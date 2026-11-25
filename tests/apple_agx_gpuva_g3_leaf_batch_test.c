/* LB: AppleAgxGpuvaG3GraphPublishLeafBatch + the v5 client batch call against
 * a fake broker that models one owner's grants and leaves, the per-leaf
 * commands (REGISTER_BACKING / REGISTER_SHARED_BACKING / UPDATE_LEAF /
 * REVOKE_BACKING) and the draft MAP_LEAVES / UNMAP_LEAVES contract
 * (investigation/analysis/GPUVA-V5-BATCH-DESIGN.md): the per-entry validation
 * table below, all or nothing.  The m1n1 broker implements the real checks; this
 * model pins what the KMD side sends and how it books the answer. */
#include "apple_agx_gpuva_g3_graph.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGES 256u
#define BASE 0x40000000ULL
#define ROOT 0x10000000ULL
#define L1 0x10004000ULL
#define L2 0x10008000ULL

struct grant { unsigned long long gen; unsigned live, shared, refs; };
struct leaf { unsigned long long ipa; unsigned writable, cached; };
struct broker {
  struct grant grants[PAGES];
  struct leaf leaves[2048];
};
struct fixture {
  AGX_GPUVA_V5_REQUEST window;
  AGX_GPUVA_V5_RESPONSE response;
  unsigned char *mailbox;
  struct broker b;
  unsigned caps, max_entries, refuse_page, bad_applied, mailbox_attached;
  unsigned long long calls[32], tlbi;
};

static int page_of(unsigned long long ipa) {
  if (ipa < BASE || ipa >= BASE + PAGES * 0x4000ULL || (ipa & 0x3fffULL)) return -1;
  return (int)((ipa - BASE) / 0x4000ULL);
}

/* Per-leaf commands, today's broker semantics for one owner. */
static unsigned per_leaf(struct fixture *f, const AGX_GPUVA_V5_REQUEST *q) {
  struct broker *b = &f->b;
  int pg;
  switch (q->Command) {
  case AGX_GPUVA_V5_REGISTER_BACKING:
  case AGX_GPUVA_V5_REGISTER_SHARED_BACKING:
    if ((pg = page_of(q->AuxIpa)) < 0) return 1u;
    if (f->refuse_page == (unsigned)pg + 1u) return 7u; /* CAPACITY */
    if (b->grants[pg].live) return 4u;
    b->grants[pg] = (struct grant){q->AllocationGeneration, 1u,
        q->Command == AGX_GPUVA_V5_REGISTER_SHARED_BACKING, 0u};
    return 0u;
  case AGX_GPUVA_V5_REVOKE_BACKING:
    if ((pg = page_of(q->AuxIpa)) < 0 || !b->grants[pg].live ||
        b->grants[pg].gen != q->AllocationGeneration) return 2u;
    if (b->grants[pg].refs) return 3u;
    memset(&b->grants[pg], 0, sizeof(b->grants[pg]));
    return 0u;
  case AGX_GPUVA_V5_UPDATE_LEAF: {
    struct leaf *l;
    if (q->TableIpa != L2 || q->Index >= 2048u) return 1u;
    l = &b->leaves[q->Index];
    if (q->ValidMask == 15u) {
      if ((pg = page_of(q->LogicalIpa[0])) < 0 || !b->grants[pg].live ||
          b->grants[pg].gen != q->AllocationGeneration) return 4u;
      if (l->ipa) { --b->grants[page_of(l->ipa)].refs; ++f->tlbi; }
      l->ipa = q->LogicalIpa[0];
      l->writable = q->WritableMask ? 1u : 0u;
      l->cached = (q->Flags & AGX_GPUVA_V5_LEAF_PRIVATE_CACHED) ? 1u : 0u;
      ++b->grants[pg].refs;
    } else {
      if (l->ipa) { --b->grants[page_of(l->ipa)].refs; ++f->tlbi; }
      memset(l, 0, sizeof(*l));
    }
    return 0u;
  }
  default:
    return 0u; /* CREATE, tables, parents, jobs: accepted */
  }
}

