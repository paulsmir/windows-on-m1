"""PREFILL-IDLE receipt Wom1PoolPrefillIdle v1: proves on a boot that Wom1PoolPrefillIdleOnly was read and
that the paging-idle gate deferred fills.

Without it a null or PREFILL-like kit result cannot separate "switch not read" from "gate ineffective"
(architect ruling 2026-12-08, before package 30.0.3068.0). The counters are driven here through the real
AdmissionPoolPrefillWork and AdmissionPoolStagePrefillIdleLocked bodies; the decoder is run on a real blob.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

from test_apple_agx_pool_headroom import function
from test_rc88_pool_prefill import build_and_run

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
POOL = RENDER / 'src/pool_windows.c'
RECEIPTS = RENDER / 'src/receipts.c'
DECODER = ROOT / 'tools/agx_pool_prefill_idle_decode.py'

HARNESS = r'''
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "render_pool_demand.h"
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef unsigned int ULONG;
typedef int LONG;
typedef unsigned char BOOLEAN;
typedef void *PVOID, *PDEVICE_OBJECT;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define VOID void
#define _In_
#define _In_opt_
#define KernelMode 0
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define ADMISSION_POOL_PREFILL_BATCH 64u
#define ADMISSION_POOL_PREFILL_POLL_100NS (20ULL * 10000ULL)
typedef struct { int unused; } ADMISSION_POOL_SLAB_COST;
typedef struct { int unused; } ADMISSION_POOL_SLAB;
typedef struct { int Slabs; } SLABS;
typedef struct _ADMISSION_CONTEXT { int unused; } ADMISSION_CONTEXT;
typedef struct {
  int Lock; volatile int PrefillQueued, WorkPending;
  BOOLEAN PrefillEnabled, PrefillIdleOnly, ConstructLargePages;
  ULONGLONG IdleWaits, IdleWaitUs, IdleWaitUsMax, IdleBuiltAfterWait;
  ULONGLONG StagedIdleWaits, StagedIdleBuilt;
  ULONGLONG IdleWaitsPacketBusy, IdleWaitsQuietWindow, IdleSleepersMax;
  ULONG IdleGateReason; volatile int IdleSleepers;
  ULONGLONG PrefillUs, PrefillDiscards, PrefillFailures;
  SLABS Slabs; ADMISSION_CONTEXT *Context;
} ADMISSION_POOL_RUNTIME;
static int locked;
static ULONGLONG now_us;
static void ExAcquireFastMutex(int *l) { assert(!locked); (void)l; locked = 1; }
static void ExReleaseFastMutex(int *l) { assert(locked); (void)l; locked = 0; }
static int InterlockedExchange(volatile int *p, int v) { int o = *p; *p = v; return o; }
static int InterlockedDecrement(volatile int *p) { return --*p; }
static int InterlockedIncrement(volatile int *p) { return ++*p; }
static int InterlockedCompareExchange(volatile int *p, int v, int e) { int o = *p; if (o == e) *p = v; return o; }
static LARGE_INTEGER KeQueryPerformanceCounter(void *f) { LARGE_INTEGER t; (void)f; t.QuadPart = (LONGLONG)now_us; return t; }
static ULONGLONG AdmissionPoolElapsedUs(LARGE_INTEGER s) { return now_us - (ULONGLONG)s.QuadPart; }
static int delays;
static int KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *d) {
  (void)mode; (void)alertable;
  assert(!locked && d->QuadPart == -(LONGLONG)ADMISSION_POOL_PREFILL_POLL_100NS);
  ++delays; now_us += 20000u + (ULONGLONG)delays; /* 20 ms plus a visible per-wait offset */
  return 0;
}
/* Scripted paging state, one letter per loop top: B = only paging blocks (a
 * packet queued or executing), Q = only paging blocks (200 ms quiet window),
 * Y = wanted, N = not wanted (cache full or window over). Like
 * AdmissionPoolPagingIdleNow, Wanted(FALSE) leaves the gate reason. */
static const char *script; static int pos; static char state;
static BOOLEAN AdmissionPoolPrefillWanted(ADMISSION_POOL_RUNTIME *p, BOOLEAN ignore_paging) {
  assert(locked);
  if (!ignore_paging) {
    state = script[pos] ? script[pos++] : 'N';
    p->IdleGateReason = state == 'B' ? 1u : state == 'Q' ? 2u : 0u;
    return state == 'Y';
  }
  return state != 'N';
}
static ADMISSION_POOL_SLAB slab_storage; static int built;
static ADMISSION_POOL_SLAB *AdmissionPoolAllocSlab(ADMISSION_POOL_SLAB_COST *c, BOOLEAN large) {
  (void)c; (void)large; assert(!locked); ++built; now_us += 7000u; return &slab_storage;
}
static void AdmissionPoolAddSlabCost(ADMISSION_POOL_RUNTIME *p, ADMISSION_POOL_SLAB_COST *c) { (void)p; (void)c; }
static BOOLEAN AdmissionPoolSlabAdopt(SLABS *s, ADMISSION_POOL_SLAB *slab) { (void)slab; ++s->Slabs; return TRUE; }
static void AdmissionPoolFreeSlab(ADMISSION_POOL_RUNTIME *p, ADMISSION_POOL_SLAB *s) { (void)p; (void)s; assert(0); }
static ADMISSION_POOL_PREFILL_IDLE_RECEIPT staged; static int stages;
static void AdmissionRecordM2PoolPrefillIdle(ADMISSION_CONTEXT *c, const ADMISSION_POOL_PREFILL_IDLE_RECEIPT *r) {
  (void)c; staged = *r; ++stages;
}
@@STAGE@@
@@WORK@@
static ADMISSION_POOL_RUNTIME pool;
static void run(const char *s) {
  script = s; pos = 0; pool.WorkPending = 1; pool.PrefillQueued = 1;
  AdmissionPoolPrefillWork(NULL, &pool);
  assert(!locked && pool.WorkPending == 0 && pool.PrefillQueued == 0);
}
int main(void) {
  ADMISSION_CONTEXT ctx;
  pool.Context = &ctx; pool.PrefillEnabled = 1;
  /* Off boot: the start copy says IdleOnly=0 and every counter 0. */
  AdmissionPoolStagePrefillIdleLocked(&pool, TRUE);
  assert(stages == 1 && staged.Version == 2u && staged.IdleOnly == 0u && staged.PrefillEnabled == 1u);
  assert(staged.Waits == 0u && staged.WaitUs == 0u && staged.MaxWaitUs == 0u && staged.SlabsBuiltAfterWait == 0u);
  assert(staged.Version == 2u && staged.WaitsPacketBusy == 0u && staged.WaitsQuietWindow == 0u &&
         staged.MaxSleepers == 0u);
  /* Unchanged counters: the periodic worker stages nothing. */
  AdmissionPoolStagePrefillIdleLocked(&pool, FALSE);
  assert(stages == 1);
  /* IdleOnly off: a paging-busy state never waits (B is just "not wanted"). */
  run("YB");
  assert(built == 1 && delays == 0 && pool.IdleWaits == 0u);
  pool.PrefillIdleOnly = 1;
  /* Two waits, a build (after a wait), a build without wait, then three waits and a build. */
  run("BQYYQBBYN");
  assert(delays == 5 && built == 4);
  assert(pool.IdleWaits == 5u);
  assert(pool.IdleWaitUs == 5u * 20000u + (1u + 2u + 3u + 4u + 5u));
  assert(pool.IdleWaitUsMax == 3u * 20000u + (3u + 4u + 5u)); /* the longer run, not the sum */
  assert(pool.IdleBuiltAfterWait == 2u);
  /* Each wait counts once, by the reason that closed the gate at its loop top. */
  assert(pool.IdleWaitsPacketBusy == 3u && pool.IdleWaitsQuietWindow == 2u);
  assert(pool.IdleSleepersMax == 1u && pool.IdleSleepers == 0);
  AdmissionPoolStagePrefillIdleLocked(&pool, FALSE);
  assert(stages == 2 && staged.IdleOnly == 1u && staged.Waits == 5u &&
         staged.SlabsBuiltAfterWait == 2u && staged.WaitsPacketBusy == 3u &&
         staged.WaitsQuietWindow == 2u && staged.MaxSleepers == 1u);
  /* Waits that end with the item (cache full) count, but build nothing. */
  run("BN");
  assert(pool.IdleWaits == 6u && pool.IdleBuiltAfterWait == 2u && built == 4);
  assert(pool.IdleWaitsPacketBusy + pool.IdleWaitsQuietWindow == pool.IdleWaits);
  /* A run never continues into the next item: a fresh item starts at zero. */
  assert(pool.IdleWaitUsMax == 3u * 20000u + (3u + 4u + 5u));
  /* Only Waits changed: still staged. */
  AdmissionPoolStagePrefillIdleLocked(&pool, FALSE);
  assert(stages == 3 && staged.IdleOnly == 1u && staged.Waits == 6u &&
         staged.WaitUs == pool.IdleWaitUs && staged.MaxWaitUs == pool.IdleWaitUsMax &&
         staged.SlabsBuiltAfterWait == 2u && staged.WaitsPacketBusy == 4u);
  AdmissionPoolStagePrefillIdleLocked(&pool, FALSE);
  assert(stages == 3);
  return 0;
}
'''


def harness():
    source = POOL.read_text()
    return (HARNESS.replace('@@STAGE@@', function(source, 'AdmissionPoolStagePrefillIdleLocked'))
            .replace('@@WORK@@', function(source, 'AdmissionPoolPrefillWork')))


class PrefillIdleReceipt(unittest.TestCase):
    def test_counters_follow_the_real_prefill_worker(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The kit's ARMCHECK reads IdleOnly, Waits and SlabsBuiltAfterWait. A wait that is not counted, a
        build counted as "after a wait" when no wait preceded it, a MaxWaitUs that sums runs instead of
        taking the longest one, a run carried into the next build, or a staging that fires without a
        change (or never) would each make an on boot look like an off boot or the reverse.
        """
        build_and_run(self, harness())

    def test_layout_is_the_bench_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The bench note gpu-line-prefill-idle-receipt-v2.md fixes 80 bytes and these offsets (v1's seven
        fields where v1 had them); a reordered or widened field would decode silently wrong on the bench.
        """
        build_and_run(self, r'''
#include <assert.h>
#include <stddef.h>
#include "render_pool_demand.h"
int main(void) {
  assert(sizeof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT) == 80u);
  assert(ADMISSION_POOL_PREFILL_IDLE_RECEIPT_VERSION == 2u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, Version) == 0u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, IdleOnly) == 8u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, PrefillEnabled) == 16u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, Waits) == 24u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, WaitUs) == 32u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, MaxWaitUs) == 40u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, SlabsBuiltAfterWait) == 48u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, WaitsPacketBusy) == 56u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, WaitsQuietWindow) == 64u);
  assert(offsetof(ADMISSION_POOL_PREFILL_IDLE_RECEIPT, MaxSleepers) == 72u);
  return 0;
}
''')

    def test_written_by_the_receipt_worker_only(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Registry I/O on a DDI path (the defect test_paging_ddi_no_registry_io guards), a receipt that an
        off boot never writes (no start copy), or a start copy staged before the pool exists.
        """
        receipts = RECEIPTS.read_text()
        self.assertEqual(receipts.count('L"Wom1PoolPrefillIdle"'), 1)
        worker = function(receipts, 'AdmissionPagingReceiptWorker')
        self.assertIn('L"Wom1PoolPrefillIdle"', worker)
        self.assertIn('&prefillIdle, sizeof(prefillIdle), FALSE)', worker)
        record = function(receipts, 'AdmissionRecordM2PoolPrefillIdle')
        self.assertIn('AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptPrefillIdle', record)
        self.assertNotIn('Zw', record)
        pool = POOL.read_text()
        self.assertEqual(pool.count('AdmissionRecordM2PoolPrefillIdle('), 1)
        start = function(pool, 'AdmissionPoolDemandStart')
        self.assertLess(start.index('pool->PrefillIdleOnly ='), start.index('Context->PoolDemand = pool;'))
        self.assertLess(start.index('Context->PoolDemand = pool;'),
                        start.index('AdmissionPoolStagePrefillIdleLocked(pool, TRUE);'))
        reclaim = function(pool, 'AdmissionPoolReclaimWork')
        self.assertLess(reclaim.index('AdmissionPoolStagePrefillIdleLocked(pool, FALSE);'),
                        reclaim.index('AdmissionMemoryPoolUnlock(pool->Context);'))
        self.assertEqual(pool.count('AdmissionPoolStagePrefillIdleLocked('), 3)  # definition + 2 calls
        for name in ('paging_windows.c', 'gpuva_g3_windows.c', 'gpuva_g3_paging_windows.c'):
            path = RENDER / 'src' / name
            if path.exists():
                self.assertNotIn('PrefillIdle', path.read_text().replace('PrefillIdleOnly', ''), name)


