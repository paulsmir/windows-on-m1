/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Actual Windows admission must allow neutral memory and refuse LowMemory,
 * and pressure reclaim must drop only safe, surplus backing without aging. */
#ifdef __cplusplus
extern "C" {
#endif
#include "render_pool_demand.h"
#include "render_pool_slab.h"
#ifdef __cplusplus
}
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned long long ULONGLONG;
typedef void VOID;
typedef void *PDEVICE_OBJECT, *PVOID;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define _Use_decl_annotations_
#define _In_
#define _In_opt_
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define G ADMISSION_POOL_DEMAND_GRANULE
#define N 128
/* R1 reserve in slabs; R0: the G-sized reservations that fill it (4 slabs
 * each, ADMISSION_POOL_EMERGENCY_REFILL_STEP) plus one. */
#define ES ADMISSION_POOL_EMERGENCY_SLABS
#define R0 (ES / 4u + 1u)

typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef unsigned int ULONG;
typedef int *PKEVENT;
typedef struct _ADMISSION_CONTEXT ADMISSION_CONTEXT;
typedef struct {
    ADMISSION_POOL_DEMAND Demand;
    ADMISSION_POOL_SLABS Slabs;
    int *HighMemory, *LowMemory;
    ADMISSION_POOL_RESERVE_FAILURE LastReserveFailure, ReserveAttempt;
    ULONGLONG RefusalCounts[ADMISSION_POOL_REFUSAL_COUNT];
    ADMISSION_CONTEXT *Context;
    int WorkQueued, WorkPending, Stopping;
    ULONGLONG ReserveCalls, ReserveUs, ReserveUsMax, CacheDrops, LastReserveMs;
    ULONGLONG LeaseZeroCount, LeaseZeroUs, LeaseZeroSkips;
    ULONGLONG LastLargeReserveMs; /* rc88 prefill trigger */
    ADMISSION_POOL_PRESSURE Pressure; /* rc104 floor wait */
    ULONGLONG ReservedAllocations;
    BOOLEAN StageExact; /* rc104: the worker asks for an exact receipt */
    ULONGLONG BaseGranules, HeadroomRefusals; /* rc109 headroom floor */
    ULONGLONG NeutralHeadroomGranules; /* rc115 */
    ULONGLONG MustCompleteReservations; /* R1 receipt v17 */
    ADMISSION_POOL_LOW_SPAN LowSpan;    /* R1 measurement */
    ADMISSION_POOL_DRILL Drill;         /* R1 Wom1PoolRefuseDrill */
    BOOLEAN ReclaimWake;                /* C2: a wake the reclaim asked for */
} ADMISSION_POOL_RUNTIME;
struct _ADMISSION_CONTEXT { ADMISSION_POOL_RUNTIME *PoolDemand; int PoolLeaks; };
static ADMISSION_POOL_RUNTIME pool;
static ADMISSION_CONTEXT context = { &pool, 0 };
typedef ADMISSION_POOL_PRIVATE *PADMISSION_POOL_PRIVATE;
static unsigned lease_zeroes, fail_zero;
/* The real clear maps the slot's pages; here it only counts and can fail. */
static BOOLEAN AdmissionPoolZeroLease(const ADMISSION_POOL_PRIVATE *lease) {
    assert(lease && lease->Slab);
    ++lease_zeroes;
    return !fail_zero;
}
static int InterlockedIncrement(int *p) { return ++*p; }
static ADMISSION_POOL_GRANULE granules[N];
static unsigned long long candidates[N];
static ADMISSION_POOL_SLAB *backing[N];
static unsigned slots[N];
static int high, low, locked, busy[N], broken[N];
static unsigned allocations, releases, unmaps;
static int fail_new, clear_low_after_read;
static unsigned low_on_allocation, fail_on_allocation;
static ULONGLONG now;
static int KeReadStateEvent(int *event) {
    int value = *event;
    if (event == &low && clear_low_after_read) {
        low = 0;
        clear_low_after_read = 0;
    }
    return value;
}
static ULONGLONG AdmissionPoolNowMs(void) { return now; }
static LARGE_INTEGER KeQueryPerformanceCounter(void *frequency) {
    LARGE_INTEGER value = { (long long)now };
    (void)frequency;
    return value;
}
static ULONGLONG AdmissionPoolElapsedUs(LARGE_INTEGER start) {
    return now - (ULONGLONG)start.QuadPart;
}
static int InterlockedExchange(int *p, int v) { int old = *p; *p = v; return old; }
static int InterlockedCompareExchange(int *p, int v, int expected) {
    int old = *p; if (old == expected) *p = v; return old;
}
static int InterlockedDecrement(int *p) { return --*p; }
static ADMISSION_POOL_DEMAND *AdmissionMemoryPoolLock(ADMISSION_CONTEXT *ctx) {
    assert(!locked++);
    return &ctx->PoolDemand->Demand;
}
static void AdmissionMemoryPoolUnlock(ADMISSION_CONTEXT *ctx) {
    assert(ctx == &context && locked-- == 1);
}
/* rc104: the real wait sleeps on HighMemoryCondition; here time advances
 * by the requested step and LowMemory clears once clear_low_at is reached
 * (0: never). Every sleep must happen outside the pool lock. */
static unsigned sleeps, refs;
static ULONGLONG clear_low_at, slept_ms, set_high_at;
static int stop_after_sleeps;
ULONGLONG AdmissionPoolPressureSleep(PKEVENT high_event, ULONGLONG ms) {
    assert(!locked && high_event == &high && ms != 0 && ms <= 50);
    ++sleeps;
    now += ms;
    slept_ms += ms;
    if (clear_low_at && now >= clear_low_at) low = 0;
    if (set_high_at && now >= set_high_at) high = 1;
    if (stop_after_sleeps && sleeps == (unsigned)stop_after_sleeps) pool.Stopping = 1;
    return ms;
}
__attribute__((unused)) static void ObReferenceObject(PKEVENT event) { assert(event); ++refs; }
__attribute__((unused)) static void ObDereferenceObject(PKEVENT event) { assert(event && refs); --refs; }
/* rc104: the floor itself: no Windows page is taken while LowMemory is set. */
static int strict_floor;
BOOLEAN AdmissionMemoryPoolReserveEx(ADMISSION_CONTEXT *, ULONGLONG, BOOLEAN);
/* C2: the device key behind AdmissionPoolRefuseDrillStart (Windows-only
 * registry I/O, pinned by the source-contract tests): one value, a clear that
 * can fail, and the rule that it is never touched under the pool lock. */
static unsigned reg_drill, reg_fail_clear, reg_reads, before_poll_allocations;
static unsigned reg_pid, reg_skip; /* C3: Wom1PoolRefuseDrillPid / ...Skip */
static int reg_clear(void *opaque) {
    (void)opaque;
    assert(!locked);
    if (reg_fail_clear) return 0;
    reg_drill = reg_pid = reg_skip = 0;
    return 1;
}
static void AdmissionPoolRefuseDrillStart(ADMISSION_CONTEXT *ctx, ADMISSION_POOL_DRILL *drill) {
    assert(!locked && ctx == &context);
    ++reg_reads;
    AdmissionPoolDrillArmOnce(drill, reg_drill, reg_pid, reg_skip, reg_clear, 0);
}
/* C3: the process in whose context DxgkDdiCreateAllocation runs. */
static unsigned current_pid = 100u;
typedef void *HANDLE;
static HANDLE PsGetCurrentProcessId(void) { return (HANDLE)(unsigned long)current_pid; }
static unsigned HandleToULong(HANDLE h) { return (unsigned)(unsigned long)h; }
#include "pool_policy.inc"

static ADMISSION_POOL_SLAB *new_slab(void *opaque) {
    (void)opaque;
    assert(!strict_floor || !low);
    ++allocations;
    if (fail_new || allocations == fail_on_allocation) return NULL;
    if (allocations == low_on_allocation) low = 1;
    ADMISSION_POOL_SLAB *slab =
        (ADMISSION_POOL_SLAB *)calloc(1, sizeof(ADMISSION_POOL_SLAB));
    for (unsigned i = 0; slab && i != ADMISSION_POOL_SLAB_SLOTS; ++i)
        slab->Pa[i] = 0x800000000ULL + allocations * 0x200000ULL + i * G;
    return slab;
}
static void free_slab(void *opaque, ADMISSION_POOL_SLAB *slab) {
    (void)opaque;
    assert(slab->Live == 0);
    ++releases;
    free(slab);
}
static unsigned long long room(void *opaque) {
    (void)opaque;
    return AdmissionPoolSlabRoom(&pool.Slabs);
}
static int commit(void *opaque, ULONGLONG first, ULONGLONG count) {
    (void)opaque;
    return AdmissionPoolSlabTake(&pool.Slabs, count, backing + first, slots + first);
}
static ADMISSION_POOL_RELEASE release(void *opaque, ULONGLONG index) {
    (void)opaque;
    assert(locked);
    ++unmaps;
    if (broken[index]) return AdmissionPoolReleaseFailed;
    if (busy[index]) return AdmissionPoolReleaseBusy;
    AdmissionPoolSlabGive(&pool.Slabs, backing[index], slots[index]);
    backing[index] = NULL;
    return AdmissionPoolReleased;
}
static void reset(void) {
    AdmissionPoolSlabDrain(&pool.Slabs);
    memset(&pool, 0, sizeof(pool));
    memset(granules, 0, sizeof(granules));
    memset(backing, 0, sizeof(backing));
    memset(busy, 0, sizeof(busy));
    memset(broken, 0, sizeof(broken));
    ADMISSION_POOL_DEMAND_OPS ops = { &pool, commit, release, room };
    assert(AdmissionPoolDemandInit(&pool.Demand, granules, candidates, N, &ops));
    pool.Demand.ReleaseDelay = 5000;
    pool.Slabs.Context = &pool;
    pool.Slabs.NewSlab = new_slab;
    pool.Slabs.FreeSlab = free_slab;
    pool.Slabs.MayGrow = AdmissionPoolMayGrow;
    pool.Slabs.SpareLimit = 1;
    pool.Slabs.ReserveCap = N;
    pool.HighMemory = &high;
    pool.LowMemory = &low;
    pool.Context = &context;
    context.PoolLeaks = 0;
    lease_zeroes = fail_zero = 0;
    pool.Slabs.PrivateCap = 64;
    high = 1; low = 0; now = 100;
    allocations = releases = unmaps = 0;
    fail_new = clear_low_after_read = 0;
    low_on_allocation = fail_on_allocation = 0;
    /* The pre-rc104 contract (Wom1PoolPressureWaitMs=0) unless a test opts in. */
    memset(&pool.Pressure, 0, sizeof(pool.Pressure));
    sleeps = refs = 0; clear_low_at = slept_ms = set_high_at = 0; stop_after_sleeps = 0;
    /* No extension (the pre-rc109 segment) unless a test opts in. */
    pool.BaseGranules = N;
    strict_floor = 0;
    reg_drill = reg_fail_clear = reg_reads = reg_pid = reg_skip = 0;
    current_pid = 100u;
}

