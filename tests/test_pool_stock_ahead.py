"""Slabs stocked ahead of demand (Wom1PoolStockAhead).

EXP3251: after seconds without demand an application's first large frame still
waited 1.2 s for page allocation. The harness of test_pool_parallel_slabs runs
the actual pool_windows.c functions on real threads; the clock is the test's.
"""
import unittest

from test_apple_agx_pool_headroom import function
import test_pool_parallel_slabs as parallel

TESTS = r'''
static void lock(void) { ExAcquireFastMutex(&pool.Lock); }
static void unlock(void) { ExReleaseFastMutex(&pool.Lock); }
static void advance(ULONGLONG ms) { __atomic_add_fetch(&clock_ms, ms, __ATOMIC_SEQ_CST); }
/* Waits (10 s at most) for a condition on the pool, under its lock. */
#define UNTIL(c) do { int ok_ = 0; for (int i_ = 0; i_ < 100000 && !ok_; ++i_) { lock(); ok_ = (c); unlock(); if (!ok_) usleep(100); } if (!ok_) dump(); assert(ok_ && #c); } while (0)
#define CHECK(c) do { lock(); assert(c); unlock(); } while (0)
#define A pool.Ahead
#define LOAD(x) InterlockedCompareExchange(&(x), 0, 0)
#define ARMED LOAD(A.Armed)
#define PENDING LOAD(pool.WorkPending)
#define CALLS LOAD(calls)
#define LIVE LOAD(live)
#include <stdio.h>
static void dump(void) { lock(); fprintf(stderr, "armed %d filling %d count %llu want %llu done %llu held %llu made %llu used %llu unused %llu\n", ARMED, A.Filling, A.Count, A.Want, A.Done, pool.Slabs.Stats.Slabs, A.Made, A.Used, A.Unused); unlock(); }
#define QUIET ADMISSION_POOL_AHEAD_QUIET_MS
#define IDLE (!A.Filling && !A.InFlight)
static void start(ULONG helpers, LONG cap) {
  memset(&pool, 0, sizeof(pool)); memset(threads, 0, sizeof(threads));
  calls = live = running = peak = fail_at = low_at = helper_calls = late = drops = thread_count = 0; pace = 0;
  pthread_mutex_init(&pool.Lock, 0); ev_init(&high, 1); ev_init(&low, 0);
  pool.HighMemory = &high; pool.LowMemory = &low; ctx.PoolDemand = &pool;
  pool.BaseGranules = pool.Slabs.ReserveCap = 2000 * 32;
  pool.Slabs.Context = &pool; pool.Slabs.NewSlab = AdmissionPoolNewSlab; pool.Slabs.FreeSlab = AdmissionPoolFreeSlab;
  pool.Slabs.MayGrow = AdmissionPoolMayGrow; pool.Slabs.PrivateCap = 100 * 32;
  pool.Ahead.Cap = cap;
  AdmissionPoolParallelStart(&pool, helpers);
}
/* The real quiesce, at any moment; then only the pool's own slabs are left. */
static void stop(void) {
  assert(AdmissionPoolQuiesceRuntime(&pool) && AdmissionPoolQuiesceRuntime(&pool));
  assert(!threads_live && !pool.WorkPending && !A.List && !A.Count && !A.InFlight && !pool.Parallel.Ready);
  assert(A.Made == A.Used + A.Unused && live == (int)pool.Slabs.Stats.Slabs);
  lock(); AdmissionPoolSlabDrain(&pool.Slabs); unlock();
  assert(live == 0);
}
static BOOLEAN reserve(ULONGLONG slabs) { ULONG why; return AdmissionPoolReserveOnce(&ctx, slabs << 21, &why); }
static void unreserve(ULONGLONG slabs) { lock(); AdmissionPoolSlabUnreserve(&pool.Slabs, slabs * 32); unlock(); }
static volatile LONG done;
static void *user(void *p) {
  for (int i = 0; i < 120; ++i) {
    BOOLEAN got = reserve(40 + i % 90);
    usleep(i % 4 ? 200 : 4000); /* a burst, then a quiet moment */
    if (got) unreserve(40 + i % 90);
  }
  return p;
}
static void *weather(void *p) {
  for (int i = 0; !InterlockedCompareExchange(&done, 0, 0); ++i) {
    advance(i % 90 == 89 ? 11000 : 130);
    add(&high, i % 37 != 36, 1); add(&low, i % 53 == 52, 1);
    InterlockedExchange(&A.Cap, i % 71 == 70 ? 0 : 384);
    usleep(300);
  }
  return p;
}
/* A stock of 200 with slow calls, caught while it runs. */
static void half_way(void) {
  start(3, 384); assert(reserve(400)); lock(); pace = 1000; unlock();
  advance(QUIET); UNTIL(A.Count >= 5); CHECK(A.Filling);
}

int main(void) {
  /* Burst, quiet, burst: the second one needs no Windows call. */
  start(3, 384); assert(reserve(100)); usleep(20000);
  CHECK(ARMED && !A.Stocks && !A.Made); /* not quiet yet */
  advance(QUIET); UNTIL(IDLE && A.Count == 50);
  CHECK(CALLS == 150 && LIVE == 150 && pool.Slabs.Stats.Slabs == 100 && A.Stocks == 1 && A.Ends[AdmissionPoolAheadFull] == 1);
  /* Outside every Slabs counter, and Trim leaves it alone. */
  lock(); AdmissionPoolSlabUnreserve(&pool.Slabs, 0); assert(A.Count == 50 && pool.Slabs.Empty == 100 && pool.Slabs.Stats.NewSlabs == 100); unlock();
  assert(reserve(40)); CHECK(CALLS == 150 && A.Used == 40);
  /* More than the stock: the rest in the foreground, in parallel. */
  { ULONGLONG stocks; lock(); stocks = pool.Parallel.Stocks; unlock(); assert(reserve(30)); CHECK(CALLS == 170 && pool.Parallel.Stocks == stocks + 1 && !pool.Parallel.Unused); }
  stop();

  /* The cap; small growth and the switch make nothing. */
  start(3, 20); assert(reserve(100)); advance(QUIET); UNTIL(IDLE && A.Count == 20); stop();
  start(3, 384); assert(reserve(63)); advance(QUIET); usleep(20000); CHECK(!ARMED && CALLS == 63); stop();
  start(3, 0); assert(reserve(100)); advance(QUIET); usleep(20000); CHECK(!ARMED && CALLS == 100 && !A.Ends[AdmissionPoolAheadSwitch]); stop();
  start(0, 384); assert(reserve(100)); advance(QUIET); usleep(20000); CHECK(!ARMED && CALLS == 100); stop();

  /* Never past the default share together with what is held. */
  start(3, 384); lock(); pool.BaseGranules = 110 * 32; unlock(); assert(reserve(100)); advance(QUIET);
  UNTIL(IDLE && A.Ends[AdmissionPoolAheadShare] == 1); CHECK(A.Count == 10 && LIVE == 110);
  /* MayGrow's view of the pool is that of a pool without a stock. */
  assert(reserve(5)); CHECK(pool.Slabs.Stats.Slabs == 105 && LIVE == 110); stop();

  /* No HighMemory: no stock, although the pool itself may grow. */
  start(3, 384); add(&high, 0, 1); assert(reserve(100)); advance(QUIET);
  UNTIL(A.Ends[AdmissionPoolAheadNotHigh] == 1 && !ARMED); CHECK(CALLS == 100); stop();

  /* Unused for HOLD_MS: back to Windows, and the helpers sleep. Use renews it. */
  start(3, 384); assert(reserve(100)); advance(QUIET); UNTIL(IDLE && A.Count == 50);
  advance(ADMISSION_POOL_AHEAD_HOLD_MS - 10); assert(reserve(1)); advance(ADMISSION_POOL_AHEAD_HOLD_MS - 10); usleep(20000);
  CHECK(A.Count == 49); advance(10); UNTIL(!A.Count && !ARMED && !PENDING);
  CHECK(LIVE == 101 && A.Unused == 49 && A.Ends[AdmissionPoolAheadExpired] == 1); stop();

  /* The pool halves (its user left): the stock follows. */
  start(3, 384); assert(reserve(100)); advance(QUIET); UNTIL(IDLE && A.Count == 50);
  unreserve(60); UNTIL(!A.Count && !PENDING); CHECK(LIVE == 40 && A.Ends[AdmissionPoolAheadShrunk] == 1); stop();

  /* Demand that goes to Windows during a stock, in one job or slab by slab:
   * takes what is there, the stock pauses, then goes on. */
  half_way(); assert(reserve(60)); CHECK(pool.Slabs.Stats.Slabs == 460 && A.Used >= 5);
  UNTIL(A.Paused && !A.InFlight); { int before; lock(); before = CALLS; unlock(); usleep(20000); CHECK(CALLS == before); }
  CHECK(A.Pauses >= 1 && A.Filling); advance(QUIET); UNTIL(IDLE && A.Done == 200); stop();
  { ULONGLONG n, jobs; start(3, 384); assert(reserve(400)); lock(); pace = 20000; unlock(); advance(QUIET); UNTIL(A.Count >= 3);
    lock(); n = A.Count + 7; jobs = pool.Parallel.Stocks; unlock(); /* at most 3 calls are in flight */
    assert(reserve(n)); UNTIL(A.Paused && !A.InFlight); CHECK(pool.Parallel.Stocks == jobs && A.Pauses == 1); stop(); }
  /* Demand the stock serves does not pause it: no time passes here. */
  half_way(); UNTIL(A.Count >= 20); assert(reserve(10)); UNTIL(IDLE && A.Done == 200); CHECK(!A.Pauses && A.Used == 10 && CALLS == 600); stop();

  /* The FULL run of EXP3396: about 770 slabs held, then a load that takes 245
   * slabs, never 250 ms apart, and two frames that take 400. The stock was
   * paused four times and the frames took at least 221 slabs from Windows. */
  start(3, 384); InterlockedExchange(&A.Refill, 1); assert(reserve(773)); lock(); pace = 300; unlock(); advance(QUIET); {
    ULONGLONG missed;
    UNTIL(A.Count >= 7); lock(); missed = A.Missed; unlock();
    for (int i = 0; i < 35; ++i) { UNTIL(A.Count >= 7); assert(reserve(7)); advance(100); }
    /* A refill waits for 32 used slabs, so up to 31 may be short. */
    UNTIL(IDLE && A.Count > 384 - 32); CHECK(!A.Pauses && A.Missed == missed && A.Used == 245 && A.CountMax <= 384);
    CHECK(LIVE == 773 + 245 + (int)A.Count);
    assert(reserve(400)); CHECK(A.Missed - missed <= 16 + 31);
    /* As before the stock goes back when nobody uses it. */
    advance(QUIET); UNTIL(IDLE && A.Count > 384 - 32); advance(ADMISSION_POOL_AHEAD_HOLD_MS); UNTIL(!A.Count && IDLE && !PENDING);
  } stop();

  /* The signals change during a stock: all of it goes back. */
  half_way(); add(&high, 0, 1); UNTIL(!A.Count && IDLE && !PENDING);
  CHECK(LIVE == 400 && A.Ends[AdmissionPoolAheadNotHigh] == 1);
  add(&high, 1, 1); advance(QUIET); usleep(20000); CHECK(!A.Count && A.Stocks == 1); stop();
  half_way(); add(&low, 1, 1); UNTIL(!A.Count && IDLE && !PENDING); CHECK(LIVE == 400 && A.Ends[AdmissionPoolAheadLow] == 1); stop();
  /* The pressure path asks once, not once per call. */
  start(3, 384); assert(reserve(100)); advance(QUIET); UNTIL(IDLE && A.Count == 50);
  add(&high, 0, 1); lock(); for (int i = 0; i < 9; ++i) AdmissionPoolAheadPressureLocked(&pool); assert(KeReadStateEvent(&pool.Parallel.Wake) <= 1); unlock();
  UNTIL(!A.Count && !PENDING); CHECK(LIVE == 100); stop();

  /* Switched off, and the parallel switch off, during a stock. */
  half_way(); InterlockedExchange(&A.Cap, 0); UNTIL(!A.Count && IDLE && !PENDING); CHECK(LIVE == 400 && A.Ends[AdmissionPoolAheadSwitch] == 1); stop();
  half_way(); InterlockedExchange(&pool.Parallel.Limit, 0); UNTIL(!A.Count && IDLE && !PENDING); CHECK(LIVE == 400); stop();

  /* Quiesce during a stock. */
  for (int i = 0; i < 5; ++i) { half_way(); usleep(300 * i); stop(); }

  /* A refused call ends the stock and keeps what is stocked; the two other
   * helpers return the slabs they finish after it. */
  start(3, 384); assert(reserve(100)); lock(); fail_at = 120; unlock(); advance(QUIET);
  UNTIL(IDLE && A.Ends[AdmissionPoolAheadFailed] == 1); CHECK(A.Made == 19 && A.Count >= 17 && LIVE == 100 + (int)A.Count && !pool.Slabs.Stats.NewSlabFailures); stop();

  /* The TVB step takes the stock. */
  start(3, 384); assert(reserve(200)); advance(QUIET); UNTIL(IDLE && A.Count == 100); {
    static ADMISSION_POOL_PRIVATE lease[2048];
    assert(!AdmissionMemoryPoolTvbStock(&ctx, 2048));
    lock(); for (int i = 0; i < 2048; ++i) assert(AdmissionPoolSlabTakePrivate(&pool.Slabs, &lease[i])); unlock();
    CHECK(CALLS == 300 && A.Used == 64);
    lock(); for (int i = 0; i < 2048; ++i) assert(AdmissionPoolSlabGivePrivate(&pool.Slabs, &lease[i])); unlock();
  } stop();

  /* Everything at once. */
  ULONGLONG used = 0;
  for (int round = 0; round < 4; ++round) {
    pthread_t t[4], w; start(3, 384); pace = 20; done = 0;
    pthread_create(&w, 0, weather, 0);
    for (int i = 0; i < 4; ++i) pthread_create(&t[i], 0, user, 0);
    for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
    InterlockedExchange(&done, 1); pthread_join(w, 0);
    CHECK(A.Made == A.Used + A.Unused + A.Count);
    stop(); used += A.Used;
  }
  assert(used); /* else the rounds tested nothing */
  return 0;
}
'''


