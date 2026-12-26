"""A used stock is renewed (Wom1PoolStockRefill).

EXP3253: the slabs used shortly before an application's first large frames
were too few for a new burst, so its second large frame found the stock empty
and waited 0.20-0.25 s for Windows. Harness and clock: test_pool_stock_ahead.
"""
import unittest

from test_apple_agx_pool_headroom import function
import test_pool_parallel_slabs as parallel
import test_pool_stock_ahead as ahead

TESTS = ahead.TESTS[:ahead.TESTS.index('static volatile LONG done;')] + r'''
#define ENDED(n) (IDLE && A.Stocks == (n))
#define SETTLE do { advance(QUIET); usleep(20000); } while (0)
static void refill_on(void) { InterlockedExchange(&A.Refill, 1); }
/* 100 slabs held, 50 in stock. */
static void stocked(LONG refill) {
  start(3, 384); InterlockedExchange(&A.Refill, refill); assert(reserve(100));
  advance(QUIET); UNTIL(ENDED(1) && A.Count == 50);
}
/* The slab demand of EXP3253: load, load, 104 slabs, two large frames. */
static void replay(LONG refill) {
  int before;
  start(3, 384); lock(); pool.BaseGranules = 1536 * 32; unlock(); InterlockedExchange(&A.Refill, refill);
  assert(reserve(868)); advance(QUIET); UNTIL(ENDED(1) && A.Count == 384);
  assert(reserve(200)); advance(QUIET); UNTIL(ENDED(2) && A.Count == 384);
  assert(reserve(104)); SETTLE;
  if (refill) { UNTIL(ENDED(3)); CHECK(A.Count == 364 && A.Ends[AdmissionPoolAheadShare] == 1); }
  else CHECK(A.Count == 280 && A.Stocks == 2);
  lock(); before = CALLS; assert(A.Missed == 868); unlock();
  assert(reserve(275) && reserve(77));
  CHECK(CALLS - before == (refill ? 0 : 72) && A.Missed == (refill ? 868u : 940u));
  CHECK(A.Refills == (refill ? 1u : 0u) && A.RefillMade == (refill ? 84u : 0u) && !A.RefillCut);
  stop();
}
static volatile LONG done;
static void *user(void *p) {
  for (int i = 0; i < 120; ++i) {
    ULONGLONG n = i % 5 ? 33 + i % 7 : 130;
    BOOLEAN got = reserve(n);
    usleep(i % 4 ? 200 : 8000);
    if (got) unreserve(n);
  }
  return p;
}
static void *weather(void *p) {
  for (int i = 0; !InterlockedCompareExchange(&done, 0, 0); ++i) {
    advance(i % 90 == 89 ? 11000 : 130);
    add(&high, i % 137 != 136, 1); add(&low, i % 153 == 152, 1);
    InterlockedExchange(&A.Cap, i % 171 == 170 ? 0 : 384);
    InterlockedExchange(&A.Refill, i % 9 != 8);
    usleep(300);
  }
  return p;
}

int main(void) {
  replay(0); replay(1);

  /* 31 slabs used: nothing. The 32nd: back to half of what is held. */
  stocked(1); assert(reserve(31)); SETTLE; CHECK(A.Count == 19 && A.Stocks == 1);
  assert(reserve(1)); UNTIL(A.Used == 32); CHECK(A.Stocks == 1); /* not quiet yet */
  advance(QUIET); UNTIL(ENDED(2)); CHECK(A.Count == 66 && A.Refills == 1 && A.RefillMade == 48);
  /* No further use, no further refill. */
  SETTLE; SETTLE; CHECK(A.Stocks == 2 && LIVE == 132 + 66); stop();
  /* The same with the switch off. */
  stocked(0); assert(reserve(32)); SETTLE; CHECK(A.Count == 18 && A.Stocks == 1); stop();
  /* A stock used to the last slab is renewed too. */
  stocked(1); assert(reserve(50)); SETTLE; UNTIL(ENDED(2) && A.Count == 75); stop();

  /* A refused call ends the refill; only new use starts another. */
  stocked(1); lock(); fail_at = CALLS + 5; unlock(); assert(reserve(40)); advance(QUIET);
  UNTIL(IDLE && A.RefillCut == 1); lock(); fail_at = 0; unlock();
  SETTLE; SETTLE; CHECK(A.Stocks == 2 && A.Refills == 1); stop();

  /* HighMemory clears during a refill: all goes back and none follows. */
  stocked(1); lock(); pace = 3000; unlock(); assert(reserve(40)); advance(QUIET); UNTIL(A.Filling && A.Refilling);
  add(&high, 0, 1); UNTIL(!A.Count && IDLE && !PENDING); CHECK(LIVE == 140 && A.RefillCut == 1);
  add(&high, 1, 1); SETTLE; CHECK(!A.Count && A.Stocks == 2); stop();
  /* Use before a drop does not count for a burst that vanished. */
  stocked(1); assert(reserve(40)); add(&high, 0, 1); UNTIL(!A.Count && !ARMED && !PENDING); add(&high, 1, 1);
  assert(reserve(64)); CHECK(ARMED); unreserve(60); SETTLE; CHECK(!A.Count && A.Stocks == 1 && LIVE == 144); stop();

  /* Expiry and a halved pool end a refilled stock. */
  stocked(1); assert(reserve(40)); advance(QUIET); UNTIL(ENDED(2));
  advance(ADMISSION_POOL_AHEAD_HOLD_MS); UNTIL(!A.Count && !ARMED && !PENDING); CHECK(LIVE == 140); stop();
  stocked(1); assert(reserve(40)); advance(QUIET); UNTIL(ENDED(2));
  unreserve(80); UNTIL(!A.Count && !PENDING); CHECK(LIVE == 60); stop();

  /* Quiesce during a refill. */
  for (int i = 0; i < 5; ++i) {
    stocked(1); lock(); pace = 1000; unlock(); assert(reserve(40)); advance(QUIET); UNTIL(A.Filling);
    usleep(300 * i); stop();
  }

  /* Everything at once. */
  ULONGLONG refills = 0;
  for (int round = 0; round < 4; ++round) {
    pthread_t t[2], w; start(3, 384); refill_on(); pace = 20; done = 0; assert(reserve(300));
    pthread_create(&w, 0, weather, 0);
    for (int i = 0; i < 2; ++i) pthread_create(&t[i], 0, user, 0);
    for (int i = 0; i < 2; ++i) pthread_join(t[i], 0);
    InterlockedExchange(&done, 1); pthread_join(w, 0);
    CHECK(A.Made == A.Used + A.Unused + A.Count && A.RefillMade <= A.Made && A.RefillCut <= A.Refills);
    stop(); refills += A.Refills;
  }
  assert(refills); /* else the rounds tested nothing */
  return 0;
}
'''