/* The per-entry validation table of MAP_LEAVES / UNMAP_LEAVES. Every row is a
 * refusal before any store; the whole batch then applies nothing.
 *   envelope : N in 1..MaxEntries, Token == batch offset, TableIpa a live
 *              level-2 table of the owner                         INVALID 1
 *   entry    : Index < 2048, unique in the batch, Flags known      INVALID 1
 *   MAP      : Ipa 16-KiB aligned guest RAM                        INVALID 1
 *              REGISTER and the owner already holds the page       OWNERSHIP 4
 *              REGISTER and no capacity                            CAPACITY 7
 *              no REGISTER and no grant of that generation         OWNERSHIP 4
 *   UNMAP    : Ipa 0 and Flags only REVOKE_PREVIOUS; a leaf there  OWNERSHIP 4
 *   REVOKE_PREVIOUS: the previous page's grant has PreviousGeneration
 *                                                                  STALE 2
 *              and no leaf of the owner maps it after the batch    BUSY 3  */
static unsigned batch(struct fixture *f, const AGX_GPUVA_V5_REQUEST *q,
                      AGX_GPUVA_V5_RESPONSE *r) {
  AGX_GPUVA_V5_LEAF_ENTRY e[AGX_GPUVA_V5_LEAF_BATCH_CAPACITY];
  struct broker s;
  unsigned char seen[2048] = {0};
  int prevs[AGX_GPUVA_V5_LEAF_BATCH_CAPACITY];
  unsigned i, n = q->Index, changed = 0u;
  bool map = q->Command == AGX_GPUVA_V5_MAP_LEAVES;
  r->Reserved[1] = 0xffffffffULL;
  if (!f->mailbox_attached || !n || n > f->max_entries ||
      q->Token != AGX_GPUVA_V5_LEAF_BATCH_OFFSET || q->TableIpa != L2) return 1u;
  memcpy(e, f->mailbox + AGX_GPUVA_V5_LEAF_BATCH_OFFSET, n * sizeof(e[0])); /* snapshot */
  s = f->b;
  for (i = 0; i < n; ++i) {
    struct leaf *l;
    int pg = -1, prev = -1;
    unsigned st = 0u;
    if (e[i].Index >= 2048u || seen[e[i].Index] ||
        (e[i].Flags & ~AGX_GPUVA_V5_LEAF_ENTRY_FLAGS)) st = 1u;
    else seen[e[i].Index] = 1u;
    l = &s.leaves[e[i].Index < 2048u ? e[i].Index : 0];
    if (!st && l->ipa) prev = page_of(l->ipa);
    prevs[i] = prev;
    if (!st && map) {
      if ((pg = page_of(e[i].Ipa)) < 0) st = 1u;
      else if (e[i].Flags & AGX_GPUVA_V5_LEAF_REGISTER) {
        if (f->refuse_page == (unsigned)pg + 1u) st = 7u;
        else if (s.grants[pg].live) st = 4u;
        else s.grants[pg] = (struct grant){e[i].AllocationGeneration, 1u,
            (e[i].Flags & AGX_GPUVA_V5_LEAF_SHARED) ? 1u : 0u, 0u};
      } else if (!s.grants[pg].live || s.grants[pg].gen != e[i].AllocationGeneration)
        st = 4u;
    }
    if (!st && !map && (e[i].Ipa || !l->ipa ||
        (e[i].Flags & ~AGX_GPUVA_V5_LEAF_REVOKE_PREVIOUS))) st = 4u;
    if (!st) {
      if (prev >= 0) { --s.grants[prev].refs; ++changed; }
      if (map) {
        l->ipa = e[i].Ipa;
        l->writable = (e[i].Flags & AGX_GPUVA_V5_LEAF_WRITABLE) ? 1u : 0u;
        l->cached = (e[i].Flags & AGX_GPUVA_V5_LEAF_ENTRY_PRIVATE_CACHED) ? 1u : 0u;
        ++s.grants[pg].refs;
      } else memset(l, 0, sizeof(*l));
    }
    if (!st && (e[i].Flags & AGX_GPUVA_V5_LEAF_REVOKE_PREVIOUS) &&
        (prev < 0 || !s.grants[prev].live ||
         s.grants[prev].gen != e[i].PreviousGeneration)) st = 2u;
    if (st) { r->Reserved[1] = i; return st; }
  }
  /* Revocations after every store and the invalidate. */
  for (i = 0; i < n; ++i)
    if (e[i].Flags & AGX_GPUVA_V5_LEAF_REVOKE_PREVIOUS) {
      int prev = prevs[i];
      if (s.grants[prev].refs) { r->Reserved[1] = i; return 3u; }
      memset(&s.grants[prev], 0, sizeof(s.grants[prev]));
    }
  f->b = s;
  /* One invalidate per batch, always (m1n1 line 2026-11-25: skipping it for
   * invalid -> valid is EXP2261's separate variable, not part of batching). */
  (void)changed;
  ++f->tlbi;
  r->Token = 1u;
  r->Reserved[0] = f->bad_applied ? n - 1u : n;
  return 0u;
}

