/* AGX_GPUVA_V5_MAP_RUN end to end: the actual AdmissionG3UpdateLeaf and
 * AdmissionG3TvbMapBlock, the real graph and broker client, and the real m1n1
 * MMIO wire, dispatch and v5 broker. Only Windows services, the pool leases
 * and the page tables' memory (the broker's own test fixture) are modeled.
 *
 * WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * - a run that ends in another broker or KMD state than the single calls:
 *   tables, records, reference counts, generations, leaves, grants, frames,
 *   omitted-group accounting, rollback (two worlds, one random sequence);
 * - m1n1 reading the page list again after the guest changed it;
 * - pages published although a native-staging update must omit them;
 * - a new KMD that behaves differently on an m1n1 without MAP_RUN, or with
 *   runs switched off;
 * - a run whose TLB pass failed being reported or booked as mapped. */
#include <stdio.h>
#define main broker_selftest
#include "hv_agx_gpuva_v5_test.c"
#undef main
#include "hv_agx_gpuva_v5_mmio.h"
#include "apple_agx_gpuva_g3_graph.h"
#include "apple_agx_gpuva_g3_translation.h"
#include "apple_agx_g3_native_cache.h"
#include "apple_agx_g3_tvb.h"
#include "render_omitted_leaves.h"
#include "render_pool_demand.h"

typedef int NTSTATUS, BOOLEAN;
typedef unsigned UINT, ULONG;
typedef unsigned long long ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void VOID;
#define TRUE 1
#define FALSE 0
#define MAXULONGLONG (~0ULL)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_DEVICE_BUSY (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_INSUFFICIENT_RESOURCES (-4)
#define STATUS_INTEGER_OVERFLOW (-5)
#define STATUS_DEVICE_HARDWARE_ERROR (-6)
#define NT_SUCCESS(s) ((s) >= 0)
#define POOL_FLAG_NON_PAGED 0
#define ADMISSION_POOL_TAG 0
#define ADMISSION_MEMORY_LOCAL_SEGMENT 2u
#define ADMISSION_MEMORY_POOL_SEGMENT 3u
#define ADMISSION_G3_FRAME_SEGMENT(s) ((s) == 0u || (s) == 3u)
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define RtlCopyMemory(d, s, n) memcpy(d, s, n)
#define ADMISSION_G3_POISON(p, file) ((p)->Poisoned = 1)

/* Guest memory of the fixture (range_backing: 4 GiB from P_DATA). */
#define LOCAL_BASE P_DATA
#define LOCAL_BYTES UINT64_C(0x3b800000)
#define PRIVATE_BASE (LOCAL_BASE + LOCAL_BYTES)
#define SYSTEM_BASE UINT64_C(0x80000000)
#define POOL_BASE UINT64_C(0xa0000000)
#define POOL_BYTES UINT64_C(0x1000000)
#define MAILBOX_IPA UINT64_C(0xb0000000)

typedef struct { ULONGLONG GuestIpaAddress, Bytes; } ADMISSION_SCANOUT_MEMORY_VIEW;
typedef struct { int PoolEvictTrack, GdiAccel; } ADMISSION_CONTEXT, ADMISSION_G3_PAGING_FAILURE,
    ADMISSION_BACKEND_MEMORY_VIEW;
typedef struct { unsigned Granule; void *Slab; ULONGLONG Ipa; } ADMISSION_POOL_PRIVATE;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef int LONG;
typedef size_t SIZE_T;
typedef struct {
  UINT Valid, Zero, CacheCoherent, NoExecute, LargePage, PhysicalAdapterIndex;
  UINT PageTablePageSize, SystemReserved0, Reserved, Segment, ReadOnly;
  ULONGLONG PageAddress;
} DXGK_PTE;
typedef struct {
  struct { UINT Use64KBPages, Repeat; } Flags;
  UINT NumPageTableEntries, StartIndex;
  ULONGLONG FirstPteVirtualAddress, AllocationOffsetInBytes;
  void *hAllocation;
  DXGK_PTE *pPageTableEntries;
} DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE;
typedef struct _SHADOW {
  struct _SHADOW *Next;
  ULONGLONG BrokerIpa;
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *PendingPtes, *LogicalPtes, *ResidentPtes;
} ADMISSION_G3_TABLE_SHADOW;
enum { AdmissionG3PagingFailureLeafGraph = 7,
       ADMISSION_G3_PRIVATE_STAT_MAPPED_PAGES = 0,
       ADMISSION_G3_PRIVATE_STAT_UNMAPPED_PAGES,
       ADMISSION_G3_PRIVATE_STAT_HEAP_GROW };
typedef struct {
  ADMISSION_CONTEXT *Adapter;
  APPLE_AGX_GPUVA_V5_CLIENT Client;
  ULONGLONG SystemGroups[8], UnpublishedGroups[32], PrivateStats[3];
  ULONGLONG Omitted, GcGroups;
  ADMISSION_OMITTED_EVENT LastOmitted;
  APPLE_AGX_GPUVA_G3_LEAF_WORK LeafWork;
  LONG TvbMapRuns;
  struct { ULONGLONG Steps, Pages, Us, UsMax, Runs, Refused; } TvbGrowth[2];
  ULONG TvbGrowthReason;
} ADMISSION_G3_STATE;
typedef struct { ULONGLONG Generation; UINT Blocks; } APPLE_AGX_G3_PRIVATE_MANAGER;
typedef struct {
  APPLE_AGX_GPUVA_G3_GRAPH Graph;
  APPLE_AGX_G3_NATIVE_CACHE NativeReady;
  ADMISSION_G3_TABLE_SHADOW *TableShadows;
  ADMISSION_G3_STATE *State;
  UINT CpuOnlyMappings, OsProcessId, Poisoned;
  ULONGLONG TvbLeafIpa[APPLE_AGX_G3_TVB_LEAVES];
  ADMISSION_POOL_PRIVATE *TvbLeases;
  ULONGLONG TvbVa, PrivateLeafIpa;
  APPLE_AGX_G3_PRIVATE_MANAGER PrivateManager;
  APPLE_AGX_G3_TVB_STATE Tvb;
} ADMISSION_G3_PROCESS;

struct call { AGX_GPUVA_V5_REQUEST q; unsigned status, completed; };
#define CALLS_MAX 200000u
struct world {
  struct fixture *f;
  struct hv_agx_gpuva_v5_wire wire;
  unsigned char box[AGX_GPUVA_V5_MAILBOX_BYTES];
  bool old_broker;              /* an m1n1 without QUERY_CAPS and MAP_RUN */
  unsigned fail_tlb;            /* invalidations that fail in the next MAP_RUN */
  struct call *calls;
  unsigned count, mark, runs, partial;
  APPLE_AGX_GPUVA_G3_REGISTRY registry;
  APPLE_AGX_GPUVA_G3_SLOTS slots;
  ADMISSION_CONTEXT adapter;
  ADMISSION_G3_STATE state;
  ADMISSION_G3_PROCESS process[2];
  ADMISSION_G3_TABLE_SHADOW shadow[2];
  ADMISSION_POOL_PRIVATE leases[APPLE_AGX_G3_TVB_WINDOW_BLOCKS *
                                APPLE_AGX_G3_TVB_GRANULES_PER_BLOCK];
  unsigned takes_left, held, used_pages; /* takes_left ~0u: no refusal */
  bool destroyed;               /* the graph's grants and tables are revoked */
};
static struct world *W;
static bool request_powered = true, gpuva_capacity_reported = true;
#define gpuva_v5 (W->f->broker)
#define gpuva_v5_wire (W->wire)
/* GPUVA_EXECUTE */
#undef gpuva_v5_wire
#undef gpuva_v5

