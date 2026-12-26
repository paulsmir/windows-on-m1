"""Parallel slab allocation of the demand pool (Wom1PoolParallel).

EXP3248: 566 MiB of BOs in GravityMark's frame 2 waited 1.3-1.6 s for
MmAllocatePagesForMdlEx, one 2 MiB slab after another under the pool lock.
The harness compiles the actual pool_windows.c functions and runs them on real
threads; only the Windows primitives and the page allocator are substitutes.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_apple_agx_pool_headroom import function

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
POOL = RENDER / 'src/pool_windows.c'

MISSING = r'''
#include "render_pool_slab.h"
#include <assert.h>
#include <stdlib.h>
static unsigned news;
static ADMISSION_POOL_SLAB *new_slab(void *c) { (void)c; ++news; return calloc(1, sizeof(ADMISSION_POOL_SLAB)); }
static void free_slab(void *c, ADMISSION_POOL_SLAB *s) { (void)c; free(s); }
int main(void) {
  static ADMISSION_POOL_PRIVATE lease[200];
  static const unsigned long long counts[] = {1, 31, 32, 33, 700, 5000};
  assert(AdmissionPoolSlabMissingReserve(0, 1) == 0 && AdmissionPoolSlabMissingPrivate(0, 1) == 0);
  for (unsigned c = 0; c < 6; ++c) for (unsigned held = 0; held < 100; held += 33) {
    ADMISSION_POOL_SLABS p = {0};
    unsigned long long want;
    p.NewSlab = new_slab; p.FreeSlab = free_slab; p.ReserveCap = 2000; p.PrivateCap = 150;
    assert(!held || AdmissionPoolSlabReserve(&p, held));
    /* The prediction is what the real call then takes. */
    want = AdmissionPoolSlabMissingPrivate(&p, 70); news = 0;
    for (unsigned i = 0; i < 70; ++i) assert(AdmissionPoolSlabTakePrivate(&p, &lease[i]));
    assert(news == want);
    want = AdmissionPoolSlabMissingReserve(&p, counts[c]); news = 0;
    assert(AdmissionPoolSlabReserve(&p, counts[c]) && news == want);
    /* The private cap bounds the prediction. */
    want = AdmissionPoolSlabMissingPrivate(&p, 5000); news = 0;
    for (unsigned i = 70; i < 150; ++i) assert(AdmissionPoolSlabTakePrivate(&p, &lease[i]));
    assert(news == want && AdmissionPoolSlabMissingPrivate(&p, 5) == 0);
    /* Overflow: the call is refused, so nothing is missing. */
    assert(AdmissionPoolSlabMissingReserve(&p, ~0ULL) == 0);
    p.ReserveCap = ~0ULL;
    assert(AdmissionPoolSlabMissingReserve(&p, ~0ULL - p.Reserved) == 0);
    for (unsigned i = 0; i < 150; ++i) assert(AdmissionPoolSlabGivePrivate(&p, &lease[i]));
    AdmissionPoolSlabDrain(&p);
  }
  return 0;
}
'''

HARNESS = r'''
#include "render_pool_demand.h"
#include "render_pool_slab.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef void VOID, *PVOID, *HANDLE; typedef unsigned ULONG; typedef unsigned long long ULONGLONG; typedef long long LONGLONG;
typedef int LONG, BOOLEAN; typedef int KIRQL; typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef pthread_mutex_t FAST_MUTEX, KSPIN_LOCK;
typedef struct { pthread_mutex_t m; pthread_cond_t c; int n; } KSEMAPHORE, KEVENT;
typedef int OBJECT_ATTRIBUTES; typedef KEVENT *PKEVENT;
#define TRUE 1
#define FALSE 0
#define MAXLONG 0x7fffffff
#define _Use_decl_annotations_
#define _In_
#define KernelMode 0
#define Executive 0
#define IO_NO_INCREMENT 0
#define NotificationEvent 0
#define THREAD_ALL_ACCESS 0
#define SYNCHRONIZE 0
#define OBJ_KERNEL_HANDLE 0
#define STATUS_SUCCESS 0
#define NT_SUCCESS(s) ((s) >= 0)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define InitializeObjectAttributes(a, b, c, d, e) (*(a) = 0)
#define InterlockedCompareExchange(p, n, o) __sync_val_compare_and_swap((p), (o), (n))
#define InterlockedExchange(p, n) __atomic_exchange_n((p), (n), __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
typedef struct { void *PoolDemand; } ADMISSION_CONTEXT;
@@TYPES@@
typedef struct {
  FAST_MUTEX Lock; ADMISSION_POOL_SLABS Slabs; ADMISSION_POOL_DEMAND Demand;
  volatile LONG WorkPending, Stopping; PKEVENT HighMemory, LowMemory;
  BOOLEAN ConstructLargePages, AllocProbe, AllocProbeDone;
  ULONGLONG BaseGranules, NeutralHeadroomGranules, HeadroomRefusals, ReservedAllocations;
  ULONGLONG SlabAllocCalls, SlabAllocUs, SlabAllocUsMax, SlabCheckUs, SlabFailUs, SlabContiguous,
      SlabChunked, SlabFastMisses, SlabContiguousUs, SlabChunkedUs;
  ULONGLONG ReserveCalls, ReserveUs, ReserveUsMax, LastReserveMs, LastLargeReserveMs;
  ULONGLONG RefusalCounts[ADMISSION_POOL_REFUSAL_COUNT];
  ADMISSION_POOL_RESERVE_FAILURE LastReserveFailure, ReserveAttempt;
  ADMISSION_POOL_PARALLEL Parallel;
  ADMISSION_POOL_AHEAD Ahead;
  int Timer;
  ADMISSION_POOL_PRESSURE Pressure; ULONGLONG HoldUntilMs;
} ADMISSION_POOL_RUNTIME;
#define ADMISSION_POOL_PREFILL_MIN_BYTES 0x1000000ULL

static ADMISSION_POOL_RUNTIME pool; static ADMISSION_CONTEXT ctx;
static KEVENT high, low;
static __thread int lock_held, is_helper, in_region;
static int calls, live, running, peak, fail_at, low_at, helper_calls, late, threads_live, drops, thread_limit = 9, ref_fail_at;
static useconds_t pace;
static void ev_init(KEVENT *e, int n) { pthread_mutex_init(&e->m, 0); pthread_cond_init(&e->c, 0); e->n = n; }
#define KeInitializeSemaphore(s, n, max) ev_init((s), (n))
#define KeInitializeEvent(e, t, n) ev_init((e), (n))
#define KeInitializeSpinLock(l) pthread_mutex_init((l), 0)
#define KeAcquireSpinLock(l, q) ((void)(*(q) = 0), pthread_mutex_lock(l))
#define KeReleaseSpinLock(l, q) ((void)(q), pthread_mutex_unlock(l))
static void add(KEVENT *e, int n, int set) { pthread_mutex_lock(&e->m); e->n = set ? n : e->n + n; pthread_cond_broadcast(&e->c); pthread_mutex_unlock(&e->m); }
static int KeReleaseSemaphore(KSEMAPHORE *s, int i, int n, int w) { (void)i; (void)w; add(s, n, 0); return 0; }
#define KeSetEvent(e, i, w) add((e), 1, 1)
#define KeClearEvent(e) add((e), 0, 1)
static int KeReadStateEvent(PKEVENT e) { pthread_mutex_lock(&e->m); int n = e->n; pthread_mutex_unlock(&e->m); return n; }
typedef struct { pthread_t t; int joined; } THREAD; static THREAD threads[8]; static int thread_count;
static int KeWaitForSingleObject(void *o, int a, int b, int c, void *t) {
  (void)a; (void)b; (void)c;
  assert(!lock_held);
  for (int i = 0; i < 8; ++i) if (o == &threads[i]) { assert(!pthread_join(threads[i].t, 0)); threads[i].joined = 1; return 0; }
  KEVENT *e = o; pthread_mutex_lock(&e->m);
  while (!e->n) {
    struct timespec until;
    if (!t) { pthread_cond_wait(&e->c, &e->m); continue; }
    if (((LARGE_INTEGER *)t)->QuadPart) { /* a tick: 1 ms here */
      clock_gettime(CLOCK_REALTIME, &until); until.tv_nsec += 1000000;
      if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; ++until.tv_sec; }
      (void)pthread_cond_timedwait(&e->c, &e->m, &until);
    }
    if (!e->n) { pthread_mutex_unlock(&e->m); return 0x102; }
  }
  if (e != &pool.Parallel.JobDone) --e->n;
  pthread_mutex_unlock(&e->m); return 0;
}
static void ExAcquireFastMutex(FAST_MUTEX *m) { assert(!lock_held); pthread_mutex_lock(m); lock_held = 1; }
static void ExReleaseFastMutex(FAST_MUTEX *m) { assert(lock_held); lock_held = 0; ++drops; pthread_mutex_unlock(m); }
static void KeEnterCriticalRegion(void) { ++in_region; }
static void KeLeaveCriticalRegion(void) { assert(in_region); --in_region; }
static LARGE_INTEGER KeQueryPerformanceCounter(void *p) { (void)p; LARGE_INTEGER x = {1}; return x; }
static ULONGLONG AdmissionPoolElapsedUs(LARGE_INTEGER s) { (void)s; return 5; }
static ULONGLONG clock_ms = 1;
static ULONGLONG AdmissionPoolNowMs(void) { return __atomic_load_n(&clock_ms, __ATOMIC_SEQ_CST); }
#define KeGetCurrentThread() 0
#define KeSetPriorityThread(t, p) (is_helper = 1)
#define PsTerminateSystemThread(s) (__atomic_sub_fetch(&threads_live, 1, __ATOMIC_SEQ_CST), 0)
typedef VOID (*START)(PVOID); static struct { START f; PVOID p; } boot[8]; static void *PsThreadTypeValue, **PsThreadType = &PsThreadTypeValue;
static void *entry(void *p) { int i = (int)(size_t)p; boot[i].f(boot[i].p); return 0; }
static int PsCreateSystemThread(HANDLE *h, int a, void *o, void *p, void *c, START f, PVOID arg) {
  (void)a; (void)o; (void)p; (void)c; int i = thread_count;
  if (i >= thread_limit) return -1;
  boot[i].f = f; boot[i].p = arg; InterlockedIncrement(&threads_live);
  assert(!pthread_create(&threads[i].t, 0, entry, (void *)(size_t)i));
  ++thread_count; *h = &threads[i]; return 0;
}
static int ObReferenceObjectByHandle(HANDLE h, int a, void *t, int m, PVOID *o, void *x) {
  (void)a; (void)t; (void)m; (void)x; if (ref_fail_at && thread_count == ref_fail_at) return -1; *o = h; return 0;
}
#define KeCancelTimer(t) ((void)(t))
#define KeFlushQueuedDpcs() ((void)0)
#define KeDelayExecutionThread(m, a, d) ((void)(d), usleep(1000))
#define ObDereferenceObject(o) assert(((THREAD *)(o))->joined)
#define ZwClose(h) ((void)(h), 0)
/* The Windows page allocator. */
static ADMISSION_POOL_SLAB *AdmissionPoolAllocSlab(ADMISSION_POOL_SLAB_COST *cost, BOOLEAN large) {
  (void)large;
  int n = InterlockedIncrement(&calls), r = InterlockedIncrement(&running), p;
  while ((p = InterlockedCompareExchange(&peak, 0, 0)) < r && !__sync_bool_compare_and_swap(&peak, p, r)) {}
  if (is_helper) { assert(!lock_held); InterlockedIncrement(&helper_calls); }
  if (low_at && KeReadStateEvent(&low)) InterlockedIncrement(&late);
  if (pace) usleep(pace);
  ++cost->Calls; cost->Us += 5;
  if (low_at && n == low_at) add(&low, 1, 1);
  InterlockedDecrement(&running);
  if (fail_at && n >= fail_at) return 0;
  ++cost->Chunked; InterlockedIncrement(&live);
  return calloc(1, sizeof(ADMISSION_POOL_SLAB));
}
static VOID AdmissionPoolFreeSlab(void *o, ADMISSION_POOL_SLAB *s) { assert(o == &pool && lock_held); InterlockedDecrement(&live); free(s); }
static ULONGLONG AdmissionPoolReturnSlab(ADMISSION_POOL_SLAB *s) { assert(!lock_held); InterlockedDecrement(&live); free(s); return 1; }
static VOID AdmissionPoolAllocProbeLocked(ADMISSION_POOL_RUNTIME *p) { (void)p; abort(); }
static BOOLEAN AdmissionPoolShouldReclaim(ADMISSION_POOL_RUNTIME *p) { (void)p; return 0; }
static VOID AdmissionPoolReclaimLocked(ADMISSION_POOL_RUNTIME *p) { (void)p; }
static ADMISSION_POOL_DEMAND *AdmissionMemoryPoolLock(ADMISSION_CONTEXT *c) { ExAcquireFastMutex(&pool.Lock); assert(c->PoolDemand == &pool); return &pool.Demand; }
static VOID AdmissionMemoryPoolUnlock(ADMISSION_CONTEXT *c) { (void)c; ExReleaseFastMutex(&pool.Lock); }
@@FUNCS@@
/*TESTS*/
static void start(ULONG helpers) {
  memset(&pool, 0, sizeof(pool)); memset(threads, 0, sizeof(threads));
  calls = live = running = peak = fail_at = low_at = helper_calls = late = drops = thread_count = 0;
  pthread_mutex_init(&pool.Lock, 0); ev_init(&high, 0); ev_init(&low, 0);
  pool.HighMemory = &high; pool.LowMemory = &low; ctx.PoolDemand = &pool;
  pool.BaseGranules = 200 * 32; pool.Slabs.ReserveCap = 300 * 32; pool.NeutralHeadroomGranules = 50 * 32;
  pool.Slabs.Context = &pool; pool.Slabs.NewSlab = AdmissionPoolNewSlab; pool.Slabs.FreeSlab = AdmissionPoolFreeSlab;
  pool.Slabs.MayGrow = AdmissionPoolMayGrow; pool.Slabs.PrivateCap = 100 * 32;
  AdmissionPoolParallelStart(&pool, helpers);
}
static void stop(void) {
  AdmissionPoolParallelJoin(&pool, pool.Parallel.Helpers);
  assert(!threads_live && !pool.Parallel.Helpers && !pool.WorkPending && !pool.Parallel.Busy && !in_region);
  assert(!pool.Parallel.Ready && !pool.Parallel.ReadyCount);
  AdmissionPoolParallelJoin(&pool, pool.Parallel.Helpers); /* idempotent */
  ExAcquireFastMutex(&pool.Lock); AdmissionPoolSlabDrain(&pool.Slabs); ExReleaseFastMutex(&pool.Lock);
  assert(live == 0);
}
static BOOLEAN reserve(ULONGLONG slabs, ULONG *why) { return AdmissionPoolReserveOnce(&ctx, slabs << 21, why); }
static void *other(void *p) {
  ULONG why;
  for (int i = 0; i < 20; ++i) {
    assert(reserve(9, &why));
    ExAcquireFastMutex(&pool.Lock); AdmissionPoolSlabUnreserve(&pool.Slabs, 9 * 32); ExReleaseFastMutex(&pool.Lock);
  }
  return p;
}

int main(void) {
  ULONG why;
  /* Policy. */
  assert(AdmissionPoolStockAllowed(1, 0, 9000, 6400, 9600, 128) && AdmissionPoolStockAllowed(0, 0, 0, 6400, 9600, 128));
  assert(!AdmissionPoolStockAllowed(1, 1, 0, 6400, 9600, 8) && !AdmissionPoolStockAllowed(1, 2, 0, 6400, 9600, 8));
  assert(!AdmissionPoolStockAllowed(0, 0, 6400 - 8 * 32 + 1, 6400, 9600, 8) && AdmissionPoolStockAllowed(0, 0, 6400 - 8 * 32, 6400, 9600, 8));
  assert(!AdmissionPoolStockAllowed(2, 0, 6400, 6400, 9600, 8) && AdmissionPoolStockAllowed(0, 0, 9600, 9600, 9600, 8));

  /* Off: today's sequence, one lock hold, every slab on the caller. */
  start(0); assert(reserve(64, &why));
  assert(calls == 64 && drops == 1 && peak == 1 && !helper_calls && !pool.Parallel.Stocks && pool.Slabs.Stats.Slabs == 64 && pool.SlabAllocCalls == 64);
  assert(!AdmissionMemoryPoolTvbStock(&ctx, 2048) && drops == 1 && calls == 64);
  stop();

  /* On: the same slabs, no extra, made by several threads at once. */
  start(3); pace = 2000; assert(pool.Parallel.Helpers == 3 && reserve(64, &why)); pace = 0;
  assert(calls == 64 && live == 64 && pool.Slabs.Stats.Slabs == 64 && pool.Slabs.Stats.NewSlabs == 64 && !pool.Parallel.Unused);
  assert(helper_calls > 0 && peak > 1 && peak <= 4 && pool.Parallel.HelperSlabs == (ULONGLONG)helper_calls);
  assert(pool.SlabAllocCalls == 64 && pool.SlabChunked == 64 && pool.Parallel.CallUs == 320 && pool.Parallel.Stocks == 1 && pool.Parallel.Stocked == 64);
  /* A small shortage stays on the old path. */
  assert(reserve(7, &why) && calls == 71 && pool.Parallel.Stocks == 1);
  /* Beyond the cap of one stock the rest comes one by one. */
  add(&high, 1, 1); assert(reserve(140, &why) && calls == 211 && pool.Parallel.Stocked == 64 + 128 && live == 211);
  stop();

  /* A failed call: the reservation is refused and nothing stays behind. */
  start(3); assert(reserve(4, &why)); fail_at = 20;
  assert(!reserve(64, &why) && why == ADMISSION_POOL_REFUSAL_BACKING && live == 4 && pool.Slabs.Stats.Slabs == 4 && pool.Slabs.Reserved == 128 && pool.Parallel.Failures == 1);
  stop();

  /* Low memory in mid-stock: each other worker may still start the one call
   * it had passed the check for; then all stop and MayGrow refuses. */
  start(3); low_at = 10; pace = 200;
  assert(!reserve(100, &why) && why == ADMISSION_POOL_REFUSAL_LOW_MEMORY && late <= 3 && calls < 100 && !live && pool.Parallel.LowStops == 1);
  /* Low memory before: no stock at all. */
  { int before = calls; assert(!reserve(100, &why) && calls == before && pool.Parallel.Stocks == 1); }
  pace = 0; stop();

  /* Past the default share in neutral memory: one by one, as before. */
  start(3); assert(reserve(195, &why) && pool.Parallel.Stocks == 1 && reserve(20, &why) && pool.Parallel.Stocks == 1 && live == 215); stop();

  /* Stopping: no stock. */
  start(3); pool.Stopping = 1; assert(reserve(64, &why) && !pool.Parallel.Stocks); stop();

  /* TVB: stocked slabs back the leases; leftovers go back. */
  start(3); {
    static ADMISSION_POOL_PRIVATE lease[2048]; int i;
    assert(AdmissionMemoryPoolTvbStock(&ctx, 2048) && live == 64 && pool.Parallel.ReadyCount == 64 && !pool.Slabs.Stats.Slabs);
    ExAcquireFastMutex(&pool.Lock); for (i = 0; i < 1000; ++i) assert(AdmissionPoolSlabTakePrivate(&pool.Slabs, &lease[i])); ExReleaseFastMutex(&pool.Lock);
    assert(calls == 64);
    AdmissionMemoryPoolTvbStockEnd(&ctx); assert(live == 32 && pool.Parallel.Unused == 32);
    assert(!AdmissionMemoryPoolTvbStock(&ctx, 100));
    ExAcquireFastMutex(&pool.Lock); for (i = 0; i < 1000; ++i) assert(AdmissionPoolSlabGivePrivate(&pool.Slabs, &lease[i])); ExReleaseFastMutex(&pool.Lock);
  } stop();

  /* Reservations from four threads at once: no lost or doubled slab. */
  for (int round = 0; round < 20; ++round) {
    pthread_t t[4]; start(3);
    for (int i = 0; i < 4; ++i) pthread_create(&t[i], 0, other, 0);
    for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
    assert(pool.Slabs.Reserved == 0 && live == (int)pool.Slabs.Stats.Slabs);
    stop();
  }

  /* Fewer threads than asked, and none at all. */
  /* The live limit: 0 allocates one by one with the threads idle, 1 lets one help. */
  start(3); pool.Parallel.Limit = 0; assert(reserve(64, &why) && live == 64 && !pool.Parallel.Stocks); stop();
  start(3); pool.Parallel.Limit = 1; assert(reserve(64, &why) && live == 64 && pool.Parallel.Stocks == 1 && pool.Parallel.HelperJoins <= 1); stop();
  thread_limit = 1; start(3); assert(pool.Parallel.Helpers == 1 && reserve(64, &why) && live == 64); stop();
  thread_limit = 0; start(3); assert(!pool.Parallel.Helpers && reserve(64, &why) && live == 64); stop();
  /* A thread that cannot be referenced: all end, the pool runs without. */
  thread_limit = 9; ref_fail_at = 2; start(3); pthread_join(threads[1].t, 0);
  assert(!pool.Parallel.Helpers && !threads_live && reserve(64, &why) && live == 64); stop();
  return 0;
}
'''


def types(source):
    defines = re.findall(r'^#define ADMISSION_POOL_(?:PARALLEL|AHEAD)_.*$', source, re.M)
    begin = source.index('typedef struct _ADMISSION_POOL_SLAB_COST {')
    end = source.index('} ADMISSION_POOL_AHEAD;') + len('} ADMISSION_POOL_AHEAD;')
    return '\n'.join(defines) + '\n' + source[begin:end]


FUNCS = ('AdmissionPoolAddSlabCost', 'AdmissionPoolAheadBurst', 'AdmissionPoolAheadEvent', 'AdmissionPoolAheadSignals', 'AdmissionPoolAheadRefillDue',
         'AdmissionPoolAheadTake', 'AdmissionPoolNewSlab',
         'AdmissionPoolMayGrow', 'AdmissionPoolPressureWaits', 'AdmissionPoolAheadPressureLocked', 'AdmissionPoolStockAllowed',
         'AdmissionPoolStockRun', 'AdmissionPoolStockHelp', 'AdmissionPoolStockLocked', 'AdmissionPoolReadyDrain',
         'AdmissionPoolAheadBlocked', 'AdmissionPoolAheadEndLocked', 'AdmissionPoolAheadDetachLocked', 'AdmissionPoolAheadFree',
         'AdmissionPoolAheadStep', 'AdmissionMemoryPoolTvbStock', 'AdmissionMemoryPoolTvbStockEnd',
         'AdmissionPoolReserveOnce', 'AdmissionPoolParallelThread', 'AdmissionPoolParallelJoin',
         'AdmissionPoolParallelStart', 'AdmissionPoolAheadQuiesce', 'AdmissionPoolQuiesceRuntime')


def fill(harness, source):
    return harness.replace('@@TYPES@@', types(source)).replace(
        '@@FUNCS@@', '\n\n'.join(function(source, n) for n in FUNCS))


class ParallelSlabs(unittest.TestCase):
    def build(self, text, *flags):
        with tempfile.TemporaryDirectory(prefix='pool-parallel-') as tmp:
            src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
            src.write_text(text)
            build = subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-g', '-Wall', '-Wextra',
                                    '-Werror', '-Wno-unused-function', *flags, '-I', str(RENDER / 'include'), str(src),
                                    str(RENDER / 'src/render_pool_slab.c'), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_missing_count_is_what_the_call_takes(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Too many predicted slabs take memory only to return it; too few leave
        the shortage on the serial path; an overflow would ask for 2^59 slabs.
        """
        self.build(MISSING, '-fsanitize=address,undefined')

    def harness(self):
        return fill(HARNESS, POOL.read_text())

    def test_stock_and_reservation(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A leaked or doubled slab, an allocation under the pool lock by a
        helper, growth in low memory, a refused reservation that keeps pages,
        a thread that outlives the pool, or a switch-off path that differs
        from the one-by-one allocation.
        """
        self.build(self.harness(), '-fsanitize=address,undefined')

    def test_no_data_race(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The job's fields are shared by the caller and the helpers without the
        pool lock; ThreadSanitizer checks the claimed ownership.
        """
        self.build(self.harness(), '-fsanitize=thread')

    def test_wiring(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch must be read before the pool is published; the helpers
        must be joined on every quiesce (RQ-1) and never sit in a system
        queue shared with the paging worker (rc91, rc114).
        """
        source = POOL.read_text()
        reader = function(source, 'AdmissionPoolParallelHelpers')
        self.assertIn('L"Wom1PoolParallel"', reader)
        self.assertIn('helpers = ADMISSION_POOL_PARALLEL_HELPERS', reader)
        self.assertEqual(reader.count('IoOpenDeviceRegistryKey'), reader.count('ZwClose(key)'))
        begin = function(source, 'AdmissionPoolDemandStart')
        started = begin.index('AdmissionPoolParallelStart(pool, AdmissionPoolParallelHelpers(Context));')
        self.assertLess(started, begin.index('Context->PoolDemand = pool;'))
        self.assertNotIn('AdmissionPoolDemandFree(pool);', begin[started:])
        quiesce = function(source, 'AdmissionPoolQuiesceRuntime')
        self.assertLess(quiesce.index('&pool->WorkPending'), quiesce.index('AdmissionPoolParallelJoin('))
        for name in ('AdmissionPoolStockLocked', 'AdmissionPoolParallelStart'):
            self.assertNotIn('IoQueueWorkItem', function(source, name))
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        grow = function(g3, 'AdmissionG3TvbGrow')
        self.assertLess(grow.index('AdmissionMemoryPoolTvbStock('), grow.index('AdmissionG3TvbMapBlock('))
        self.assertLess(grow.index('AdmissionG3TvbMapBlock('), grow.index('AdmissionMemoryPoolTvbStockEnd('))


if __name__ == '__main__':
    unittest.main()
