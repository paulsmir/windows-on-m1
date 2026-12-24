#include "render_admission.h"

/* Internal-panel power: the monitor D-state Windows sends
 * (DxgkDdiSetPowerState for the video-output child) becomes one broker BLANK
 * or ON.  DCP and scan-out keep running; only the surface and the backlight
 * go away.
 *
 * REG_DWORD Wom1DisplayPower (device key, read at scan-out start):
 *   absent or any other value: every entry point returns at once;
 *   1, broker without CAP_DISPLAY_POWER: the calls are recorded only;
 *   1, broker with it: the calls are recorded and the panel follows them;
 *   2: as 1 without lease renewals, to see the broker light the panel.
 *
 * Who brings the picture back: Windows (D0 -> ON, then the next flip); if ON
 * is refused, flips are shown again anyway and the broker's lease runs out;
 * if Windows stops running, the renewals stop and the lease runs out. */

/* The broker fails a swap that did not latch within 100 ms. */
#define ADMISSION_DISPLAY_POWER_SWAP_WAIT_MS 300u
#define ADMISSION_DISPLAY_POWER_ON_TRIES 3u

static VOID AdmissionDisplayPowerEvent(ADMISSION_DISPLAY_POWER *Power,
                                       ULONG Kind, ULONG Argument,
                                       ULONG Detail, ULONG From) {
  ADMISSION_DISPLAY_POWER_RECEIPT *receipt = &Power->Receipt;
  ADMISSION_DISPLAY_POWER_EVENT *event;
  ULONG ordinal = (ULONG)InterlockedIncrement(&receipt->Events);

  event = &receipt->Ring[(ordinal - 1u) % ADMISSION_DISPLAY_POWER_EVENTS];
  event->Ordinal = ordinal;
  event->Kind = Kind;
  event->Argument = Argument;
  event->Detail = Detail;
  event->States =
      (From & 0xffu) | (((ULONG)Power->Machine.State & 0xffu) << 8u);
  event->TimeMs = (ULONG)(KeQueryInterruptTime() / 10000ULL);
}

/* A new scan-out starts lit: the machine restarts in On and keeps the last
 * two inputs. */
static VOID AdmissionDisplayPowerSync(ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  APPLE_AGX_DISPLAY_POWER_BOOL supported =
      AdmissionScanoutDisplayPowerAdvertised(Context)
          ? APPLE_AGX_DISPLAY_POWER_TRUE
          : APPLE_AGX_DISPLAY_POWER_FALSE;
  LONG generation =
      InterlockedCompareExchange(&power->ScanoutGeneration, 0, 0);
  APPLE_AGX_DISPLAY_POWER_BOOL off = power->Machine.MonitorOff;
  APPLE_AGX_DISPLAY_POWER_BOOL visible = power->Machine.SourceVisible;

  if (generation == power->SeenGeneration &&
      supported == power->Machine.Supported)
    return;
  AppleAgxDisplayPowerInit(&power->Machine, supported);
  power->Machine.MonitorOff = off;
  power->Machine.SourceVisible = visible;
  power->SeenGeneration = generation;
}

/* Blanking -> Blank when the blank swap latched, -> On when it failed or did
 * not finish within WaitMs (WaitMs 0: a pending swap stays pending). */
static VOID AdmissionDisplayPowerTakeSwap(ADMISSION_CONTEXT *Context,
                                          ULONG WaitMs) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  ULONG from = (ULONG)power->Machine.State;
  ULONG swap;

  if (power->Machine.State != AppleAgxDisplayPowerBlanking)
    return;
  swap = AdmissionScanoutDisplayPowerTakeSwap(Context, WaitMs);
  if (swap == ADMISSION_DISPLAY_POWER_SWAP_PENDING && WaitMs == 0u)
    return;
  if (swap == ADMISSION_DISPLAY_POWER_SWAP_LATCHED)
    InterlockedIncrement(&power->Receipt.SwapLatches);
  else if (swap == ADMISSION_DISPLAY_POWER_SWAP_PENDING)
    InterlockedIncrement(&power->Receipt.SwapTimeouts);
  else
    InterlockedIncrement(&power->Receipt.SwapFailures);
  AppleAgxDisplayPowerComplete(&power->Machine,
                               AppleAgxDisplayPowerActionBlank,
                               swap == ADMISSION_DISPLAY_POWER_SWAP_LATCHED
                                   ? AppleAgxDisplayPowerLatched
                                   : AppleAgxDisplayPowerFailed);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_SWAP, swap,
                             0u, from);
  if (AppleAgxDisplayPowerPresentsShown(&power->Machine))
    AdmissionScanoutDisplayPowerShow(Context);
}

/* Issues the owed command.  A refused BLANK is offered again by the next
 * input; a refused ON is tried a few times and then forced (machine). */