# Wom1PoolStockKeep and the event ring.
KEEP = (TESTS[:TESTS.index('static volatile LONG done;')] +
        TESTS[TESTS.index('/* A stock of 200'):TESTS.index('int main(void)')]) + r'''
#define UNICODE_NAME(n) (!strcmp((n), "Wom1PoolStockEvents"))
static ULONGLONG ring[70]; static size_t ring_bytes;
typedef const char *UNICODE_STRING;
#define ExTryToAcquireFastMutex(m) (ExAcquireFastMutex(m), 1)
#define RtlInitUnicodeString(u, s) (*(u) = (s))
#define REG_BINARY 3
static int ZwSetValueKey(HANDLE k, UNICODE_STRING *n, int t, int type, const void *data, size_t bytes) {
  (void)k; (void)t; (void)type; assert(!lock_held);
  if (UNICODE_NAME(*n)) { assert(bytes <= sizeof(ring)); memcpy(ring, data, bytes); ring_bytes = bytes; }
  return 0;
}
static ULONG keep_value;
#define AdmissionPoolAheadCap(c) 384u
#define AdmissionPoolAheadRefillOn(c) 0u
#define AdmissionPoolAheadKeepOn(c) keep_value
@@EXPORT@@
static void export(ULONG keep) { keep_value = keep; AdmissionPoolAheadExport(&ctx, 0); }
#define SETTLE do { advance(QUIET); usleep(20000); } while (0)
#define GONE (!A.Count && IDLE && !ARMED && !PENDING)
#define KINDS(k) ({ int n_ = 0; for (ULONGLONG e_ = 0; e_ < A.EventCount && e_ < 16; ++e_) n_ += (ULONG)A.Events[e_].What == (k); n_; })
/* 100 slabs held, 50 in stock, then HighMemory clears. */
static void kept(void) {
  start(3, 384); InterlockedExchange(&A.Keep, 1); assert(reserve(100)); advance(QUIET);
  UNTIL(IDLE && A.Count == 50); add(&high, 0, 1); UNTIL(!(A.Signals & 1));
}
static volatile LONG done;
static void *user(void *p) {
  for (int i = 0; i < 120; ++i) {
    BOOLEAN got = reserve(40 + i % 90); usleep(i % 4 ? 200 : 4000);
    if (got) unreserve(40 + i % 90);
  }
  return p;
}
static void *weather(void *p) {
  for (int i = 0; !InterlockedCompareExchange(&done, 0, 0); ++i) {
    advance(i % 90 == 89 ? 11000 : 130);
    add(&high, i % 37 > 3, 1); add(&low, i % 53 == 52, 1);
    InterlockedExchange(&A.Keep, i % 31 != 30);
    if (i % 7 == 0) { lock(); AdmissionPoolAheadPressureLocked(&pool); unlock(); }
    usleep(300);
  }
  return p;
}

int main(void) {
  /* Kept and usable; nothing new is made while the signal is clear. */
  kept(); SETTLE; CHECK(A.Count == 50 && LIVE == 150 && !A.Ends[AdmissionPoolAheadNotHigh] && KINDS(AdmissionPoolEventHighClear) == 1);
  assert(reserve(40)); CHECK(CALLS == 150 && A.Used == 40 && A.Count == 10);
  InterlockedExchange(&A.Refill, 1); SETTLE; CHECK(CALLS == 150 && A.Stocks == 1);
  /* The signal returns: the used stock is renewed by the rule of refills. */
  add(&high, 1, 1); advance(QUIET); UNTIL(IDLE && A.Stocks == 2 && A.Count == 70); CHECK(KINDS(AdmissionPoolEventHighSet) == 2); stop();
  /* Used to the last slab while clear: the helpers sleep, as without a stock. */
  kept(); assert(reserve(50)); UNTIL(GONE); CHECK(CALLS == 150 && LIVE == 150); stop();

  /* The signal stays clear for good: the stock still expires. */
  kept(); advance(ADMISSION_POOL_AHEAD_HOLD_MS); UNTIL(GONE); CHECK(LIVE == 100 && A.Ends[AdmissionPoolAheadExpired] == 1 && KINDS(AdmissionPoolEventDrop) == 1); stop();
  /* Use renews the ten seconds, and only those. */
  kept(); advance(ADMISSION_POOL_AHEAD_HOLD_MS - 10); assert(reserve(1)); advance(ADMISSION_POOL_AHEAD_HOLD_MS - 10); usleep(20000);
  CHECK(A.Count == 49); advance(10); UNTIL(GONE); stop();
  /* The user leaves. */
  kept(); unreserve(60); UNTIL(GONE); CHECK(LIVE == 40 && A.Ends[AdmissionPoolAheadShrunk] == 1); stop();

  /* Calls in flight at the clear: each slab goes back once, the rest stay. */
  for (int i = 0; i < 5; ++i) {
    half_way(); InterlockedExchange(&A.Keep, 1); usleep(200 * i); add(&high, 0, 1); UNTIL(IDLE && !PENDING);
    CHECK(A.Count >= 5 && A.Count < 200 && LIVE == 400 + (int)A.Count && A.Made == A.Used + A.Unused + A.Count && A.Ends[AdmissionPoolAheadNotHigh] == 1);
    usleep(5000); CHECK(A.Ends[AdmissionPoolAheadNotHigh] == 1);
    advance(ADMISSION_POOL_AHEAD_HOLD_MS); UNTIL(GONE); CHECK(LIVE == 400); stop();
  }

  /* LowMemory during a keep: by the tick, and asked for by the pressure path. */
  kept(); add(&low, 1, 1); UNTIL(GONE); CHECK(LIVE == 100 && A.Ends[AdmissionPoolAheadLow] == 1); stop();
  kept(); lock(); AdmissionPoolAheadPressureLocked(&pool); assert(!A.DropAsked);
  add(&low, 1, 1); AdmissionPoolAheadPressureLocked(&pool); assert(A.DropAsked); unlock(); UNTIL(GONE); stop();
  /* A request whose cause is gone again must not block the next one. */
  kept(); lock(); A.DropAsked = TRUE; unlock(); UNTIL(!A.DropAsked); CHECK(A.Count == 50); stop();

  /* Switched off during a keep: today's rule at once. */
  kept(); InterlockedExchange(&A.Keep, 0); UNTIL(GONE); CHECK(LIVE == 100 && A.Ends[AdmissionPoolAheadNotHigh] == 1); stop();
  /* Without a stock the switch changes nothing. */
  start(3, 384); InterlockedExchange(&A.Keep, 1); add(&high, 0, 1); assert(reserve(100)); advance(QUIET);
  UNTIL(A.Ends[AdmissionPoolAheadNotHigh] == 1 && !ARMED); CHECK(CALLS == 100); stop();
  /* Quiesce during a keep. */
  kept(); stop();

  /* The receipt: switch, order, reasons, and the oldest events leave first. */
  start(3, 384); export(1); CHECK(LOAD(A.Keep) == 1); assert(ring_bytes == 560 && ring[1] == 560 && ring[2] == 1 && !ring[3] && !ring[6]);
  assert(reserve(100)); advance(QUIET); UNTIL(IDLE && A.Count == 50); add(&high, 0, 1); UNTIL(!(A.Signals & 1)); add(&low, 1, 1); UNTIL(GONE);
  export(0); CHECK(!LOAD(A.Keep));
  { static const ULONGLONG want[5][3] = {{4, 0, 0}, {2, 50, 5}, {3, 50, 0}, {5, 50, 0}, {7 | 4ULL << 32, 50, 0}};
    assert(ring[0] == 1 && ring[3] == 5 && ring[4] == 1000);
    for (int e = 0; e < 5; ++e) assert(ring[7 + 4 * e] == want[e][0] && ring[8 + 4 * e] == want[e][1] && ring[9 + 4 * e] == want[e][2] && (!e || ring[6 + 4 * e] > ring[2 + 4 * e]));
    assert(ring[5] > ring[22] && !ring[26]); }
  lock(); for (ULONG e = 0; e < 20; ++e) AdmissionPoolAheadEvent(&A, 1, 0, 1000 + e, 0); unlock(); export(0);
  assert(ring[3] == 25); for (int e = 0; e < 16; ++e) assert(ring[8 + 4 * e] == 1004u + e);
  stop();
  /* A short foreground stock leaves no event, a slow one does. */
  start(3, 0); assert(reserve(100)); CHECK(!A.EventCount); __atomic_store_n(&elapsed, 1000, __ATOMIC_SEQ_CST);
  assert(reserve(100)); CHECK(A.EventCount == 1 && A.Events[0].What == 1 && A.Events[0].Slabs == 100 && A.Events[0].Us == 1000);
  __atomic_store_n(&elapsed, 5, __ATOMIC_SEQ_CST); stop();

  /* Everything at once; more rounds until a stock was used. */
  ULONGLONG used = 0;
  for (int round = 0; round < 4 || (!used && round < 40); ++round) {
    pthread_t t[4], w; start(3, 384); InterlockedExchange(&A.Keep, 1); pace = 20; done = 0;
    pthread_create(&w, 0, weather, 0);
    for (int i = 0; i < 4; ++i) pthread_create(&t[i], 0, user, 0);
    for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
    InterlockedExchange(&done, 1); pthread_join(w, 0);
    CHECK(A.Made == A.Used + A.Unused + A.Count); stop(); used += A.Used;
  }
  assert(used);
  return 0;
}
'''