static void execute(void *context, const AGX_GPUVA_V5_REQUEST *q,
                    AGX_GPUVA_V5_RESPONSE *r) {
  if (W->old_broker && q->Command > AGX_GPUVA_V5_ATTACH_MAILBOX) {
    /* Its MMIO layer answers Status 1 and Epoch 0, and does not execute. */
    W->wire.last_sequence = q->Sequence - 1u;
  } else {
    if (q->Command == AGX_GPUVA_V5_MAP_RUN) {
      /* The guest changes the page while m1n1 works on the request. */
      memset(W->box + AGX_GPUVA_V5_MAILBOX_RUN, 0x5a,
             sizeof(AGX_GPUVA_V5_RUN_ENTRY) * AGX_GPUVA_V5_RUN_PAGES);
      W->f->fail_once = W->fail_tlb;
      W->fail_tlb = 0u;
    }
    gpuva_execute(context, q, r);
  }
  assert(W->count < CALLS_MAX);
  W->calls[W->count].q = *q;
  W->calls[W->count].status = r->Status;
  if (q->Command == AGX_GPUVA_V5_MAP_RUN) {
    ++W->runs;
    W->calls[W->count].completed = (unsigned)r->Reserved[0];
    if (r->Status && r->Reserved[0]) ++W->partial;
  }
  ++W->count;
}
static bool w64(void *opaque, unsigned offset, unsigned long long value) {
  uint64_t word = value;
  return hv_agx_gpuva_v5_mmio(&W->wire, offset - AGX_GPUVA_V5_OFFSET, &word,
                              true, 3, execute, opaque);
}
static bool r64(void *opaque, unsigned offset, unsigned long long *value) {
  uint64_t word = 0;
  bool ok = hv_agx_gpuva_v5_mmio(&W->wire, offset - AGX_GPUVA_V5_OFFSET, &word,
                                 false, 3, execute, opaque);
  if (ok) *value = word;
  return ok;
}
static bool w32(void *opaque, unsigned offset, unsigned value) {
  uint64_t word = value;
  return hv_agx_gpuva_v5_mmio(&W->wire, offset - AGX_GPUVA_V5_OFFSET, &word,
                              true, 2, execute, opaque);
}
static void barrier(void *opaque) { (void)opaque; }
static void *allocate(void *opaque, unsigned long long bytes) {
  (void)opaque; return malloc((size_t)bytes);
}
static void release_node(void *opaque, void *p) { (void)opaque; free(p); }
static unsigned fail_allocation; /* the n-th one from now on, once */
static void *ExAllocatePool2(UINT flags, size_t bytes, UINT tag) {
  (void)flags; (void)tag;
  if (fail_allocation && !--fail_allocation) return NULL;
  return calloc(1, bytes);
}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency) {
  static long long now;
  LARGE_INTEGER v;
  if (frequency) frequency->QuadPart = 1000000;
  v.QuadPart = ++now;
  return v;
}
static void ExFreePoolWithTag(void *p, UINT tag) { (void)tag; free(p); }

/* The boundary of UpdateLeaf and TvbMapBlock. */
static NTSTATUS AdmissionMemoryRuntimeLocalView(ADMISSION_CONTEXT *a,
    ADMISSION_SCANOUT_MEMORY_VIEW *v) {
  (void)a; v->GuestIpaAddress = LOCAL_BASE; v->Bytes = LOCAL_BYTES; return 0;
}
static int AdmissionMemoryPoolView(ADMISSION_CONTEXT *a,
    ADMISSION_SCANOUT_MEMORY_VIEW *v) {
  (void)a; v->GuestIpaAddress = POOL_BASE; v->Bytes = POOL_BYTES; return 0;
}
static NTSTATUS AdmissionG3PoolPlace(ADMISSION_CONTEXT *a, ADMISSION_G3_PROCESS *p,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u,
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  (void)a; (void)p; (void)u; (void)ptes; (void)first; (void)count; return 0;
}
static void AdmissionG3NoteLocalPlacement(ADMISSION_CONTEXT *a, ADMISSION_G3_PROCESS *p,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u,
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  (void)a; (void)p; (void)u; (void)ptes; (void)first; (void)count;
}
static void AdmissionG3PoolPagingRefs(ADMISSION_CONTEXT *a,
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *old, APPLE_AGX_GPUVA_G3_LOGICAL_PTE *next,
    UINT first, UINT count) {
  (void)a; (void)old; (void)next; (void)first; (void)count;
}
/* Wom1PoolEvictTrack is off here (tests/g3_vidmm_replay.py counts). */
static void AdmissionG3PoolUserRefs(ADMISSION_G3_PROCESS *p,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count,
    const ADMISSION_POOL_PLACEMENT *owner, int delta) {
  (void)p; (void)ptes; (void)first; (void)count; (void)owner; (void)delta;
}
static ADMISSION_POOL_DEMAND *AdmissionMemoryPoolLock(ADMISSION_CONTEXT *a) {
  (void)a; return NULL;
}
static void AdmissionMemoryPoolUnlock(ADMISSION_CONTEXT *a) { (void)a; }
static void AdmissionG3CountLeaf64K(ADMISSION_G3_STATE *s,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u) { (void)s; (void)u; }
static void AdmissionG3RecordUnmapOwners(ADMISSION_G3_PROCESS *p, ULONGLONG table,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *old,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *next, UINT first, UINT count) {
  (void)p; (void)table; (void)u; (void)old; (void)next; (void)first; (void)count;
}
static void AdmissionG3RecordOmitted(ADMISSION_G3_PROCESS *p,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u,
    const ADMISSION_OMITTED_EVENT *event) {
  (void)u; p->State->LastOmitted = *event; p->State->Omitted += event->OmittedGroups;
}
static void AdmissionG3NoteSystemShape(ADMISSION_G3_STATE *s, ULONGLONG allocation,
    BOOLEAN wide, BOOLEAN complete, BOOLEAN pool, ULONGLONG va, ULONGLONG ipa) {
  (void)s; (void)allocation; (void)wide; (void)complete; (void)pool; (void)va; (void)ipa;
}
static NTSTATUS AdmissionG3RejectPaging(ADMISSION_G3_PAGING_FAILURE *f, UINT branch,
    UINT index, const DXGK_PTE *pte, ULONGLONG ipa, NTSTATUS status) {
  (void)f; (void)branch; (void)index; (void)pte; (void)ipa; return status;
}
static BOOLEAN AdmissionG3LeafGpuPrivate(const void *update) { (void)update; return FALSE; }
/* No surface of Wom1GdiAccel here (tests/g4_aperture_native_leaf.c counts). */
#define ADMISSION_ALLOCATION_TYPE_GDI_STAGING_CPUVISIBLE 2u
typedef struct {
  ULONG GdiType;
  ADMISSION_POOL_PLACEMENT PoolPlacement;
} ADMISSION_ALLOCATION_HANDLE;
static const ADMISSION_ALLOCATION_HANDLE *AdmissionG3LeafHandle(const void *update) {
  (void)update; return NULL;
}
static void AdmissionNoteGdiGroup(BOOLEAN mapped) { (void)mapped; abort(); }
static bool AdmissionG3GcSegment(const void *adapter, unsigned segment) {
  (void)adapter; return segment == ADMISSION_MEMORY_LOCAL_SEGMENT;
}
static void AdmissionG3GcCount(void *adapter, const void *update,
    ADMISSION_G3_PROCESS *process, unsigned segment, bool gpu_private, ULONGLONG ipa) {
  (void)adapter; (void)update; (void)segment; (void)gpu_private; (void)ipa;
  ++process->State->GcGroups;
}
#ifdef APPLE_AGX_NATIVE_STAGING
/* Only the first group of a native-staging update may be published. */
static void *native_binding_value;
static void *AdmissionG3NativeStagingBinding(void *allocation) {
  (void)allocation; return native_binding_value;
}
static void AdmissionG3NativeStagingRebase(void *binding,
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  (void)binding; (void)ptes; (void)first; (void)count;
}
static BOOLEAN AdmissionG3NativeStagingGroup(ADMISSION_G3_PROCESS *p,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u, void *binding,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT group, UINT first,
    UINT count, UINT scale, BOOLEAN *noted) {
  (void)p; (void)u; (void)binding; (void)ptes; (void)count; (void)scale; (void)noted;
  return group == first / 4u;
}
typedef void *PVOID;
#endif
static UINT AdmissionG3TvbEnsureLeaf(ADMISSION_G3_PROCESS *p,
    ADMISSION_BACKEND_MEMORY_VIEW *view, UINT leaf) {
  (void)view; return p->TvbLeafIpa[leaf] ? 0u : APPLE_AGX_G3_TVB_FAIL_TABLE;
}
/* Granule n of the private leases is the slab lease (system memory). */
#define TVB_BASE UINT64_C(0x90000000)
static BOOLEAN AdmissionMemoryPoolTvbTake(ADMISSION_CONTEXT *a,
    ADMISSION_POOL_PRIVATE *lease, ULONGLONG *ipa) {
  (void)a;
  *ipa = 0u;
  assert(!lease->Granule);
  if (!W->takes_left) return FALSE;
  if (W->takes_left != ~0u) --W->takes_left;
  lease->Granule = 1u;
  lease->Slab = lease;
  lease->Ipa = *ipa = TVB_BASE +
      (ULONGLONG)(lease - W->leases) * APPLE_AGX_G3_TVB_GRANULE_BYTES;
  ++W->held;
  return TRUE;
}
/* A granule goes back to Windows only when no page table names it. */
static BOOLEAN AdmissionMemoryPoolTvbGive(ADMISSION_CONTEXT *a,
    ADMISSION_POOL_PRIVATE *lease) {
  (void)a;
  assert(lease->Granule);
  if (!W->destroyed)
    for (unsigned t = 0; t < 9u; ++t)
      for (unsigned i = 0; i < 2048u; ++i) {
        const uint64_t pa = W->f->pages[t][i] & UINT64_C(0xffffffc000);
        assert(!(W->f->pages[t][i] & 1u) || pa < lease->Ipa ||
               pa >= lease->Ipa + APPLE_AGX_G3_TVB_GRANULE_BYTES);
      }
  lease->Granule = 0u;
  lease->Slab = NULL;
  --W->held;
  return TRUE;
}
static ULONGLONG clock_ms = 1000u;
static ULONGLONG AdmissionG3TvbNowMs(VOID) { return clock_ms; }
static LONG InterlockedCompareExchange(LONG *p, LONG value, LONG compare) {
  const LONG old = *p;
  if (old == compare) *p = value;
  return old;
}
static ULONG AdmissionG3TvbUsedPages(const ADMISSION_G3_PROCESS *p) {
  (void)p; return W->used_pages;
}
static NTSTATUS AdmissionG3GrowPrivateHeap(ADMISSION_G3_PROCESS *p,
    ADMISSION_BACKEND_MEMORY_VIEW *view, UINT blocks, UINT *offset) {
  (void)p; (void)view; (void)blocks; (void)offset; assert(0); return -1;
}
static BOOLEAN AdmissionMemoryPoolTvbStock(ADMISSION_CONTEXT *a, ULONGLONG n) {
  (void)a; (void)n; return FALSE;
}
static void AdmissionMemoryPoolTvbStockEnd(ADMISSION_CONTEXT *a) { (void)a; }
/* KMD_FUNCTIONS */