static void execute(struct fixture *f, const AGX_GPUVA_V5_REQUEST *q,
                    AGX_GPUVA_V5_RESPONSE *r) {
  memset(r, 0, sizeof(*r));
  r->Receipt = q->Sequence;
  r->Epoch = 7u;
  if (q->Command < 32u) ++f->calls[q->Command];
  if (q->Command == AGX_GPUVA_V5_ATTACH_MAILBOX) {
    f->mailbox_attached = q->AuxIpa != 0;
    return;
  }
  if (q->Command == AGX_GPUVA_V5_QUERY_CAPS) {
    if (!f->caps) { r->Status = 1u; return; } /* old broker: unknown command */
    r->Reserved[0] = f->caps;
    r->Token = f->max_entries;
    return;
  }
  if (q->Command == AGX_GPUVA_V5_MAP_LEAVES || q->Command == AGX_GPUVA_V5_UNMAP_LEAVES) {
    if (!(f->caps & AGX_GPUVA_V5_CAP_LEAF_BATCH)) { r->Status = 1u; return; }
    r->Status = batch(f, q, r);
    return;
  }
  r->Status = per_leaf(f, q);
}

static bool write64(void *o, unsigned off, unsigned long long v) {
  struct fixture *f = o;
  if (off < AGX_GPUVA_V5_OFFSET || off + 8u > AGX_GPUVA_V5_OFFSET + sizeof(f->window)) return false;
  memcpy((unsigned char *)&f->window + off - AGX_GPUVA_V5_OFFSET, &v, 8);
  return true;
}
static bool write32(void *o, unsigned off, unsigned v) {
  struct fixture *f = o;
  AGX_GPUVA_V5_REQUEST q;
  if (off != AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL) return false;
  if (v == AGX_GPUVA_V5_DOORBELL_WINDOW) q = f->window;
  else if (v == AGX_GPUVA_V5_DOORBELL_MAILBOX && f->mailbox_attached) memcpy(&q, f->mailbox, sizeof(q));
  else return false;
  execute(f, &q, &f->response);
  if (v == AGX_GPUVA_V5_DOORBELL_MAILBOX)
    memcpy(f->mailbox + AGX_GPUVA_V5_MAILBOX_RESPONSE, &f->response, sizeof(f->response));
  return true;
}
static bool read64(void *o, unsigned off, unsigned long long *v) {
  struct fixture *f = o;
  unsigned base = AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET;
  if (off < base || off + 8u > base + sizeof(f->response)) return false;
  memcpy(v, (unsigned char *)&f->response + off - base, 8);
  return true;
}
static void barrier(void *o) { (void)o; }
static void *allocate(void *o, unsigned long long n) { (void)o; return malloc((size_t)n); }
static void release(void *o, void *p) { (void)o; free(p); }

struct world {
  struct fixture f;
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  APPLE_AGX_GPUVA_G3_REGISTRY registry;
};