/* Execute one periodic wake; there is no fake paging completion. */
static void worker_tick(void) {
    now += 500;
    pool.WorkQueued = pool.WorkPending = 1;
    pool.StageExact = FALSE;
    pool.ReclaimWake = TRUE; /* armed by an unlock that saw a reclaim condition */
    AdmissionPoolReclaimWork(NULL, &pool);
    assert(!locked && !pool.WorkQueued && !pool.WorkPending);
    assert(pool.StageExact == !pool.Stopping); /* rc104: idle receipts are exact */
}

/* C2: a wake no reclaim condition asked for (the timer runs for the drill
 * poll): the reclaim body must not run, the drill is polled. */
static void poll_tick(void) {
    now += 500;
    pool.WorkQueued = pool.WorkPending = 1;
    pool.StageExact = FALSE;
    pool.ReclaimWake = FALSE;
    AdmissionPoolReclaimWork(NULL, &pool);
    assert(!locked && !pool.WorkQueued && !pool.WorkPending && !pool.StageExact);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Process graph teardown can remove the final broker hold without executing
 * another paging record. Caching Busy until that unrelated epoch changes
 * leaks the backing forever. A timer wake retries, but only acknowledged
 * unmaps may free slots, and surviving allocations keep their promises. */
static void test_idle_worker_after_broker_release(void) {
    for (int pressure = 0; pressure != 2; ++pressure) {
        ADMISSION_POOL_PLACEMENT dead = {0}, live = {0};
        reset();
        assert(AdmissionMemoryPoolReserve(&context, 64 * G));
        assert(AdmissionMemoryPoolReserve(&context, 32 * G));
        assert(AdmissionPoolDemandPlace(&pool.Demand, &dead, 0, 64 * G) == AdmissionPoolPlaced);
        assert(AdmissionPoolDemandPlace(&pool.Demand, &live, 64 * G, 32 * G) == AdmissionPoolPlaced);
        AdmissionPoolDemandRecord(&pool.Demand, 0, 64 * G, 7);
        AdmissionMemoryPoolExecuted(&context, 7);
        AdmissionPoolDemandUnplace(&pool.Demand, &dead);
        AdmissionMemoryPoolUnreserve(&context, 64 * G);
        for (unsigned i = 0; i != 64; ++i) busy[i] = 1;
        high = !pressure;
        AdmissionMemoryPoolReclaim(&context);
        now += pool.Demand.ReleaseDelay;
        AdmissionMemoryPoolReclaim(&context);
        assert(unmaps == 64 && pool.Demand.Stats.BusyRetries == 64);
        assert(pool.Demand.Candidates == 64 && pool.Slabs.Stats.Slabs == 3);
        /* Frequent reserve/execution/destroy reclaim calls do not spin. */
        for (unsigned i = 0; i != 100; ++i) AdmissionMemoryPoolReclaim(&context);
        assert(unmaps == 64);
        worker_tick();
        assert(unmaps == 128 && releases == 0); /* still genuinely busy */
        for (unsigned i = 0; i != 64; ++i) busy[i] = 0;
        fail_new = 1;
        worker_tick();
        assert(pool.Demand.ExecutedSeq == 7 && pool.Slabs.Reserved == 32);
        assert(pool.Demand.Stats.CommittedGranules == 32 && !pool.Demand.Candidates);
        assert(unmaps == 192 && allocations == 3);
        assert(pool.Slabs.Stats.Slabs == (pressure ? 1u : 2u));
        assert(releases == (pressure ? 2u : 1u)); /* at most one empty spare */
        for (unsigned i = 64; i != 96; ++i)
            assert(backing[i] && granules[i].Owner == &live);
        /* A surviving, evicted allocation restores from its promise even
         * with physical allocation denied, then final destruction shrinks. */
        AdmissionPoolDemandUnplace(&pool.Demand, &live);
        high = 0;
        AdmissionMemoryPoolReclaim(&context);
        assert(pool.Slabs.Stats.Slabs == 1 && pool.Slabs.Reserved == 32);
        assert(AdmissionPoolDemandPlace(&pool.Demand, &live, 96 * G, 32 * G) == AdmissionPoolPlaced);
        assert(allocations == 3);
        AdmissionPoolDemandUnplace(&pool.Demand, &live);
        AdmissionMemoryPoolUnreserve(&context, 32 * G);
        worker_tick();
        assert(!pool.Slabs.Reserved && !pool.Slabs.Stats.Slabs && releases == 3);
    }
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Retrying the broker must not discard CPU/paging/owner/stop safety gates,
 * shorten idle aging, or reuse a slot after an unacknowledged hard failure. */
static void test_idle_worker_keeps_all_release_guards(void) {
    ADMISSION_POOL_PLACEMENT dead = {0}, live = {0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool.Demand, &dead, 0, 7 * G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool.Demand, &dead);
    for (unsigned i = 0; i != 7; ++i) busy[i] = 1;
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    assert(unmaps == 7);
    for (unsigned i = 0; i != 7; ++i) busy[i] = 0;
    assert(AdmissionPoolDemandPin(&pool.Demand, 0, G));
    AdmissionPoolDemandPagingRef(&pool.Demand, G, 1);
    AdmissionPoolDemandRecord(&pool.Demand, 2 * G, G, 9);
    assert(AdmissionPoolDemandPlace(&pool.Demand, &live, 3 * G, G) == AdmissionPoolPlaced);
    broken[4] = 1;
    busy[5] = 1;
    worker_tick();
    assert(unmaps == 10 && pool.Demand.Stats.CommittedGranules == 6);
    assert(!backing[6] && granules[4].Pinned);
    worker_tick();
    assert(unmaps == 11 && pool.Demand.Stats.ReleaseFailures == 1);
    assert(backing[0] && backing[1] && backing[2] && backing[3] && backing[4] && backing[5]);
    pool.Stopping = 1;
    busy[5] = 0;
    worker_tick();
    assert(unmaps == 11 && backing[5]);

    reset();
    dead.Base = dead.Bytes = 0;
    assert(AdmissionPoolDemandPlace(&pool.Demand, &dead, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool.Demand, &dead);
    worker_tick();
    ULONGLONG first_idle = now;
    while (now - first_idle < pool.Demand.ReleaseDelay - 500) worker_tick();
    assert(unmaps == 0 && backing[0]);
    worker_tick();
    assert(unmaps == 1 && !backing[0]);
}
static void test_event_policy(void) {
    reset();
    /* HighMemory controls reclaim, not admission; LowMemory must be known. */
    for (int h = -1; h <= 1; ++h) {
        for (int l = -1; l <= 1; ++l) {
            high = h; low = l;
            pool.HighMemory = h < 0 ? NULL : &high;
            pool.LowMemory = l < 0 ? NULL : &low;
            assert(AdmissionPoolMayGrow(&pool) == (l == 0));
        }
    }
    reset();
    assert(AdmissionPoolSlabTake(&pool.Slabs, 1, backing, slots));
    AdmissionPoolSlabGive(&pool.Slabs, backing[0], slots[0]);
    high = 0;
    /* Do not discard a reusable spare before deciding whether creation
     * needs new physical pages. This promise fits the backing already held. */
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(allocations == 1 && releases == 0 && pool.Slabs.Reserved == 1);
    reset();
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; /* Neutral memory must permit fully backed creation. */
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(allocations == 2 && pool.Slabs.Reserved == 33);
    low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(allocations == 2 && pool.Slabs.Reserved == 33);
    assert(pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.Slabs.Stats.NewSlabFailures == 0);
    high = 1; low = 0;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(allocations == 3);
}
static void test_admitted_paging_under_pressure(void) {
    ADMISSION_POOL_PLACEMENT owner = {0}, overlap = {0};
    reset();
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0;
    assert(AdmissionPoolDemandPlace(&pool.Demand, &owner, 0, 32 * G) == AdmissionPoolPlaced);
    assert(allocations == 1); /* promised pages need no Windows allocation */
    /* A paging move's overlap can still take a new slab; gating this path
     * turns a recoverable creation refusal into a poisoned process. */
    assert(AdmissionPoolDemandPlace(&pool.Demand, &overlap, 32 * G, G) == AdmissionPoolPlaced);
    assert(allocations == 2 && pool.Slabs.Stats.FloorRefusals == 0);
}
static void test_pressure_reclaim(void) {
    ADMISSION_POOL_PLACEMENT owner = {0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool.Demand, &owner, 0, 64 * G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool.Demand, &owner);
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Demand.Stats.CommittedGranules == 64 && releases == 0);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Demand.Stats.CommittedGranules == 0 && releases == 2);
    assert(pool.Slabs.SpareLimit == 1);
    /* Also drop an empty spare when there are no demand candidates. */
    reset();
    assert(AdmissionPoolSlabTake(&pool.Slabs, 1, backing, slots));
    AdmissionPoolSlabGive(&pool.Slabs, backing[0], slots[0]);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Slabs.Stats.Slabs == 0);
}
static void test_safety_and_promises(void) {
    ADMISSION_POOL_PLACEMENT owner = {0}, active = {0};
    reset();
    assert(AdmissionMemoryPoolReserve(&context, 63 * G));
    assert(AdmissionPoolDemandPlace(&pool.Demand, &owner, 0, 64 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandPin(&pool.Demand, 0, G));
    AdmissionPoolDemandPagingRef(&pool.Demand, G, 1);
    AdmissionPoolDemandRecord(&pool.Demand, 2 * G, G, 7);
    busy[3] = 1;
    AdmissionPoolDemandUnplace(&pool.Demand, &owner);
    assert(AdmissionPoolDemandPlace(&pool.Demand, &active, 4 * G, G) == AdmissionPoolPlaced);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Demand.Stats.CommittedGranules == 5);
    for (int i = 0; i < 5; ++i) assert(granules[i].Committed);
    assert(pool.Slabs.Stats.Slabs == 2); /* promised backing stays */
    AdmissionMemoryPoolExecuted(&context, 6);
    assert(granules[2].Committed);
    AdmissionMemoryPoolExecuted(&context, 7);
    assert(!granules[2].Committed);
    busy[3] = 0;
    /* A BUSY broker unmap is retried only after paging makes progress.
     * Clearing the fixture's busy flag alone is not a new paging epoch. */
    AdmissionMemoryPoolExecuted(&context, 8);
    AdmissionPoolDemandPagingRef(&pool.Demand, G, -1);
    AdmissionPoolDemandUnplace(&pool.Demand, &active);
    /* Reserve also performs pressure reclaim, even if already backed. */
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Demand.Stats.CommittedGranules == 1 && granules[0].Pinned);
    assert(pool.Slabs.Reserved == 64 && allocations == 2);
}
/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * A notification can change between the admission check and failure capture.
 * The refusal receipt must retain the value actually used by the veto. */
