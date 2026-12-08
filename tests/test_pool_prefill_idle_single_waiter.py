"""PREFILL-IDLE (EXP3154): at most one prefill item waits for a quiet paging path.

EXP3154 read Waits=1876204 and WaitUs=39730674619 1614 s after boot: 21.2 ms per wait (the 20 ms poll in
microseconds), but 39731 s of waiting in 1614 s of wall time, i.e. about 25 items waiting at once. The
item cleared PrefillQueued on entry and then slept, so every pool unlock while it slept queued another
item on DelayedWorkQueue, which slept too. The receipt test ran one item with no unlocks and could not see
it. Here the real AdmissionPoolPrefillWork and AdmissionPoolPrefillQueueLocked run while the paging path is
busy for one simulated second with a pool unlock every millisecond; a queued item starts at once (nested:
it runs while the queuing item is still asleep).
"""
from pathlib import Path
import unittest

from test_apple_agx_pool_headroom import function
from test_rc88_pool_prefill import build_and_run

ROOT = Path(__file__).resolve().parents[1]
POOL = ROOT / 'drivers/apple-agx/render-admission/src/pool_windows.c'

HARNESS = r'''
#include <assert.h>
#include <stddef.h>
#include <string.h>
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
#define DelayedWorkQueue 1
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define ADMISSION_POOL_PREFILL_BATCH 64u
#define ADMISSION_POOL_PREFILL_POLL_100NS (20ULL * 10000ULL)
typedef struct { int unused; } ADMISSION_POOL_SLAB_COST;
typedef struct { int unused; } ADMISSION_POOL_SLAB;
typedef struct { int Slabs; } SLABS;
typedef struct {
  int Lock; volatile int PrefillQueued, WorkPending; void *PrefillWork;
  BOOLEAN PrefillEnabled, PrefillIdleOnly, ConstructLargePages;
  ULONGLONG IdleWaits, IdleWaitUs, IdleWaitUsMax, IdleBuiltAfterWait;
  ULONGLONG IdleWaitsPacketBusy, IdleWaitsQuietWindow, IdleSleepersMax;
  ULONG IdleGateReason; volatile int IdleSleepers;
  ULONGLONG PrefillUs, PrefillDiscards, PrefillFailures;
  SLABS Slabs;
} ADMISSION_POOL_RUNTIME;
static int locked;
static ULONGLONG now_us;
#define BUSY_US 1000000ULL /* paging busy for one second, then the cache window closes */
static void ExAcquireFastMutex(int *l) { assert(!locked); (void)l; locked = 1; }
static void ExReleaseFastMutex(int *l) { assert(locked); (void)l; locked = 0; }
static int InterlockedExchange(volatile int *p, int v) { int o = *p; *p = v; return o; }
static int InterlockedCompareExchange(volatile int *p, int v, int e) { int o = *p; if (o == e) *p = v; return o; }
static int InterlockedIncrement(volatile int *p) { return ++*p; }
static int InterlockedDecrement(volatile int *p) { return --*p; }
static LARGE_INTEGER KeQueryPerformanceCounter(void *f) { LARGE_INTEGER t; (void)f; t.QuadPart = (LONGLONG)now_us; return t; }
static ULONGLONG AdmissionPoolElapsedUs(LARGE_INTEGER s) { return now_us - (ULONGLONG)s.QuadPart; }
/* Wanted except for paging until BUSY_US, then not wanted at all. */
static BOOLEAN AdmissionPoolPrefillWanted(ADMISSION_POOL_RUNTIME *p, BOOLEAN ignore_paging) {
  assert(locked);
  if (!ignore_paging) p->IdleGateReason = 1u; /* a packet queued or executing */
  return ignore_paging && now_us < BUSY_US;
}
static ADMISSION_POOL_SLAB *AdmissionPoolAllocSlab(ADMISSION_POOL_SLAB_COST *c, BOOLEAN large) { (void)c; (void)large; assert(0); return NULL; }
static void AdmissionPoolAddSlabCost(ADMISSION_POOL_RUNTIME *p, ADMISSION_POOL_SLAB_COST *c) { (void)p; (void)c; }
static BOOLEAN AdmissionPoolSlabAdopt(SLABS *s, ADMISSION_POOL_SLAB *slab) { (void)s; (void)slab; return FALSE; }
static void AdmissionPoolFreeSlab(ADMISSION_POOL_RUNTIME *p, ADMISSION_POOL_SLAB *s) { (void)p; (void)s; }
typedef void IO_WORKITEM_ROUTINE(PDEVICE_OBJECT, PVOID);
static void AdmissionPoolPrefillWork(PDEVICE_OBJECT Device, PVOID Opaque);
static int queued_runs, sleeping, max_sleeping, in_flight, max_in_flight;
static ADMISSION_POOL_RUNTIME *pending;
static void IoQueueWorkItem(void *item, IO_WORKITEM_ROUTINE *routine, int queue, PVOID ctx) {
  (void)item; (void)queue; assert(routine == AdmissionPoolPrefillWork && pending == NULL);
  ++queued_runs; pending = (ADMISSION_POOL_RUNTIME *)ctx;
}
@@QUEUE@@
static void start_pending(void) {
  ADMISSION_POOL_RUNTIME *p = pending;
  if (p == NULL) return;
  pending = NULL;
  ++in_flight; if (in_flight > max_in_flight) max_in_flight = in_flight;
  AdmissionPoolPrefillWork(NULL, p); /* a second DelayedWorkQueue thread */
  --in_flight;
}
static ADMISSION_POOL_RUNTIME pool;
/* One pool unlock per simulated millisecond (AdmissionMemoryPoolUnlock queues under the lock). */
static int KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *d) {
  int ms;
  (void)mode; (void)alertable;
  assert(!locked && d->QuadPart == -(LONGLONG)ADMISSION_POOL_PREFILL_POLL_100NS);
  ++sleeping; if (sleeping > max_sleeping) max_sleeping = sleeping;
  for (ms = 0; ms < 20; ++ms) {
    now_us += 1000u;
    ExAcquireFastMutex(&pool.Lock);
    AdmissionPoolPrefillQueueLocked(&pool);
    ExReleaseFastMutex(&pool.Lock);
    start_pending();
  }
  --sleeping;
  return 0;
}
@@WORK@@
int main(void) {
  pool.PrefillEnabled = 1; pool.PrefillIdleOnly = 1; pool.PrefillWork = &pool;
  pool.WorkPending = 1; pool.PrefillQueued = 1; ++in_flight; max_in_flight = 1;
  AdmissionPoolPrefillWork(NULL, &pool);
  --in_flight;
  start_pending();
  assert(!locked && pending == NULL && pool.WorkPending == 0 && pool.PrefillQueued == 0);
  /* One waiter: no item is queued while one sleeps, and no two sleep at once. */
  assert(max_sleeping == 1);
  assert(queued_runs == 0);
  /* Bounded waits per simulated second: one 20 ms poll at a time. */
  assert(pool.IdleWaits <= BUSY_US / 20000u + 1u);
  /* Summed wait time is wall time, not a multiple of it (EXP3154: 39731 s in 1614 s). */
  assert(pool.IdleWaitUs <= now_us);
  /* Receipt v2: the field the kit checks reads 1, and every wait has its reason. */
  assert(pool.IdleSleepersMax == 1u && pool.IdleSleepers == 0);
  assert(pool.IdleWaitsPacketBusy == pool.IdleWaits && pool.IdleWaitsQuietWindow == 0u);
  return 0;
}
'''

