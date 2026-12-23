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

  /* Demand during a stock: takes what is there, the stock pauses, then goes on. */
  half_way(); assert(reserve(60)); CHECK(pool.Slabs.Stats.Slabs == 460 && A.Used >= 5);
  UNTIL(A.Paused && !A.InFlight); { int before; lock(); before = CALLS; unlock(); usleep(20000); CHECK(CALLS == before); }
  CHECK(A.Pauses >= 1 && A.Filling); advance(QUIET); UNTIL(IDLE && A.Done == 200); stop();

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


class StockAhead(unittest.TestCase):
    build = parallel.ParallelSlabs.build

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