class PrefillIdleDecoder(unittest.TestCase):
    def run_decoder(self, *paths):
        return subprocess.run([sys.executable, str(DECODER), *map(str, paths)],
                              capture_output=True, text=True)

    def test_decoder_reads_dumps_and_deltas(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The kit builds ARMCHECK=prefill_idle from the decoder's line; a field swap, a missing delta or
        a silent pass on a missing / wrong-size value would turn a broken receipt into a verdict.
        """
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            post = struct.pack('<10Q', 2, 1, 1, 40, 820000, 260000, 31, 28, 12, 1)
            pre = struct.pack('<10Q', 2, 1, 1, 15, 300000, 90000, 12, 10, 5, 1)
            (tmp / 'post.txt').write_text('Wom1M2PoolDemand 00\nWom1PoolPrefillIdle %s\n' % post.hex())
            (tmp / 'pre.bin').write_bytes(pre)
            out = self.run_decoder(tmp / 'post.txt', '--pre', tmp / 'pre.bin')
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertEqual(out.stdout.splitlines(), [
                'PREFILL_IDLE version=2 idle_only=1 prefill=1 waits=40 wait_us=820000 '
                'max_wait_us=260000 slabs_built_after_wait=31 waits_packet_busy=28 '
                'waits_quiet_window=12 max_sleepers=1',
                'PREFILL_IDLE_DELTA waits=25 wait_us=520000 slabs_built_after_wait=19 '
                'waits_packet_busy=18 waits_quiet_window=7'])
            (tmp / 'off.bin').write_bytes(struct.pack('<10Q', 2, 0, 1, 0, 0, 0, 0, 0, 0, 0))
            out = self.run_decoder(tmp / 'off.bin')
            self.assertEqual(out.returncode, 0)
            self.assertIn('idle_only=0 prefill=1 waits=0', out.stdout)
            (tmp / 'none.txt').write_text('Wom1M2PoolDemand 00\n')
            (tmp / 'short.bin').write_bytes(post[:72])
            (tmp / 'v1.bin').write_bytes(struct.pack('<7Q', 1, 1, 1, 0, 0, 0, 0))
            (tmp / 'v1long.bin').write_bytes(struct.pack('<10Q', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0))
            for bad in ('none.txt', 'short.bin', 'v1.bin', 'v1long.bin'):
                out = self.run_decoder(tmp / bad)
                self.assertEqual(out.returncode, 2, bad)
                self.assertTrue(out.stdout.startswith('PREFILL_IDLE_ERROR'), bad)


if __name__ == '__main__':
    unittest.main()