static void test_failure_snapshot(void) {
    reset();
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; low = 1; clear_low_after_read = 1;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.LastReserveFailure.RequestBytes == G);
    assert(pool.LastReserveFailure.ReservedBytes == 32 * G);
    assert(pool.LastReserveFailure.HeldBytes == 32 * G);
    assert(pool.LastReserveFailure.CommittedBytes == 0);
    assert(pool.LastReserveFailure.TimeMs == 100);
    assert(pool.LastReserveFailure.HighMemory == 0);
    assert(pool.LastReserveFailure.LowMemory == 1);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_LOW_MEMORY);
    assert(pool.LastReserveFailure.RequiredGranules == 33);
    assert(pool.LastReserveFailure.HeldGranules == 32);
    assert(pool.LastReserveFailure.ReserveCapGranules == N);
    assert(pool.LastReserveFailure.PrivateGranules == 0);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    high = 1; low = 0; now = 200;
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.LastReserveFailure.TimeMs == 100); /* success preserves evidence */
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_LOW_MEMORY);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    fail_new = 1; now = 300;
    assert(!AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.Slabs.Stats.NewSlabFailures == 1);
    assert(pool.LastReserveFailure.RequestBytes == 64 * G);
    assert(pool.LastReserveFailure.ReservedBytes == 33 * G);
    assert(pool.LastReserveFailure.TimeMs == 300);
    assert(pool.LastReserveFailure.HighMemory == 1);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_BACKING);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_BACKING - 1] == 1);
    reset();
    pool.HighMemory = pool.LowMemory = NULL;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(pool.LastReserveFailure.HighMemory == 2);
    assert(pool.LastReserveFailure.LowMemory == 2);
    assert(pool.LastReserveFailure.HeldBytes == 0);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_NO_SIGNAL);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_NO_SIGNAL - 1] == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Mid-request pressure/allocator failure must record the failing slab's
 * decision before rollback, return every new slab, and keep old promises.
 * Arithmetic refusal is not pressure and must not inherit stale samples. */
static void test_partial_growth_and_arithmetic_receipts(void) {
    for (int physical = 0; physical != 2; ++physical) {
        reset();
        assert(AdmissionMemoryPoolReserve(&context, 32 * G));
        high = 0;
        if (physical) fail_on_allocation = 3;
        else low_on_allocation = 2;
        assert(!AdmissionMemoryPoolReserve(&context, 64 * G));
        unsigned reason = physical ? ADMISSION_POOL_REFUSAL_BACKING :
                                     ADMISSION_POOL_REFUSAL_LOW_MEMORY;
        assert(pool.LastReserveFailure.Reason == reason);
        assert(pool.LastReserveFailure.RequiredGranules == 96);
        assert(pool.LastReserveFailure.HeldGranules == 64);
        assert(pool.LastReserveFailure.ReservedBytes == 32 * G);
        assert(pool.LastReserveFailure.HeldBytes == 32 * G);
        assert(pool.LastReserveFailure.HighMemory == 0);
        assert(pool.LastReserveFailure.LowMemory == (physical ? 0u : 1u));
        assert(pool.Slabs.Reserved == 32 && pool.Slabs.Stats.Slabs == 1);
        assert(releases == 1 && pool.RefusalCounts[reason - 1] == 1);
        /* Fully backed creation under pressure does not discard last refusal. */
        assert(AdmissionMemoryPoolReserve(&context, 0));
        assert(pool.LastReserveFailure.Reason == reason);
    }
    reset();
    pool.Slabs.Reserved = ~0ULL;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.Reserved == ~0ULL && allocations == 0);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_ARITHMETIC);
    assert(pool.LastReserveFailure.RequiredGranules == 0);
    assert(pool.LastReserveFailure.HighMemory == 2);
    assert(pool.LastReserveFailure.LowMemory == 2);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_ARITHMETIC - 1] == 1);
    pool.Slabs.Reserved = 0;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * RC28: returning native backing on eviction while allocations remain live
 * makes the third serial page-in fail after a two-batch reserve is consumed.
 * Creation-only admission cannot repair this. Run the real Windows reserve,
 * reclaim and unreserve wrappers with every later OS allocation denied. */
static void test_serial_restore_and_destruction_shrink(void) {
    ADMISSION_POOL_PLACEMENT owners[3] = {{0}};
    reset();
    for (unsigned i = 0; i != 3; ++i) {
        assert(AdmissionMemoryPoolReserve(&context, 32 * G));
        assert(AdmissionPoolDemandPlace(&pool.Demand, &owners[i],
            i * 32 * G, 32 * G) == AdmissionPoolPlaced);
    }
    for (unsigned i = 0; i != 3; ++i)
        AdmissionPoolDemandUnplace(&pool.Demand, &owners[i]);
    high = 0; fail_new = 1;
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Demand.Stats.CommittedGranules == 0);
    assert(pool.Slabs.Stats.Slabs == 3 && pool.Slabs.Reserved == 96);
    unsigned before = allocations;
    for (unsigned i = 0; i != 3; ++i)
        assert(AdmissionPoolDemandPlace(&pool.Demand, &owners[i],
            i * 32 * G, 32 * G) == AdmissionPoolPlaced);
    assert(allocations == before && !pool.Demand.Stats.CommitFailures);
    /* Destroy one by one: remaining live objects keep their promise, and
     * acknowledged safe empty backing above that promise returns to the OS. */
    for (unsigned i = 0; i != 3; ++i) {
        AdmissionPoolDemandUnplace(&pool.Demand, &owners[i]);
        AdmissionMemoryPoolUnreserve(&context, 32 * G);
        AdmissionMemoryPoolReclaim(&context);
        assert(pool.Slabs.Reserved == (2 - i) * 32);
        assert(pool.Slabs.Stats.Slabs == 2 - i);
        assert(pool.Demand.Stats.CommittedGranules == (2 - i) * 32);
    }
    assert(releases == 3 && allocations == before);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * min(live,cap) must allow overcommitted allocations without extra locked
 * pages, yet retain a full segment across eviction and a change of residents.
 * Shrink begins only when destruction lowers the promise below the cap. */
static void test_over_cap_restore_uses_same_backing(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0}, c = {0};
    reset();
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    high = 0; fail_new = 1;
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(pool.Slabs.Reserved == 192 && pool.Slabs.Stats.Slabs == 4);
    assert(AdmissionPoolDemandPlace(&pool.Demand, &a, 0, 64 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandPlace(&pool.Demand, &b, 64 * G, 64 * G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool.Demand, &a);
    AdmissionMemoryPoolReclaim(&context);
    assert(AdmissionPoolDemandPlace(&pool.Demand, &c, 0, 64 * G) == AdmissionPoolPlaced);
    AdmissionMemoryPoolUnreserve(&context, 64 * G); /* destroy evicted A */
    assert(pool.Slabs.Reserved == 128 && pool.Slabs.Stats.Slabs == 4);
    AdmissionPoolDemandUnplace(&pool.Demand, &b);
    AdmissionPoolDemandUnplace(&pool.Demand, &c);
    AdmissionMemoryPoolUnreserve(&context, 128 * G);
    AdmissionMemoryPoolReclaim(&context);
    assert(allocations == 4 && releases == 4);
    assert(!pool.Slabs.Reserved && !pool.Slabs.Stats.Slabs);
}
/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * rc86 (EXP2015b: 3116 slabs allocated for a 1632-slab peak): in high memory
 * a destroyed creation's empty slabs must serve the next one without asking
 * Windows again, bounded by the cache size. The M2-f7c/RC53 early reclaim
 * must still return every surplus slab as soon as HighMemory clears (on the
 * destroy itself), an idle cache must age out, and live promises stay. */
static void test_high_memory_slab_cache(void) {
    ADMISSION_POOL_PLACEMENT owner = {0};
    reset();
    pool.Slabs.SpareLimit = ADMISSION_POOL_CACHE_SLABS;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));     /* survivor */
    assert(AdmissionMemoryPoolReserve(&context, 96 * G));
    assert(AdmissionPoolDemandPlace(&pool.Demand, &owner, 32 * G, 96 * G) ==
           AdmissionPoolPlaced);
    assert(allocations == 4);
    AdmissionPoolDemandUnplace(&pool.Demand, &owner);
    AdmissionMemoryPoolReclaim(&context);
    now += pool.Demand.ReleaseDelay;
    AdmissionMemoryPoolReclaim(&context);                     /* aged out */
    assert(pool.Demand.Stats.CommittedGranules == 0);
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    assert(releases == 0 && pool.Slabs.Stats.Slabs == 4);     /* cached */
    assert(AdmissionMemoryPoolReserve(&context, 96 * G));
    assert(allocations == 4 && pool.Slabs.Stats.ReserveNoGrowth >= 1);
    /* HighMemory clears: the destroy returns all surplus at once. */
    high = 0;
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    assert(releases == 3 && pool.Slabs.Stats.Slabs == 1 && pool.Slabs.Reserved == 32);
    assert(pool.Slabs.SpareLimit == ADMISSION_POOL_CACHE_SLABS && pool.CacheDrops == 1);
    /* High again: the cache refills from use and ages out when idle. */
    high = 1;
    assert(AdmissionMemoryPoolReserve(&context, 96 * G));
    assert(allocations == 7);
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    assert(pool.Slabs.Stats.Slabs == 4);
    worker_tick();
    assert(pool.Slabs.Stats.Slabs == 4);                      /* recent use */
    now += ADMISSION_POOL_RELEASE_DELAY_MS;
    worker_tick();
    assert(pool.Slabs.Stats.Slabs == 1); /* the promised slab is the spare */
    assert(pool.Slabs.Reserved == 32 && pool.CacheDrops == 2);
    /* The cache never holds more than its bound of empty slabs. */
    reset();
    pool.Slabs.SpareLimit = 2;
    assert(AdmissionMemoryPoolReserve(&context, 128 * G));
    AdmissionMemoryPoolUnreserve(&context, 128 * G);
    assert(pool.Slabs.Stats.Slabs == 2 && releases == 2);
}
/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * rc86: a TVB lease may skip its clear only on a slot that still holds the
 * zeroed pages Windows supplied. A slot that served a placement, or a lease
 * whose return clear failed, must be cleared (or never reused); a lease the
 * GPU used must never come back marked zero without being cleared. */