ELAPSED = r'''
#include <assert.h>
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
static LONGLONG ticks, freq;
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f) {
  LARGE_INTEGER t; t.QuadPart = ticks; if (f) f->QuadPart = freq; return t;
}
@@ELAPSED@@
int main(void) {
  LARGE_INTEGER start;
  freq = 24000000; ticks = 1000; start = KeQueryPerformanceCounter(0);
  ticks += 480000; /* 20 ms at the J313 24 MHz counter */
  assert(AdmissionPoolElapsedUs(start) == 20000u);
  freq = 10000000; ticks = 0; start = KeQueryPerformanceCounter(0);
  ticks += 4869494ULL * 10u; /* EXP3154 MaxWaitUs at a 10 MHz counter */
  assert(AdmissionPoolElapsedUs(start) == 4869494u);
  freq = 0; assert(AdmissionPoolElapsedUs(start) == 0u);
  return 0;
}
'''

REASON = r'''
#include <assert.h>
#include <stddef.h>
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef unsigned int ULONG;
typedef int LONG;
typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
typedef struct { volatile ULONG PagingNodeCount; volatile LONG PagingPending, PagingWorkersActive;
                 volatile LONGLONG PagingLastBuildTime; } ADMISSION_CONTEXT;
typedef struct { BOOLEAN PrefillIdleOnly; ULONG IdleGateReason; ADMISSION_CONTEXT *Context; } ADMISSION_POOL_RUNTIME;
static ULONGLONG now;
static ULONGLONG KeQueryInterruptTime(void) { return now; }
static ULONG ReadULongNoFence(volatile ULONG *p) { return *p; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG e) { LONG o = *p; if (o == e) *p = v; return o; }
static LONGLONG InterlockedCompareExchange64(volatile LONGLONG *p, LONGLONG v, LONGLONG e) { LONGLONG o = *p; if (o == e) *p = v; return o; }
@@QUIET@@
@@IDLE@@
@@NOW@@
int main(void) {
  ADMISSION_CONTEXT c = {0}; ADMISSION_POOL_RUNTIME p = {0};
  p.Context = &c; p.IdleGateReason = 9u;
  /* IdleOnly off: open, reason cleared. */
  assert(AdmissionPoolPagingIdleNow(&p) == 1u && p.IdleGateReason == 0u);
  p.PrefillIdleOnly = 1; now = 100000000ULL;
  assert(AdmissionPoolPagingIdleNow(&p) == 1u && p.IdleGateReason == 0u); /* never built */
  c.PagingPending = 1; p.IdleGateReason = 9u;
  assert(AdmissionPoolPagingIdleNow(&p) == 0u && p.IdleGateReason == 1u);
  c.PagingPending = 0; c.PagingWorkersActive = 1;
  assert(AdmissionPoolPagingIdleNow(&p) == 0u && p.IdleGateReason == 1u);
  c.PagingWorkersActive = 0; c.PagingNodeCount = 2;
  assert(AdmissionPoolPagingIdleNow(&p) == 0u && p.IdleGateReason == 1u);
  /* No packet, last build 100 ms ago: the quiet window. */
  c.PagingNodeCount = 0; c.PagingLastBuildTime = (LONGLONG)(now - 1000000ULL);
  assert(AdmissionPoolPagingIdleNow(&p) == 0u && p.IdleGateReason == 2u);
  /* A packet and a recent build: the packet wins. */
  c.PagingPending = 1;
  assert(AdmissionPoolPagingIdleNow(&p) == 0u && p.IdleGateReason == 1u);
  /* 200 ms after the build, nothing queued: open, reason cleared. */
  c.PagingPending = 0; now += 1000000ULL;
  assert(AdmissionPoolPagingIdleNow(&p) == 1u && p.IdleGateReason == 0u);
  return 0;
}
'''