static VOID AdmissionDisplayPowerRun(ADMISSION_CONTEXT *Context,
                                     APPLE_AGX_DISPLAY_POWER_ACTION Action) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  APPLE_AGX_DISPLAY_POWER_OUTCOME outcome;
  ULONG from = (ULONG)power->Machine.LastFrom;
  ULONG submit;
  ULONG tries = 1u;

  if (Action == AppleAgxDisplayPowerActionNone)
    return;
  if (Action == AppleAgxDisplayPowerActionBlank) {
    InterlockedIncrement(&power->Receipt.Blanks);
    submit = AdmissionScanoutDisplayPowerSubmit(
        Context, APPLE_AGX_SCANOUT_DISPLAY_BLANK);
  } else {
    InterlockedIncrement(&power->Receipt.Ons);
    while ((submit = AdmissionScanoutDisplayPowerSubmit(
                Context, APPLE_AGX_SCANOUT_DISPLAY_ON)) !=
               ADMISSION_DISPLAY_POWER_SUBMIT_STORED &&
           tries < ADMISSION_DISPLAY_POWER_ON_TRIES) {
      LARGE_INTEGER interval;
      interval.QuadPart = -200000LL; /* 20 ms: more than one refresh */
      (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
      ++tries;
    }
  }
  switch (submit) {
  case ADMISSION_DISPLAY_POWER_SUBMIT_STORED:
    InterlockedIncrement(&power->Receipt.Stored);
    outcome = AppleAgxDisplayPowerStored;
    break;
  case ADMISSION_DISPLAY_POWER_SUBMIT_PENDING:
    InterlockedIncrement(&power->Receipt.Pending);
    outcome = AppleAgxDisplayPowerSwapPending;
    break;
  case ADMISSION_DISPLAY_POWER_SUBMIT_BUSY:
    InterlockedIncrement(&power->Receipt.Busy);
    outcome = AppleAgxDisplayPowerBusy;
    break;
  default:
    InterlockedIncrement(&power->Receipt.Failed);
    outcome = AppleAgxDisplayPowerFailed;
    break;
  }
  AppleAgxDisplayPowerComplete(&power->Machine, Action, outcome);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_TRANSITION,
                             submit, (ULONG)Action, from);
  if (AppleAgxDisplayPowerPresentsShown(&power->Machine))
    AdmissionScanoutDisplayPowerShow(Context);
}

static VOID AdmissionDisplayPowerPublish(ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  ADMISSION_DISPLAY_POWER_RECEIPT *receipt = &power->Receipt;

  receipt->Supported = power->Machine.Supported ? 1 : 0;
  receipt->State = (LONG)power->Machine.State;
  receipt->MonitorOff = power->Machine.MonitorOff ? 1 : 0;
  receipt->SourceVisible = power->Machine.SourceVisible ? 1 : 0;
  receipt->Transitions = (LONG)power->Machine.Transitions;
  receipt->Unexpected = (LONG)power->Machine.Unexpected;
  receipt->ForcedOns = (LONG)power->Machine.ForcedOns;
  AdmissionRecordDisplayPower(Context);
}

_Use_decl_annotations_ VOID AdmissionDisplayPowerInitialize(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;

  KeInitializeMutex(&power->Lock, 0u);
  AppleAgxDisplayPowerInit(&power->Machine, APPLE_AGX_DISPLAY_POWER_FALSE);
  power->ScanoutGeneration = 0;
  power->SeenGeneration = 0;
  RtlZeroMemory((VOID *)&power->Receipt, sizeof(power->Receipt));
  power->Receipt.Version = (LONG)ADMISSION_DISPLAY_POWER_RECEIPT_VERSION;
  power->Receipt.Bytes = (LONG)sizeof(power->Receipt);
}

_Use_decl_annotations_ VOID AdmissionDisplayPowerSetChild(
    ADMISSION_CONTEXT *Context, ULONG DeviceUid,
    DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType) {
  ADMISSION_DISPLAY_POWER *power;
  BOOLEAN off;

  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !AdmissionScanoutDisplayPowerEnabled(Context))
    return;
  power = &Context->DisplayPower;
  off = DevicePowerState != PowerDeviceD0 ? TRUE : FALSE;
  (void)KeWaitForSingleObject(&power->Lock, Executive, KernelMode, FALSE, NULL);
  AdmissionDisplayPowerSync(Context);
  InterlockedIncrement(&power->Receipt.ChildCalls);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_CHILD_POWER,
                             (ULONG)DevicePowerState, (ULONG)ActionType,
                             (ULONG)power->Machine.State);
  if (DeviceUid != ADMISSION_DISPLAY_CHILD_UID ||
      DevicePowerState < PowerDeviceD0 || DevicePowerState > PowerDeviceD3) {
    InterlockedIncrement(&power->Receipt.ChildIgnored);
  } else {
    /* On after a blank: its swap must be over first. */
    AdmissionDisplayPowerTakeSwap(
        Context, off ? 0u : ADMISSION_DISPLAY_POWER_SWAP_WAIT_MS);
    AdmissionDisplayPowerRun(
        Context, AppleAgxDisplayPowerSetMonitor(
                     &power->Machine, off ? APPLE_AGX_DISPLAY_POWER_TRUE
                                          : APPLE_AGX_DISPLAY_POWER_FALSE));
  }
  AdmissionDisplayPowerPublish(Context);
  (void)KeReleaseMutex(&power->Lock, FALSE);
}

_Use_decl_annotations_ VOID AdmissionDisplayPowerVisibility(
    ADMISSION_CONTEXT *Context, BOOLEAN Visible) {
  ADMISSION_DISPLAY_POWER *power;

  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !AdmissionScanoutDisplayPowerEnabled(Context))
    return;
  power = &Context->DisplayPower;
  (void)KeWaitForSingleObject(&power->Lock, Executive, KernelMode, FALSE, NULL);
  AdmissionDisplayPowerSync(Context);
  InterlockedIncrement(&power->Receipt.VisibilityCalls);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_VISIBILITY,
                             Visible ? 1u : 0u, 0u,
                             (ULONG)power->Machine.State);
  AdmissionDisplayPowerTakeSwap(Context, 0u);
  AdmissionDisplayPowerRun(
      Context, AppleAgxDisplayPowerSetVisible(
                   &power->Machine, Visible ? APPLE_AGX_DISPLAY_POWER_TRUE
                                            : APPLE_AGX_DISPLAY_POWER_FALSE));
  AdmissionDisplayPowerPublish(Context);
  (void)KeReleaseMutex(&power->Lock, FALSE);
}