static void test_tvb_lease_zero_skip(void) {
    ADMISSION_POOL_PRIVATE a = {0}, b = {0}, c = {0};
    ULONGLONG ipa = 0;
    reset();
    assert(AdmissionMemoryPoolTvbTake(&context, &a, &ipa) && ipa);
    assert(lease_zeroes == 0 && pool.LeaseZeroSkips == 1 && a.Zero == 0);
    assert(AdmissionMemoryPoolTvbGive(&context, &a));        /* clears first */
    assert(lease_zeroes == 1 && !a.Slab);
    assert(AdmissionMemoryPoolTvbTake(&context, &b, &ipa));  /* clean again */
    assert(lease_zeroes == 1 && pool.LeaseZeroSkips == 2);
    assert(AdmissionMemoryPoolTvbGive(&context, &b) && lease_zeroes == 2);
    /* Every slot served placements: each lease is cleared before use. */
    reset();
    assert(AdmissionPoolSlabTake(&pool.Slabs, 32, backing, slots));
    for (unsigned i = 0; i != 32; ++i)
        AdmissionPoolSlabGive(&pool.Slabs, backing[i], slots[i]);
    assert(AdmissionMemoryPoolTvbTake(&context, &a, &ipa));
    assert(lease_zeroes == 1 && pool.LeaseZeroSkips == 0 && a.Zero == 0);
    /* A failed clear on return keeps the slot out of the pool for good. */
    fail_zero = 1;
    assert(!AdmissionMemoryPoolTvbGive(&context, &a));
    assert(a.Slab && context.PoolLeaks == 1 && pool.Slabs.PrivateCount == 1);
    /* A failed clear on take returns the dirty slot without marking it. */
    reset();
    assert(AdmissionPoolSlabTake(&pool.Slabs, 32, backing, slots));
    for (unsigned i = 0; i != 32; ++i)
        AdmissionPoolSlabGive(&pool.Slabs, backing[i], slots[i]);
    fail_zero = 1;
    assert(!AdmissionMemoryPoolTvbTake(&context, &c, &ipa) && !c.Slab && !ipa);
    fail_zero = 0;
    b.Slab = NULL; b.Slot = b.Zero = 0;
    assert(AdmissionMemoryPoolTvbTake(&context, &b, &ipa) && lease_zeroes == 2);
    assert(AdmissionMemoryPoolTvbGive(&context, &b));
}
/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * EXP2033 arm e: GravityMark (5th app of the boot) failed with E_OUTOFMEMORY
 * and was removed because one creation sampled LowMemoryCondition set and
 * was refused at once (reserve_failures 4, all low_memory). The memory
 * manager rebalances within its trim period; a creation must wait for it,
 * outside the pool lock, and then reserve. The floor stays: no slab is taken
 * while LowMemory is set, and the creation is refused only once. */
static void test_pressure_wait_recovers(void) {
    reset();
    strict_floor = 1;
    pool.Pressure.BudgetMs = ADMISSION_POOL_PRESSURE_DEFAULT_BUDGET_MS;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; low = 1; clear_low_at = now + 300;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.Slabs.Reserved == 64 && allocations == 2 && !locked && !refs);
    assert(sleeps == 6 && slept_ms == 300);
    assert(pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.Pressure.Waits == 1 && pool.Pressure.Recovered == 1);
    assert(pool.Pressure.WaitMs == 300 && pool.Pressure.WaitMsMax == 300);
    assert(!pool.Pressure.TimedOut && !pool.Pressure.FastFails);
    assert(pool.ReservedAllocations == 2);
    /* Memory dips again while the creation grows: it keeps waiting within
     * the same budget and the floor still holds. */
    strict_floor = 0;
    low_on_allocation = allocations + 1;
    clear_low_at = now + 200;
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(pool.Slabs.Reserved == 128 && pool.Pressure.Recovered == 2);
    assert(pool.Slabs.Stats.FloorRefusals == 2 && pool.Pressure.Waits == 2);
    AdmissionMemoryPoolUnreserve(&context, 64 * G);
    assert(pool.ReservedAllocations == 2);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * A workload that cannot fit must still fail (STATUS_NO_MEMORY), bounded by
 * one budget, and not stall one budget per creation; a FastFail window skips
 * only the wait, never the fresh floor sample. Only the floor waits. */
static void test_pressure_wait_budget_and_fast_fail(void) {
    reset();
    strict_floor = 1;
    pool.Pressure.BudgetMs = 2000;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 40 && slept_ms == 2000 && !refs && !locked);
    assert(pool.Pressure.TimedOut == 1 && pool.Pressure.Waits == 1);
    assert(pool.Slabs.Reserved == 32 && allocations == 1);
    assert(pool.Pressure.FastFailUntilMs == now + ADMISSION_POOL_PRESSURE_FAST_FAIL_MS);
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(sleeps == 40 && pool.Pressure.FastFails == 1);
    low = 0;                                   /* recovered inside the window */
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 40 && allocations == 2);
    low = 1; now += ADMISSION_POOL_PRESSURE_FAST_FAIL_MS;
    clear_low_at = now + 100;                  /* window over: waits again */
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 42 && pool.Pressure.Recovered == 1 && !pool.Pressure.FastFailUntilMs);
    /* Not the floor: a physical allocation failure fails at once. */
    reset();
    pool.Pressure.BudgetMs = 2000;
    fail_new = 1;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!sleeps && pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_BACKING);
    /* Nor does a missing signal (fail closed, no wait). */
    reset();
    pool.Pressure.BudgetMs = 2000;
    pool.HighMemory = pool.LowMemory = NULL;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!sleeps && pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_NO_SIGNAL);
    /* A stopping pool stops waiting. */
    reset();
    pool.Pressure.BudgetMs = 2000;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; low = 1; stop_after_sleeps = 3;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 3 && !refs && pool.Pressure.TimedOut == 1);
    pool.Stopping = 0;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Wom1PoolPressureWaitMs=0 must restore the exact pre-rc104 refusal: one
 * floor sample, no sleep, no event reference, no pressure counters. */
static void test_pressure_kill_switch(void) {
    reset();
    assert(AdmissionPoolPressureBudget(0) == 0);
    assert(AdmissionPoolPressureBudget(2000) == 2000);
    assert(AdmissionPoolPressureBudget(~0ULL) == ADMISSION_POOL_PRESSURE_MAX_BUDGET_MS);
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    high = 0; low = 1; clear_low_at = now + 50;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!sleeps && !refs && pool.Slabs.Stats.FloorRefusals == 1);
    assert(!pool.Pressure.Waits && !pool.Pressure.FastFails && !pool.Pressure.TimedOut);
}
/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * rc109: a segment the machine policy enlarged past the default share may
 * take pages beyond that share only while HighMemoryCondition is set (DWM
 * keeps the headroom it had at the old size); below the share, neutral memory
 * still admits (RC53); the refusal waits for HighMemory within the budget,
 * takes no slab while refused, and is counted apart from the four v9
 * reasons (an out-of-range RefusalCounts index). A default-size segment
 * (BaseGranules == ReserveCap) never applies it. */
static void test_extension_needs_high_memory(void) {
    reset();
    pool.BaseGranules = 64; /* two slabs of the 128-granule segment */
    high = 0; low = 0; /* neutral */
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(pool.Slabs.Stats.Slabs == 2 && !pool.HeadroomRefusals);
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.Slabs.Stats.Slabs == 2 && allocations == 2);
    assert(pool.HeadroomRefusals == 1 && pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_HEADROOM);
    for (unsigned i = 0; i != ADMISSION_POOL_REFUSAL_COUNT; ++i)
        assert(pool.RefusalCounts[i] == 0);
    /* Held slots below the share are reused without growth. */
    AdmissionMemoryPoolUnreserve(&context, 32 * G);
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    /* HighMemory set: the extension opens. */
    high = 1;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.Slabs.Stats.Slabs == 3 && pool.HeadroomRefusals == 1);
    /* LowMemory still wins over High (the RC53 reason, not headroom). */
    low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    assert(pool.HeadroomRefusals == 1);
    /* With the floor wait, a headroom refusal waits for HighMemory. */
    low = 0; high = 0;
    pool.Pressure.BudgetMs = ADMISSION_POOL_PRESSURE_DEFAULT_BUDGET_MS;
    set_high_at = now + 150;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.Slabs.Stats.Slabs == 4 && sleeps == 3 && !locked && !refs);
    assert(pool.HeadroomRefusals == 2 && pool.Pressure.Recovered == 1);
    /* Never past the budget, then the fast-fail window. */
    high = 0; set_high_at = 0; sleeps = 0;
    pool.Slabs.ReserveCap = N + 64; /* room for one more slab */
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 40 && pool.Pressure.TimedOut == 1 && pool.Slabs.Stats.Slabs == 4);
    /* rc115: neutral memory grows NeutralHeadroomGranules past the share,
     * then waits for HighMemory; LowMemory still refuses inside it. */
    reset();
    pool.BaseGranules = 64;
    pool.NeutralHeadroomGranules = 32; /* one slab */
    high = 0; low = 0;
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.Slabs.Stats.Slabs == 3 && !pool.HeadroomRefusals);
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.HeadroomRefusals == 1 && pool.Slabs.Stats.Slabs == 3);
    reset();
    pool.BaseGranules = 64;
    pool.NeutralHeadroomGranules = 32;
    high = 0; low = 0;
    assert(AdmissionMemoryPoolReserve(&context, 64 * G));
    low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    /* The default-size segment: neutral memory admits as before rc109, also
     * a TVB lease past the whole segment. */
    reset();
    high = 0; low = 0;
    assert(AdmissionMemoryPoolReserve(&context, 128 * G));
    assert(pool.Slabs.Stats.Slabs == 4 && !pool.HeadroomRefusals);
    {
        ADMISSION_POOL_PRIVATE lease = {0};
        ULONGLONG ipa = 0;
        assert(AdmissionMemoryPoolTvbTake(&context, &lease, &ipa) && ipa);
        assert(pool.Slabs.Stats.Slabs == 5 && !pool.HeadroomRefusals);
        assert(AdmissionMemoryPoolTvbGive(&context, &lease));
    }
}

/* R1 fixture: the pool as AdmissionPoolDemandStart configures it with the
 * emergency reserve on (Wom1PoolMustCompleteReserve absent). */
