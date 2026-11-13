#include "render_admission.h"

/* B1 step A: display off/on for the internal panel (design
 * investigation/analysis/COMPLETENESS-B1B3B4-display-off-sleep-lid.md).
 *
 * Inputs (PASSIVE_LEVEL, serialized by DisplayPower.Lock):
 * - DxgkDdiSetPowerState for the video-output child: the monitor D-state;
 * - DxgkDdiSetVidPnSourceVisibility: recorded, re-offers an owed command;
 * - DxgkDdiNotifyAcpiEvent: a lid power-state event is recorded.
 * The pure machine (apple_agx_display_power.c) decides the broker command;
 * the scan-out runtime issues it (scanout_windows.c).  Without the broker
 * capability nothing reaches the broker and every DDI answers as before;
 * the Wom1DisplayPower receipt is recorded either way. */

static ULONG AdmissionDisplayPowerNowMs(void) {
  return (ULONG)(KeQueryInterruptTime() / 10000ULL);
}

static VOID AdmissionDisplayPowerEvent(ADMISSION_DISPLAY_POWER *Power,
                                       ULONG Kind, ULONG Argument,
                                       ULONG Detail, ULONG From, ULONG To) {
  ADMISSION_DISPLAY_POWER_RECEIPT *receipt = &Power->Receipt;
  ADMISSION_DISPLAY_POWER_EVENT *event;
  ULONG ordinal = (ULONG)InterlockedIncrement(&receipt->Events);

  event = &receipt->Ring[(ordinal - 1u) % ADMISSION_DISPLAY_POWER_EVENTS];
  event->Ordinal = ordinal;
  event->Kind = Kind;
  event->Argument = Argument;
  event->Detail = Detail;
  event->States = (From & 0xffu) | ((To & 0xffu) << 8u);
  event->TimeMs = AdmissionDisplayPowerNowMs();
}

static VOID AdmissionDisplayPowerSnapshot(ADMISSION_DISPLAY_POWER *Power) {
  ADMISSION_DISPLAY_POWER_RECEIPT *receipt = &Power->Receipt;
  const APPLE_AGX_DISPLAY_POWER *machine = &Power->Machine;

  receipt->Supported = machine->Supported ? 1 : 0;
  receipt->State = (LONG)machine->State;
  receipt->MonitorOff = machine->MonitorOff ? 1 : 0;
  receipt->SourceVisible = machine->SourceVisible ? 1 : 0;
}

/* A new scan-out (or one that lost or gained the capability) starts lit:
 * the machine restarts in On, keeping the last monitor and visibility
 * inputs. */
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

static APPLE_AGX_DISPLAY_POWER_OUTCOME AdmissionDisplayPowerOutcome(
    ULONG Submit) {
  switch (Submit) {
  case ADMISSION_DISPLAY_POWER_SUBMIT_STORED:
    return AppleAgxDisplayPowerStored;
  case ADMISSION_DISPLAY_POWER_SUBMIT_PENDING:
    return AppleAgxDisplayPowerSwapPending;
  case ADMISSION_DISPLAY_POWER_SUBMIT_BUSY:
    return AppleAgxDisplayPowerBusy;
  default:
    return AppleAgxDisplayPowerFailed;
  }
}

/* Blanking -> Blank once the ISR saw the blank swap latch (WaitMs bounds
 * the wait for a pending one). */
static VOID AdmissionDisplayPowerTakeLatch(ADMISSION_CONTEXT *Context,
                                           ULONG WaitMs) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  ULONG from = (ULONG)power->Machine.State;

  if (power->Machine.State != AppleAgxDisplayPowerBlanking ||
      !AdmissionScanoutDisplayPowerTakeLatch(Context, WaitMs))
    return;
  AppleAgxDisplayPowerComplete(&power->Machine,
                               AppleAgxDisplayPowerActionBlank,
                               AppleAgxDisplayPowerLatched);
  InterlockedIncrement(&power->Receipt.Latches);
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_LATCH, 0u,
                             (ULONG)AppleAgxDisplayPowerActionBlank, from,
                             (ULONG)power->Machine.State);
}

/* Issues the owed command and the one after it at most (a refusal is
 * re-offered by the next input, never retried in a loop here). */
