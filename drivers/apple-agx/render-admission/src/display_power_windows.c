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
 * Only the child's D1..D3 makes the panel dark.  Microsoft
 * (DXGKARG_COMMITVIDPN_FLAGS): a driver should not rely on a later
 * SetPowerState, e.g. at a resume.  So each of these brings the light back:
 *   - child D0;
 *   - the source made visible;
 *   - a commit with an active path and neither flag set (a mode change with
 *     the monitor on);
 *   - a commit with an active path followed by the mode set's primary or a
 *     flip.  PathPowerTransition
 *     is set for off and for on alike: at EXP3273's display-off Windows
 *     committed with it, PathPoweredOff clear, 5 ms before the standby event,
 *     and sent neither; at the wake both came at once.
 * None of them does while the panel has no path (another screen is the only
 * one): it stays dark until a commit gives it one.  The light comes with the
 * picture held for the source while its memory is still its own, else black.
 * If ON is refused, flips are shown again anyway and the broker's lease runs
 * out; if Windows runs no more worker threads, the renewals stop and the
 * lease runs out. */

/* All waits of one call from Windows together, by the clock: a 1 ms sleep
 * lasts up to a clock tick (15.6 ms).  The broker fails a swap that did not
 * latch within 100 ms. */
#define ADMISSION_DISPLAY_POWER_BUDGET_MS 300u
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

/* A new scan-out starts lit: the machine restarts in On with the monitor on
 * and keeps the visibility. */
static VOID AdmissionDisplayPowerSync(ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  APPLE_AGX_DISPLAY_POWER_BOOL supported =
      AdmissionScanoutDisplayPowerAdvertised(Context)
          ? APPLE_AGX_DISPLAY_POWER_TRUE
          : APPLE_AGX_DISPLAY_POWER_FALSE;
  LONG generation =
      InterlockedCompareExchange(&power->ScanoutGeneration, 0, 0);
  /* An off that the old scan-out was told is not repeated for the new one. */
  APPLE_AGX_DISPLAY_POWER_BOOL off = generation == power->SeenGeneration
                                         ? power->Machine.MonitorOff
                                         : APPLE_AGX_DISPLAY_POWER_FALSE;
  APPLE_AGX_DISPLAY_POWER_BOOL visible = power->Machine.SourceVisible;

  AppleAgxDisplayPowerSetPath(&power->Machine,
                              Context->DisplayActive
                                  ? APPLE_AGX_DISPLAY_POWER_TRUE
                                  : APPLE_AGX_DISPLAY_POWER_FALSE);
  if (generation == power->SeenGeneration &&
      supported == power->Machine.Supported)
    return;
  AppleAgxDisplayPowerInit(&power->Machine, supported);
  power->Machine.MonitorOff = off;
  power->Machine.SourceVisible = visible;
  AppleAgxDisplayPowerSetPath(&power->Machine,
                              Context->DisplayActive
                                  ? APPLE_AGX_DISPLAY_POWER_TRUE
                                  : APPLE_AGX_DISPLAY_POWER_FALSE);
  power->SeenGeneration = generation;
}

static VOID AdmissionDisplayPowerStartBudget(ADMISSION_DISPLAY_POWER *Power) {
  Power->Deadline100ns =
      KeQueryInterruptTime() + ADMISSION_DISPLAY_POWER_BUDGET_MS * 10000ULL;
}

/* Blanking -> Blank when the blank swap latched, -> On when it failed.  Not
 * over at once, or with Wait within the budget: -> On with GiveUp, else it
 * stays pending. */