static struct world *world_new(unsigned caps, unsigned max_entries,
                               unsigned long long shared_generation) {
  struct world *w = calloc(1, sizeof(*w));
  APPLE_AGX_GPUVA_V5_IO io = {&w->f, write64, read64, write32, barrier, 0};
  w->f.mailbox = calloc(1, AGX_GPUVA_V5_MAILBOX_BYTES);
  w->f.caps = caps;
  w->f.max_entries = max_entries;
  assert(AppleAgxGpuvaV5ClientInit(&w->client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&w->graph, &w->client, 1u, 1u, allocate, release, 0));
  w->graph.Registry = &w->registry;
  w->graph.SharedBackingGeneration = shared_generation;
  assert(AppleAgxGpuvaG3GraphCreate(&w->graph, ROOT, false));   /* discovers the epoch */
  assert(AppleAgxGpuvaV5ClientAttachMailbox(&w->client, w->f.mailbox, 0x7ff00000ULL));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&w->graph, L1, 1u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&w->graph, ROOT, 0u, L1));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&w->graph, L2, 2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&w->graph, L1, 0u, L2));
  w->graph.LeafBatch = AppleAgxGpuvaV5ClientLeafBatchMax(&w->client);
  for (unsigned i = 0; i < PAGES; ++i)    /* VidMm references for system pages */
    assert(AppleAgxGpuvaG3MappingAcquire(&w->graph, BASE + i * 0x4000ULL));
  memset(w->f.calls, 0, sizeof(w->f.calls));
  return w;
}

static void world_free(struct world *w) {
  for (unsigned i = 0; i < PAGES; ++i)
    AppleAgxGpuvaG3MappingRelease(&w->graph, BASE + i * 0x4000ULL);
  (void)AppleAgxGpuvaG3GraphDestroy(&w->graph);
  free(w->f.mailbox);
  free(w);
}

/* The KMD's loop: the batch path first, then TryLeafBackingEx from where it
 * stopped (an unavailable system grant is retired to a clear, as the KMD does). */
static unsigned apply(struct world *w, const APPLE_AGX_GPUVA_G3_LEAF_UPDATE *u,
                      unsigned n, bool batched) {
  unsigned done = batched ? AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, u, n) : 0u;
  for (unsigned i = done; i < n; ++i) {
    bool unavailable = false;
    if (!AppleAgxGpuvaG3GraphTryLeafBackingEx(&w->graph, L2, u[i].Index, u[i].GuestIpa,
            u[i].Writable != 0u, u[i].Kind, &unavailable, u[i].GpuPrivate != 0u)) {
      if (!unavailable) return i;
      assert(AppleAgxGpuvaG3GraphUpdateLeafBacking(&w->graph, L2, u[i].Index, 0ULL,
                                                   false, AppleAgxGpuvaG3SystemBacking));
    }
  }
  return n;
}

static void same_state(struct world *a, struct world *b) {
  assert(!memcmp(&a->f.b, &b->f.b, sizeof(a->f.b)));
  assert(a->graph.Uncertain == b->graph.Uncertain);
  assert(a->graph.RetainedLocal == b->graph.RetainedLocal);
  assert(a->graph.MappingGeneration == b->graph.MappingGeneration);
  for (unsigned i = 0; i < 2048u; ++i) {
    const APPLE_AGX_GPUVA_G3_NODE *x = AppleAgxGpuvaG3GraphLeaf(&a->graph, L2, i);
    const APPLE_AGX_GPUVA_G3_NODE *y = AppleAgxGpuvaG3GraphLeaf(&b->graph, L2, i);
    assert(!x == !y);
    if (x) assert(x->AuxIpa == y->AuxIpa && x->Writable == y->Writable &&
                  x->Kind == y->Kind && x->Generation == y->Generation);
  }
  {
    unsigned na = 0, nb = 0;
    const APPLE_AGX_GPUVA_G3_NODE *k;
    for (k = a->graph.Backings; k; k = k->Next) ++na;
    for (k = b->graph.Backings; k; k = k->Next) ++nb;
    assert(na == nb);
  }
}

static unsigned long long leaf_calls(const struct world *w) {
  return w->f.calls[AGX_GPUVA_V5_UPDATE_LEAF] + w->f.calls[AGX_GPUVA_V5_REGISTER_BACKING] +
         w->f.calls[AGX_GPUVA_V5_REGISTER_SHARED_BACKING] +
         w->f.calls[AGX_GPUVA_V5_REVOKE_BACKING] + w->f.calls[AGX_GPUVA_V5_MAP_LEAVES] +
         w->f.calls[AGX_GPUVA_V5_UNMAP_LEAVES];
}