static void reset_emergency(void) {
    reset();
    strict_floor = 1; /* no Windows page while LowMemory is set, ever */
    pool.Slabs.MayRefill = AdmissionPoolMayRefill;
    pool.Slabs.MayDraw = AdmissionPoolMayDraw;
    pool.Slabs.EmergencyTarget = ADMISSION_POOL_EMERGENCY_SLABS;
    pool.Slabs.ReserveCap = 8192;
    pool.BaseGranules = 8192;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 through the real Windows wrappers: the reserve is first taken a bounded
 * step per reservation, only while the floor allows a slab; under
 * LowMemoryCondition a must-complete creation is covered from it with no
 * wait and no Windows page while an ordinary creation is refused as before;
 * pressure reclaim and the periodic worker leave it; it is NEVER refilled
 * while LowMemory is set (EXP1911) and is refilled once it clears; when it
 * cannot cover a request the creation waits and fails exactly like an
 * ordinary one. */
static void test_must_complete_emergency_reserve(void) {
    unsigned before;
    reset_emergency();
    assert(ADMISSION_POOL_EMERGENCY_REFILL_STEP == 4);
    /* First fill: 4 slabs per reservation, none at start. */
    assert(pool.Slabs.EmergencySlabs == 0);
    for (unsigned i = 1; i <= ES / 4u; ++i) {
        assert(AdmissionMemoryPoolReserve(&context, G));
        assert(pool.Slabs.EmergencySlabs == 4 * i);
    }
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.EmergencySlabs == ES && allocations == ES + 1);
    assert(pool.Slabs.Reserved == R0 && pool.Slabs.Stats.EmergencyRefills == ES);
    /* Low memory. Ordinary: refused, the reserve untouched. */
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, 40 * G));
    assert(!AdmissionMemoryPoolReserveEx(&context, 40 * G, FALSE));
    assert(pool.Slabs.EmergencySlabs == ES && allocations == ES + 1 && !sleeps);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 2);
    /* Must-complete: 32 - R0 held slots + one reserve slab; no wait, no page. */
    pool.Pressure.BudgetMs = 2000;
    assert(AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE));
    assert(pool.Slabs.EmergencySlabs == ES - 1 && allocations == ES + 1 && !sleeps);
    assert(pool.Slabs.Reserved == R0 + 40 && pool.ReservedAllocations == R0 + 1);
    assert(pool.Slabs.Stats.MustCompleteDraws == 1 && pool.Slabs.Stats.MustCompleteDrawSlabs == 1);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 2);
    assert(pool.Slabs.Stats.ReserveFailures == 2 && !pool.Pressure.Waits);
    /* Pressure reclaim and the periodic worker under LowMemory: the reserve
     * stays, and is not refilled. */
    AdmissionMemoryPoolReclaim(&context);
    worker_tick();
    worker_tick();
    assert(releases == 0 && allocations == ES + 1 && pool.Slabs.EmergencySlabs == ES - 1);
    assert(pool.Slabs.Stats.Slabs == ES + 1);
    /* A request the reserve cannot cover takes today's path: the same wait,
     * the same refusal, the same counters as an ordinary creation. */
    before = sleeps;
    assert(!AdmissionMemoryPoolReserveEx(&context, (ES + 1) * 32 * G, TRUE));
    assert(sleeps - before == 40 && pool.Pressure.Waits == 1 && pool.Pressure.TimedOut == 1);
    assert(pool.Slabs.EmergencySlabs == ES - 1 && pool.Slabs.Reserved == R0 + 40);
    assert(pool.Slabs.Stats.MustCompleteExhausted == 1);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 3);
    assert(pool.LastReserveFailure.RequestBytes == (ES + 1) * 32 * G);
    assert(!AdmissionMemoryPoolReserveEx(&context, (ES + 1) * 32 * G, TRUE)); /* fast-fail window */
    assert(sleeps - before == 40 && pool.Pressure.FastFails == 1);
    /* ... while one it can cover still succeeds inside that window. */
    assert(AdmissionMemoryPoolReserveEx(&context, (ES - 1) * 32 * G, TRUE));
    assert(pool.Slabs.EmergencySlabs == 0 && allocations == ES + 1);
    /* LowMemory clears: the refill resumes (reservation and worker). */
    low = 0;
    worker_tick();
    assert(pool.Slabs.EmergencySlabs == 4 && allocations == ES + 5);
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.EmergencySlabs == 8);
    /* A missing signal is no floor the reserve covers, and refills nothing. */
    pool.LowMemory = NULL;
    before = allocations;
    assert(!AdmissionMemoryPoolReserveEx(&context, 20 * 32 * G, TRUE));
    worker_tick();
    assert(pool.Slabs.EmergencySlabs == 8 && allocations == before);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_NO_SIGNAL);
    /* A stopping pool takes nothing more. */
    pool.LowMemory = &low;
    pool.Stopping = 1;
    assert(!AdmissionPoolMayRefill(&pool));
    pool.Stopping = 0;
    assert(AdmissionPoolMayRefill(&pool));

    /* Reserve off (Wom1PoolMustCompleteReserve=0): the mark changes nothing. */
    reset_emergency();
    pool.Slabs.EmergencyTarget = 0;
    assert(AdmissionMemoryPoolReserve(&context, G));
    assert(allocations == 1 && pool.Slabs.EmergencySlabs == 0);
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE));
    assert(pool.Slabs.Stats.MustCompleteExhausted == 0 && allocations == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 measurement through the real wrappers: the span of LowMemoryCondition
 * is taken from the samples the pool already takes (the refusal, the wait
 * loop, the next growth or refill sample) and changes no outcome: the same
 * creation sequence refuses, sleeps and recovers identically with it. */
static void test_low_memory_span_is_measured_where_the_pool_samples(void) {
    reset();
    strict_floor = 1;
    pool.Pressure.BudgetMs = 2000;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(!pool.LowSpan.SetCount && !pool.LowSpan.Open);
    high = 0; low = 1; now = 10000;
    clear_low_at = now + 300; /* clears during the wait, seen by its loop */
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 6 && pool.Pressure.Recovered == 1);
    assert(pool.LowSpan.SetCount == 1 && !pool.LowSpan.Open);
    assert(pool.LowSpan.LongestSetMs == 300 && pool.LowSpan.LastClearMs == 10300);
    assert(pool.LowSpan.LastSetMs == 10250 && !pool.LowSpan.OpenSinceMs);
    /* Budget spent with the event still set: the span stays open ... */
    low = 1; now = 20000; clear_low_at = 0;
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(sleeps == 46 && pool.Pressure.TimedOut == 1);
    assert(pool.LowSpan.SetCount == 2 && pool.LowSpan.Open == 1);
    assert(pool.LowSpan.OpenSinceMs == 20000 && pool.LowSpan.LastSetMs == 22000);
    assert(!AdmissionMemoryPoolReserve(&context, 32 * G)); /* fast fail: one more refusal */
    assert(pool.LowSpan.SetCount == 3 && pool.LowSpan.OpenSinceMs == 20000);
    /* ... until the next sample that sees it clear: a later creation's growth. */
    low = 0; now = 29000;
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(!pool.LowSpan.Open && pool.LowSpan.LongestSetMs == 9000);
    assert(pool.LowSpan.LastClearMs == 29000 && pool.LowSpan.SetCount == 3);
    /* A headroom or backing refusal is no low-memory sample. */
    reset();
    fail_new = 1;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!pool.LowSpan.SetCount && !pool.LowSpan.Open);
    /* The refill's sample closes a span too (no creation needs growth). */
    reset_emergency();
    assert(AdmissionMemoryPoolReserve(&context, G));
    high = 0; low = 1; now = 5000;
    assert(!AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(pool.LowSpan.Open == 1 && pool.LowSpan.OpenSinceMs == 5000);
    low = 0; now = 5600;
    worker_tick(); /* +500 ms, then the refill samples */
    assert(!pool.LowSpan.Open && pool.LowSpan.LongestSetMs == 1100);
    /* Marked creations are counted once each, retries not. */
    reset_emergency();
    pool.Pressure.BudgetMs = 200;
    assert(AdmissionMemoryPoolReserveEx(&context, G, TRUE));
    assert(AdmissionMemoryPoolReserve(&context, G));
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserveEx(&context, 64 * 32 * G, TRUE));
    assert(sleeps == 4 && pool.MustCompleteReservations == 2);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 drill through the real wrappers, in plenty of memory: a drilled
 * creation is refused through the low-memory refusal path (same receipt
 * counters, plus Drill.Refusals) without sleeping and without opening the
 * fast-fail window; a drilled marked creation is covered by the reserve, or
 * refused when bit 31 says the reserve is empty; one count per creation;
 * afterwards, and with the switch absent, nothing is different. */