static void open_process(struct world *w, unsigned n, uint64_t root, uint64_t l1,
                         uint64_t l2) {
  ADMISSION_G3_PROCESS *p = &w->process[n];
  APPLE_AGX_GPUVA_G3_GRAPH *g = &p->Graph;
  assert(AppleAgxGpuvaG3GraphInit(g, &w->state.Client, n + 1u, 1u, allocate,
                                  release_node, 0));
  g->SharedBackingGeneration = LOCAL_BASE; /* as AdmissionDdiCreateProcess */
  g->Registry = &w->registry;
#ifdef NODE_SLAB /* Wom1PagingNodeSlab: the same calls and the same end state */
  g->NodeSlab = 1u;
#endif
  assert(AppleAgxGpuvaG3GraphCreate(g, root, false));
  g->SlotTable = &w->slots;
  assert(AppleAgxGpuvaG3GraphRegisterTable(g, l1, 1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(g, l2, 2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(g, root, 0u, l1));
  assert(AppleAgxGpuvaG3GraphUpdateParent(g, l1, 0u, l2));
  p->State = &w->state;
  p->TvbLeases = w->leases;
  w->shadow[n].BrokerIpa = l2;
  p->TableShadows = &w->shadow[n];
}

static struct world *open_world(bool runs, bool old_broker) {
  struct world *w = calloc(1, sizeof(*w));
  APPLE_AGX_GPUVA_V5_IO io;
  AGX_GPUVA_V5_REQUEST probe = {0};
  AGX_GPUVA_V5_RESPONSE response = {0};
  assert(w);
  w->calls = malloc(CALLS_MAX * sizeof(*w->calls));
  assert(w->calls);
  W = w;
  w->old_broker = old_broker;
  w->f = new_fixture();
  w->f->range_backing = true;
  assert(hv_agx_gpuva_v5_configure_local(&w->f->broker, LOCAL_BASE, LOCAL_BYTES,
             UINT64_C(0x4000000)) == HV_AGX_GPUVA_V5_OK);
  assert(hv_agx_gpuva_v5_configure_system_backings(&w->f->broker, 220u) ==
         HV_AGX_GPUVA_V5_OK); /* CAPACITY is reached now and then */
  assert(AppleAgxGpuvaG3SlotsEnable(&w->slots, 2u, 4u));
  io = (APPLE_AGX_GPUVA_V5_IO){w->f, w64, r64, w32, barrier, NULL};
  w->state.Adapter = &w->adapter;
  assert(AppleAgxGpuvaV5ClientInit(&w->state.Client, &io));
  probe.Command = AGX_GPUVA_V5_CREATE; /* learn the epoch, as G3 start */
  assert(AppleAgxGpuvaV5ClientCall(&w->state.Client, &probe, &response) &&
         response.Status == 2u);
  assert(AppleAgxGpuvaV5ClientAttachMailbox(&w->state.Client, w->box, MAILBOX_IPA));
  assert(w->wire.mailbox == (unsigned char *)(uintptr_t)MAILBOX_IPA);
  w->wire.mailbox = w->box;
  if (runs)
    assert(AppleAgxGpuvaV5ClientEnableRuns(&w->state.Client) == !old_broker);
  assert(w->state.Client.RunPages ==
         (runs && !old_broker ? AGX_GPUVA_V5_RUN_PAGES : 0u));
  /* A refused query leaves the receipts of the old m1n1 as they were. */
  assert(w->state.Client.FailureCount == 1u);
  w->mark = w->count;
  open_process(w, 0u, P_ROOT, P_L1, P_L2);
  open_process(w, 1u, Q_ROOT, Q_L1, Q_L2);
  assert(AppleAgxGpuvaG3GraphRegisterTable(&w->process[0].Graph, P_ROOT2, 2u));
  w->process[0].TvbLeafIpa[0] = P_ROOT2;
  w->takes_left = ~0u;
  return w;
}

static void close_world(struct world *w) {
  W = w;
  for (unsigned n = 0; n < 2u; ++n) {
    (void)AppleAgxGpuvaG3GraphDestroy(&w->process[n].Graph);
    free(w->shadow[n].LogicalPtes);
    free(w->shadow[n].ResidentPtes);
    free(w->shadow[n].PendingPtes);
  }
  free(w->state.LeafWork.Buffer);
  free(w->calls);
  free(w->f);
  free(w);
}

static void same_nodes(const APPLE_AGX_GPUVA_G3_NODE *a,
                       const APPLE_AGX_GPUVA_G3_NODE *b) {
  for (; a && b; a = a->Next, b = b->Next) {
    assert(a->Ipa == b->Ipa && a->AuxIpa == b->AuxIpa &&
           a->Generation == b->Generation && a->Index == b->Index &&
           a->Level == b->Level && a->References == b->References &&
           a->Writable == b->Writable && a->Retained == b->Retained &&
           a->PrivateCached == b->PrivateCached && a->Kind == b->Kind &&
           !a->Frame == !b->Frame && !a->ChildTable == !b->ChildTable);
  }
  assert(!a && !b);
}

/* Broker and KMD state of two worlds after the same operations. */
static void same_state(const struct world *a, struct world *b, bool full) {
  const struct hv_agx_gpuva_v5 *x = &a->f->broker, *y = &b->f->broker;
  const APPLE_AGX_GPUVA_G3_FRAME *f, *g;
  unsigned n, i;
  assert(memcmp(a->f->pages, b->f->pages, sizeof(a->f->pages)) == 0);
  assert(memcmp(a->f->slots, b->f->slots, sizeof(a->f->slots)) == 0);
  assert(memcmp(x->processes, y->processes, sizeof(x->processes)) == 0);
  assert(memcmp(x->owner_backings, y->owner_backings, sizeof(x->owner_backings)) == 0);
  assert(memcmp(x->slots, y->slots, sizeof(x->slots)) == 0);
  assert(x->next_token == y->next_token && x->tainted == y->tainted &&
         x->mailbox_pa == y->mailbox_pa && x->system_backings == y->system_backings &&
         x->private_backings == y->private_backings &&
         x->backing_high == y->backing_high &&
         x->backing_free_count == y->backing_free_count);
  assert(memcmp(x->builtin_backings, y->builtin_backings,
                x->backing_high * sizeof(x->builtin_backings[0])) == 0);
  assert(memcmp(x->builtin_free, y->builtin_free,
                x->backing_free_count * sizeof(x->builtin_free[0])) == 0);
  if (full) {
    assert(memcmp(x->builtin_by_pa, y->builtin_by_pa, sizeof(x->builtin_by_pa)) == 0);
    assert(memcmp(x->builtin_by_ipa, y->builtin_by_ipa, sizeof(x->builtin_by_ipa)) == 0);
    assert(memcmp(x->local_grants, y->local_grants, sizeof(x->local_grants)) == 0);
    assert(memcmp(x->local_leaf_refs, y->local_leaf_refs, sizeof(x->local_leaf_refs)) == 0);
    for (i = 0; i < HV_AGX_GPUVA_V5_TABLES; ++i)
      assert(x->tables[i].ipa == y->tables[i].ipa && x->tables[i].pa == y->tables[i].pa &&
             x->tables[i].owner == y->tables[i].owner &&
             x->tables[i].level == y->tables[i].level &&
             x->tables[i].live == y->tables[i].live);
  }
  for (n = 0; n < 2u; ++n) {
    const APPLE_AGX_GPUVA_G3_GRAPH *s = &a->process[n].Graph, *t = &b->process[n].Graph;
    same_nodes(s->Leaves, t->Leaves);
    same_nodes(s->Backings, t->Backings);
    same_nodes(s->Tables, t->Tables);
    assert(s->NextGeneration == t->NextGeneration &&
           s->MappingGeneration == t->MappingGeneration &&
           s->LeaseToken == t->LeaseToken && s->Slot == t->Slot &&
           s->Uncertain == t->Uncertain && s->JobInFlight == t->JobInFlight &&
           s->RetainedLocal == t->RetainedLocal);
    assert(a->process[n].Poisoned == b->process[n].Poisoned);
    assert(!a->shadow[n].ResidentPtes == !b->shadow[n].ResidentPtes &&
           !a->shadow[n].PendingPtes == !b->shadow[n].PendingPtes);
    if (a->shadow[n].ResidentPtes)
      assert(memcmp(a->shadow[n].ResidentPtes, b->shadow[n].ResidentPtes,
                    8192u * sizeof(APPLE_AGX_GPUVA_G3_LOGICAL_PTE)) == 0);
    if (a->shadow[n].PendingPtes)
      assert(memcmp(a->shadow[n].PendingPtes, b->shadow[n].PendingPtes,
                    8192u * sizeof(APPLE_AGX_GPUVA_G3_LOGICAL_PTE)) == 0);
    assert(!a->shadow[n].LogicalPtes == !b->shadow[n].LogicalPtes);
    if (a->shadow[n].LogicalPtes)
      assert(memcmp(a->shadow[n].LogicalPtes, b->shadow[n].LogicalPtes,
                    8192u * sizeof(APPLE_AGX_GPUVA_G3_LOGICAL_PTE)) == 0);
    /* Every leaf is found through its backing's hash bucket. */
    for (const APPLE_AGX_GPUVA_G3_NODE *l = t->Leaves; l; l = l->Next)
      assert(AppleAgxGpuvaG3GraphLeaf(&b->process[n].Graph, l->Ipa, l->Index) == l);
  }
  for (f = a->registry.Frames, g = b->registry.Frames; f && g; f = f->Next, g = g->Next)
    assert(f->Ipa == g->Ipa && f->Generation == g->Generation &&
           f->Mappings == g->Mappings && f->Grants == g->Grants);
  assert(!f && !g);
  assert(a->registry.NextGeneration == b->registry.NextGeneration);
  assert(a->slots.Leases == b->slots.Leases && a->slots.Releases == b->slots.Releases &&
         a->slots.Clock == b->slots.Clock);
  assert(memcmp(a->state.SystemGroups, b->state.SystemGroups,
                sizeof(a->state.SystemGroups)) == 0);
  assert(memcmp(a->state.UnpublishedGroups, b->state.UnpublishedGroups,
                sizeof(a->state.UnpublishedGroups)) == 0);
  assert(memcmp(a->state.PrivateStats, b->state.PrivateStats,
                sizeof(a->state.PrivateStats)) == 0);
  assert(a->state.Omitted == b->state.Omitted && a->state.GcGroups == b->state.GcGroups);
  assert(memcmp(&a->state.LastOmitted, &b->state.LastOmitted,
                sizeof(a->state.LastOmitted)) == 0);
}

/* Wom1PagingLeafBuffer. Real bugs: an entry left by an earlier update that
 * is read as part of a later one, a neighbour group lost, a table freed or
 * kept twice. Between two updates the whole kept table is therefore filled
 * with entries that look valid: an update that reads outside its own groups
 * publishes or records them, and the two worlds differ. */
static void poison(struct world *w) {
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *t = w->state.LeafWork.Buffer;
  unsigned i;
  for (i = 0; t && i < 8192u; ++i)
    t[i] = (APPLE_AGX_GPUVA_G3_LOGICAL_PTE){
        .GuestIpa = SYSTEM_BASE + (i % 1280u) * 0x1000ULL, .SegmentId = 0u,
        .Flags = APPLE_AGX_GPUVA_G3_VALID | APPLE_AGX_GPUVA_G3_WRITE,
        .Allocation = 0xdeadULL, .AllocationOffset = i * 0x1000ULL,
        .NativeIpa = SYSTEM_BASE + (i % 1280u) * 0x1000ULL};
}

/* The kept table as an earlier update of another table left it. */
static void used_buffer(struct world *w) {
  w->state.LeafWork.On = 1u;
  w->state.LeafWork.Buffer = calloc(8192u, sizeof(*w->state.LeafWork.Buffer));
  assert(w->state.LeafWork.Buffer);
  poison(w);
}

static unsigned long long seed;
static unsigned rnd(unsigned n) {
  seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
  return (unsigned)(seed >> 33) % n;
}

struct op {
  unsigned kind, process, block;
  uint64_t blocked;
  DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update;
  DXGK_PTE pte[1024];
};

static void fill_update(struct op *o) {
  DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u = &o->update;
  const unsigned wide = rnd(5u) == 0u, groups = 1u + rnd(rnd(3u) ? 12u : 150u);
  /* Pages (4 or 64 KiB) of the update and of a 16-KiB group. */
  const unsigned per_group = wide ? 1u : 4u;
  unsigned i, segment = 0u, readonly = 0u, unmap = rnd(4u) == 0u, table = 0u;
  ULONGLONG page = 0u;
  memset(u, 0, sizeof(*u));
  u->Flags.Use64KBPages = wide;
  u->NumPageTableEntries = wide ? 1u + groups / 4u : groups * per_group;
  u->StartIndex = wide ? rnd(60u) : rnd(200u) * 4u;
  if (!wide && rnd(6u) == 0u) { /* an edge inside a 16-KiB group */
    u->StartIndex += rnd(4u);
    u->NumPageTableEntries -= rnd(4u);
  }
  if (!u->NumPageTableEntries) u->NumPageTableEntries = 1u;
  u->FirstPteVirtualAddress = (ULONGLONG)u->StartIndex * (wide ? 0x10000u : 0x1000u);
  u->hAllocation = (void *)(uintptr_t)0x1000;
  u->pPageTableEntries = o->pte;
  for (i = 0; i < u->NumPageTableEntries; ++i, ++page) {
    DXGK_PTE *p = &o->pte[i];
    memset(p, 0, sizeof(*p));
    if (!i || rnd(40u) == 0u) { /* a new extent */
      static const unsigned segments[4] = {0u, 0u, 2u, 3u};
      segment = segments[rnd(4u)];
      readonly = rnd(4u) == 0u;
      page = rnd(320u);
      if (rnd(8u)) page = page / 4u * 4u + (u->StartIndex + i) % 4u;
    }
    p->Valid = !unmap && rnd(60u) != 0u;
    p->Segment = segment;
    p->ReadOnly = readonly;
    if (wide) {
      p->PageAddress = page % 64u * 16u +
          (segment ? 0u : (SYSTEM_BASE >> 12));
    } else {
      p->PageAddress = page + (segment ? 0u : (SYSTEM_BASE >> 12));
    }
    if ((u->StartIndex + i) % 4u == 0u) table = rnd(60u) == 0u;
    if (!segment && !wide && table) /* a page-table page: OWNERSHIP */
      p->PageAddress = (Q_L1 >> 12) + (u->StartIndex + i) % 4u;
  }
}

static int apply_op(struct world *w, const struct op *o) {
  ADMISSION_G3_PROCESS *p = &w->process[o->process];
  ADMISSION_G3_PAGING_FAILURE failure = {0};
  ADMISSION_BACKEND_MEMORY_VIEW view = {0};
  int result = 0;
  unsigned leaf, pte, i;
  W = w;
  w->f->blocked_ipa = o->blocked;
  switch (o->kind) {
  case 0:
    result = AdmissionG3UpdateLeaf(p, w->shadow[o->process].BrokerIpa, &o->update,
                                   &w->adapter, &failure);
    break;
  case 1: /* a job retains its slot; the next update releases it once */
    result = AppleAgxGpuvaG3GraphBeginJob(&p->Graph, 1u);
    if (result && o->block & 1u) /* refused, with or without runs */
      assert(AdmissionG3UpdateLeaf(p, w->shadow[o->process].BrokerIpa, &o->update,
                                   &w->adapter, &failure) == STATUS_DEVICE_BUSY);
    if (result) assert(AppleAgxGpuvaG3GraphEndJob(&p->Graph));
    break;
  default:
    p = &w->process[0];
    assert(AppleAgxG3TvbBlockSlot(o->block, &leaf, &pte) && !leaf);
    if (AppleAgxGpuvaG3GraphLeaf(&p->Graph, P_ROOT2, pte)) {
      assert(AdmissionG3TvbUnmapPages(p, P_ROOT2, pte, 8u));
      for (i = 0; i < 2u; ++i)
        (void)AdmissionMemoryPoolTvbGive(&w->adapter,
            &w->leases[(o->block - APPLE_AGX_G3_TVB_FLOOR_BLOCKS) * 2u + i]);
    } else {
      result = (int)AdmissionG3TvbMapBlock(p, &view, o->block);
    }
    break;
  }
  w->f->blocked_ipa = 0;
  return result;
}

static int apply(struct world *w, const struct op *o) {
  const int result = apply_op(w, o);
  poison(w);
  return result;
}

static void next_op(struct op *o) {
  const unsigned r = rnd(20u);
  o->kind = r < 14u ? 0u : r < 16u ? 1u : 2u;
  o->process = rnd(2u);
  o->block = APPLE_AGX_G3_TVB_FLOOR_BLOCKS + rnd(40u);
  o->blocked = 0u;
  fill_update(o);
  if (rnd(8u) == 0u) { /* m1n1 refuses one page of the guest */
    const uint64_t base[4] = {SYSTEM_BASE, LOCAL_BASE, POOL_BASE,
        TVB_BASE + (uint64_t)(o->block - APPLE_AGX_G3_TVB_FLOOR_BLOCKS) * 0x20000u};
    o->blocked = base[o->kind == 2u ? 3u : rnd(3u)] + rnd(o->kind == 2u ? 8u : 80u) * 0x4000u;
  }
}

static void random_equivalence(unsigned long long start, unsigned steps) {
  unsigned done = 0u, rounds = 0u, runs = 0u, partial = 0u, failed = 0u;
  unsigned long long omitted = 0u, refused = 0u, fallback = 0u, calls[2] = {0u, 0u};
  static struct op o;
  seed = start;
  while (done < steps) {
    struct world *single = open_world(false, false), *run = open_world(true, false);
    unsigned i;
    bool stop = false;
    ++rounds;
    for (i = 0; !stop && done < steps; ++i, ++done) {
      int a, b;
      next_op(&o);
      a = apply(single, &o);
      b = apply(run, &o);
      assert(a == b);
      if (a && o.kind != 1u) ++failed;
      /* A rollback onto a page that m1n1 refuses now is uncertain, in both
       * worlds or in none (same_state); such a process does nothing more. */
      stop = run->process[0].Graph.Uncertain || run->process[1].Graph.Uncertain;
      same_state(single, run, stop || i % 64u == 0u || done + 1u == steps);
    }
    for (i = 0; i < single->count; ++i)
      assert(single->calls[i].q.Command <= AGX_GPUVA_V5_ATTACH_MAILBOX);
    assert(!single->state.Client.Runs);
    calls[0] += single->count;
    calls[1] += run->count;
    runs += run->runs;
    partial += run->partial;
    omitted += run->state.Omitted;
    refused += run->state.SystemGroups[2] + run->state.SystemGroups[6];
    fallback += run->state.Client.RunFallbackPages;
    close_world(single);
    close_world(run);
  }
  printf("seed %llu: %u worlds, %llu calls single, %llu with %u runs (%u partial), "
         "%u refused updates, groups: %llu omitted, %llu unavailable\n", start,
         rounds, calls[0], calls[1], runs, partial, failed, omitted, refused);
  /* The sequence reached what it is for. */
  assert(runs > steps / 4u && partial > 50u && failed > 10u);
  assert(omitted > refused && refused > 100u && fallback && calls[1] < calls[0]);
}

/* The same updates with a new and with the kept table, cpu_only: process 1
 * is the paging process. */
static void leaf_buffer_equivalence(unsigned long long start, unsigned steps,
                                    bool runs, bool cpu_only) {
  unsigned done = 0u, uncertain = 0u, updates = 0u;
  static struct op o;
  seed = start;
  while (done < steps) {
    struct world *off = open_world(runs, false), *on = open_world(runs, false);
    bool stop = false;
    unsigned i;
    used_buffer(on);
    off->process[1].CpuOnlyMappings = on->process[1].CpuOnlyMappings = cpu_only;
    for (i = 0; !stop && done < steps; ++i, ++done) {
      next_op(&o);
      if (on->process[o.process].CpuOnlyMappings) o.kind = 0u;
      if (rnd(30u) == 0u) { /* the switch changes between two updates */
        on->state.LeafWork.On = rnd(4u) != 0u;
        if (!on->state.LeafWork.On) {
          free(on->state.LeafWork.Buffer);
          on->state.LeafWork.Buffer = NULL;
        }
      }
      assert(apply(off, &o) == apply(on, &o));
      stop = on->process[0].Graph.Uncertain || on->process[1].Graph.Uncertain;
      uncertain += stop;
      same_state(off, on, stop || i % 64u == 0u || done + 1u == steps);
    }
    assert(off->count == on->count);
    for (i = 0; i < off->count; ++i)
      assert(!memcmp(&off->calls[i].q, &on->calls[i].q, sizeof(off->calls[i].q)));
    assert(!off->state.LeafWork.Updates[1] && !off->state.LeafWork.Buffer);
    assert(off->state.LeafWork.Updates[0] == on->state.LeafWork.Updates[0] +
                                             on->state.LeafWork.Updates[1]);
    updates += (unsigned)on->state.LeafWork.Updates[1];
    close_world(off);
    close_world(on);
  }
  printf("leaf buffer, seed %llu: %u updates with the kept table, %u uncertain\n",
         start, updates, uncertain);
  assert(updates > steps / 3u);
}

/* The first update of a table is one page inside a group: its three
 * neighbours are empty, whatever the kept table held before. */
static void first_page(bool cpu_only) {
  struct world *off = open_world(true, false), *on = open_world(true, false);
  static struct op o;
  used_buffer(on);
  off->process[0].CpuOnlyMappings = on->process[0].CpuOnlyMappings = cpu_only;
  memset(&o, 0, sizeof(o));
  o.update.pPageTableEntries = o.pte;
  o.update.NumPageTableEntries = 1u;
  o.update.StartIndex = 4097u;
  o.update.FirstPteVirtualAddress = 4097u * 0x1000ULL;
  o.pte[0].Valid = 1u;
  o.pte[0].PageAddress = (SYSTEM_BASE >> 12) + 1u;
  assert(apply(off, &o) == 0 && apply(on, &o) == 0);
  same_state(off, on, true);
  assert(on->state.LeafWork.Updates[1] == 1u);
  close_world(off);
  close_world(on);
}

/* The whole table first, then one page at a time inside it. */
static void large_then_small(bool cpu_only) {
  struct world *off = open_world(true, false), *on = open_world(true, false);
  static struct op o;
  unsigned i;
  on->state.LeafWork.On = 1u;
  off->process[0].CpuOnlyMappings = on->process[0].CpuOnlyMappings = cpu_only;
  memset(&o, 0, sizeof(o));
  o.update.pPageTableEntries = o.pte;
  o.update.hAllocation = (void *)(uintptr_t)0x1000;
  o.update.Flags.Use64KBPages = 1u;
  o.update.NumPageTableEntries = 512u;
  for (i = 0; i < 512u; ++i) {
    o.pte[i].Valid = 1u;
    o.pte[i].PageAddress = (SYSTEM_BASE >> 12) + i % 64u * 16u;
  }
  assert(apply(off, &o) == 0 && apply(on, &o) == 0);
  same_state(off, on, true);
  o.update.Flags.Use64KBPages = 0u;
  o.update.NumPageTableEntries = 1u;
  for (i = 0; i < 400u; ++i) {
    o.update.StartIndex = i * 2657u % 8192u;
    o.update.FirstPteVirtualAddress = o.update.StartIndex * 0x1000ULL;
    o.pte[0].Valid = i % 3u != 0u;
    o.pte[0].PageAddress = (SYSTEM_BASE >> 12) + i % 1024u;
    assert(apply(off, &o) == apply(on, &o));
    same_state(off, on, i % 64u == 0u);
  }
  assert(on->state.LeafWork.Allocated == 1u && on->state.LeafWork.Updates[1] == 401u);
  /* 400 small updates cost less than two whole tables. */
  assert(on->state.LeafWork.Bytes[1] < 6u * 8192u *
         sizeof(APPLE_AGX_GPUVA_G3_LOGICAL_PTE));
  close_world(off);
  close_world(on);
}

/* No memory for the kept table: a new one for this update. None for the first
 * resident record: refused before anything is published. */
static void leaf_buffer_memory(void) {
  struct world *w = open_world(true, false);
  static struct op o;
  unsigned before;
  memset(&o, 0, sizeof(o));
  o.update.NumPageTableEntries = 4u;
  o.update.pPageTableEntries = o.pte;
  for (unsigned i = 0; i < 4u; ++i) {
    o.pte[i].Valid = 1u;
    o.pte[i].PageAddress = (SYSTEM_BASE >> 12) + i;
  }
  w->state.LeafWork.On = 1u;
  before = w->count;
  fail_allocation = 3u; /* kept table, before[], resident record */
  assert(apply(w, &o) == STATUS_INSUFFICIENT_RESOURCES);
  assert(!fail_allocation && w->count == before && !w->registry.Frames &&
         !w->shadow[0].ResidentPtes && w->state.LeafWork.Buffer);
  free(w->state.LeafWork.Buffer);
  w->state.LeafWork.Buffer = NULL;
  fail_allocation = 1u;
  assert(apply(w, &o) == 0);
  assert(w->state.LeafWork.Refused == 1u && w->state.LeafWork.Updates[0] == 1u &&
         !w->state.LeafWork.Buffer && w->shadow[0].ResidentPtes);
  assert(apply(w, &o) == 0 && w->state.LeafWork.Buffer &&
         w->state.LeafWork.Updates[1] == 2u);
  close_world(w);
}

/* The same operations send the same requests: an m1n1 without MAP_RUN costs
 * the new KMD one refused QUERY_CAPS, the switch not even that. */
static void old_broker_sequence(void) {
  struct world *off = open_world(false, true), *on = open_world(true, true);
  static struct op o;
  unsigned i;
  assert(on->count == off->count + 1u && on->mark == off->mark + 1u);
  assert(on->calls[on->mark - 1u].q.Command == AGX_GPUVA_V5_QUERY_CAPS &&
         on->calls[on->mark - 1u].status == 1u);
  seed = 77u;
  for (i = 0; i < 300u; ++i) {
    next_op(&o);
    assert(apply(off, &o) == apply(on, &o));
  }
  same_state(off, on, true);
  assert(on->count == off->count + 1u && on->count > 2000u);
  for (i = off->mark; i < off->count; ++i) {
    AGX_GPUVA_V5_REQUEST q = on->calls[i + 1u].q;
    assert(q.Sequence == off->calls[i].q.Sequence + 1u);
    q.Sequence = off->calls[i].q.Sequence;
    assert(memcmp(&q, &off->calls[i].q, sizeof(q)) == 0);
    assert(on->calls[i + 1u].status == off->calls[i].status);
  }
  close_world(off);
  close_world(on);
}

/* 48 fresh pages are one call; 100 are three. */
static void full_runs(void) {
  struct world *w = open_world(true, false);
  static struct op o;
  unsigned i, before;
  memset(&o, 0, sizeof(o));
  o.update.NumPageTableEntries = 400u; /* 100 GPU pages */
  o.update.pPageTableEntries = o.pte;
  for (i = 0; i < 400u; ++i) {
    o.pte[i].Valid = 1u;
    o.pte[i].PageAddress = (SYSTEM_BASE >> 12) + i;
  }
  before = w->count;
  assert(apply(w, &o) == 0);
  assert(w->count == before + 3u && w->calls[before].completed == 48u &&
         w->calls[before + 2u].completed == 4u);
  o.kind = 2u; /* a TVB block: one call instead of sixteen */
  o.block = APPLE_AGX_G3_TVB_FLOOR_BLOCKS;
  before = w->count;
  assert(apply(w, &o) == 0 && w->count == before + 1u &&
         w->calls[before].completed == 8u);
  assert(w->state.Client.Runs == 4u && w->state.Client.RunMappedPages == 108u &&
         !w->state.Client.RunFallbackPages);
  close_world(w);
}

/* A failed TLB pass: nothing booked as mapped, every grant kept; the broker is
 * tainted when the pass after its rollback fails too, as with UPDATE_LEAF. */
static void tlb_failure(unsigned failures, bool kept) {
  struct world *w = open_world(true, false);
  APPLE_AGX_GPUVA_G3_GRAPH *g = &w->process[0].Graph;
  const APPLE_AGX_GPUVA_G3_NODE *n;
  static struct op o;
  unsigned i, grants = 0u;
  memset(&o, 0, sizeof(o));
  o.update.NumPageTableEntries = 40u;
  o.update.StartIndex = 8u;
  o.update.FirstPteVirtualAddress = 0x8000u;
  o.update.pPageTableEntries = o.pte;
  for (i = 0; i < 40u; ++i) {
    o.pte[i].Valid = 1u;
    o.pte[i].PageAddress = (SYSTEM_BASE >> 12) + i;
  }
  /* A leased slot of the owner that the KMD does not know about, so that the
   * broker has an ASID to invalidate. */
  {
    uint64_t token = 0;
    assert(hv_agx_gpuva_v5_lease(&w->f->broker, 1u, 1u, 9u, &token) == 0);
  }
  if (kept) used_buffer(w); /* its other entries must not become pending */
  w->fail_tlb = failures;
  assert(apply(w, &o) == STATUS_DEVICE_HARDWARE_ERROR);
  assert(w->runs == 1u && w->calls[w->count - 1u].status == 4u + failures &&
         !w->calls[w->count - 1u].completed);
  assert(!w->f->fail_once && g->Uncertain && !g->Leaves &&
         w->f->broker.tainted == (failures == 2u));
  assert(w->shadow[0].PendingPtes && !w->state.LeafWork.Buffer);
  for (i = 0; i < 8192u; ++i)
    assert(!w->shadow[0].PendingPtes[i].Flags == (i < 8u || i >= 48u) &&
           (w->shadow[0].PendingPtes[i].Flags ||
            !w->shadow[0].PendingPtes[i].Allocation));
  for (i = 0; i < 2048u; ++i) assert(!w->f->pages[2][i]);
  for (n = g->Backings; n; n = n->Next) {
    assert(n->Frame && n->Frame->Grants == 1u && !n->References);
    ++grants;
  }
  assert(grants == 10u);
  close_world(w);
}

/* TVB window growth: the actual Grow, MapBlocks, Release and ReturnLeases. One
 * world maps block by block (Wom1TvbMapRuns off), the other in larger runs. */
static struct world *open_growth(int on) {
  struct world *w = open_world(true, false);
  ADMISSION_G3_PROCESS *p = &w->process[0];
  assert(hv_agx_gpuva_v5_configure_system_backings(&w->f->broker, 20000u) ==
         HV_AGX_GPUVA_V5_OK);
  assert(AppleAgxGpuvaG3GraphRegisterTable(&p->Graph, Q_DATA, 2u));
  p->TvbLeafIpa[1] = Q_DATA;
  p->TvbVa = 0x2000000u;
  p->PrivateLeafIpa = 1u;
  p->PrivateManager.Generation = 1u;
  p->PrivateManager.Blocks = APPLE_AGX_G3_TVB_FLOOR_BLOCKS;
  w->state.TvbMapRuns = on;
  return w;
}

static void grow(struct world *w, unsigned used_pages) {
  ADMISSION_BACKEND_MEMORY_VIEW view = {0};
  W = w;
  w->used_pages = used_pages;
  AdmissionG3TvbGrow(&w->process[0], &view, 32u);
}

/* Blocks, leases and page tables agree with each other. */
static void growth_state(struct world *w) {
  ADMISSION_G3_PROCESS *p = &w->process[0];
  const unsigned n = p->Tvb.LeaseBlocks;
  unsigned i, j;
  assert(p->PrivateManager.Blocks == APPLE_AGX_G3_TVB_FLOOR_BLOCKS + n);
  if (p->Poisoned) return;
  assert(w->held == 2u * n);
  for (i = 0; i < 512u; ++i) {
    assert(w->leases[2u * i].Granule == (i < n) &&
           w->leases[2u * i + 1u].Granule == (i < n));
    for (j = 0; j < 8u; ++j) {
      const APPLE_AGX_GPUVA_G3_NODE *l = AppleAgxGpuvaG3GraphLeaf(&p->Graph,
          p->TvbLeafIpa[i / 256u], i % 256u * 8u + j);
      assert(!l == (i >= n));
      if (l) assert(l->Writable && l->AuxIpa ==
                    w->leases[2u * i + j / 4u].Ipa + j % 4u * 0x4000u);
    }
  }
}

static void same_growth(struct world *off, struct world *on) {
  growth_state(off);
  growth_state(on);
  assert(memcmp(&off->process[0].Tvb, &on->process[0].Tvb,
                sizeof(off->process[0].Tvb)) == 0);
  assert(off->held == on->held);
  /* The runs also clear the untouched blocks of a refused run. */
  assert(on->state.PrivateStats[1] >= off->state.PrivateStats[1]);
  on->state.PrivateStats[1] = off->state.PrivateStats[1];
  same_state(off, on, true);
}

static void release(struct world *w) {
  W = w;
  assert(AdmissionG3TvbRelease(&w->process[0]));
  assert(!w->held && !w->process[0].Tvb.LeaseBlocks &&
         w->process[0].PrivateManager.Blocks == APPLE_AGX_G3_TVB_FLOOR_BLOCKS);
  assert(AdmissionG3TvbReturnLeases(&w->process[0]));
  growth_state(w);
}

static void growth_whole(void) {
  struct world *off = open_growth(0), *on = open_growth(1);
  unsigned before[2] = {off->count, on->count};
  grow(off, 720u); grow(on, 720u); /* 540 blocks: 508 of the window, two leaves */
  assert(off->process[0].PrivateManager.Blocks == 540u);
  same_growth(off, on);
  /* 256 blocks in 43 runs and 252 in 42; page for page the same mapping. */
  assert(off->count - before[0] == 508u && on->count - before[1] == 85u);
  assert(off->state.TvbGrowth[0].Steps == 1u && off->state.TvbGrowth[0].Pages == 4064u &&
         off->state.TvbGrowth[0].Runs == 508u && !off->state.TvbGrowth[1].Steps);
  assert(on->state.TvbGrowth[1].Steps == 1u && on->state.TvbGrowth[1].Pages == 4064u &&
         on->state.TvbGrowth[1].Runs == 85u && on->state.TvbGrowth[1].Us &&
         !on->state.TvbGrowth[0].Steps && !on->state.TvbGrowth[1].Refused);
  printf("growth of 508 blocks: %u calls off, %u on\n", off->count - before[0],
         on->count - before[1]);
  /* Nothing is due, and nothing grows under a job. */
  grow(on, 720u);
  assert(on->state.TvbGrowth[1].Steps == 1u);
  on->process[0].Graph.JobInFlight = 1u;
  grow(on, 1000u);
  on->process[0].Graph.JobInFlight = 0u;
  assert(on->process[0].PrivateManager.Blocks == 540u);
  release(off); release(on);
  same_growth(off, on);
  /* Switched off, the next growth is the old one again. */
  on->state.TvbMapRuns = 0;
  before[1] = on->count;
  grow(off, 720u); grow(on, 720u);
  assert(on->count - before[1] == 508u && on->state.TvbGrowth[0].Runs == 508u);
  same_growth(off, on);
  release(off); release(on);
  close_world(off); close_world(on);
}

/* No memory after n granules (also a stopping pool), then memory again. */
static void growth_no_memory(void) {
  for (unsigned n = 0; n < 40u; ++n) {
    struct world *off = open_growth(0), *on = open_growth(1);
    struct world *w[2] = {off, on};
    for (unsigned i = 0; i < 2u; ++i) {
      w[i]->takes_left = n;
      grow(w[i], 66u);
      assert(w[i]->process[0].PrivateManager.Blocks == (n / 2u < 18u ? 32u + n / 2u : 50u));
    }
    same_growth(off, on);
    for (unsigned i = 0; i < 2u; ++i) { w[i]->takes_left = n; grow(w[i], 200u); }
    same_growth(off, on);
    for (unsigned i = 0; i < 2u; ++i) {
      w[i]->takes_left = ~0u;
      clock_ms += APPLE_AGX_G3_TVB_RETRY_MS;
      grow(w[i], 200u);
      assert(w[i]->process[0].PrivateManager.Blocks == 150u);
    }
    same_growth(off, on);
    release(off); release(on);
    close_world(off); close_world(on);
  }
}

/* m1n1 refuses page n: the blocks before it stay, the rest goes back. */
static void growth_refused_page(void) {
  for (unsigned n = 0; n < 120u; ++n) {
    struct world *off = open_growth(0), *on = open_growth(1);
    struct world *w[2] = {off, on};
    for (unsigned i = 0; i < 2u; ++i) {
      w[i]->f->blocked_ipa = TVB_BASE + (uint64_t)n * 0x4000u;
      grow(w[i], 100u);
      assert(w[i]->process[0].PrivateManager.Blocks == 32u + n / 8u &&
             w[i]->process[0].Tvb.LastReason == APPLE_AGX_G3_TVB_FAIL_MAP &&
             w[i]->state.TvbGrowth[i].Refused == 1u);
    }
    same_growth(off, on);
    for (unsigned i = 0; i < 2u; ++i) {
      w[i]->f->blocked_ipa = 0u;
      clock_ms += APPLE_AGX_G3_TVB_RETRY_MS;
      grow(w[i], 100u);
      assert(w[i]->process[0].PrivateManager.Blocks == 75u);
    }
    same_growth(off, on);
    release(off); release(on);
    close_world(off); close_world(on);
  }
}

/* A lost run in the middle: the process is poisoned and keeps every granule
 * until the graph is destroyed; the counted blocks are the proven ones. */
static void growth_lost_run(void) {
  struct world *w = open_growth(1);
  ADMISSION_G3_PROCESS *p = &w->process[0];
  uint64_t token = 0;
  grow(w, 66u);
  assert(p->PrivateManager.Blocks == 50u);
  assert(hv_agx_gpuva_v5_lease(&w->f->broker, 1u, 1u, 9u, &token) == 0);
  w->fail_tlb = 1u;
  grow(w, 200u);
  assert(p->Graph.Uncertain && p->Poisoned && p->PrivateManager.Blocks == 50u &&
         p->Tvb.LeaseBlocks == 18u && w->held == 36u + 12u);
  growth_state(w);
  grow(w, 400u);
  assert(w->held == 48u);
  assert(!AdmissionG3TvbRelease(p) && w->held == 48u);
  w->destroyed = true; /* what DestroyStorage proves before it returns them */
  assert(AdmissionG3TvbReturnLeases(p) && !w->held);
  close_world(w);
}

/* A broker with shorter runs, and one without. */
static void growth_short_runs(void) {
  static const unsigned pages[6] = {0u, 8u, 15u, 16u, 20u, 47u};
  for (unsigned n = 0; n < 6u; ++n) {
    struct world *off = open_growth(0), *on = open_growth(1);
    off->state.Client.RunPages = on->state.Client.RunPages = pages[n];
    grow(off, 400u); grow(on, 400u);
    assert(on->process[0].PrivateManager.Blocks == 300u);
    same_growth(off, on);
    release(off); release(on);
    close_world(off); close_world(on);
  }
}

#ifdef APPLE_AGX_NATIVE_STAGING
static void native_staging(void) {
  struct world *w = open_world(true, false);
  static struct op o;
  unsigned i;
  memset(&o, 0, sizeof(o));
  o.update.NumPageTableEntries = 64u;
  o.update.pPageTableEntries = o.pte;
  for (i = 0; i < 64u; ++i) {
    o.pte[i].Valid = 1u;
    o.pte[i].PageAddress = (SYSTEM_BASE >> 12) + i;
  }
  native_binding_value = &o;
  assert(apply(w, &o) == 0);
  native_binding_value = NULL;
  assert(!w->runs && w->state.Omitted == 15u);
  for (i = 0; i < 16u; ++i)
    assert(!AppleAgxGpuvaG3GraphLeaf(&w->process[0].Graph, P_L2, i) == (i != 0u));
  close_world(w);
}
#endif

int main(void) {
  full_runs();
  tlb_failure(1u, false);
  tlb_failure(2u, false);
  tlb_failure(1u, true);
  tlb_failure(2u, true);
  first_page(false);
  first_page(true);
  large_then_small(false);
  large_then_small(true);
  leaf_buffer_memory();
  old_broker_sequence();
  growth_whole();
  growth_no_memory();
  growth_refused_page();
  growth_lost_run();
  growth_short_runs();
#ifdef APPLE_AGX_NATIVE_STAGING
  native_staging();
#endif
  random_equivalence(1u, 1500u);
  random_equivalence(20261223u, 1500u);
  leaf_buffer_equivalence(3u, 1200u, true, false);
  leaf_buffer_equivalence(4u, 1200u, false, false);
  leaf_buffer_equivalence(5u, 1200u, true, true);
  puts("g3_broker_run_replay: PASS");
  return 0;
}