# Each fault must fail the harness.
FAULTS = {
    'refill with the switch off': ('InterlockedCompareExchange(&Ahead->Refill, 0, 0) != 0 &&', ''),
    'retry without new use': ('    ahead->UsedAtStart = ahead->Used;\n    ahead->Want', '    ahead->Want'),
    'threshold': ('Ahead->Used - Ahead->UsedAtStart >=', 'Ahead->Used - Ahead->UsedAtStart >'),
    'refill after a drop': ('  ahead->UsedAtStart = ahead->Used;\n  ahead->Filling', '  ahead->Filling'),
    'cut not counted': ('      if (ahead->Refilling) ++ahead->RefillCut;\n', ''),
    'misses not counted': ('    ++ahead->Missed;', '    ;'),
}


class StockRefill(unittest.TestCase):
    build = parallel.ParallelSlabs.build

    def harness(self, source):
        return parallel.fill(parallel.HARNESS[:parallel.HARNESS.index('/*TESTS*/')] + TESTS, source)

    def test_refill(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The EXP3253 demand finding the stock short with the switch on; the
        switch off differing from the burst rule; a refill that repeats
        without use, ignores a signal, leaks a slab or survives the quiesce.
        """
        self.build(self.harness(parallel.POOL.read_text()), '-fsanitize=address,undefined')

    def test_no_data_race(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The refill state is shared by users, helpers and the switch.
        """
        self.build(self.harness(parallel.POOL.read_text()), '-fsanitize=thread')

    def test_planted_faults(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A harness that would pass whatever the refill rule does.
        """
        source = parallel.POOL.read_text()

        def text(source):
            return self.harness(source).replace('i_ < 100000', 'i_ < 5000')

        self.build(text(source))
        for name, (old, new) in FAULTS.items():
            with self.subTest(name):
                self.assertEqual(source.count(old), 1)
                with self.assertRaises(self.failureException):
                    self.build(text(source.replace(old, new)))

    def test_wiring(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch must default to on, reach the pool at start and at each
        export under the pool lock, and leave the older receipt unchanged.
        """
        source = parallel.POOL.read_text()
        reader = function(source, 'AdmissionPoolAheadRefillOn')
        self.assertIn('ULONG on = 1u;', reader)
        self.assertIn('L"Wom1PoolStockRefill", &on)) on = 1u;', reader)
        self.assertNotIn('return 0u;', reader)
        self.assertEqual(reader.count('IoOpenDeviceRegistryKey'), reader.count('ZwClose(key)'))
        start = function(source, 'AdmissionPoolDemandStart')
        self.assertLess(start.index('AdmissionPoolAheadRefillOn(Context)'), start.index('AdmissionPoolParallelStart('))
        export = function(source, 'AdmissionPoolAheadExport')
        held = export[export.index('ExTryToAcquireFastMutex'):export.index('ExReleaseFastMutex')]
        self.assertIn('InterlockedExchange(&pool->Ahead.Refill, (LONG)on)', held)
        self.assertNotIn('ZwSetValueKey', held)
        self.assertIn('L"Wom1PoolStockRefillReceipt"', export)
        self.assertIn('words[13 + AdmissionPoolAheadReasons]', export)
        self.assertIn('#define ADMISSION_POOL_AHEAD_RECEIPT_VERSION 1ULL', source)


if __name__ == '__main__':
    unittest.main()