static VOID AdmissionDisplayPowerTakeSwap(ADMISSION_CONTEXT *Context,
                                          BOOLEAN Wait, BOOLEAN GiveUp) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  ULONG from = (ULONG)power->Machine.State;
  ULONG swap;

  if (power->Machine.State != AppleAgxDisplayPowerBlanking)
    return;
  swap = AdmissionScanoutDisplayPowerTakeSwap(
      Context, Wait ? power->Deadline100ns : 0ULL);
  if (swap == ADMISSION_DISPLAY_POWER_SWAP_PENDING && !GiveUp)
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
        Context, APPLE_AGX_SCANOUT_DISPLAY_BLANK, power->Deadline100ns);
  } else {
    InterlockedIncrement(&power->Receipt.Ons);
    while ((submit = AdmissionScanoutDisplayPowerSubmit(
                Context, APPLE_AGX_SCANOUT_DISPLAY_ON,
                power->Deadline100ns)) !=
               ADMISSION_DISPLAY_POWER_SUBMIT_STORED &&
           tries < ADMISSION_DISPLAY_POWER_ON_TRIES &&
           KeQueryInterruptTime() < power->Deadline100ns) {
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

/* The monitor is on.  A blank swap still outstanding must be over first. */
static VOID AdmissionDisplayPowerOn(ADMISSION_CONTEXT *Context) {
  AdmissionDisplayPowerTakeSwap(Context, TRUE, TRUE);
  AdmissionDisplayPowerRun(
      Context,
      AppleAgxDisplayPowerSetMonitor(&Context->DisplayPower.Machine,
                                     APPLE_AGX_DISPLAY_POWER_FALSE));
}

/* The monitor is off.  Returns with the swap over: Windows may stop the
 * adapter next, and a scan-out with a swap outstanding does not stop. */
static VOID AdmissionDisplayPowerOff(ADMISSION_CONTEXT *Context) {
  AdmissionDisplayPowerTakeSwap(Context, FALSE, FALSE);
  AdmissionDisplayPowerRun(
      Context,
      AppleAgxDisplayPowerSetMonitor(&Context->DisplayPower.Machine,
                                     APPLE_AGX_DISPLAY_POWER_TRUE));
  AdmissionDisplayPowerTakeSwap(Context, TRUE, FALSE);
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
  AdmissionDisplayPowerStartBudget(power);
  InterlockedIncrement(&power->Receipt.ChildCalls);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_CHILD_POWER,
                             (ULONG)DevicePowerState, (ULONG)ActionType,
                             (ULONG)power->Machine.State);
  if (DeviceUid != ADMISSION_DISPLAY_CHILD_UID ||
      DevicePowerState < PowerDeviceD0 || DevicePowerState > PowerDeviceD3) {
    InterlockedIncrement(&power->Receipt.ChildIgnored);
  } else {
    if (off)
      AdmissionDisplayPowerOff(Context);
    else
      AdmissionDisplayPowerOn(Context);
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
  AdmissionDisplayPowerStartBudget(power);
  InterlockedIncrement(&power->Receipt.VisibilityCalls);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_VISIBILITY,
                             Visible ? 1u : 0u,
                             Context->DisplayActive ? 1u : 0u,
                             (ULONG)power->Machine.State);
  AdmissionDisplayPowerTakeSwap(Context, Visible, Visible);
  AdmissionDisplayPowerRun(
      Context, AppleAgxDisplayPowerSetVisible(
                   &power->Machine, Visible ? APPLE_AGX_DISPLAY_POWER_TRUE
                                            : APPLE_AGX_DISPLAY_POWER_FALSE));
  AdmissionDisplayPowerTakeSwap(Context, TRUE, FALSE);
  AdmissionDisplayPowerPublish(Context);
  (void)KeReleaseMutex(&power->Lock, FALSE);
}

_Use_decl_annotations_ VOID AdmissionDisplayPowerCommit(
    ADMISSION_CONTEXT *Context, ULONG Flags, BOOLEAN Active) {
  ADMISSION_DISPLAY_POWER *power;

  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !AdmissionScanoutDisplayPowerEnabled(Context))
    return;
  power = &Context->DisplayPower;
  (void)KeWaitForSingleObject(&power->Lock, Executive, KernelMode, FALSE, NULL);
  AdmissionDisplayPowerSync(Context);
  AdmissionDisplayPowerStartBudget(power);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_COMMIT, Flags,
                             Active ? 1u : 0u, (ULONG)power->Machine.State);
  /* A D0 that came while there was no path is honoured by any of them. */
  if (Active && (Flags == 0u || !power->Machine.MonitorOff))
    AdmissionDisplayPowerOn(Context);
  AdmissionDisplayPowerPublish(Context);
  (void)KeReleaseMutex(&power->Lock, FALSE);
}

/* From the worker: a picture followed a commit on the dark panel.  Asked again
 * under the lock, because the monitor may have gone off anew. */
_Use_decl_annotations_ VOID AdmissionDisplayPowerWake(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;

  (void)KeWaitForSingleObject(&power->Lock, Executive, KernelMode, FALSE, NULL);
  if (AdmissionScanoutDisplayWakeDue(Context)) {
    AdmissionDisplayPowerSync(Context);
    AdmissionDisplayPowerStartBudget(power);
    AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_WAKE, 0u,
                               0u, (ULONG)power->Machine.State);
    AdmissionDisplayPowerOn(Context);
    AdmissionDisplayPowerPublish(Context);
  }
  (void)KeReleaseMutex(&power->Lock, FALSE);
}

/* From the worker.  A lost lease (the broker lit the panel although Windows
 * runs) is recorded only: a lit panel does no harm, and a second BLANK would
 * hide the fault. */
_Use_decl_annotations_ VOID AdmissionDisplayPowerRenew(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;

  (void)KeWaitForSingleObject(&power->Lock, Executive, KernelMode, FALSE, NULL);
  if (AdmissionScanoutDisplayPowerRenew(Context)) {
    AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_LEASE_LOST,
                               0u, 0u, (ULONG)power->Machine.State);
    AdmissionDisplayPowerPublish(Context);
  }
  (void)KeReleaseMutex(&power->Lock, FALSE);
}