static VOID AdmissionDisplayPowerRun(ADMISSION_CONTEXT *Context,
                                     APPLE_AGX_DISPLAY_POWER_ACTION Action) {
  ADMISSION_DISPLAY_POWER *power = &Context->DisplayPower;
  ULONG round;

  for (round = 0u; round < 2u && Action != AppleAgxDisplayPowerActionNone;
       ++round) {
    ULONG from = (ULONG)power->Machine.LastFrom;
    ULONG submit;
    APPLE_AGX_DISPLAY_POWER_OUTCOME outcome;

    if (Action == AppleAgxDisplayPowerActionBlank)
      InterlockedIncrement(&power->Receipt.Blanks);
    else
      InterlockedIncrement(&power->Receipt.Ons);
    submit = AdmissionScanoutDisplayPowerSubmit(
        Context, Action == AppleAgxDisplayPowerActionBlank
                     ? APPLE_AGX_SCANOUT_DISPLAY_BLANK
                     : APPLE_AGX_SCANOUT_DISPLAY_ON);
    outcome = AdmissionDisplayPowerOutcome(submit);
    switch (outcome) {
    case AppleAgxDisplayPowerStored:
      InterlockedIncrement(&power->Receipt.Stored);
      break;
    case AppleAgxDisplayPowerSwapPending:
      InterlockedIncrement(&power->Receipt.Pending);
      break;
    case AppleAgxDisplayPowerBusy:
      InterlockedIncrement(&power->Receipt.Busy);
      break;
    default:
      InterlockedIncrement(&power->Receipt.Failed);
      break;
    }
    AppleAgxDisplayPowerComplete(&power->Machine, Action, outcome);
    AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_TRANSITION,
                               submit, (ULONG)Action, from,
                               (ULONG)power->Machine.State);
    /* Flips follow the machine: deferred unless On. */
    AdmissionScanoutDisplayPowerShow(
        Context, AppleAgxDisplayPowerPresentsShown(&power->Machine) ? TRUE
                                                                    : FALSE);
    if (outcome == AppleAgxDisplayPowerBusy ||
        outcome == AppleAgxDisplayPowerFailed)
      break;
    Action = AppleAgxDisplayPowerNextAction(&power->Machine);
  }
  power->Receipt.Transitions = (LONG)power->Machine.Transitions;
  power->Receipt.Unexpected = (LONG)power->Machine.Unexpected;
}

static VOID AdmissionDisplayPowerLock(ADMISSION_DISPLAY_POWER *Power) {
  (void)KeWaitForSingleObject(&Power->Lock, Executive, KernelMode, FALSE,
                              NULL);
}

static VOID AdmissionDisplayPowerUnlock(ADMISSION_DISPLAY_POWER *Power) {
  (void)KeReleaseMutex(&Power->Lock, FALSE);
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

/* DxgkDdiSetPowerState for a child.  Without the capability: SUCCESS for
 * every argument, as before.  With it: only the video-output child and
 * D0..D3 are taken (INVALID_PARAMETER otherwise); D1..D3 blank the panel,
 * D0 lights it again.  A refused broker command leaves the panel lit (blank)
 * or dark (on), is recorded, and is re-offered by the next input; the DDI
 * still succeeds (the panel state is not a device failure). */
_Use_decl_annotations_ NTSTATUS AdmissionDisplayPowerSetChild(
    ADMISSION_CONTEXT *Context, ULONG DeviceUid,
    DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType) {
  ADMISSION_DISPLAY_POWER *power;
  NTSTATUS status = STATUS_SUCCESS;
  ULONG from;

  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_SUCCESS;
  power = &Context->DisplayPower;
  AdmissionDisplayPowerLock(power);
  AdmissionDisplayPowerSync(Context);
  InterlockedIncrement(&power->Receipt.ChildCalls);
  from = (ULONG)power->Machine.State;
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_CHILD_POWER,
                             (ULONG)DevicePowerState, (ULONG)ActionType, from,
                             from);
  if (power->Machine.Supported) {
    if (DeviceUid != ADMISSION_DISPLAY_CHILD_UID ||
        DevicePowerState < PowerDeviceD0 ||
        DevicePowerState > PowerDeviceD3) {
      InterlockedIncrement(&power->Receipt.ChildRefusals);
      status = STATUS_INVALID_PARAMETER;
    } else {
      /* D0 after a blank: its swap must have latched first. */
      AdmissionDisplayPowerTakeLatch(
          Context, DevicePowerState == PowerDeviceD0 ? 100u : 0u);
      AdmissionDisplayPowerRun(
          Context, AppleAgxDisplayPowerSetMonitor(
                       &power->Machine, DevicePowerState != PowerDeviceD0
                                            ? APPLE_AGX_DISPLAY_POWER_TRUE
                                            : APPLE_AGX_DISPLAY_POWER_FALSE));
    }
  } else {
    /* Recorded for the receipt; nothing is owed without the capability. */
    power->Machine.MonitorOff = DevicePowerState != PowerDeviceD0
                                    ? APPLE_AGX_DISPLAY_POWER_TRUE
                                    : APPLE_AGX_DISPLAY_POWER_FALSE;
  }
  AdmissionDisplayPowerSnapshot(power);
  AdmissionDisplayPowerUnlock(power);
  AdmissionRecordDisplayPower(Context);
  return status;
}

