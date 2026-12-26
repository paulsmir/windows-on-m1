/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * A slot that one process used goes back to the pool with its content. VidMm
 * may give another process a range that this process had before, without a
 * Fill, and the KMD may put that slot behind it: the second process then reads
 * the first one's data. Every granule must read as zero when it is committed,
 * whoever clears it, and the clearing worker must never touch a live one.
 * The real commit, release, clearing and worker code of pool_windows.c runs on
 * real aliases: one file is the memory, the window is a second mapping of it. */
#define _DARWIN_C_SOURCE
#include "render_pool_demand.h"
#include "render_pool_slab.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef unsigned long long ULONGLONG;
typedef unsigned int ULONG;
typedef void VOID, *PVOID;
typedef int BOOLEAN;
typedef unsigned char UCHAR, *PUCHAR;
typedef size_t SIZE_T;
typedef unsigned long long PFN_NUMBER;
typedef struct { long long QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define G ADMISSION_POOL_DEMAND_GRANULE
#define PAGE_SHIFT 12
#define PAGE_SIZE 4096u
#define N 256u      /* granules of the window */
#define SLABS 32u
#define SLAB_BYTES (32ull * G)
#define ADMISSION_POOL_MAX_RUN 1024ull
#define NormalPagePriority 0
#define MdlMappingNoExecute 0
#define KernelMode 0
#define MmWriteCombined 0
#define RtlZeroMemory(p, n) (cleared_bytes += (n), memset(p, 0, n))
#define KeMemoryBarrier() ((void)0)
enum { AGX_POOL_WINDOW_CMD_MAP_AT = 3, AGX_POOL_WINDOW_CMD_UNMAP_RANGE = 4 };
enum { AgxPoolWindowOk = 0, AgxPoolWindowPage = 4, AgxPoolWindowBusy = 6 };

typedef struct { ULONGLONG Offset; ULONG Bytes; PFN_NUMBER Pfn[512]; } MDL, *PMDL;
struct _RUNTIME;
typedef struct { struct _RUNTIME *PoolDemand; void *PoolCpu; int PoolLeaks; } ADMISSION_CONTEXT;
typedef struct _RUNTIME {
  ADMISSION_CONTEXT *Context;
  ADMISSION_POOL_DEMAND Demand;
  ADMISSION_POOL_SLABS Slabs;
  ADMISSION_POOL_SLAB *SlabOf[N], *RunSlab[1024];
  UCHAR SlotOf[N], RunZero[1024];
  unsigned int RunSlot[1024];
  ULONGLONG CommitUs, CommitUsMax, ReleaseUs, ReleaseUsMax;
  ULONGLONG CommitZeroGranules, CommitZeroUs;
  ULONGLONG AheadZeroGranules, AheadZeroUs, AheadZeroUsMax, AheadZeroFailures;
  ULONG LastWindowResult;
  int Stopping;
  BOOLEAN StageExact;
} ADMISSION_POOL_RUNTIME;

static ADMISSION_POOL_RUNTIME pool;
static ADMISSION_CONTEXT context;
static ADMISSION_POOL_GRANULE granules[N];
static ULONGLONG candidates[N];
static unsigned char *memory, *window, slab_used[SLABS];
static int fd, locked, fail_mapping, fail_map_at, gaps, stop_after;
static ULONGLONG cleared_bytes;

static LARGE_INTEGER KeQueryPerformanceCounter(void *f) {
  LARGE_INTEGER v = {0};
  (void)f;
  return v;
}
static ULONGLONG AdmissionPoolElapsedUs(LARGE_INTEGER s) { (void)s; return 1; }
static int InterlockedIncrement(int *p) { return ++*p; }
static int InterlockedCompareExchange(int *p, int v, int e) {
  int old = *p;
  if (old == e) *p = v;
  return old;
}
static ADMISSION_POOL_DEMAND *AdmissionMemoryPoolLock(ADMISSION_CONTEXT *c) {
  assert(!locked++);
  return &c->PoolDemand->Demand;
}
static int holds; /* lock holds of the worker since the last gap */
static void AdmissionMemoryPoolUnlock(ADMISSION_CONTEXT *c) {
  (void)c;
  assert(locked-- == 1);
  assert(++holds == 1); /* never twice without a gap for the others */
  if (stop_after && --stop_after == 0) c->PoolDemand->Stopping = 1;
}
static void KeStallExecutionProcessor(ULONG us) {
  assert(!locked && us && us <= 50 && !context.PoolDemand->Stopping);
  ++gaps;
  holds = 0;
}

static ULONG AdmissionPoolWindowRange(ADMISSION_CONTEXT *c, ULONG cmd, ULONGLONG at,
                                      ULONGLONG pa, ULONGLONG bytes) {
  void *p;
  (void)c;
  assert(!(at % G) && !(bytes % G) && at + bytes <= N * G);
  if (cmd == AGX_POOL_WINDOW_CMD_MAP_AT) {
    if (fail_map_at && --fail_map_at == 0) return AgxPoolWindowPage;
    p = mmap(window + at, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)pa);
  } else {
    p = mmap(window + at, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
  }
  assert(p == window + at);
  return AgxPoolWindowOk;
}

static void *MmGetMdlVirtualAddress(PMDL m) { return memory + m->Offset; }
static PFN_NUMBER *MmGetMdlPfnArray(PMDL m) { return m->Pfn; }
static PMDL IoAllocateMdl(void *base, ULONG bytes, int a, int b, void *c) {
  PMDL m = calloc(1, sizeof(*m));
  (void)a; (void)b; (void)c;
  assert(m);
  m->Offset = (ULONGLONG)((unsigned char *)base - memory);
  m->Bytes = bytes;
  return m;
}
static void IoBuildPartialMdl(PMDL source, PMDL part, void *base, ULONG bytes) {
  ULONGLONG first = ((ULONGLONG)((unsigned char *)base - memory) - source->Offset) / PAGE_SIZE;
  for (ULONG i = 0; i < bytes / PAGE_SIZE; ++i) part->Pfn[i] = source->Pfn[first + i];
}
static void IoFreeMdl(PMDL m) { free(m); }
static void *MmMapLockedPagesSpecifyCache(PMDL m, int a, int b, void *c, int d, int e) {
  (void)a; (void)b; (void)c; (void)d; (void)e;
  return fail_mapping ? NULL : memory + (m->Pfn[0] << PAGE_SHIFT);
}
static void MmUnmapLockedPages(void *p, PMDL m) { (void)p; (void)m; }

#include "pool_zero.inc"

static void Worker(void) {
  holds = 0;
  AdmissionPoolCleanAhead(&pool);
}

static ADMISSION_POOL_SLAB *NewSlab(void *c) {
  ADMISSION_POOL_SLAB *s;
  PMDL m;
  unsigned i;
  (void)c;
  for (i = 0; i < SLABS && slab_used[i]; ++i) {}
  if (i == SLABS) return NULL;
  slab_used[i] = 1;
  s = calloc(1, sizeof(*s));
  m = calloc(1, sizeof(*m));
  assert(s && m);
  m->Offset = i * SLAB_BYTES;
  m->Bytes = (ULONG)SLAB_BYTES;
  for (unsigned p = 0; p < 512; ++p) m->Pfn[p] = (m->Offset >> PAGE_SHIFT) + p;
  for (unsigned k = 0; k < 32; ++k) s->Pa[k] = m->Offset + k * G;
  s->Handle = m;
  memset(memory + m->Offset, 0, SLAB_BYTES); /* Windows gives zeroed pages */
  return s;
}
static void FreeSlab(void *c, ADMISSION_POOL_SLAB *s) {
  (void)c;
  slab_used[((PMDL)s->Handle)->Offset / SLAB_BYTES] = 0;
  free(s->Handle);
  free(s);
}

static void Reset(void) {
  ADMISSION_POOL_DEMAND_OPS ops = {&pool, AdmissionPoolCommitRun, AdmissionPoolReleaseGranule};
  AdmissionPoolSlabDrain(&pool.Slabs);
  assert(mmap(window, N * G, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == window);
  memset(&pool, 0, sizeof(pool));
  memset(granules, 0, sizeof(granules));
  assert(AdmissionPoolDemandInit(&pool.Demand, granules, candidates, N, &ops));
  context.PoolDemand = &pool;
  context.PoolCpu = window;
  pool.Context = &context;
  pool.Slabs.Context = &pool;
  pool.Slabs.NewSlab = NewSlab;
  pool.Slabs.FreeSlab = FreeSlab;
  pool.Slabs.SpareLimit = SLABS;
  pool.Slabs.ReserveCap = N;
  pool.Slabs.PrivateCap = 64;
  cleared_bytes = 0;
  gaps = holds = stop_after = 0;
  fail_mapping = fail_map_at = 0;
}

static int Holds(ULONGLONG first, ULONGLONG count, unsigned char v) {
  const unsigned char *p = window + first * G;
  return p[0] == v && !memcmp(p, p + 1, count * G - 1);
}
static void Write(ULONGLONG first, ULONGLONG count, unsigned char v) {
  memset(window + first * G, v, count * G);
}
static void Place(ADMISSION_POOL_PLACEMENT *p, ULONGLONG first, ULONGLONG count) {
  assert(AdmissionPoolDemandPlace(&pool.Demand, p, first * G, count * G) == AdmissionPoolPlaced);
}
static void End(ADMISSION_POOL_PLACEMENT *p) {
  ++locked;
  AdmissionPoolDemandUnplace(&pool.Demand, p);
  (void)AdmissionPoolDemandReclaim(&pool.Demand);
  --locked;
}
static unsigned long long Dirty(void) {
  unsigned long long n = 0;
  for (ADMISSION_POOL_SLAB *s = pool.Slabs.List; s; s = s->Next)
    n += (unsigned)__builtin_popcount(s->FreeMask & ~s->CleanMask);
  return n;
}

/* The reviewer's case, with and without a worker wake in between. */
static void test_other_process_reads_zero(int worker, int mapping_fails) {
  ADMISSION_POOL_PLACEMENT p1 = {0}, p2 = {0};
  ULONGLONG before;
  Reset();
  Place(&p1, 0, 4);
  assert(pool.CommitZeroGranules == 0 && cleared_bytes == 0); /* new pages cost nothing */
  End(&p1);
  Place(&p2, 100, 32); /* 28 new slots and the four that p1 used */
  before = pool.CommitZeroGranules;
  assert(before == 4 && Holds(100, 32, 0));
  Write(100, 32, 0xa5);
  End(&p2);
  assert(pool.Slabs.DirtyFree == Dirty() && Dirty() == 32);
  fail_mapping = mapping_fails;
  if (worker) Worker();
  Place(&p1, 0, 4); /* its own old address, no Fill */
  assert(Holds(0, 4, 0));
  if (worker && !mapping_fails)
    assert(pool.CommitZeroGranules == before && pool.AheadZeroGranules == 32 && Dirty() == 0);
  else
    assert(pool.CommitZeroGranules == before + 4 && pool.AheadZeroGranules == 0 &&
           pool.AheadZeroFailures == (mapping_fails ? 1u : 0u));
  End(&p1);
}

/* A commit that the window refuses half way leaves nothing readable behind. */
static void test_refused_commit(void) {
  ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
  Reset();
  Place(&a, 0, 40);
  Write(0, 40, 0x11);
  End(&a);
  fail_map_at = 2;
  assert(AdmissionPoolDemandPlace(&pool.Demand, &b, 0, 40 * G) == AdmissionPoolPlaceNoMemory);
  assert(pool.Slabs.DirtyFree == Dirty());
  fail_map_at = 0;
  Place(&b, 0, 40);
  assert(Holds(0, 40, 0));
  End(&b);
}

/* Any order of use, worker wakes, lost slabs and leases. */
static void test_random(unsigned seed) {
  ADMISSION_POOL_PLACEMENT own[16] = {{0}};
  ADMISSION_POOL_PRIVATE lease[8] = {{0}};
  unsigned long long r = seed * 0x9e3779b97f4a7c15ull + 1;
  Reset();
  for (unsigned step = 0; step < 300; ++step) {
    r ^= r << 13; r ^= r >> 7; r ^= r << 17;
    unsigned i = (r >> 20) & 15u, what = (r >> 30) % 10u, n = 1u + (r >> 40) % 16u;
    if (what < 6) {
      if (own[i].Bytes) {
        assert(Holds(own[i].Base / G, own[i].Bytes / G, (unsigned char)(i + 1)));
        End(&own[i]);
      } else {
        Place(&own[i], i * 16u, n);
        assert(Holds(i * 16u, n, 0));
        Write(i * 16u, n, (unsigned char)(i + 1));
      }
    } else if (what < 8) {
      fail_mapping = (r >> 50) % 4u == 0;
      Worker();
    } else if (what == 8) {
      ADMISSION_POOL_PRIVATE *l = &lease[i & 7u];
      if (l->Slab) {
        memset(memory + l->Slab->Pa[l->Slot], 0xee, G);
        assert(AdmissionPoolSlabGivePrivate(&pool.Slabs, l));
      } else if (AdmissionPoolSlabTakePrivate(&pool.Slabs, l) && l->Zero) {
        const unsigned char *p = memory + l->Slab->Pa[l->Slot];
        assert(!p[0] && !memcmp(p, p + 1, G - 1));
        l->Zero = 0;
      }
    } else {
      pool.Slabs.SpareLimit = 0; /* the pressure trim */
      AdmissionPoolSlabUnreserve(&pool.Slabs, 0);
      pool.Slabs.SpareLimit = SLABS;
    }
    assert(pool.Slabs.DirtyFree == Dirty());
  }
  for (unsigned i = 0; i < 16; ++i)
    if (own[i].Bytes) {
      assert(Holds(own[i].Base / G, own[i].Bytes / G, (unsigned char)(i + 1)));
      End(&own[i]);
    }
  for (unsigned i = 0; i < 8; ++i)
    if (lease[i].Slab) assert(AdmissionPoolSlabGivePrivate(&pool.Slabs, &lease[i]));
}

/* The worker gives the lock up after each short run and ends at Stop. */
static void test_worker_bounds(void) {
  ADMISSION_POOL_PLACEMENT a = {0};
  Reset();
  Place(&a, 0, 64);
  Write(0, 64, 1);
  End(&a);
  pool.Stopping = 1;
  Worker();
  assert(pool.AheadZeroGranules == 0 && Dirty() == 64);
  /* Stop arrives during a run: no gap and no other run after it. */
  pool.Stopping = 0;
  stop_after = 2;
  Worker();
  assert(pool.AheadZeroGranules == 2 * ADMISSION_POOL_CLEAN_RUN && gaps == 1);
  pool.Stopping = 0;
  Worker();
  assert(Dirty() == 0 && pool.AheadZeroGranules == 64 &&
         pool.AheadZeroUs == 64 / ADMISSION_POOL_CLEAN_RUN && pool.StageExact);
}

int main(void) {
  FILE *f = tmpfile();
  assert(f);
  fd = fileno(f);
  assert(!ftruncate(fd, SLABS * SLAB_BYTES));
  memory = mmap(NULL, SLABS * SLAB_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  window = mmap(NULL, N * G, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(memory != MAP_FAILED && window != MAP_FAILED);
  test_other_process_reads_zero(0, 0);
  test_other_process_reads_zero(1, 0);
  test_other_process_reads_zero(1, 1);
  test_refused_commit();
  test_worker_bounds();
  for (unsigned seed = 1; seed <= 6; ++seed) test_random(seed);
  Reset();
  return 0;
}
