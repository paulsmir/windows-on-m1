"""PREFILL-IDLE: Wom1PoolPrefillIdleOnly lets the rc88 prefill run only while the paging path is quiet.

EXP3147-3150 (KIT-PREFILL): with the prefill on, alloc_s fell 1.06 -> 0.11-0.32 s but bind_s grew 1.01 -> 1.46-1.54 s.
MakeResident was 3-6x slower per MiB, the same UpdatePageTable work (3.50 M entries) built 12-17 % slower and
DispatchToWorker grew 5 -> 67-230 ms, while the prefill ran 17-23 s of MmAllocatePagesForMdlEx per launch
inside the app's bind bursts.
"""
from pathlib import Path
import unittest

from test_apple_agx_pool_headroom import function
import test_g4_pool_residency_limit as residency_limit
from test_rc88_pool_prefill import build_and_run

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
POOL = RENDER / 'src/pool_windows.c'
PAGING = RENDER / 'src/paging_windows.c'

HARNESS = r'''
#include <assert.h>
typedef unsigned long long ULONGLONG;
typedef unsigned int ULONG;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define ADMISSION_POOL_RELEASE_DELAY_MS 2000ULL
@@QUIET@@
@@IDLE@@
@@ALLOWED@@
#define MS(x) ((ULONGLONG)(x) * 10000ULL)
/* One prefill step of the worker: 1 = builds a slab, 0 = waits (busy), -1 = exits. */
static int step(BOOLEAN idle_only, ULONG busy, ULONGLONG now, ULONGLONG last_build, ULONGLONG wants) {
  ULONG idle = AdmissionPoolPrefillPagingIdle(idle_only, busy, now, last_build);
  BOOLEAN wanted = AdmissionPoolPrefillAllowed(1, 0, 1, 0, now / 10000ULL, now / 10000ULL - 100, wants, idle);
  BOOLEAN except_paging = AdmissionPoolPrefillAllowed(1, 0, 1, 0, now / 10000ULL, now / 10000ULL - 100, wants, 1u);
  if (wanted) return 1;
  return idle_only && except_paging ? 0 : -1;
}
int main(void) {
  /* IdleOnly off: the rc88 behaviour, whatever the paging state. */
  assert(AdmissionPoolPrefillPagingIdle(FALSE, 1u, MS(10000), MS(10000)) == 1u);
  assert(step(FALSE, 1u, MS(10000), MS(10000), 4) == 1);
  /* busy -> no prefill: a queued or executing packet, or a build within 200 ms. */
  assert(AdmissionPoolPrefillPagingIdle(TRUE, 1u, MS(10000), MS(1000)) == 0u);
  assert(step(TRUE, 1u, MS(10000), MS(1000), 4) == 0);
  assert(AdmissionPoolPrefillPagingIdle(TRUE, 0u, MS(10000), MS(9801)) == 0u);
  assert(step(TRUE, 0u, MS(10000), MS(9801), 4) == 0);
  /* idle N ms -> prefill (N = 200 ms, inclusive). */
  assert(AdmissionPoolPrefillPagingIdle(TRUE, 0u, MS(10000), MS(9800)) == 1u);
  assert(step(TRUE, 0u, MS(10000), MS(9800), 4) == 1);
  /* never built: idle; a clock behind the stamp: busy. */
  assert(AdmissionPoolPrefillPagingIdle(TRUE, 0u, MS(10000), 0ULL) == 1u);
  assert(AdmissionPoolPrefillPagingIdle(TRUE, 0u, MS(100), MS(200)) == 0u);
  /* a burst starts -> stops within one slab: the worker re-checks before each slab. */
  {
    ULONGLONG now = MS(20000), last = MS(19000);
    int built = 0, i;
    for (i = 0; i < 8; ++i) {
      int r;
      if (i == 3) last = now;           /* BuildPagingBuffer entry between slabs 3 and 4 */
      r = step(TRUE, 0u, now, last, 64);
      if (r != 1) break;
      ++built; now += MS(13);           /* one slab (~13 ms, EXP3148) */
    }
    assert(built == 3 && step(TRUE, 0u, now, last, 64) == 0);
    /* quiet again for 200 ms: the same item resumes. */
    assert(step(TRUE, 0u, last + MS(200), last, 64) == 1);
  }
  /* the cache full or the window closed ends the wait (no busy loop forever). */
  assert(step(TRUE, 1u, MS(10000), MS(10000), 0) == -1);
  return 0;
}
'''


def define(source, name):
    for line in source.splitlines():
        if line.startswith('#define ' + name + ' '):
            return line
    raise AssertionError(name)


class PoolPrefillIdle(unittest.TestCase):
    def test_state_machine(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        With Wom1PoolPrefillIdleOnly the prefill must build no slab while a paging packet is queued or executing
        or within 200 ms of a BuildPagingBuffer, must build once the path is quiet for 200 ms, must stop within
        one slab when a burst starts (re-check before each slab) and resume after quiet, and must leave the rc88
        behaviour unchanged with the switch off.
        """
        src = POOL.read_text()
        source = (HARNESS.replace('@@QUIET@@', define(src, 'ADMISSION_POOL_PREFILL_QUIET_100NS'))
                  .replace('@@IDLE@@', function(src, 'AdmissionPoolPrefillPagingIdle'))
                  .replace('@@ALLOWED@@', function(src, 'AdmissionPoolPrefillAllowed')))
        build_and_run(self, source)

    def test_switch_reader_and_wiring(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch must be opt-in (only REG_DWORD 1), effective only with Wom1PoolPrefill=1, and wired: the
        worker's per-slab check includes the paging condition, the adoption of a slab already built and the
        queueing do not (so a burst never discards built pages and a busy path still queues the item that waits).
        """
        residency_limit.PoolResidencyLimit.check_registry_reader(self, 'AdmissionPoolPrefillIdleOnlyEnabled',
                                                                 'Wom1PoolPrefillIdleOnly', 1)
        src = POOL.read_text()
        self.assertIn('pool->PrefillIdleOnly = pool->PrefillEnabled && AdmissionPoolPrefillIdleOnlyEnabled(Context);', src)
        work = function(src, 'AdmissionPoolPrefillWork')
        self.assertIn('wanted = AdmissionPoolPrefillWanted(pool, FALSE);', work)
        self.assertIn('if (AdmissionPoolPrefillWanted(pool, TRUE) &&\n          AdmissionPoolSlabAdopt', work)
        self.assertLess(work.index('KeDelayExecutionThread('), work.index('AdmissionPoolAllocSlab('))
        self.assertIn('!AdmissionPoolPrefillWanted(Pool, TRUE)', function(src, 'AdmissionPoolPrefillQueueLocked'))

    def test_paging_stamp_has_no_io(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The paging DDI stamps its entry and exit time for the prefill: an interlocked store only (EXP996/EXP1073:
        no registry I/O or lock in BuildPagingBuffer), around the build.
        """
        ddi = function(PAGING.read_text(), 'AdmissionDdiBuildPagingBuffer')
        stamp = 'InterlockedExchange64(&context->PagingLastBuildTime, (LONG64)KeQueryInterruptTime());'
        self.assertEqual(ddi.count(stamp), 2)
        build = ddi.index('status = AdmissionBuildPagingBuffer(Adapter, Args);')
        self.assertLess(ddi.index(stamp), build)
        self.assertGreater(ddi.rindex(stamp), build)


if __name__ == '__main__':
    unittest.main()