#define U(i, ipa, wr, kind) ((APPLE_AGX_GPUVA_G3_LEAF_UPDATE){(ipa), (i), (wr), 0u, (kind)})
static const APPLE_AGX_GPUVA_G3_BACKING_KIND K[3] = {
    AppleAgxGpuvaG3LocalBacking, AppleAgxGpuvaG3SystemBacking, AppleAgxGpuvaG3PrivateBacking};

/* One sequence of UpdatePageTable spans: map, remap to another page, writable
 * change, the same page at two leaves, unmap, remap after unmap. */
static void run_sequence(struct world *w, bool batched, unsigned kind) {
  APPLE_AGX_GPUVA_G3_LEAF_UPDATE u[300];
  unsigned i;
  for (i = 0; i < 200u; ++i) u[i] = U(i, BASE + i * 0x4000ULL, i & 1u, K[kind]);
  assert(apply(w, u, 200u, batched) == 200u);
  /* Swap two pages in one span (an old page is another entry's new one), then
   * map a leaf onto the page another entry just left: both split the batch
   * instead of planning a revoke the broker must refuse. */
  u[0] = U(0u, BASE + 1u * 0x4000ULL, 1u, K[kind]);
  u[1] = U(1u, BASE + 0u * 0x4000ULL, 1u, K[kind]);
  assert(apply(w, u, 2u, batched) == 2u);
  u[0] = U(2u, BASE + 250u * 0x4000ULL, 1u, K[kind]);
  u[1] = U(3u, BASE + 2u * 0x4000ULL, 1u, K[kind]);
  assert(apply(w, u, 2u, batched) == 2u);
  for (i = 0; i < 100u; ++i) u[i] = U(i, BASE + (200u + (i % 50u)) * 0x4000ULL, 1u, K[kind]);
  assert(apply(w, u, 100u, batched) == 100u);            /* remaps; pages 200.. twice */
  for (i = 0; i < 100u; ++i) u[i] = U(i, BASE + (100u + i) * 0x4000ULL, 0u, K[kind]);
  assert(apply(w, u, 100u, batched) == 100u);            /* both sharers of a page leave it */
  for (i = 0; i < 60u; ++i) u[i] = U(100u + i, BASE + (100u + i) * 0x4000ULL, 0u, K[kind]);
  assert(apply(w, u, 60u, batched) == 60u);             /* writable flips + no-ops */
  for (i = 0; i < 150u; ++i) u[i] = U(50u + i, 0ULL, 0u, K[kind]);
  assert(apply(w, u, 150u, batched) == 150u);           /* unmaps (some already empty) */
  for (i = 0; i < 120u; ++i) u[i] = U(i * 3u, (i % 2u) ? 0ULL : BASE + i * 0x4000ULL, 1u, K[kind]);
  assert(apply(w, u, 120u, batched) == 120u);           /* mixed map / unmap */
}

static void equivalence(void) {
  for (unsigned kind = 0; kind < 3u; ++kind)
    for (unsigned shared = 0; shared < 2u; ++shared)
      for (unsigned max = 1u; max <= 256u; max *= 16u) {
        unsigned long long gen = shared && kind != 2u ? 99u : 0u;
        struct world *a = world_new(0u, 0u, gen);
        struct world *b = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, max, gen);
        assert(a->graph.LeafBatch == 0u && b->graph.LeafBatch == max);
        run_sequence(a, false, kind);
        run_sequence(b, true, kind);
        same_state(a, b);
        assert(!b->graph.Uncertain && b->graph.LeafBatchRefusals == 0u);
        /* Mixed map/unmap spans split batches (two commands in the draft ABI). */
        if (max >= 16u) assert(leaf_calls(b) * 2u < leaf_calls(a));
        assert(b->f.calls[AGX_GPUVA_V5_UPDATE_LEAF] == 0u);
        world_free(a);
        world_free(b);
      }
}

/* A refused entry in the middle: nothing of that batch applied, the graph
 * unchanged by it, the caller's per-leaf path reports the refusal itself. */
