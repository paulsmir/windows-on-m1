#include "apple_agx_brightness.h"

#define APPLE_AGX_BRIGHTNESS_NULL ((void *)0)

APPLE_AGX_BRIGHTNESS_BOOL AppleAgxBrightnessRangeValid(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range) {
  return Range != APPLE_AGX_BRIGHTNESS_NULL && Range->MinMnits != 0u &&
                 Range->MinMnits < Range->MaxMnits &&
                 Range->MaxMnits <= APPLE_AGX_BRIGHTNESS_MAX_MNITS
             ? APPLE_AGX_BRIGHTNESS_TRUE
             : APPLE_AGX_BRIGHTNESS_FALSE;
}

void AppleAgxBrightnessRangeVisible(APPLE_AGX_BRIGHTNESS_RANGE *Range) {
  APPLE_AGX_BRIGHTNESS_U32 floor;
  if (!AppleAgxBrightnessRangeValid(Range))
    return;
  floor = Range->MaxMnits / APPLE_AGX_BRIGHTNESS_VISIBLE_DIVISOR;
  if (Range->MinMnits < floor)
    Range->MinMnits = floor;
}

APPLE_AGX_BRIGHTNESS_U32 AppleAgxBrightnessClamp(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U32 Mnits) {
  if (!AppleAgxBrightnessRangeValid(Range))
    return 0u;
  if (Mnits < Range->MinMnits)
    return Range->MinMnits;
  if (Mnits > Range->MaxMnits)
    return Range->MaxMnits;
  return Mnits;
}

APPLE_AGX_BRIGHTNESS_U32 AppleAgxBrightnessPercentToMillinits(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U8 Percent) {
  APPLE_AGX_BRIGHTNESS_U64 p;
  APPLE_AGX_BRIGHTNESS_U64 span;

  if (!AppleAgxBrightnessRangeValid(Range))
    return 0u;
  p = Percent > APPLE_AGX_BRIGHTNESS_MAX_PERCENT
          ? (APPLE_AGX_BRIGHTNESS_U64)APPLE_AGX_BRIGHTNESS_MAX_PERCENT
          : (APPLE_AGX_BRIGHTNESS_U64)Percent;
  if (p < APPLE_AGX_BRIGHTNESS_MIN_PERCENT)
    p = APPLE_AGX_BRIGHTNESS_MIN_PERCENT;
  span = (APPLE_AGX_BRIGHTNESS_U64)(Range->MaxMnits - Range->MinMnits);
  /* span <= 65535000 and p * p <= 10000: the product fits in 64 bits and
   * the quotient is at most span. */
  return Range->MinMnits +
         (APPLE_AGX_BRIGHTNESS_U32)(span * (p * p - 1u) /
                                    ((APPLE_AGX_BRIGHTNESS_U64)
                                         APPLE_AGX_BRIGHTNESS_MAX_PERCENT *
                                     APPLE_AGX_BRIGHTNESS_MAX_PERCENT - 1u));
}

APPLE_AGX_BRIGHTNESS_U8 AppleAgxBrightnessMillinitsToPercent(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U32 Mnits) {
  APPLE_AGX_BRIGHTNESS_U32 best = APPLE_AGX_BRIGHTNESS_MIN_PERCENT;
  APPLE_AGX_BRIGHTNESS_U32 best_distance = 0xffffffffu;
  APPLE_AGX_BRIGHTNESS_U32 level;

  if (!AppleAgxBrightnessRangeValid(Range))
    return APPLE_AGX_BRIGHTNESS_MIN_PERCENT;
  for (level = APPLE_AGX_BRIGHTNESS_MIN_PERCENT; level <= APPLE_AGX_BRIGHTNESS_MAX_PERCENT; ++level) {
    APPLE_AGX_BRIGHTNESS_U32 value = AppleAgxBrightnessPercentToMillinits(
        Range, (APPLE_AGX_BRIGHTNESS_U8)level);
    APPLE_AGX_BRIGHTNESS_U32 distance =
        value > Mnits ? value - Mnits : Mnits - value;
    if (distance < best_distance) {
      best_distance = distance;
      best = level;
    }
  }
  return (APPLE_AGX_BRIGHTNESS_U8)best;
}

