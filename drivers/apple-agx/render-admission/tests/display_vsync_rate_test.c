#include <stdio.h>
#include "apple_agx_vsync.h"

static unsigned int Failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); ++Failures; } } while (0)

/* The pre-C6 timeline arithmetic with the compile-time panel rate. */
static APPLE_AGX_SCANOUT_U64 OldPeriod(APPLE_AGX_SCANOUT_U64 Elapsed) {
  return (Elapsed / APPLE_AGX_VSYNC_PERIOD_NUMERATOR) * APPLE_AGX_VSYNC_RATE_NUMERATOR +
         ((Elapsed % APPLE_AGX_VSYNC_PERIOD_NUMERATOR) * APPLE_AGX_VSYNC_RATE_NUMERATOR) /
             APPLE_AGX_VSYNC_PERIOD_NUMERATOR;
}

static void Start(APPLE_AGX_VSYNC_TIMELINE *T, APPLE_AGX_SCANOUT_U32 Num, APPLE_AGX_SCANOUT_U32 Den) {
  APPLE_AGX_VSYNC_TIMELINE zero = {0};
  *T = zero;
  T->Running = T->Enabled = APPLE_AGX_SCANOUT_TRUE;
  AppleAgxVsyncSetRate(T, Num, Den);
  CHECK(AppleAgxVsyncLatch(T, 1u, 0x1000u, 1000u));
}

/* C6 step 2: at the panel rate the run-time period gives the same periods
 * and deadlines as the constants did, at every probed time. */
static void TestPanelRateIsBitIdentical(void) {
  APPLE_AGX_VSYNC_TIMELINE t;
  APPLE_AGX_SCANOUT_U64 now, last = 0u, deadline;
  Start(&t, APPLE_AGX_VSYNC_RATE_NUMERATOR, APPLE_AGX_VSYNC_RATE_DENOMINATOR);
  for (now = 1000u; now < 1000u + 36000000000ULL; now = now * 3u + 777u) {
    APPLE_AGX_SCANOUT_U64 expected = OldPeriod(now - 1000u);
    APPLE_AGX_SCANOUT_BOOL advanced = AppleAgxVsyncAdvance(&t, now);
    CHECK(advanced == (expected > last ? APPLE_AGX_SCANOUT_TRUE : APPLE_AGX_SCANOUT_FALSE));
    if (expected > last) last = expected;
    CHECK(t.LastPeriod == last);
    CHECK(AppleAgxVsyncDeadline(&t, &deadline));
    /* The old deadline: ceil((n) * PERIOD / RATE) + phase. */
    CHECK(deadline == 1000u + ((t.LastPeriod + 1u) * APPLE_AGX_VSYNC_PERIOD_NUMERATOR +
                               APPLE_AGX_VSYNC_RATE_NUMERATOR - 1u) / APPLE_AGX_VSYNC_RATE_NUMERATOR);
  }
}

/* Another display's refresh: an exact 50 Hz and 144 Hz grid; no rate, no
 * periods. */
static void TestOtherRates(void) {
  APPLE_AGX_VSYNC_TIMELINE t;
  APPLE_AGX_SCANOUT_U64 d;
  Start(&t, 50u, 1u);
  CHECK(!AppleAgxVsyncAdvance(&t, 1000u + 199999u));
  CHECK(AppleAgxVsyncAdvance(&t, 1000u + 200000u) && t.LastPeriod == 1u);
  CHECK(AppleAgxVsyncDeadline(&t, &d) && d == 1000u + 400000u);
  CHECK(AppleAgxVsyncAdvance(&t, 1000u + 10000000u) && t.LastPeriod == 50u);
  Start(&t, 144u * 65536u, 65536u);
  CHECK(AppleAgxVsyncAdvance(&t, 1000u + 69445u) && t.LastPeriod == 1u);
  CHECK(AppleAgxVsyncDeadline(&t, &d) && d == 1000u + 138889u);
  Start(&t, 0u, 65536u);
  CHECK(t.RateNumerator == 0u && t.PeriodNumerator == 0u);
  CHECK(!AppleAgxVsyncAdvance(&t, 1000u + 10000000u));
  CHECK(!AppleAgxVsyncDeadline(&t, &d));
}

int main(void) {
  TestPanelRateIsBitIdentical();
  TestOtherRates();
  if (Failures != 0u)
    return 1;
  puts("display_vsync_rate_test: OK");
  return 0;
}