static void refusal_is_atomic(void) {
  struct world *a = world_new(0u, 0u, 0u);
  struct world *b = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, 64u, 0u);
  struct broker before;
  APPLE_AGX_GPUVA_G3_LEAF_UPDATE u[40];
  unsigned long long generation;
  unsigned i;
  for (i = 0; i < 40u; ++i) u[i] = U(i, BASE + i * 0x4000ULL, 1u, AppleAgxGpuvaG3SystemBacking);
  a->f.refuse_page = b->f.refuse_page = 21u;                     /* page 20 */
  before = b->f.b;
  generation = b->graph.MappingGeneration;
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&b->graph, L2, u, 40u) == 0u);
  assert(!memcmp(&before, &b->f.b, sizeof(before)));
  assert(b->graph.MappingGeneration == generation && b->graph.Backings == 0);
  assert(b->graph.LeafBatchRefusals == 1u && !b->graph.Uncertain && b->graph.LastStatus == 7u);
  for (i = 0; i < 2048u; ++i) assert(!AppleAgxGpuvaG3GraphLeaf(&b->graph, L2, i));
  assert(apply(b, u, 40u, false) == 40u && apply(a, u, 40u, false) == 40u);
  same_state(a, b);
  assert(!AppleAgxGpuvaG3GraphLeaf(&b->graph, L2, 20u));        /* unavailable -> clear */
  world_free(a);
  world_free(b);
}

static void old_broker_and_guards(void) {
  struct world *w = world_new(0u, 0u, 0u);                       /* QUERY_CAPS refused */
  APPLE_AGX_GPUVA_G3_LEAF_UPDATE u = U(0u, BASE, 1u, AppleAgxGpuvaG3LocalBacking);
  AGX_GPUVA_V5_LEAF_ENTRY e[2] = {{0}};
  AGX_GPUVA_V5_REQUEST q = {0};
  AGX_GPUVA_V5_RESPONSE r;
  assert(w->graph.LeafBatch == 0u);
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, &u, 1u) == 0u);
  assert(w->f.calls[AGX_GPUVA_V5_MAP_LEAVES] == 0u);
  w->graph.LeafBatch = 8u;                                       /* forced on an old broker */
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, &u, 1u) == 0u);
  assert(w->graph.LeafBatchRefusals == 1u && !w->graph.Uncertain);
  assert(apply(w, &u, 1u, false) == 1u);                         /* per-leaf still works */
  w->graph.JobInFlight = 1u;
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, &u, 1u) == 0u);
  w->graph.JobInFlight = 0u;
  q.Command = AGX_GPUVA_V5_UPDATE_LEAF;
  assert(!AppleAgxGpuvaV5ClientCallLeafBatch(&w->client, &q, e, 1u, &r));
  q.Command = AGX_GPUVA_V5_MAP_LEAVES;
  assert(!AppleAgxGpuvaV5ClientCallLeafBatch(&w->client, &q, e, 0u, &r));
  assert(!AppleAgxGpuvaV5ClientCallLeafBatch(&w->client, &q, e,
                                             AGX_GPUVA_V5_LEAF_BATCH_CAPACITY + 1u, &r));
  {
    volatile unsigned char *mb = w->client.Mailbox;
    w->client.Mailbox = 0;                                       /* window path: no batch */
    assert(!AppleAgxGpuvaV5ClientCallLeafBatch(&w->client, &q, e, 1u, &r));
    assert(AppleAgxGpuvaV5ClientLeafBatchMax(&w->client) == 0u);
    w->client.Mailbox = mb;
  }
  world_free(w);
  w = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, AGX_GPUVA_V5_LEAF_BATCH_CAPACITY + 1u, 0u);
  assert(w->graph.LeafBatch == 0u);                              /* out-of-range MaxEntries */
  world_free(w);
  assert(AGX_GPUVA_V5_LEAF_BATCH_CAPACITY == 504u && sizeof(AGX_GPUVA_V5_LEAF_ENTRY) == 32u);
}

/* A success that does not report every entry applied is not trusted. */
static void bad_answer_is_uncertain(void) {
  struct world *w = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, 16u, 0u);
  APPLE_AGX_GPUVA_G3_LEAF_UPDATE u[4];
  for (unsigned i = 0; i < 4u; ++i) u[i] = U(i, BASE + i * 0x4000ULL, 1u, AppleAgxGpuvaG3LocalBacking);
  w->f.bad_applied = 1u;
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, u, 4u) == 0u);
  assert(w->graph.Uncertain && w->graph.Backings == 0);
  world_free(w);
}