# Each fault must fail the KEEP harness.
FAULTS = {
    'never expires while HighMemory is clear': ('(reason == AdmissionPoolAheadReasons || keep) && ahead->Count', 'reason == AdmissionPoolAheadReasons && ahead->Count'),
    'goes on filling': ('  if (keep && ahead->Filling) {', '  if (0) {'),
    'slab in flight released twice': ('      slab = NULL;\n      if (++ahead->Count', '      if (++ahead->Count'),
    'stock released twice': ('  ahead->List = NULL;\n', ''),
    'LowMemory ignored during a keep': ('keep = reason == AdmissionPoolAheadNotHigh &&', 'if (reason == AdmissionPoolAheadLow) reason = AdmissionPoolAheadNotHigh;\n  keep = reason == AdmissionPoolAheadNotHigh &&'),
    'pressure path ignores LowMemory': ('      Pool->LowMemory != NULL && KeReadStateEvent(Pool->LowMemory) == 0)', '      Pool->LowMemory != NULL)'),
    'pressure path asks without LowMemory': ('InterlockedCompareExchange(&ahead->Keep, 0, 0) != 0 &&\n      Pool->LowMemory', '0 &&\n      Pool->LowMemory'),
    'drop request stays set': ('    ahead->DropAsked = FALSE;\n    if (held', '    if (held'),
    'ring order': ('? ahead->EventCount - ADMISSION_POOL_AHEAD_EVENTS : 0ULL', '? 0ULL : 0ULL'),
}
# With the switch off the older harness, written before it, must notice.
OFF_FAULT = ('         InterlockedCompareExchange(&ahead->Keep, 0, 0) != 0 ? TRUE : FALSE;', '         TRUE;')