static void test_refuse_drill(void) {
    reset_emergency();
    pool.Pressure.BudgetMs = 2000;
    for (unsigned i = 0; i < R0; ++i) assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.EmergencySlabs == ES && allocations == ES + 1);
    AdmissionPoolDrillDecode(&pool.Drill, 0x00020001u); /* 1 ordinary, 2 marked */
    /* ordinary: refused although the held slab has 32 - R0 free slots */
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!sleeps && !pool.Pressure.Waits && !pool.Pressure.FastFails);
    assert(!pool.Pressure.FastFailUntilMs && pool.Drill.Refusals == 1);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    assert(pool.Slabs.Stats.ReserveFailures == 1 && pool.Slabs.Stats.FloorRefusals == 1);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_LOW_MEMORY);
    assert(pool.LastReserveFailure.RequestBytes == G);
    /* the events are recorded as they are: a drilled refusal is recognisable */
    assert(pool.LastReserveFailure.LowMemory == 0 && pool.LastReserveFailure.HighMemory == 1);
    assert(!pool.LowSpan.SetCount && !pool.LowSpan.Open); /* no real low-memory sample */
    assert(pool.Slabs.Reserved == R0 && allocations == ES + 1);
    assert(AdmissionMemoryPoolReserve(&context, G)); /* the ordinary count is used up */
    assert(AdmissionPoolDrillPending(&pool.Drill) == 0x00020000u);
    /* marked: the reserve path runs (40 granules -> two slabs), then, memory
     * not being low, the reserve is refilled in the same call */
    assert(AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE));
    assert(pool.Slabs.Stats.MustCompleteDraws == 1 && pool.Slabs.Stats.MustCompleteDrawSlabs == 2);
    assert(pool.Slabs.Reserved == R0 + 41 && pool.Slabs.EmergencySlabs == ES && allocations == ES + 2);
    assert(pool.Slabs.Stats.EmergencyRefills == ES + 2);
    assert(AdmissionMemoryPoolReserveEx(&context, G, TRUE));
    assert(pool.Slabs.Stats.MustCompleteDraws == 2 && pool.Slabs.Stats.MustCompleteDrawSlabs == 3);
    assert(AdmissionPoolDrillPending(&pool.Drill) == 0u);
    assert(AdmissionMemoryPoolReserveEx(&context, G, TRUE)); /* marked count used up */
    assert(pool.Slabs.Stats.MustCompleteDraws == 2 && !sleeps);
    assert(pool.Drill.Refusals == 1 && pool.Slabs.Stats.ReserveFailures == 1);
    /* bit 31: the reserve counts as empty -> the exhausted path, no wait */
    AdmissionPoolDrillDecode(&pool.Drill, 0x80010000u);
    assert(!AdmissionMemoryPoolReserveEx(&context, G, TRUE));
    assert(pool.Slabs.Stats.MustCompleteExhausted == 1 && pool.Drill.Refusals == 1);
    assert(pool.Slabs.EmergencySlabs == ES && !sleeps && !pool.Pressure.FastFailUntilMs);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 2);
    assert(pool.Slabs.Reserved == R0 + 43 && pool.MustCompleteReservations == 4);
    assert(AdmissionMemoryPoolReserveEx(&context, G, TRUE));
    assert(AdmissionPoolDrillPending(&pool.Drill) == 0u);
    /* A drilled refusal does not wait even while memory really is low; the
     * next, undrilled creation waits as before. */
    AdmissionPoolDrillDecode(&pool.Drill, 1u);
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(!sleeps && pool.Drill.Refusals == 1 && !pool.LowSpan.SetCount);
    assert(pool.LastReserveFailure.LowMemory == 1);
    assert(!AdmissionMemoryPoolReserve(&context, 64 * G));
    assert(sleeps == 40 && pool.Pressure.Waits == 1 && pool.LowSpan.SetCount == 1);
    assert(pool.Drill.Refusals == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 rule 9 and the bound of rule 4 at the rc109/rc115 headroom floor: with
 * the reserve held, ordinary growth is refused at exactly the slab where it
 * was refused without it; marked creations past that floor can use up the
 * reserve and nothing else, because a reserve is not refilled where the
 * floor refuses an ordinary slab. */
static void test_emergency_reserve_at_the_headroom_floor(void) {
    unsigned refused_at[2] = {0, 0};
    for (unsigned with = 0; with < 2; ++with) {
        reset_emergency();
        if (!with) pool.Slabs.EmergencyTarget = 0;
        pool.BaseGranules = 64; /* default share: two slabs */
        pool.NeutralHeadroomGranules = 32;
        for (unsigned i = 0; with && i < ES / 4u; ++i) {
            assert(AdmissionMemoryPoolReserve(&context, 0x1000));
            AdmissionMemoryPoolUnreserve(&context, 0x1000);
        }
        assert(pool.Slabs.EmergencySlabs == (with ? ES : 0u));
        high = 0; /* neutral: one slab of headroom past the share */
        for (unsigned i = 1; i <= 6 && !refused_at[with]; ++i)
            if (!AdmissionMemoryPoolReserve(&context, 32 * G)) refused_at[with] = i;
        assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_HEADROOM);
        assert(pool.HeadroomRefusals == 1);
    }
    assert(refused_at[0] == 4 && refused_at[1] == refused_at[0]);
    /* State: reserve full, ordinary growth refused (HEADROOM, LowMemory clear). */
    {
        unsigned taken = allocations, covered = 0;
        while (AdmissionMemoryPoolReserveEx(&context, 32 * G, TRUE)) ++covered;
        assert(covered == ES && pool.Slabs.EmergencySlabs == 0);
        assert(allocations == taken); /* not one page past the floor */
        worker_tick();
        assert(pool.Slabs.EmergencySlabs == 0 && allocations == taken);
        assert(pool.Slabs.Stats.MustCompleteExhausted == 1);
        high = 1; /* plenty of memory again: growth and the refill resume */
        assert(AdmissionMemoryPoolReserve(&context, 32 * G));
        assert(pool.Slabs.EmergencySlabs == 4 && allocations == taken + 5);
    }
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C1 through the real wrappers: with the 32 MiB reserve full, a marked
 * 40 MiB creation under LowMemoryCondition is NOT covered: it counts
 * MustCompleteExhausted and takes today's refusal (reason low_memory,
 * RefusalCounts, LastReserveFailure with its size), no page and no draw. */
static void test_must_complete_larger_than_the_reserve(void) {
    reset_emergency();
    for (unsigned i = 0; i < R0; ++i) assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.EmergencySlabs == ES && allocations == ES + 1);
    high = 0; low = 1;
    assert(!AdmissionMemoryPoolReserveEx(&context, 40ULL << 20, TRUE));
    assert(pool.Slabs.Stats.MustCompleteExhausted == 1 && !pool.Slabs.Stats.MustCompleteDraws);
    assert(pool.RefusalCounts[ADMISSION_POOL_REFUSAL_LOW_MEMORY - 1] == 1);
    assert(pool.LastReserveFailure.Reason == ADMISSION_POOL_REFUSAL_LOW_MEMORY);
    assert(pool.LastReserveFailure.RequestBytes == 40ULL << 20);
    assert(pool.Slabs.EmergencySlabs == ES && allocations == ES + 1 && pool.Slabs.Reserved == R0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C2 through the real worker: Wom1PoolRefuseDrill written while the pool
 * runs is consumed and armed by the next periodic wake, without a restart,
 * outside the pool lock; it is not read while a drill is pending (nor by a
 * stopping pool); Arms and Refusals accumulate over arms; a failed clear arms
 * nothing. A wake that only polls runs no reclaim, no cache drop and no
 * reserve refill (that wake did not exist before C2). */
static void test_refuse_drill_armed_at_run_time(void) {
    reset_emergency();
    pool.Drill.PollEnabled = 1u; /* C4: Wom1PoolRefuseDrillPoll=1 */
    for (unsigned i = 0; i < R0; ++i) assert(AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Slabs.EmergencySlabs == ES);
    /* default: the wake reads nothing and arms nothing */
    poll_tick();
    assert(reg_reads == 1 && !pool.Drill.Arms && !AdmissionPoolDrillPending(&pool.Drill));
    /* written at run time: armed by the next wake, consumed in the key */
    reg_drill = 1u;
    poll_tick();
    assert(reg_reads == 2 && reg_drill == 0u && pool.Drill.Arms == 1u);
    assert(AdmissionPoolDrillPending(&pool.Drill) == 1u);
    assert(!AdmissionMemoryPoolReserve(&context, G) && pool.Drill.Refusals == 1u);
    assert(AdmissionMemoryPoolReserve(&context, G));
    /* while a drill is pending the value is not read */
    reg_drill = 2u;
    worker_tick();
    assert(reg_reads == 3 && pool.Drill.Arms == 2u && AdmissionPoolDrillPending(&pool.Drill) == 2u);
    reg_drill = 7u;
    poll_tick();
    worker_tick();
    assert(reg_reads == 3 && reg_drill == 7u && pool.Drill.Arms == 2u);
    assert(!AdmissionMemoryPoolReserve(&context, G) && !AdmissionMemoryPoolReserve(&context, G));
    poll_tick();
    assert(reg_reads == 4 && reg_drill == 0u && pool.Drill.Arms == 3u);
    assert(pool.Drill.Refusals == 3u && AdmissionPoolDrillPending(&pool.Drill) == 7u);
    for (unsigned i = 0; i < 7; ++i) assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Drill.Refusals == 10u && !AdmissionPoolDrillPending(&pool.Drill));
    /* a failed clear arms nothing, keeps the value and says so */
    reg_drill = 1u; reg_fail_clear = 1;
    poll_tick();
    assert(reg_drill == 1u && pool.Drill.ClearFailed && pool.Drill.Arms == 3u);
    assert(AdmissionMemoryPoolReserve(&context, G));
    reg_fail_clear = 0;
    poll_tick();
    assert(reg_drill == 0u && !pool.Drill.ClearFailed && pool.Drill.Arms == 4u);
    assert(!AdmissionMemoryPoolReserve(&context, G));
    /* a stopping pool reads nothing */
    reg_drill = 1u;
    pool.Stopping = 1;
    pool.WorkQueued = pool.WorkPending = 1;
    AdmissionPoolReclaimWork(NULL, &pool);
    assert(reg_reads == 6 && reg_drill == 1u && !pool.WorkPending);
    pool.Stopping = 0;
    /* a poll-only wake takes no reserve refill; a reclaim wake does */
    reg_drill = 0u;
    high = 0; low = 1;
    assert(AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE));
    assert(pool.Slabs.EmergencySlabs == ES - 1);
    high = 1; low = 0;
    before_poll_allocations = allocations;
    poll_tick();
    assert(pool.Slabs.EmergencySlabs == ES - 1 && allocations == before_poll_allocations);
    worker_tick();
    assert(pool.Slabs.EmergencySlabs == ES && allocations == before_poll_allocations + 1);
}

/* C3: one fixed creation sequence through the real wrappers (ordinary and
 * marked, plenty of memory, a draw under LowMemoryCondition, a reclaim wake,
 * a wait budget); everything the receipt reports about it. */
struct reservation_outcome {
    unsigned results, allocations, releases, sleeps;
    ULONGLONG refusals[ADMISSION_POOL_REFUSAL_COUNT], reserved, emergency, waits, refills;
    ULONGLONG stats_slabs, stats_failures, stats_floor, draws, exhausted, drill_refusals;
    ADMISSION_POOL_RESERVE_FAILURE last;
};
static void run_reservation_sequence(struct reservation_outcome *out) {
    unsigned bit = 0;
    memset(out, 0, sizeof(*out));
    pool.Pressure.BudgetMs = 200;
    out->results |= (unsigned)AdmissionMemoryPoolReserve(&context, G) << bit++;
    out->results |= (unsigned)AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE) << bit++;
    out->results |= (unsigned)AdmissionMemoryPoolReserve(&context, 64 * G) << bit++;
    worker_tick();
    high = 0; low = 1;
    out->results |= (unsigned)AdmissionMemoryPoolReserveEx(&context, 40 * G, TRUE) << bit++;
    out->results |= (unsigned)AdmissionMemoryPoolReserve(&context, 64 * G) << bit++;
    out->results |= (unsigned)AdmissionMemoryPoolReserveEx(&context, 40ULL << 20, TRUE) << bit++;
    high = 1; low = 0;
    worker_tick();
    out->results |= (unsigned)AdmissionMemoryPoolReserve(&context, 3 * G) << bit++;
    out->results |= (unsigned)AdmissionMemoryPoolReserveEx(&context, G, TRUE) << bit++;
    out->allocations = allocations; out->releases = releases; out->sleeps = sleeps;
    memcpy(out->refusals, pool.RefusalCounts, sizeof(out->refusals));
    out->reserved = pool.Slabs.Reserved; out->emergency = pool.Slabs.EmergencySlabs;
    out->waits = pool.Pressure.Waits; out->refills = pool.Slabs.Stats.EmergencyRefills;
    out->stats_slabs = pool.Slabs.Stats.Slabs;
    out->stats_failures = pool.Slabs.Stats.ReserveFailures;
    out->stats_floor = pool.Slabs.Stats.FloorRefusals;
    out->draws = pool.Slabs.Stats.MustCompleteDraws;
    out->exhausted = pool.Slabs.Stats.MustCompleteExhausted;
    out->drill_refusals = pool.Drill.Refusals;
    out->last = pool.LastReserveFailure;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Default (no drill value, the shipped state) and C3 filters: with no drill
 * armed, with a drill armed for another process, and with a skip larger
 * than the matching reservations, the reservation path is IDENTICAL to the
 * path with no drill at all: the same results, pages, waits, counters and
 * last-refusal record. Then, through the real wrappers and the worker: a
 * drill for this process with skip 2 lets exactly two of its creations pass
 * (creations of other processes neither refuse nor consume the skip),
 * refuses the third, and the worker consumed all three values. */
