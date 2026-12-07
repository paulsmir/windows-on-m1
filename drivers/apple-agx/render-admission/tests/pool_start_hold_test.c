/* pool_start_hold_test.c: the start-bound hold state machine (src/pool_start_hold.c) over the REAL render_pool_slab.c (tests/test_pool_start_hold.py).
 * Prints START_HOLD_TEST_OK <n> or exits non-zero at the first failed check. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pool_start_hold.h"

static int live_allocs, checks;
#define CHECK(c) do { ++checks; if (!(c)) { printf("START_HOLD_TEST_FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static ADMISSION_POOL_SLAB *new_slab(void *ctx) {
  static unsigned long long next_pa = 0x100000000ULL;
  ADMISSION_POOL_SLAB *s = calloc(1, sizeof(*s));
  (void)ctx;
  if (!s) return 0;
  s->Handle = s;
  for (unsigned int i = 0; i < ADMISSION_POOL_SLAB_SLOTS; ++i) { s->Pa[i] = next_pa; next_pa += 0x10000ULL; }
  ++live_allocs;
  return s;
}
static void free_slab(void *ctx, ADMISSION_POOL_SLAB *s) { (void)ctx; --live_allocs; free(s); }
static int may_grow(void *ctx) { (void)ctx; return 1; }

static void slabs_init(ADMISSION_POOL_SLABS *S) {
  memset(S, 0, sizeof(*S));
  S->NewSlab = new_slab; S->FreeSlab = free_slab; S->MayGrow = may_grow;
  S->SpareLimit = ADMISSION_POOL_START_HOLD_CACHE_SLABS; S->ReserveCap = ~0ULL;
}
/* the rc88 prefill: adopt fresh slabs while the cache wants them */
static unsigned prefill(ADMISSION_POOL_SLABS *S, unsigned max) {
  unsigned n = 0;
  while (n < max && AdmissionPoolSlabPrefillWants(S) != 0u) {
    ADMISSION_POOL_SLAB *s = new_slab(0);
    if (!AdmissionPoolSlabAdopt(S, s)) { free_slab(0, s); break; }
    ++n;
  }
  return n;
}
static void invariant(const ADMISSION_POOL_START_HOLD *H) {
  const ADMISSION_POOL_START_HOLD_RECEIPT *r = &H->R;
  CHECK(r->Holds == r->EndTimeout + r->EndMemory + r->EndExit + r->EndGone + r->EndStop + r->ActiveNow);
  CHECK(r->ActiveNow == (unsigned)H->Active);
}
#define MIB (1024ULL * 1024ULL)