class StockAhead(unittest.TestCase):
    build = parallel.ParallelSlabs.build

    def keep_harness(self, source):
        base = parallel.HARNESS[:parallel.HARNESS.index('/*TESTS*/')]
        for old, new in (('return 5; }', 'return __atomic_load_n(&elapsed, __ATOMIC_SEQ_CST); }'),
                         ('static ULONGLONG AdmissionPoolElapsedUs(', 'static ULONGLONG elapsed = 5;\nstatic ULONGLONG AdmissionPoolElapsedUs('),
                         ('static LARGE_INTEGER KeQueryPerformanceCounter(void *p) { (void)p; LARGE_INTEGER x = {1}; return x; }',
                          'static long long ticks;\nstatic LARGE_INTEGER KeQueryPerformanceCounter(void *p) { LARGE_INTEGER x; if (p) ((LARGE_INTEGER *)p)->QuadPart = 1000; x.QuadPart = __atomic_add_fetch(&ticks, 1, __ATOMIC_SEQ_CST); return x; }')):
            self.assertEqual(base.count(old), 1)
            base = base.replace(old, new)
        export = function(source, 'AdmissionPoolAheadExport').replace('L"', '"')
        return parallel.fill(base + KEEP.replace('@@EXPORT@@', export), source)

    def test_keep(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A stock given back when HighMemory clears although the switch is on;
        one that then never expires, grows, survives LowMemory or the pool's
        user; a slab in flight at that moment lost or returned twice; a
        receipt whose events are out of order.
        """
        self.build(self.keep_harness(parallel.POOL.read_text()), '-fsanitize=address,undefined')

    def test_keep_no_data_race(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The ring and the kept stock are shared by users, helpers and the export.
        """
        self.build(self.keep_harness(parallel.POOL.read_text()), '-fsanitize=thread')

    def test_keep_planted_faults(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A harness that would pass whatever the keep rule does.
        """
        source = parallel.POOL.read_text()

        def short(text):
            return text.replace('i_ < 100000', 'i_ < 5000')

        self.build(short(self.keep_harness(source)), '-fsanitize=address')
        for name, (old, new) in FAULTS.items():
            with self.subTest(name):
                self.assertEqual(source.count(old), 1)
                with self.assertRaises(self.failureException) as caught:
                    self.build(short(self.keep_harness(source.replace(old, new))), '-fsanitize=address')
                self.assertNotIn('error:', str(caught.exception))
        with self.subTest('kept with the switch off'):
            self.assertEqual(source.count(OFF_FAULT[0]), 1)
            harness = parallel.HARNESS[:parallel.HARNESS.index('/*TESTS*/')] + TESTS
            with self.assertRaises(self.failureException) as caught:
                self.build(short(parallel.fill(harness, source.replace(*OFF_FAULT))))
            self.assertNotIn('error:', str(caught.exception))

    def test_keep_wiring(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch must default to on, reach the pool before the helpers
        exist and at each export, and no registry call may hold the pool lock.
        """
        source = parallel.POOL.read_text()
        reader = function(source, 'AdmissionPoolAheadKeepOn')
        self.assertIn('ULONG on = 1u;', reader)
        self.assertIn('L"Wom1PoolStockKeep", &on)) on = 1u;', reader)
        self.assertIn('return on != 0u ? 1u : 0u;', reader)
        self.assertEqual(reader.count('IoOpenDeviceRegistryKey'), reader.count('ZwClose(key)'))
        start = function(source, 'AdmissionPoolDemandStart')
        self.assertLess(start.index('AdmissionPoolAheadKeepOn(Context)'), start.index('AdmissionPoolParallelStart('))
        export = function(source, 'AdmissionPoolAheadExport')
        held = export[export.index('ExTryToAcquireFastMutex'):export.index('ExReleaseFastMutex')]
        self.assertIn('InterlockedExchange(&pool->Ahead.Keep, (LONG)keep)', held)
        self.assertNotIn('ZwSetValueKey', held)

    def harness(self):
        return parallel.fill(parallel.HARNESS[:parallel.HARNESS.index('/*TESTS*/')] + TESTS, parallel.POOL.read_text())

    def test_stock_ahead(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A slab leaked, doubled or counted as held while stocked; a stock made
        without a burst, without HighMemory, past the cap or the default
        share; one kept after the signals, the switch, its hold time or its
        user are gone; demand that calls Windows although slabs are ready; a
        thread or slab that survives the quiesce.
        """
        self.build(self.harness(), '-fsanitize=address,undefined')

    def test_no_data_race(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The stock is shared by reservations, helpers, the switch and the
        quiesce; ThreadSanitizer checks that the pool lock covers it.
        """
        self.build(self.harness(), '-fsanitize=thread')

    def test_wiring(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch must reach the pool at start, before the helpers exist,
        and at each export; no system queue may carry the stock (rc91).
        """
        source = parallel.POOL.read_text()
        reader = function(source, 'AdmissionPoolAheadCap')
        self.assertIn('L"Wom1PoolStockAhead"', reader)
        self.assertEqual(reader.count('IoOpenDeviceRegistryKey'), reader.count('ZwClose(key)'))
        start = function(source, 'AdmissionPoolDemandStart')
        self.assertLess(start.index('AdmissionPoolAheadCap(Context)'), start.index('AdmissionPoolParallelStart('))
        export = function(source, 'AdmissionPoolAheadExport')
        self.assertIn('InterlockedExchange(&pool->Ahead.Cap, (LONG)cap)', export)
        self.assertIn('L"Wom1PoolStockAheadReceipt"', export)
        self.assertIn('AdmissionPoolAheadExport(Context, Key)', function(source, 'AdmissionMemoryPoolParallelExport'))
        self.assertNotIn('IoQueueWorkItem', function(source, 'AdmissionPoolAheadStep'))


if __name__ == '__main__':
    unittest.main()