void AppleAgxBrightnessCoalescerInit(APPLE_AGX_BRIGHTNESS_COALESCER *State,
                                     APPLE_AGX_BRIGHTNESS_U32 AppliedMnits) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL)
    return;
  State->Desired = AppliedMnits;
  State->InFlight = 0u;
  State->Applied = AppliedMnits;
  State->InFlightValid = APPLE_AGX_BRIGHTNESS_FALSE;
  State->Dirty = APPLE_AGX_BRIGHTNESS_FALSE;
  State->Requests = 0u;
  State->Submissions = 0u;
  State->BusyRetries = 0u;
  State->Completions = 0u;
  State->Failures = 0u;
}

/* What the broker will hold once the in-flight request (if any) lands. */
static APPLE_AGX_BRIGHTNESS_U32 AppleAgxBrightnessPending(
    const APPLE_AGX_BRIGHTNESS_COALESCER *State) {
  return State->InFlightValid ? State->InFlight : State->Applied;
}

void AppleAgxBrightnessRequest(APPLE_AGX_BRIGHTNESS_COALESCER *State,
                               APPLE_AGX_BRIGHTNESS_U32 Mnits) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL)
    return;
  ++State->Requests;
  State->Desired = Mnits;
  State->Dirty = Mnits != AppleAgxBrightnessPending(State)
                     ? APPLE_AGX_BRIGHTNESS_TRUE
                     : APPLE_AGX_BRIGHTNESS_FALSE;
}

APPLE_AGX_BRIGHTNESS_BOOL AppleAgxBrightnessTakeSubmission(
    APPLE_AGX_BRIGHTNESS_COALESCER *State, APPLE_AGX_BRIGHTNESS_U32 *Mnits) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL ||
      Mnits == APPLE_AGX_BRIGHTNESS_NULL || !State->Dirty ||
      State->InFlightValid)
    return APPLE_AGX_BRIGHTNESS_FALSE;
  State->InFlight = State->Desired;
  State->InFlightValid = APPLE_AGX_BRIGHTNESS_TRUE;
  State->Dirty = APPLE_AGX_BRIGHTNESS_FALSE;
  ++State->Submissions;
  *Mnits = State->InFlight;
  return APPLE_AGX_BRIGHTNESS_TRUE;
}

void AppleAgxBrightnessComplete(APPLE_AGX_BRIGHTNESS_COALESCER *State) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL || !State->InFlightValid)
    return;
  ++State->Completions;
  State->Applied = State->InFlight;
  State->InFlightValid = APPLE_AGX_BRIGHTNESS_FALSE;
  State->Dirty = State->Desired != State->Applied
                     ? APPLE_AGX_BRIGHTNESS_TRUE
                     : APPLE_AGX_BRIGHTNESS_FALSE;
}

void AppleAgxBrightnessBusy(APPLE_AGX_BRIGHTNESS_COALESCER *State) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL || !State->InFlightValid)
    return;
  ++State->BusyRetries;
  State->InFlightValid = APPLE_AGX_BRIGHTNESS_FALSE;
  State->Dirty = State->Desired != State->Applied
                     ? APPLE_AGX_BRIGHTNESS_TRUE
                     : APPLE_AGX_BRIGHTNESS_FALSE;
}

void AppleAgxBrightnessFail(APPLE_AGX_BRIGHTNESS_COALESCER *State) {
  if (State == APPLE_AGX_BRIGHTNESS_NULL || !State->InFlightValid)
    return;
  ++State->Failures;
  State->Applied = 0u; /* never a request's value */
  State->InFlightValid = APPLE_AGX_BRIGHTNESS_FALSE;
  /* Only a value newer than the failed one: it becomes InFlight when taken,
   * so a failure repeats nothing. */
  State->Dirty = State->Desired != State->InFlight
                     ? APPLE_AGX_BRIGHTNESS_TRUE
                     : APPLE_AGX_BRIGHTNESS_FALSE;
}
