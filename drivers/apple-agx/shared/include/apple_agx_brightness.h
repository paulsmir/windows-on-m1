#ifndef APPLE_AGX_BRIGHTNESS_H
#define APPLE_AGX_BRIGHTNESS_H

/* C1: internal-panel brightness, pure part (no MMIO, no locks).
 *
 * Windows side (dispmprt.h DXGK_BRIGHTNESS_INTERFACE / _2): levels are
 * percentages 0..100 (UCHAR).  Broker side (apple_agx_scanout.h
 * CAP_BRIGHTNESS): millinits inside REG_BRIGHTNESS_RANGE.  This module maps
 * one to the other with a fixed curve, clamps, and coalesces requests so at
 * most one broker request is outstanding and the newest value always wins.
 * 0 % is the range floor (the broker's 4-nit minimum), never "off". */

typedef unsigned char APPLE_AGX_BRIGHTNESS_U8;
typedef unsigned int APPLE_AGX_BRIGHTNESS_U32;
typedef unsigned long long APPLE_AGX_BRIGHTNESS_U64;
typedef unsigned char APPLE_AGX_BRIGHTNESS_BOOL;

#define APPLE_AGX_BRIGHTNESS_FALSE ((APPLE_AGX_BRIGHTNESS_BOOL)0u)
#define APPLE_AGX_BRIGHTNESS_TRUE ((APPLE_AGX_BRIGHTNESS_BOOL)1u)
#define APPLE_AGX_BRIGHTNESS_MAX_PERCENT 100u
#define APPLE_AGX_BRIGHTNESS_LEVELS (APPLE_AGX_BRIGHTNESS_MAX_PERCENT + 1u)
/* The broker reports the range in whole nits in 16 bits. */
#define APPLE_AGX_BRIGHTNESS_MAX_MNITS (0xffffu * 1000u)

typedef struct _APPLE_AGX_BRIGHTNESS_RANGE {
  APPLE_AGX_BRIGHTNESS_U32 MinMnits;
  APPLE_AGX_BRIGHTNESS_U32 MaxMnits;
} APPLE_AGX_BRIGHTNESS_RANGE;

/* 0 < MinMnits < MaxMnits <= APPLE_AGX_BRIGHTNESS_MAX_MNITS. */
APPLE_AGX_BRIGHTNESS_BOOL AppleAgxBrightnessRangeValid(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range);
APPLE_AGX_BRIGHTNESS_U32 AppleAgxBrightnessClamp(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U32 Mnits);
/* Percent (clamped to 100) -> millinits: Min + (Max - Min) * p^2 / 100^2.
 * Non-decreasing over 0..100, strictly increasing when Max - Min >=
 * 10000 millinits (J313: 4..420 nits); 0 -> Min, 100 -> Max.  An invalid range yields 0 (callers refuse first). */
APPLE_AGX_BRIGHTNESS_U32 AppleAgxBrightnessPercentToMillinits(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U8 Percent);
/* The level whose millinits are nearest to Mnits (ties: the lower level);
 * the inverse of the mapping above at every level. */
APPLE_AGX_BRIGHTNESS_U8 AppleAgxBrightnessMillinitsToPercent(
    const APPLE_AGX_BRIGHTNESS_RANGE *Range, APPLE_AGX_BRIGHTNESS_U32 Mnits);

/* Coalescing state: Desired is the newest request, InFlight the one value a
 * broker request carries, Applied the last value the broker took (stored or
 * latched).  Dirty: Desired still has to be sent. */
typedef struct _APPLE_AGX_BRIGHTNESS_COALESCER {
  APPLE_AGX_BRIGHTNESS_U32 Desired;
  APPLE_AGX_BRIGHTNESS_U32 InFlight;
  APPLE_AGX_BRIGHTNESS_U32 Applied;
  APPLE_AGX_BRIGHTNESS_BOOL InFlightValid;
  APPLE_AGX_BRIGHTNESS_BOOL Dirty;
  APPLE_AGX_BRIGHTNESS_U32 Requests;
  APPLE_AGX_BRIGHTNESS_U32 Submissions;
  APPLE_AGX_BRIGHTNESS_U32 BusyRetries;
  APPLE_AGX_BRIGHTNESS_U32 Completions;
  APPLE_AGX_BRIGHTNESS_U32 Failures;
} APPLE_AGX_BRIGHTNESS_COALESCER;

void AppleAgxBrightnessCoalescerInit(APPLE_AGX_BRIGHTNESS_COALESCER *State,
                                     APPLE_AGX_BRIGHTNESS_U32 AppliedMnits);
/* A new request replaces any earlier unsent one. */
void AppleAgxBrightnessRequest(APPLE_AGX_BRIGHTNESS_COALESCER *State,
                               APPLE_AGX_BRIGHTNESS_U32 Mnits);
/* TRUE with *Mnits when a broker request should be sent now: something is
 * dirty and nothing is in flight.  The value becomes InFlight. */
APPLE_AGX_BRIGHTNESS_BOOL AppleAgxBrightnessTakeSubmission(
    APPLE_AGX_BRIGHTNESS_COALESCER *State, APPLE_AGX_BRIGHTNESS_U32 *Mnits);
/* The in-flight value was stored or latched by the broker. */
void AppleAgxBrightnessComplete(APPLE_AGX_BRIGHTNESS_COALESCER *State);
/* The broker (or the present gate) answered busy: nothing was queued; the
 * newest value is sent at the next opportunity. */
void AppleAgxBrightnessBusy(APPLE_AGX_BRIGHTNESS_COALESCER *State);
/* The request failed: dropped, no automatic retry until the next request. */
void AppleAgxBrightnessFail(APPLE_AGX_BRIGHTNESS_COALESCER *State);

#endif /* APPLE_AGX_BRIGHTNESS_H */
