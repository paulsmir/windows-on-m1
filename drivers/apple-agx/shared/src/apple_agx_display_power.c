#include "apple_agx_display_power.h"

#define APPLE_AGX_DISPLAY_POWER_NULL ((void *)0)

static void AppleAgxDisplayPowerMove(APPLE_AGX_DISPLAY_POWER *Power,
                                     APPLE_AGX_DISPLAY_POWER_STATE Next) {
  if (Power->State == Next)
    return;
  Power->LastFrom = Power->State;
  Power->LastTo = Next;
  Power->State = Next;
  ++Power->Transitions;
}

void AppleAgxDisplayPowerInit(APPLE_AGX_DISPLAY_POWER *Power,
                              APPLE_AGX_DISPLAY_POWER_BOOL Supported) {
  if (Power == APPLE_AGX_DISPLAY_POWER_NULL)
    return;
  Power->Supported = Supported ? APPLE_AGX_DISPLAY_POWER_TRUE
                               : APPLE_AGX_DISPLAY_POWER_FALSE;
  Power->MonitorOff = APPLE_AGX_DISPLAY_POWER_FALSE;
  Power->SourceVisible = APPLE_AGX_DISPLAY_POWER_TRUE;
  Power->PathActive = APPLE_AGX_DISPLAY_POWER_TRUE;
  Power->State = AppleAgxDisplayPowerOn;
  Power->Transitions = 0u;
  Power->BlanksIssued = 0u;
  Power->OnsIssued = 0u;
  Power->Failures = 0u;
  Power->Busy = 0u;
  Power->ForcedOns = 0u;
  Power->Unexpected = 0u;
  Power->LastFrom = AppleAgxDisplayPowerOn;
  Power->LastTo = AppleAgxDisplayPowerOn;
}

APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerNextAction(
    APPLE_AGX_DISPLAY_POWER *Power) {
  if (Power == APPLE_AGX_DISPLAY_POWER_NULL || !Power->Supported)
    return AppleAgxDisplayPowerActionNone;
  if (Power->State == AppleAgxDisplayPowerOn && Power->MonitorOff) {
    AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerBlanking);
    ++Power->BlanksIssued;
    return AppleAgxDisplayPowerActionBlank;
  }
  if (Power->State == AppleAgxDisplayPowerBlank && !Power->MonitorOff &&
      Power->PathActive) {
    AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerUnblanking);
    ++Power->OnsIssued;
    return AppleAgxDisplayPowerActionOn;
  }
  return AppleAgxDisplayPowerActionNone;
}

void AppleAgxDisplayPowerSetPath(APPLE_AGX_DISPLAY_POWER *Power,
                                 APPLE_AGX_DISPLAY_POWER_BOOL Active) {
  if (Power != APPLE_AGX_DISPLAY_POWER_NULL)
    Power->PathActive = Active ? APPLE_AGX_DISPLAY_POWER_TRUE
                               : APPLE_AGX_DISPLAY_POWER_FALSE;
}

APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerSetMonitor(
    APPLE_AGX_DISPLAY_POWER *Power, APPLE_AGX_DISPLAY_POWER_BOOL Off) {
  if (Power == APPLE_AGX_DISPLAY_POWER_NULL)
    return AppleAgxDisplayPowerActionNone;
  Power->MonitorOff = Off ? APPLE_AGX_DISPLAY_POWER_TRUE
                          : APPLE_AGX_DISPLAY_POWER_FALSE;
  return AppleAgxDisplayPowerNextAction(Power);
}

APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerSetVisible(
    APPLE_AGX_DISPLAY_POWER *Power, APPLE_AGX_DISPLAY_POWER_BOOL Visible) {
  if (Power == APPLE_AGX_DISPLAY_POWER_NULL)
    return AppleAgxDisplayPowerActionNone;
  Power->SourceVisible = Visible ? APPLE_AGX_DISPLAY_POWER_TRUE
                                 : APPLE_AGX_DISPLAY_POWER_FALSE;
  /* Windows wants the picture seen; D0 need not follow. */
  if (Visible && Power->PathActive)
    Power->MonitorOff = APPLE_AGX_DISPLAY_POWER_FALSE;
  return AppleAgxDisplayPowerNextAction(Power);
}

void AppleAgxDisplayPowerComplete(APPLE_AGX_DISPLAY_POWER *Power,
                                  APPLE_AGX_DISPLAY_POWER_ACTION Action,
                                  APPLE_AGX_DISPLAY_POWER_OUTCOME Outcome) {
  APPLE_AGX_DISPLAY_POWER_BOOL refused;

  if (Power == APPLE_AGX_DISPLAY_POWER_NULL)
    return;
  refused = Outcome == AppleAgxDisplayPowerBusy ||
                    Outcome == AppleAgxDisplayPowerFailed
                ? APPLE_AGX_DISPLAY_POWER_TRUE
                : APPLE_AGX_DISPLAY_POWER_FALSE;
  if (Outcome == AppleAgxDisplayPowerBusy)
    ++Power->Busy;
  else if (Outcome == AppleAgxDisplayPowerFailed)
    ++Power->Failures;
  if (Action == AppleAgxDisplayPowerActionBlank &&
      Power->State == AppleAgxDisplayPowerBlanking) {
    if (Outcome == AppleAgxDisplayPowerSwapPending)
      return;
    /* A refused blank leaves the panel lit: presents continue. */
    AppleAgxDisplayPowerMove(Power, refused ? AppleAgxDisplayPowerOn
                                            : AppleAgxDisplayPowerBlank);
    return;
  }
  if (Action == AppleAgxDisplayPowerActionOn &&
      Power->State == AppleAgxDisplayPowerUnblanking) {
    /* ON never swaps.  Whatever the broker answered, the next owner of the
     * picture is the present path (header: a refused ON). */
    if (Outcome != AppleAgxDisplayPowerStored) {
      ++Power->ForcedOns;
      if (!refused)
        ++Power->Unexpected;
    }
    AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerOn);
    return;
  }
  ++Power->Unexpected;
}

APPLE_AGX_DISPLAY_POWER_BOOL AppleAgxDisplayPowerPresentsShown(
    const APPLE_AGX_DISPLAY_POWER *Power) {
  return Power == APPLE_AGX_DISPLAY_POWER_NULL ||
                 Power->State == AppleAgxDisplayPowerOn
             ? APPLE_AGX_DISPLAY_POWER_TRUE
             : APPLE_AGX_DISPLAY_POWER_FALSE;
}
