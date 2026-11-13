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
  Power->State = AppleAgxDisplayPowerOn;
  Power->Transitions = 0u;
  Power->BlanksIssued = 0u;
  Power->OnsIssued = 0u;
  Power->Failures = 0u;
  Power->Busy = 0u;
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
  if (Power->State == AppleAgxDisplayPowerBlank && !Power->MonitorOff) {
    AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerUnblanking);
    ++Power->OnsIssued;
    return AppleAgxDisplayPowerActionOn;
  }
  return AppleAgxDisplayPowerActionNone;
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
    if (Outcome == AppleAgxDisplayPowerStored) {
      AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerOn);
      return;
    }
    /* ON never swaps; anything but stored leaves the broker blank, so
     * presents stay deferred (the broker would refuse them). */
    if (!refused)
      ++Power->Unexpected;
    AppleAgxDisplayPowerMove(Power, AppleAgxDisplayPowerBlank);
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