/* Entries land at the batch offset of the mailbox, the request names them. */
static void wire_layout(void) {
  struct world *w = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, 8u, 0u);
  APPLE_AGX_GPUVA_G3_LEAF_UPDATE u[3];
  const AGX_GPUVA_V5_LEAF_ENTRY *e =
      (const AGX_GPUVA_V5_LEAF_ENTRY *)(w->f.mailbox + AGX_GPUVA_V5_LEAF_BATCH_OFFSET);
  const AGX_GPUVA_V5_REQUEST *q = (const AGX_GPUVA_V5_REQUEST *)w->f.mailbox;
  for (unsigned i = 0; i < 3u; ++i) u[i] = U(7u + i, BASE + i * 0x4000ULL, i == 1u, AppleAgxGpuvaG3PrivateBacking);
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, u, 3u) == 3u);
  assert(q->Command == AGX_GPUVA_V5_MAP_LEAVES && q->Index == 3u && q->TableIpa == L2 &&
         q->Token == AGX_GPUVA_V5_LEAF_BATCH_OFFSET && q->ProcessId == 1u);
  for (unsigned i = 0; i < 3u; ++i) {
    assert(e[i].Index == 7u + i && e[i].Ipa == BASE + i * 0x4000ULL && e[i].AllocationGeneration);
    assert(e[i].Flags == (AGX_GPUVA_V5_LEAF_REGISTER | (i == 1u ? AGX_GPUVA_V5_LEAF_WRITABLE : 0u)));
  }
  assert(w->f.calls[AGX_GPUVA_V5_MAP_LEAVES] == 1u && w->f.tlbi == 1u); /* one per batch */
  for (unsigned i = 0; i < 3u; ++i) u[i].GuestIpa = 0ULL;
  assert(AppleAgxGpuvaG3GraphPublishLeafBatch(&w->graph, L2, u, 3u) == 3u);
  assert(q->Command == AGX_GPUVA_V5_UNMAP_LEAVES && w->f.tlbi == 2u);
  for (unsigned i = 0; i < 3u; ++i)
    assert(e[i].Ipa == 0u && e[i].Flags == AGX_GPUVA_V5_LEAF_REVOKE_PREVIOUS &&
           e[i].PreviousGeneration);
  assert(w->graph.Backings == 0 && w->graph.LeafBatchEntries == 6u);
  world_free(w);
}

/* A full table span, as VidMm's UpdatePageTable over one allocation. */
static void full_table_counts(void) {
  struct world *a = world_new(0u, 0u, 0u);
  struct world *b = world_new((unsigned)AGX_GPUVA_V5_CAP_LEAF_BATCH, 256u, 0u);
  static APPLE_AGX_GPUVA_G3_LEAF_UPDATE u[2048];
  for (unsigned i = 0; i < 2048u; ++i)
    u[i] = U(i, BASE + (i % PAGES) * 0x4000ULL, 1u, AppleAgxGpuvaG3LocalBacking);
  unsigned long long g0 = b->graph.MappingGeneration;
  for (unsigned i = 0; i < PAGES; ++i) u[i].Index = i;        /* first PAGES leaves */
  assert(apply(a, u, PAGES, false) == PAGES && apply(b, u, PAGES, true) == PAGES);
  assert(b->graph.MappingGeneration == g0 + PAGES);             /* one per changed leaf */
  for (unsigned i = 0; i < PAGES; ++i) u[i].GuestIpa = 0ULL;
  assert(apply(a, u, PAGES, false) == PAGES && apply(b, u, PAGES, true) == PAGES);
  same_state(a, b);
  assert(leaf_calls(a) == 4u * PAGES);                          /* REGISTER+UPDATE+UPDATE+REVOKE */
  assert(b->f.calls[AGX_GPUVA_V5_MAP_LEAVES] == 1u && b->f.calls[AGX_GPUVA_V5_UNMAP_LEAVES] == 1u &&
         leaf_calls(b) == 2u && b->f.tlbi == 2u);
  world_free(a);
  world_free(b);
}

int main(void) {
  full_table_counts();
  equivalence();
  refusal_is_atomic();
  old_broker_and_guards();
  bad_answer_is_uncertain();
  wire_layout();
  puts("LEAF_BATCH_OK");
  return 0;
}