static void test_refuse_drill_filter_and_default_identity(void) {
    struct reservation_outcome base, other;
    reset_emergency();
    poll_tick(); /* nothing stored */
    run_reservation_sequence(&base);
    /* the sequence meets a draw, an exhausted request and plain refusals */
    assert(base.draws != 0u && base.exhausted != 0u && base.stats_failures > base.exhausted);
    assert(!base.drill_refusals && !pool.Drill.Arms);
    /* armed for pid 4242; the sequence runs as pid 100 */
    reset_emergency();
    pool.Drill.PollEnabled = 1u;
    reg_drill = 0x00ff00ffu; reg_pid = 4242u;
    poll_tick();
    assert(pool.Drill.Arms == 1u && pool.Drill.Pid == 4242u && !reg_drill && !reg_pid);
    run_reservation_sequence(&other);
    assert(AdmissionPoolDrillPending(&pool.Drill) == 0x00ff00ffu);
    assert(memcmp(&base, &other, sizeof(base)) == 0);
    /* matching process, but a skip larger than its reservations */
    reset_emergency();
    pool.Drill.PollEnabled = 1u;
    reg_drill = 0x00ff00ffu; reg_skip = 1000u;
    poll_tick();
    run_reservation_sequence(&other);
    assert(pool.Drill.Skip == 1000u - 8u);
    assert(memcmp(&base, &other, sizeof(base)) == 0);
    /* the filter at work: pid 4242, skip 2, one ordinary refusal */
    reset_emergency();
    pool.Drill.PollEnabled = 1u;
    for (unsigned i = 0; i < R0; ++i) assert(AdmissionMemoryPoolReserve(&context, G));
    reg_drill = 1u; reg_pid = 4242u; reg_skip = 2u;
    poll_tick();
    assert(!reg_drill && !reg_pid && !reg_skip && pool.Drill.Arms == 1u);
    current_pid = 4242u;
    assert(AdmissionMemoryPoolReserve(&context, G));
    current_pid = 7u;
    assert(AdmissionMemoryPoolReserve(&context, G) && AdmissionMemoryPoolReserve(&context, G));
    current_pid = 4242u;
    assert(AdmissionMemoryPoolReserve(&context, G) && pool.Drill.Skip == 0u);
    assert(!pool.Drill.Refusals && AdmissionPoolDrillPending(&pool.Drill) == 1u);
    assert(!AdmissionMemoryPoolReserve(&context, G));
    assert(pool.Drill.Refusals == 1u && !AdmissionPoolDrillPending(&pool.Drill));
    assert(AdmissionMemoryPoolReserve(&context, G));
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C4 (C2 made opt-in): a production pool must not run a 2 Hz work item with
 * registry I/O for a diagnostic. With Wom1PoolRefuseDrillPoll absent/0 the
 * wake decision of every unlock is exactly the one before C2 (candidates or
 * surplus slabs; nothing else arms the timer), and no wake ever touches the
 * registry, whatever is stored there; with the switch on every unlock asks
 * for a wake (the 500 ms bound) while only reclaim conditions ask for the
 * reclaim body (ReclaimWake), in both modes. */
static void test_refuse_drill_poll_is_opt_in(void) {
    ADMISSION_POOL_PLACEMENT placement = {0};
    reset();
    assert(!pool.Drill.PollEnabled);
    /* off, no reclaim condition: no timer, no reclaim wake */
    assert(!AdmissionPoolWakeWanted(&pool) && !pool.ReclaimWake);
    assert(AdmissionMemoryPoolReserve(&context, 32 * G));
    assert(!AdmissionPoolWakeWanted(&pool) && !pool.ReclaimWake);
    /* off, a reclaim condition (a candidate): the pre-C2 arm, and the body */
    assert(AdmissionPoolDemandPlace(&pool.Demand, &placement, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool.Demand, &placement);
    assert(pool.Demand.Candidates != 0u);
    assert(AdmissionPoolWakeWanted(&pool) && pool.ReclaimWake);
    /* off: wakes (reclaim or not) never read the device key */
    reg_drill = 1u;
    worker_tick();
    poll_tick();
    assert(reg_reads == 0 && reg_drill == 1u && !AdmissionPoolDrillPending(&pool.Drill));
    assert(AdmissionMemoryPoolReserve(&context, G));
    /* on: every unlock asks for a wake, the reclaim body still only for a
     * reclaim condition; the stored value is armed by the next wake */
    reset();
    pool.Drill.PollEnabled = 1u;
    assert(AdmissionPoolWakeWanted(&pool) && !pool.ReclaimWake);
    reg_drill = 1u;
    poll_tick();
    assert(reg_reads == 1 && reg_drill == 0u && AdmissionPoolDrillPending(&pool.Drill) == 1u);
    assert(!AdmissionMemoryPoolReserve(&context, G));
}

/* OOM design note (GPU-OOM-CHAIN-DESIGN.md, B1 first deterministic step):
 * the two properties the promise model must keep, through the real Windows
 * wrappers. Floor consultations are counted around AdmissionPoolMayGrow. */
static unsigned floor_samples;
static int counting_may_grow(void *opaque) {
    ++floor_samples;
    return AdmissionPoolMayGrow(opaque);
}

/* The pool with a full emergency reserve and A (Ga granules at 0) and B
 * (Gb granules at Ga) reserved and placed, memory plentiful. */
static void oom_fixture(ADMISSION_POOL_PLACEMENT *a, unsigned ga,
                        ADMISSION_POOL_PLACEMENT *b, unsigned gb) {
    reset_emergency();
    pool.Slabs.SpareLimit = ADMISSION_POOL_CACHE_SLABS; /* as at pool start */
    assert(AdmissionPoolSlabEmergencyRefill(&pool.Slabs, ES) == ES);
    assert(AdmissionMemoryPoolReserve(&context, (ULONGLONG)ga * G));
    assert(AdmissionMemoryPoolReserve(&context, (ULONGLONG)gb * G));
    assert(AdmissionPoolDemandPlace(&pool.Demand, a, 0, (ULONGLONG)ga * G) ==
           AdmissionPoolPlaced);
    assert(AdmissionPoolDemandPlace(&pool.Demand, b, (ULONGLONG)ga * G,
                                    (ULONGLONG)gb * G) == AdmissionPoolPlaced);
    assert(pool.Slabs.EmergencySlabs == ES);
    pool.Slabs.MayGrow = counting_may_grow;
    floor_samples = 0;
}

/* Windows has no page and LowMemoryCondition is set from here on. */
static void oom_no_windows_pages(void) {
    high = 0; low = 1; fail_new = 1;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * (I1) A page-in of an allocation whose slots are reserved, after its
 * evicted granules were reclaimed, takes no slab from Windows and never
 * samples the memory floor: with LowMemoryCondition set and NewSlab failing
 * it is placed from the promise, at the old or at a new offset, and the
 * emergency reserve is untouched. Regression pin (holds at 1128b9030). */
static void test_oom_reserved_page_in_needs_no_windows_page(void) {
    for (unsigned moved = 0; moved != 2; ++moved) {
        ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
        unsigned before;
        /* A 32 granules at 0, B 32 at 32; A comes back at 0 or at 64. */
        oom_fixture(&a, 32, &b, 32);
        before = allocations;
        oom_no_windows_pages();
        AdmissionPoolDemandUnplace(&pool.Demand, &a); /* evicted */
        AdmissionMemoryPoolReclaim(&context);         /* pressure reclaim */
        assert(pool.Demand.Stats.CommittedGranules == 32);
        assert(AdmissionPoolDemandPlace(&pool.Demand, &a, moved ? 64 * G : 0,
                                        32 * G) == AdmissionPoolPlaced);
        assert(floor_samples == 0 && allocations == before);
        assert(pool.Slabs.Stats.FloorRefusals == 0 && pool.Slabs.Stats.NewSlabFailures == 0);
        assert(pool.Slabs.EmergencySlabs == ES && pool.Slabs.Stats.MustCompleteDraws == 0);
        assert(pool.Demand.Stats.CommittedGranules == 64);
        for (unsigned i = 0; i != 32; ++i) assert(backing[(moved ? 64u : 0u) + i]);
    }
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * (I2) Once allocations are destroyed (unplaced, unreserved) and the reclaim
 * runs, the slabs held fall to what the survivors' promise needs plus the
 * emergency reserve: exactly that under pressure reclaim; the aged path
 * (periodic worker, plentiful memory) keeps ADMISSION_POOL_SPARE_SLABS
 * empty slab beside them (rc86) and nothing more. Regression pin. */
static void test_oom_release_returns_to_promise_plus_reserve(void) {
    for (unsigned aged = 0; aged != 2; ++aged) {
        ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
        oom_fixture(&b, 32, &a, 96); /* B (kept) packs the first slab */
        assert(pool.Slabs.Stats.Slabs == ES + 4u);
        AdmissionPoolDemandUnplace(&pool.Demand, &a);
        AdmissionMemoryPoolUnreserve(&context, 96 * G);
        if (!aged) {
            high = 0; /* pressure: no idle delay, no spare cache */
            AdmissionMemoryPoolReclaim(&context);
            assert(pool.Slabs.Stats.Slabs == 1u + ES);
        } else {
            now += 2 * ADMISSION_POOL_RELEASE_DELAY_MS;
            worker_tick(); /* starts the idle clock */
            now += pool.Demand.ReleaseDelay;
            worker_tick();
            assert(pool.Demand.Stats.CommittedGranules == 32);
            assert(pool.Slabs.Stats.Slabs == 1u + ES + ADMISSION_POOL_SPARE_SLABS);
        }
        assert(pool.Slabs.EmergencySlabs == ES && pool.Slabs.Reserved == 32);
        assert(floor_samples == 0);
    }
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * OOM B1 (a), architect decision 2026-11-19 (expected failure at
 * b88e38804): A's evicted granules are releasable (no paging record
 * pending) but no reclaim ran yet when VidMm pages A in at a new offset.
 * The placement is short of free slots (the reserve's are excluded, D4):
 * it must release those granules and take their slots before it asks
 * Windows for a slab - under LowMemoryCondition with no Windows page it is
 * placed, no slab is requested, the floor is never sampled and the reserve
 * is untouched. Releases are exactly the shortfall; B is not touched. */
static void test_oom_page_in_before_reclaim_takes_released_slots(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    ADMISSION_POOL_DEMAND *demand;
    unsigned before, before_unmaps;
    oom_fixture(&a, 32, &b, 32);
    before = allocations;
    oom_no_windows_pages();
    strict_floor = 0;
    AdmissionPoolDemandUnplace(&pool.Demand, &a); /* evicted, not reclaimed */
    before_unmaps = unmaps;
    demand = AdmissionMemoryPoolLock(&context);
    assert(AdmissionPoolDemandPlace(demand, &a, 64 * G, 32 * G) ==
           AdmissionPoolPlaced);
    AdmissionMemoryPoolUnlock(&context);
    assert(floor_samples == 0 && allocations == before);
    assert(pool.Slabs.Stats.NewSlabFailures == 0 && pool.Slabs.Stats.FloorRefusals == 0);
    assert(pool.Slabs.EmergencySlabs == ES && pool.Slabs.Stats.MustCompleteDraws == 0);
    assert(unmaps - before_unmaps == 32);
    assert(pool.Demand.Stats.CommittedGranules == 64);
    for (unsigned i = 0; i != 32; ++i)
        assert(!backing[i] && backing[32u + i] && backing[64u + i]);
    assert(b.Base == 32 * G && b.Bytes == 32 * G);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * OOM B1 (a): the release before growth takes only the shortfall and
 * never a granule of the range being placed. A moves from [0,32) to
 * [16,48): 16 of its old granules are reused in place, the other 16 are
 * released for the 16 new ones, and nothing else goes. */
static void test_oom_place_reclaim_spares_own_range(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    ADMISSION_POOL_DEMAND *demand;
    unsigned before, before_unmaps;
    oom_fixture(&a, 32, &b, 32);         /* A [0,32), B [32,64) */
    AdmissionPoolDemandUnplace(&pool.Demand, &b);
    AdmissionMemoryPoolReclaim(&context); /* B's granules go */
    demand = AdmissionMemoryPoolLock(&context);
    assert(AdmissionPoolDemandPlace(demand, &b, 64 * G, 32 * G) ==
           AdmissionPoolPlaced); /* B [64,96) */
    AdmissionMemoryPoolUnlock(&context);
    before = allocations;
    oom_no_windows_pages();
    strict_floor = 0;
    AdmissionPoolDemandUnplace(&pool.Demand, &a);
    before_unmaps = unmaps;
    demand = AdmissionMemoryPoolLock(&context);
    assert(AdmissionPoolDemandPlace(demand, &a, 16 * G, 32 * G) ==
           AdmissionPoolPlaced);
    AdmissionMemoryPoolUnlock(&context);
    assert(allocations == before && floor_samples == 0);
    assert(unmaps - before_unmaps <= 16);
    for (unsigned i = 16; i != 48; ++i) assert(backing[i]);
    for (unsigned i = 64; i != 96; ++i) assert(backing[i]);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * OOM B1 (b), accepted as hysteresis (architect 2026-11-19): after
 * destruction the aged (periodic worker) reclaim settles at promise +
 * emergency reserve + at most ADMISSION_POOL_SPARE_SLABS (one) empty slab;
 * a second spare slab is a regression. */
static void test_oom_aged_reclaim_at_most_one_spare(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    oom_fixture(&b, 32, &a, 96);
    AdmissionPoolDemandUnplace(&pool.Demand, &a);
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    now += 2 * ADMISSION_POOL_RELEASE_DELAY_MS;
    worker_tick();
    now += pool.Demand.ReleaseDelay;
    worker_tick();
    assert(ADMISSION_POOL_SPARE_SLABS <= 1u);
    assert(pool.Slabs.Stats.Slabs >= 1u + ES);
    assert(pool.Slabs.Stats.Slabs <= 1u + ES + 1u);
}

/* ===== B1 promise/unpromise model (OOM note D3/D4, architect 2026-11-19/20) =====
 * In B1 an allocation is promised from its owner's MakeResident to a UMD
 * Evict the KMD has seen complete (not from creation to destroy). The model
 * uses the pool's real primitives: promise = AdmissionMemoryPoolReserve,
 * unpromise = AdmissionMemoryPoolUnreserve of the same bytes WITHOUT destroy,
 * eviction = AdmissionPoolDemandUnplace, page-in = AdmissionPoolDemandPlace
 * under the pool lock. Windows has no page and LowMemoryCondition is set
 * after the fixture (oom_no_windows_pages). */
static void b1_page_in(ADMISSION_POOL_PLACEMENT *a, ULONGLONG base, ULONGLONG bytes,
                       ADMISSION_POOL_PLACE want) {
    ADMISSION_POOL_DEMAND *demand = AdmissionMemoryPoolLock(&context);
    assert(AdmissionPoolDemandPlace(demand, a, base, bytes) == want);
    AdmissionMemoryPoolUnlock(&context);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * B1 I1: a page-in of a PROMISED allocation never samples the memory floor
 * and never needs a Windows page - also when another allocation was
 * unpromised and evicted in between (its slots are not this promise's). */
static void test_b1_i1_promised_page_in_needs_nothing_from_windows(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    unsigned before;
    oom_fixture(&a, 32, &b, 32);
    before = allocations;
    oom_no_windows_pages();
    strict_floor = 0;
    AdmissionPoolDemandUnplace(&pool.Demand, &b);   /* UMD Evict of B ... */
    AdmissionMemoryPoolUnreserve(&context, 32 * G); /* ... seen complete: unpromised */
    AdmissionPoolDemandUnplace(&pool.Demand, &a);   /* VidMm evicts A (still promised) */
    AdmissionMemoryPoolReclaim(&context);
    b1_page_in(&a, 64 * G, 32 * G, AdmissionPoolPlaced);
    assert(floor_samples == 0 && allocations == before);
    assert(pool.Slabs.EmergencySlabs == ES && pool.Slabs.Stats.MustCompleteDraws == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * B1 I2: once an allocation is unpromised and evicted, pressure reclaim
 * returns its pages: held slabs fall to the remaining promise plus the
 * emergency reserve, although the allocation still exists (today's lifetime
 * promise keeps them until destroy). */
static void test_b1_i2_unpromise_returns_pages_without_destroy(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    oom_fixture(&b, 32, &a, 96);                    /* B packs slab 1, A 3 more */
    assert(pool.Slabs.Stats.Slabs == ES + 4u);
    AdmissionPoolDemandUnplace(&pool.Demand, &a);   /* UMD Evict of A seen complete */
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    assert(pool.Slabs.Stats.Slabs == 1u + ES);
    assert(pool.Slabs.Reserved == 32 && pool.Slabs.EmergencySlabs == ES);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * B1 promise point is fallible and clean: re-promising an unpromised
 * allocation (the next MakeResident) under LowMemoryCondition with no
 * Windows page fails without changing the promise, without a slab and
 * without touching the emergency reserve (an ordinary promise is not
 * must-complete) - the caller can return E_OUTOFMEMORY at a legal point. */
static void test_b1_repromise_fails_cleanly(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    ULONGLONG reserved;
    unsigned slabs;
    oom_fixture(&a, 32, &b, 96);
    AdmissionPoolDemandUnplace(&pool.Demand, &b);
    AdmissionMemoryPoolUnreserve(&context, 96 * G);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);
    oom_no_windows_pages();
    reserved = pool.Slabs.Reserved;
    slabs = (unsigned)pool.Slabs.Stats.Slabs;
    assert(!AdmissionMemoryPoolReserve(&context, 96 * G));
    assert(pool.Slabs.Reserved == reserved && pool.Slabs.Stats.Slabs == slabs);
    assert(pool.Slabs.EmergencySlabs == ES && pool.Slabs.Stats.MustCompleteDraws == 0);
}

#if defined(OOM_B1_STRICT_UNPROMISED)
/* EXPECTED FAILURE (python: test_b1_d4_unpromised_page_in_from_reserve).
 * B1 D4 (architect): a Place of an UNPROMISED allocation (VidMm paged in
 * what the UMD evicted, no MakeResident) is served from the must-complete
 * reserve and counted (U3); it fails only when the reserve is empty. Today
 * Take never hands out the reserve's slots (R1 D4) and the page-in fails
 * with PlaceNoMemory - the KMD part waits for the architect's B1 decision. */
static void test_b1_d4_unpromised_page_in_from_reserve(void) {
    ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
    oom_fixture(&a, 32, &b, 32);
    AdmissionPoolDemandUnplace(&pool.Demand, &b);
    AdmissionMemoryPoolUnreserve(&context, 32 * G);
    high = 0;
    AdmissionMemoryPoolReclaim(&context);           /* B's pages are gone */
    oom_no_windows_pages();
    strict_floor = 0;
    b1_page_in(&b, 64 * G, 32 * G, AdmissionPoolPlaced);
    assert(pool.Slabs.Stats.MustCompleteDraws == 1);
}
#endif

int main(void) {
#if defined(OOM_B1_STRICT_UNPROMISED)
    test_b1_d4_unpromised_page_in_from_reserve();
    AdmissionPoolSlabDrain(&pool.Slabs);
    return 0;
#endif
    test_b1_i1_promised_page_in_needs_nothing_from_windows();
    test_b1_i2_unpromise_returns_pages_without_destroy();
    test_b1_repromise_fails_cleanly();
    test_oom_reserved_page_in_needs_no_windows_page();
    test_oom_page_in_before_reclaim_takes_released_slots();
    test_oom_place_reclaim_spares_own_range();
    test_oom_aged_reclaim_at_most_one_spare();
    test_oom_release_returns_to_promise_plus_reserve();
    test_refuse_drill_poll_is_opt_in();
    test_refuse_drill_filter_and_default_identity();
    test_refuse_drill_armed_at_run_time();
    test_must_complete_larger_than_the_reserve();
    test_extension_needs_high_memory();
    test_tvb_lease_zero_skip();
    test_high_memory_slab_cache();
    test_idle_worker_after_broker_release();
    test_idle_worker_keeps_all_release_guards();
    test_event_policy();
    test_admitted_paging_under_pressure();
    test_pressure_reclaim();
    test_safety_and_promises();
    test_failure_snapshot();
    test_partial_growth_and_arithmetic_receipts();
    test_serial_restore_and_destruction_shrink();
    test_over_cap_restore_uses_same_backing();
    test_pressure_wait_recovers();
    test_pressure_wait_budget_and_fast_fail();
    test_pressure_kill_switch();
    test_must_complete_emergency_reserve();
    test_low_memory_span_is_measured_where_the_pool_samples();
    test_refuse_drill();
    test_emergency_reserve_at_the_headroom_floor();
    AdmissionPoolSlabDrain(&pool.Slabs);
    return 0;
}