int main(void) {
  ADMISSION_POOL_SLABS S; ADMISSION_POOL_START_HOLD H;
  CHECK(sizeof(ADMISSION_POOL_START_HOLD_RECEIPT) == 96);

  /* 1 disabled: no hold, the target never moves */
  slabs_init(&S); AdmissionPoolHoldInit(&H, 0);
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 129 * MIB, 1000) == 0 && !H.Active && S.SpareLimit == 64);
  invariant(&H);

  /* 2 trigger only on >= 16 MiB; target follows the owner's large bytes, floor 64, cap 256 */
  AdmissionPoolHoldInit(&H, 1);
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 16 * MIB - 1, 1000) == 0 && !H.Active);
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 16 * MIB, 1000) == 0 && H.Active && H.Pid == 100 && S.SpareLimit == 64);
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 129 * MIB, 1500) == 1 && S.SpareLimit == 73);      /* 145 MiB -> 73 slabs */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 129 * MIB + 49 * MIB, 2000) == 1 && S.SpareLimit == 162); /* 323 MiB */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 100, 400 * MIB, 2500) == 1 && S.SpareLimit == 256);     /* cap */
  CHECK(H.R.MaxTargetSlabs == 256 && H.R.Holds == 1);
  /* 3 another process's creation does not move the target */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 200, 500 * MIB, 2600) == 0 && H.Pid == 100 && S.SpareLimit == 256);
  invariant(&H);
  /* the prefill fills to the target; the idle drop is blocked while active */
  CHECK(prefill(&S, 1000) == 256 && S.Empty == 256 && !AdmissionPoolHoldIdleDropAllowed(&H));
  /* 4 the owner exits: the held empties go back at once (spare 1), the target returns to 64, the end is recorded */
  CHECK(AdmissionPoolHoldProcessExit(&H, &S, 200, 3000, 5) == HOLD_END_NONE && H.Active);  /* a different pid: no end */
  CHECK(AdmissionPoolHoldProcessExit(&H, &S, 100, 3000, 7) == HOLD_END_EXIT && !H.Active);
  CHECK(S.Empty <= 1 && S.SpareLimit == 64 && H.R.EndExit == 1 && H.R.LastEndReason == HOLD_END_EXIT);
  CHECK(H.R.DroppedLast >= 255 && H.R.ExitToDropUsMax == 7 && H.R.LastHoldMs == 2000 && H.R.HoldBytesLast == 723 * MIB);
  CHECK(AdmissionPoolHoldIdleDropAllowed(&H));
  invariant(&H);

  /* 5 timeout: ends at 15 s, the target returns to 64 but the empties are left to the rc86 2 s idle drop */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 300, 200 * MIB, 10000) == 1 && H.Active && S.SpareLimit == 100);
  CHECK(prefill(&S, 1000) > 0);
  CHECK(AdmissionPoolHoldTick(&H, &S, 24999, 0, 1) == HOLD_END_NONE && H.Active && H.R.MaxHeldEmpty >= 99);
  { unsigned long long e = S.Empty;
    CHECK(AdmissionPoolHoldTick(&H, &S, 25000, 0, 1) == HOLD_END_TIMEOUT && !H.Active && S.Empty == e && S.SpareLimit == 64); }
  CHECK(H.R.EndTimeout == 1 && H.R.MaxHoldMs == 15000);
  invariant(&H);
  AdmissionPoolSlabUnreserve(&S, 0ULL);   /* the rc86 path trims to the 64 cache */
  CHECK(S.Empty <= 64);

  /* 6 memory pressure ends the hold at once and cuts to spare 1, before the timeout */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 400, 300 * MIB, 30000) == 1);
  prefill(&S, 1000);
  CHECK(AdmissionPoolHoldTick(&H, &S, 31000, 1, 1) == HOLD_END_MEMORY && S.Empty <= 1 && H.R.EndMemory == 1);
  invariant(&H);
  /* 7 the owner gone without an exit callback (backstop) */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 500, 64 * MIB, 40000) == 0 && H.Active);
  CHECK(AdmissionPoolHoldTick(&H, &S, 40500, 0, 0) == HOLD_END_GONE && H.R.EndGone == 1 && !H.Active);
  invariant(&H);
  /* 8 promised backing survives every cut: a live reservation keeps its slabs */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 600, 150 * MIB, 50000) == 1 && S.SpareLimit == 75);
  CHECK(AdmissionPoolSlabReserve(&S, 32u * 10u));                 /* 10 slabs promised */
  prefill(&S, 1000);
  CHECK(AdmissionPoolHoldProcessExit(&H, &S, 600, 51000, 3) == HOLD_END_EXIT);
  CHECK(S.Stats.Slabs * ADMISSION_POOL_SLAB_SLOTS >= S.Reserved && S.Reserved == 320u);
  AdmissionPoolSlabUnreserve(&S, 320u);
  /* 9 pool stop ends an active hold */
  CHECK(AdmissionPoolHoldNoteReserve(&H, &S, 700, 32 * MIB, 60000) == 0 && H.Active);
  AdmissionPoolHoldStop(&H, &S, 60100);
  CHECK(!H.Active && H.R.EndStop == 1);
  invariant(&H);
  CHECK(H.R.Holds == 6 && H.R.MaxHoldMs == 15000);

  AdmissionPoolSlabDrain(&S);
  CHECK(live_allocs == 0);
  printf("START_HOLD_TEST_OK %d\n", checks);
  return 0;
}