_Use_decl_annotations_ VOID AdmissionDisplayPowerVisibility(
    ADMISSION_CONTEXT *Context, BOOLEAN Visible) {
  ADMISSION_DISPLAY_POWER *power;
  ULONG from;

  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  power = &Context->DisplayPower;
  AdmissionDisplayPowerLock(power);
  AdmissionDisplayPowerSync(Context);
  InterlockedIncrement(&power->Receipt.VisibilityCalls);
  from = (ULONG)power->Machine.State;
  AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_VISIBILITY,
                             Visible ? 1u : 0u, 0u, from, from);
  if (power->Machine.Supported) {
    AdmissionDisplayPowerTakeLatch(Context, 0u);
    AdmissionDisplayPowerRun(
        Context, AppleAgxDisplayPowerSetVisible(
                     &power->Machine, Visible ? APPLE_AGX_DISPLAY_POWER_TRUE
                                              : APPLE_AGX_DISPLAY_POWER_FALSE));
  } else {
    power->Machine.SourceVisible = Visible ? APPLE_AGX_DISPLAY_POWER_TRUE
                                           : APPLE_AGX_DISPLAY_POWER_FALSE;
  }
  AdmissionDisplayPowerSnapshot(power);
  AdmissionDisplayPowerUnlock(power);
  AdmissionRecordDisplayPower(Context);
}

/* DxgkDdiNotifyAcpiEvent: a lid power-state event (DxgkPowerStateEvent,
 * PO_CB_LID_SWITCH_STATE) is recorded with its raw Argument and accepted
 * (AcpiFlags 0) when the capability is present; every other event, and the
 * lid without the capability, stays STATUS_NOT_SUPPORTED as before.  The
 * lid itself belongs to the lid device and the power policy (design 2). */
_Use_decl_annotations_ NTSTATUS AdmissionDisplayPowerAcpiEvent(
    ADMISSION_CONTEXT *Context, DXGK_EVENT_TYPE EventType, ULONG Event,
    PVOID Argument, PULONG AcpiFlags) {
  ADMISSION_DISPLAY_POWER *power;
  BOOLEAN lid = EventType == DxgkPowerStateEvent &&
                        Event == PO_CB_LID_SWITCH_STATE
                    ? TRUE
                    : FALSE;
  BOOLEAN accepted;
  ULONG state;

  if (AcpiFlags != NULL)
    *AcpiFlags = 0;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_NOT_SUPPORTED;
  power = &Context->DisplayPower;
  AdmissionDisplayPowerLock(power);
  AdmissionDisplayPowerSync(Context);
  state = (ULONG)power->Machine.State;
  if (lid) {
    InterlockedIncrement(&power->Receipt.LidEvents);
    power->Receipt.LastLid = (LONG)(ULONG_PTR)Argument;
    AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_LID,
                               (ULONG)(ULONG_PTR)Argument, Event, state,
                               state);
  } else {
    InterlockedIncrement(&power->Receipt.OtherAcpiEvents);
    power->Receipt.LastAcpiType = (LONG)EventType;
    power->Receipt.LastAcpiEvent = (LONG)Event;
    AdmissionDisplayPowerEvent(power, ADMISSION_DISPLAY_POWER_EVENT_ACPI_OTHER,
                               (ULONG)EventType, Event, state, state);
  }
  accepted = lid && power->Machine.Supported ? TRUE : FALSE;
  AdmissionDisplayPowerSnapshot(power);
  AdmissionDisplayPowerUnlock(power);
  AdmissionRecordDisplayPower(Context);
  return accepted ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}