def define(source, name):
    return next(line for line in source.splitlines() if line.startswith('#define ' + name + ' '))


class PrefillIdleSingleWaiter(unittest.TestCase):
    def test_gate_reason_is_packet_or_quiet_window(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Receipt v2 splits Waits into WaitsPacketBusy and WaitsQuietWindow from the reason the real
        AdmissionPoolPagingIdleNow leaves; swapped codes, a reason left stale from an earlier call, or a
        quiet-window wait filed as packet-busy would point the next series at the wrong gate input.
        """
        source = POOL.read_text()
        build_and_run(self, REASON.replace('@@QUIET@@', define(source, 'ADMISSION_POOL_PREFILL_QUIET_100NS'))
                      .replace('@@IDLE@@', function(source, 'AdmissionPoolPrefillPagingIdle'))
                      .replace('@@NOW@@', function(source, 'AdmissionPoolPagingIdleNow')))

    def test_one_prefill_item_waits_while_paging_is_busy(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        EXP3154: a prefill item that sleeps with PrefillQueued clear lets every pool unlock queue another
        item that sleeps too: ~25 DelayedWorkQueue threads polled at once (1162 waits/s, WaitUs 25x wall
        time), slabs built in parallel and discarded (discards +140) and the paging DDIs slowed. At most
        one item may sleep, no unlock may queue while it does, waits are bounded by one 20 ms poll at a
        time, and summed WaitUs stays within wall time.
        """
        source = POOL.read_text()
        build_and_run(self, HARNESS.replace('@@QUEUE@@', function(source, 'AdmissionPoolPrefillQueueLocked'))
                      .replace('@@WORK@@', function(source, 'AdmissionPoolPrefillWork')))

    def test_wait_time_is_microseconds_at_any_counter_frequency(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        WaitUs and MaxWaitUs come from AdmissionPoolElapsedUs; a QPC delta without the frequency would
        read 24x high on J313 (24 MHz). The real body is run against fake 24 MHz and 10 MHz counters.
        """
        build_and_run(self, ELAPSED.replace('@@ELAPSED@@',
                                            function(POOL.read_text(), 'AdmissionPoolElapsedUs')))


if __name__ == '__main__':
    unittest.main()
