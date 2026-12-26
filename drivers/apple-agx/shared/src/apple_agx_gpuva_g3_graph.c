#include "apple_agx_gpuva_g3_graph.h"
#include <string.h>

#define G3_PAGE 0x4000ULL

#ifdef APPLE_AGX_G3_LOOKUP_STATS
static unsigned long long lookup_visits;
void AppleAgxGpuvaG3LookupStatsReset(void) { lookup_visits = 0; }
unsigned long long AppleAgxGpuvaG3LookupStatsVisits(void) { return lookup_visits; }
#define LOOKUP_VISIT() (++lookup_visits)
#else
#define LOOKUP_VISIT() ((void)0)
#endif

static APPLE_AGX_GPUVA_G3_NODE *slab_node(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_REGISTRY *r = graph->Registry;
  APPLE_AGX_GPUVA_G3_SLAB *slab = graph->Slabs;
  APPLE_AGX_GPUVA_G3_NODE *item = graph->FreeNodes;
  if (item) {
    graph->FreeNodes = item->Next;
  } else {
    if (!slab || slab->Used == APPLE_AGX_GPUVA_G3_SLAB_NODES) {
      slab = graph->Allocate(graph->MemoryContext,
                             APPLE_AGX_GPUVA_G3_SLAB_BYTES);
      if (!slab) {
        if (r) ++r->SlabRefused;
        return 0;
      }
      slab->Next = graph->Slabs;
      slab->Used = 0ULL;
      graph->Slabs = slab;
      if (r && ++r->SlabChunks > r->SlabChunkPeak)
        r->SlabChunkPeak = r->SlabChunks;
    }
    item = &slab->Nodes[slab->Used++];
  }
  if (r) ++r->SlabNodes;
  return item;
}

/* A zeroed node, or NULL without memory. */
static APPLE_AGX_GPUVA_G3_NODE *new_node(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_NODE *item = graph->NodeSlab ? slab_node(graph) : 0;
  const unsigned int from_slab = item ? 1u : 0u;
  if (!item) item = graph->Allocate(graph->MemoryContext, sizeof(*item));
  if (!item) return 0;
  memset(item, 0, sizeof(*item));
  item->FromSlab = from_slab;
  return item;
}

static void put_node(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *item) {
  if (item->FromSlab) {
    item->Next = graph->FreeNodes;
    graph->FreeNodes = item;
  } else {
    graph->Free(graph->MemoryContext, item);
  }
}

/* No node of the graph is left. */
static void free_slabs(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_SLAB *slab;
  graph->FreeNodes = 0;
  while ((slab = graph->Slabs) != 0) {
    graph->Slabs = slab->Next;
    if (graph->Registry) --graph->Registry->SlabChunks;
    graph->Free(graph->MemoryContext, slab);
  }
}

static APPLE_AGX_GPUVA_G3_NODE *node(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_NODE *item = new_node(graph);
  if (!item && graph->SpareNode) {
    const unsigned int from_slab = graph->SpareNode->FromSlab;
    item = graph->SpareNode;
    graph->SpareNode = 0;
    memset(item, 0, sizeof(*item));
    item->FromSlab = from_slab;
  }
  return item;
}

bool AppleAgxGpuvaG3GraphReserveNode(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  if (!graph) return false;
  if (!graph->SpareNode)
    graph->SpareNode = new_node(graph);
  return graph->SpareNode != 0;
}

static unsigned int bucket(unsigned long long ipa, unsigned int bits) {
  unsigned long long key = (ipa >> 14) * 0x9e3779b97f4a7c15ULL;
  return (unsigned int)(key >> (64u - bits));
}

/* The bucket of ipa in the grown index, else in the inline 4096 buckets. */
static APPLE_AGX_GPUVA_G3_FRAME **frame_bucket(
    APPLE_AGX_GPUVA_G3_REGISTRY *r, unsigned long long ipa) {
  return r->FrameIndex ? &r->FrameIndex[bucket(ipa, r->FrameIndexBits)] :
      &r->FrameBuckets[bucket(ipa, APPLE_AGX_GPUVA_G3_INDEX_BITS)];
}

static APPLE_AGX_GPUVA_G3_NODE **backing_bucket(
    APPLE_AGX_GPUVA_G3_GRAPH *g, unsigned long long ipa) {
  return g->BackingIndex ? &g->BackingIndex[bucket(ipa, g->BackingIndexBits)] :
      &g->BackingBuckets[bucket(ipa, APPLE_AGX_GPUVA_G3_INDEX_BITS)];
}

/* Bits of the next larger index, or 0. A refused allocation is tried again
 * 256 entries later. */
static unsigned int index_grow_bits(const APPLE_AGX_GPUVA_G3_REGISTRY *r,
    bool grown, unsigned int bits, unsigned long long count) {
  if (!grown) bits = APPLE_AGX_GPUVA_G3_INDEX_BITS;
  return r->IndexGrow && bits < APPLE_AGX_GPUVA_G3_INDEX_MAX_BITS &&
      count > (1ULL << bits) && !(count & 255ULL) ? bits + 3u : 0u;
}

/* Every chain of the index in use moves to index (NULL: the inline buckets,
 * which are empty while a grown index is in use). */
static void move_frames(APPLE_AGX_GPUVA_G3_REGISTRY *r,
    APPLE_AGX_GPUVA_G3_FRAME **index, unsigned int bits,
    APPLE_AGX_GPUVA_G3_FREE free_index, void *memory_context) {
  APPLE_AGX_GPUVA_G3_FRAME **old = r->FrameIndex, **from, **to, *f;
  const unsigned int count = 1u << (old ? r->FrameIndexBits :
                                          APPLE_AGX_GPUVA_G3_INDEX_BITS);
  unsigned int i;
  from = old ? old : r->FrameBuckets;
  r->FrameIndex = index;
  r->FrameIndexBits = index ? bits : 0u;
  for (i = 0u; i < count; ++i)
    while ((f = from[i]) != 0) {
      from[i] = f->HashNext;
      to = frame_bucket(r, f->Ipa);
      f->HashNext = *to;
      *to = f;
      ++r->IndexMoved;
    }
  if (old) {
    r->IndexBytes -= (unsigned long long)count * sizeof(*old);
    free_index(memory_context, old);
  }
}

static void move_backings(APPLE_AGX_GPUVA_G3_GRAPH *g,
    APPLE_AGX_GPUVA_G3_NODE **index, unsigned int bits) {
  APPLE_AGX_GPUVA_G3_NODE **old = g->BackingIndex, **from, **to, *item;
  const unsigned int count = 1u << (old ? g->BackingIndexBits :
                                          APPLE_AGX_GPUVA_G3_INDEX_BITS);
  unsigned int i;
  from = old ? old : g->BackingBuckets;
  g->BackingIndex = index;
  g->BackingIndexBits = index ? bits : 0u;
  for (i = 0u; i < count; ++i)
    while ((item = from[i]) != 0) {
      from[i] = item->HashNext;
      to = backing_bucket(g, item->Ipa);
      item->HashNext = *to;
      *to = item;
      ++g->Registry->IndexMoved;
    }
  if (old) {
    g->Registry->IndexBytes -= (unsigned long long)count * sizeof(*old);
    g->Free(g->MemoryContext, old);
  }
}

static unsigned long long index_clock(const APPLE_AGX_GPUVA_G3_GRAPH *g) {
  return g->Client && g->Client->Io.Now ?
      g->Client->Io.Now(g->Client->Io.Context) : 0ULL;
}

/* A zeroed index for g->Registry, counted; NULL without memory. */
static void *allocate_index(APPLE_AGX_GPUVA_G3_GRAPH *g, unsigned int bits) {
  const unsigned long long bytes = (1ULL << bits) * sizeof(void *);
  void *index = g->Allocate(g->MemoryContext, bytes);
  if (!index) {
    ++g->Registry->IndexFailures;
    return 0;
  }
  memset(index, 0, (size_t)bytes);
  ++g->Registry->IndexGrows;
  g->Registry->IndexBytes += bytes;
  return index;
}

/* After an insertion. */
static void grow_frames(APPLE_AGX_GPUVA_G3_GRAPH *g) {
  APPLE_AGX_GPUVA_G3_REGISTRY *r = g->Registry;
  const unsigned int bits = index_grow_bits(r, r->FrameIndex != 0,
                                            r->FrameIndexBits, r->FrameCount);
  APPLE_AGX_GPUVA_G3_FRAME **index;
  unsigned long long start;
  if (!bits) return;
  start = index_clock(g);
  index = allocate_index(g, bits);
  if (index) move_frames(r, index, bits, g->Free, g->MemoryContext);
  r->IndexTicks += index_clock(g) - start;
}

static void fit_backings(APPLE_AGX_GPUVA_G3_GRAPH *g) {
  APPLE_AGX_GPUVA_G3_REGISTRY *r = g->Registry;
  APPLE_AGX_GPUVA_G3_NODE **index;
  unsigned long long start;
  unsigned int bits;
  if (!r) return;
  if (g->BackingCount > r->BackingPeak) r->BackingPeak = g->BackingCount;
  if (g->BackingIndex && !r->IndexGrow) {
    move_backings(g, 0, 0u);
    return;
  }
  bits = index_grow_bits(r, g->BackingIndex != 0, g->BackingIndexBits,
                         g->BackingCount);
  if (!bits) return;
  start = index_clock(g);
  index = allocate_index(g, bits);
  if (index) move_backings(g, index, bits);
  r->IndexTicks += index_clock(g) - start;
}

void AppleAgxGpuvaG3RegistrySetIndexGrow(APPLE_AGX_GPUVA_G3_REGISTRY *r,
    bool grow, APPLE_AGX_GPUVA_G3_FREE free_index, void *memory_context) {
  if (!r || !free_index) return;
  r->IndexGrow = grow ? 1u : 0u;
  if (!grow && r->FrameIndex) move_frames(r, 0, 0u, free_index, memory_context);
}

/* Lists keep their head-first order; Prev makes removal O(1). */
static void push_node(APPLE_AGX_GPUVA_G3_NODE **head,
                      APPLE_AGX_GPUVA_G3_NODE *item) {
  item->Prev = 0;
  item->Next = *head;
  if (*head) (*head)->Prev = item;
  *head = item;
}

static bool allocate_slots(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                           APPLE_AGX_GPUVA_G3_NODE *table) {
  table->Slots = graph->Allocate(graph->MemoryContext,
      2048u * sizeof(*table->Slots));
  if (!table->Slots) return false;
  memset(table->Slots, 0, 2048u * sizeof(*table->Slots));
  return true;
}

static APPLE_AGX_GPUVA_G3_NODE *slot(APPLE_AGX_GPUVA_G3_NODE *table,
                                    unsigned int index) {
  LOOKUP_VISIT();
  return table && table->Slots ? table->Slots[index] : 0;
}

/* rc81: drop the range proofs a mutation of TableIpa (0 = topology) can
 * change; called before every native mutation, with InvalidateNative. */
/* L3-P1b: a leaf change (table_ipa, index) alters only the page at
 * LeafVaBase[k] + index * 16 KiB for each segment k the proof recorded for
 * that table (every page of a proof is in a recorded segment); index ~0u
 * means unknown and drops every proof crossing the table. */
static void proof_invalidate(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                             unsigned long long table_ipa, unsigned int index) {
  unsigned int i, k;
  for (i = 0; i < APPLE_AGX_GPUVA_G3_PROOF_ENTRIES; ++i) {
    APPLE_AGX_GPUVA_G3_RANGE_PROOF *p = &graph->Proofs[i];
    if (!p->Valid) continue;
    if (!table_ipa) { p->Valid = 0u; continue; }
    for (k = 0; k < p->TableCount; ++k) {
      unsigned long long page;
      if (p->LeafTables[k] != table_ipa) continue;
      if (index >= 2048u) { p->Valid = 0u; break; }
      page = p->LeafVaBase[k] + (unsigned long long)index * G3_PAGE;
      if (page + G3_PAGE > (p->Va & ~(unsigned long long)(G3_PAGE - 1u)) &&
          page < p->Va + p->Bytes) { p->Valid = 0u; break; }
    }
  }
}

static void native_invalidate(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index) {
  proof_invalidate(graph, table_ipa, index);
  if (graph->InvalidateNative)
    graph->InvalidateNative(graph->InvalidateContext, table_ipa, index);
}

static bool call_with_response(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                 AGX_GPUVA_V5_REQUEST *request,
                 AGX_GPUVA_V5_RESPONSE *response_out) {
  AGX_GPUVA_V5_RESPONSE response = {0};
  if (!graph || !graph->Client || graph->Uncertain) return false;
  request->ProcessId = graph->ProcessId;
  request->ProcessGeneration = graph->ProcessGeneration;
  if (!AppleAgxGpuvaV5ClientCall(graph->Client, request, &response)) {
    graph->LastStatus = ~0u;
    graph->Uncertain = 1u;
    ++graph->Client->UncertainCalls;
    return false;
  }
  graph->LastStatus = response.Status;
  if (response_out) *response_out = response;
  if (response.Flags || response.Status == 5u || response.Status == 6u) {
    graph->Uncertain = 1u;
    ++graph->Client->UncertainCalls;
  }
  return response.Status == 0u && response.Flags == 0u;
}

static bool call(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                 AGX_GPUVA_V5_REQUEST *request) {
  return call_with_response(graph, request, 0);
}

/* V1: the graph keeps its lease between jobs (apple_agx_gpuva_g3_graph.h). */
static bool retained(const APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  return graph->SlotTable != 0 && graph->SlotTable->Count != 0u;
}

bool AppleAgxGpuvaG3SlotsEnable(APPLE_AGX_GPUVA_G3_SLOTS *table,
                                unsigned int first, unsigned int count) {
  if (!table || !first || !count || first > APPLE_AGX_GPUVA_G3_RETAINED_SLOTS_MAX ||
      count > APPLE_AGX_GPUVA_G3_RETAINED_SLOTS_MAX + 1u - first)
    return false;
  if (table->Count) return table->First == first && table->Count == count;
  table->First = first;
  table->Count = count;
  return true;
}

static bool slot_in_table(const APPLE_AGX_GPUVA_G3_SLOTS *table, unsigned int s) {
  return s >= table->First && s - table->First < table->Count;
}

static void slot_quarantine(APPLE_AGX_GPUVA_G3_SLOTS *table, unsigned int s) {
  if (!(table->Quarantined & (1u << s))) ++table->Quarantines;
  table->Quarantined |= 1u << s;
  table->QuarantinedAt[s] = table->Clock;
}

/* Not quarantined, or quarantined long enough ago to be tried again. */
static bool slot_usable(APPLE_AGX_GPUVA_G3_SLOTS *table, unsigned int s) {
  if (!(table->Quarantined & (1u << s))) return true;
  if (table->Clock - table->QuarantinedAt[s] < APPLE_AGX_GPUVA_G3_QUARANTINE_RETRY)
    return false;
  table->Quarantined &= ~(1u << s);
  ++table->Recovered;
  return true;
}

bool AppleAgxGpuvaG3GraphReleaseIdle(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_SLOTS *table;
  if (!graph) return false;
  if (!graph->LeaseToken) return true;
  if (graph->JobInFlight || graph->JobNested || graph->Uncertain) return false;
  request.Command = AGX_GPUVA_V5_RELEASE;
  request.Slot = graph->Slot;
  request.Token = graph->LeaseToken;
  if (!call(graph, &request)) {
    graph->Uncertain = 1u;
    return false;
  }
  table = graph->SlotTable;
  if (table && graph->Slot <= APPLE_AGX_GPUVA_G3_RETAINED_SLOTS_MAX &&
      table->Owner[graph->Slot] == graph) {
    table->Owner[graph->Slot] = 0;
    ++table->Releases;
  }
  graph->LeaseToken = 0ULL;
  graph->Slot = 0u;
  return true;
}

/* Rule R: every translation change of a graph retaining an idle lease runs
 * after RELEASE (TTBR cleared, slot invalidated), as in the baseline where
 * no lease outlives a job; the next LEASE writes the TTBR and invalidates. */
bool AppleAgxGpuvaG3GraphReleaseRetainedAt(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                                           unsigned int site) {
  APPLE_AGX_GPUVA_G3_SLOTS *table;
  unsigned int i;
  if (!graph) return false;
  if (!retained(graph) || !graph->LeaseToken || graph->JobInFlight) return true;
  table = graph->SlotTable;
  for (i = 0; i < 8u; ++i)
    if (table->ReleaseSite[i] == site || !table->ReleaseSite[i]) {
      table->ReleaseSite[i] = site;
      ++table->ReleaseSiteCount[i];
      break;
    }
  return AppleAgxGpuvaG3GraphReleaseIdle(graph);
}

/* Preferred slot, else the least recently used free slot, else the least
 * recently used idle lease of another graph (RELEASE first). 0: none. */
static unsigned int slot_pick(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_SLOTS *table = graph->SlotTable;
  APPLE_AGX_GPUVA_G3_GRAPH *owner;
  unsigned int s = graph->PreferredSlot, pick = 0u, end = table->First + table->Count;
  if (slot_in_table(table, s) && !table->Owner[s] && slot_usable(table, s)) return s;
  for (s = table->First; s < end; ++s)
    if (!table->Owner[s] && slot_usable(table, s) &&
        (!pick || table->LastUse[s] < table->LastUse[pick])) pick = s;
  if (pick) return pick;
  for (s = table->First; s < end; ++s) {
    owner = table->Owner[s];
    if (owner && owner != graph && slot_usable(table, s) &&
        owner->LeaseToken && owner->Slot == s && !owner->JobInFlight &&
        !owner->JobNested && !owner->Uncertain &&
        (!pick || table->LastUse[s] < table->LastUse[pick])) pick = s;
  }
  if (!pick) return 0u;
  if (!AppleAgxGpuvaG3GraphReleaseIdle(table->Owner[pick])) {
    slot_quarantine(table, pick);
    return 0u;
  }
  ++table->Steals;
  return pick;
}

bool AppleAgxGpuvaG3GraphNegotiateLive(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                                        bool enable) {
  AGX_GPUVA_V5_REQUEST q = {0};
  if (!graph || !graph->Created || graph->Uncertain || graph->JobInFlight)
    return false;
  q.Command = AGX_GPUVA_V5_NEGOTIATE_LIVE;
  q.Token = enable ? AGX_GPUVA_V5_CAP_LIVE_ADDITIVE : 0ULL;
  q.AllocationGeneration = AGX_GPUVA_V5_LIVE_ABI;
  if (!call(graph, &q)) return false;
  graph->LiveAdditive = enable ? 1u : 0u;
  return true;
}

static APPLE_AGX_GPUVA_G3_NODE *find_table(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long ipa,
    unsigned int level) {
  APPLE_AGX_GPUVA_G3_NODE *item = graph->TableHint;
  if (item && item->Ipa == ipa && item->Level == level) return item;
  for (item = graph->Tables; item; item = item->Next) {
    LOOKUP_VISIT();
    if (item->Ipa == ipa && item->Level == level) {
      graph->TableHint = item;
      return item;
    }
  }
  return 0;
}

static APPLE_AGX_GPUVA_G3_NODE *find_edge(
    APPLE_AGX_GPUVA_G3_NODE *head, unsigned long long ipa,
    unsigned int index) {
  for (; head; head = head->Next) {
    LOOKUP_VISIT();
    if (head->Ipa == ipa && head->Index == index) return head;
  }
  return 0;
}

static APPLE_AGX_GPUVA_G3_NODE *find_backing(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long ipa) {
  APPLE_AGX_GPUVA_G3_NODE *item;
  for (item = *backing_bucket(graph, ipa); item; item = item->HashNext) {
    LOOKUP_VISIT();
    if (item->Ipa == ipa) return item;
  }
  return 0;
}

static void hash_backing(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                         APPLE_AGX_GPUVA_G3_NODE *backing) {
  APPLE_AGX_GPUVA_G3_NODE **head = backing_bucket(graph, backing->Ipa);
  backing->HashNext = *head;
  *head = backing;
  ++graph->BackingCount;
  fit_backings(graph);
}

static void unhash_backing(APPLE_AGX_GPUVA_G3_GRAPH *graph,
                           APPLE_AGX_GPUVA_G3_NODE *backing) {
  APPLE_AGX_GPUVA_G3_NODE **link = backing_bucket(graph, backing->Ipa);
  while (*link && *link != backing) { LOOKUP_VISIT(); link = &(*link)->HashNext; }
  if (*link) {
    *link = backing->HashNext;
    --graph->BackingCount;
  }
  backing->HashNext = 0;
}

static void remove_node(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE **head, APPLE_AGX_GPUVA_G3_NODE *item) {
  APPLE_AGX_GPUVA_G3_NODE **link = head;
  if (!item) return;
  if (item->Prev ? item->Prev->Next == item : *head == item) {
    if (item->Prev) item->Prev->Next = item->Next; else *head = item->Next;
  } else {
    /* Not linked through push_node: keep the original search semantics. */
    while (*link && *link != item) { LOOKUP_VISIT(); link = &(*link)->Next; }
    if (!*link) return;
    *link = item->Next;
  }
  if (item->Next) item->Next->Prev = item->Prev;
  if (graph->TableHint == item) graph->TableHint = 0;
  if (item->Slots) graph->Free(graph->MemoryContext, item->Slots);
  put_node(graph, item);
}

static APPLE_AGX_GPUVA_G3_FRAME *find_frame(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long ipa) {
  APPLE_AGX_GPUVA_G3_FRAME *f;
  if (!g->Registry) return 0;
  for (f = *frame_bucket(g->Registry, ipa); f; f = f->HashNext) {
    LOOKUP_VISIT();
    if (f->Ipa == ipa) return f;
  }
  return 0;
}

static void release_frame(APPLE_AGX_GPUVA_G3_GRAPH *g,
    APPLE_AGX_GPUVA_G3_FRAME *f) {
  APPLE_AGX_GPUVA_G3_FRAME **link;
  if (!f || f->Mappings || f->Grants) return;
  if (f->Prev ? f->Prev->Next != f : g->Registry->Frames != f) return;
  if (f->Prev) f->Prev->Next = f->Next; else g->Registry->Frames = f->Next;
  if (f->Next) f->Next->Prev = f->Prev;
  for (link = frame_bucket(g->Registry, f->Ipa); *link && *link != f;
       link = &(*link)->HashNext) LOOKUP_VISIT();
  if (*link) {
    *link = f->HashNext;
    --g->Registry->FrameCount;
  }
  g->Free(g->MemoryContext, f);
}

bool AppleAgxGpuvaG3MappingAcquire(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long ipa) {
  APPLE_AGX_GPUVA_G3_FRAME *f;
  if (!g || !g->Registry || !ipa || (ipa & 0xfffULL) ||
      ipa > ~0ULL - 0xfffULL || g->Uncertain) return false;
  ipa &= ~(G3_PAGE - 1u);
  f = find_frame(g, ipa);
  if (!f) {
    if (g->Registry->NextGeneration == ~0ULL) return false;
    f = g->Allocate(g->MemoryContext, sizeof(*f));
    if (!f) return false;
    memset(f, 0, sizeof(*f));
    f->Ipa = ipa;
    f->Generation = ++g->Registry->NextGeneration;
    f->Next = g->Registry->Frames;
    if (f->Next) f->Next->Prev = f;
    g->Registry->Frames = f;
    f->HashNext = *frame_bucket(g->Registry, ipa);
    *frame_bucket(g->Registry, ipa) = f;
    if (++g->Registry->FrameCount > g->Registry->FramePeak)
      g->Registry->FramePeak = g->Registry->FrameCount;
    grow_frames(g);
  }
  if (f->Mappings == ~0ULL) return false;
  ++f->Mappings;
  return true;
}

void AppleAgxGpuvaG3MappingRelease(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long ipa) {
  APPLE_AGX_GPUVA_G3_FRAME *f = find_frame(g, ipa & ~(G3_PAGE - 1u));
  if (!f || !f->Mappings) { g->Uncertain = 1u; return; }
  --f->Mappings;
  release_frame(g, f);
}

static void release_grant(APPLE_AGX_GPUVA_G3_GRAPH *g,
    APPLE_AGX_GPUVA_G3_NODE *backing) {
  if (backing->Retained) {
    backing->Retained = 0u;
    --g->RetainedLocal;
  }
  if (backing->Frame) {
    --backing->Frame->Grants;
    release_frame(g, backing->Frame);
  }
  unhash_backing(g, backing);
  remove_node(g, &g->Backings, backing);
}

/* A kept local grant becomes referenced again. */
static void reuse_backing(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *backing) {
  if (backing->Retained) {
    backing->Retained = 0u;
    --graph->RetainedLocal;
  }
}

static bool revoke_unused_backing(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *backing) {
  AGX_GPUVA_V5_REQUEST revoke = {0};
  if (!backing || backing->References) return true;
  if (backing->Kind == AppleAgxGpuvaG3LocalBacking && !backing->Frame &&
      graph->SharedBackingGeneration &&
      backing->Generation == graph->SharedBackingGeneration) {
    if (backing->Retained) return true;
    if (graph->RetainedLocal < APPLE_AGX_GPUVA_G3_RETAINED_LOCAL) {
      backing->Retained = 1u;
      ++graph->RetainedLocal;
      return true;
    }
  }
  revoke.Command = AGX_GPUVA_V5_REVOKE_BACKING;
  revoke.AuxIpa = backing->Ipa;
  revoke.AllocationGeneration = backing->Generation;
  if (!call(graph, &revoke)) {
    graph->Uncertain = 1u;
    return false;
  }
  release_grant(graph, backing);
  return true;
}

bool AppleAgxGpuvaG3GraphInit(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_V5_CLIENT *client, unsigned long long id,
    unsigned long long generation, APPLE_AGX_GPUVA_G3_ALLOC allocate,
    APPLE_AGX_GPUVA_G3_FREE free_node, void *memory_context) {
  if (!graph || !client || !id || !generation || !allocate || !free_node)
    return false;
  memset(graph, 0, sizeof(*graph));
  graph->Client = client;
  graph->Allocate = allocate;
  graph->Free = free_node;
  graph->MemoryContext = memory_context;
  graph->ProcessId = id;
  graph->ProcessGeneration = generation;
  return true;
}

bool AppleAgxGpuvaG3GraphCreate(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long root_ipa, bool paging) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_NODE *root;
  if (!graph || graph->Created || !root_ipa || (root_ipa & (G3_PAGE - 1u)) ||
      graph->Uncertain) return false;
  root = node(graph);
  if (!root) return false;
  if (!allocate_slots(graph, root)) {
    put_node(graph, root);
    free_slabs(graph);
    return false;
  }
  request.Command = AGX_GPUVA_V5_CREATE;
  request.TableIpa = root_ipa;
  request.Flags = paging ? 1u : 0u;
  if (!call(graph, &request)) {
    graph->Free(graph->MemoryContext, root->Slots);
    put_node(graph, root);
    free_slabs(graph);
    return false;
  }
  root->Ipa = root_ipa;
  root->Level = 0u;
  push_node(&graph->Tables, root);
  graph->RootTable = root;
  graph->RootIpa = root_ipa;
  graph->Created = 1u;
  graph->LiveAdditive = 0u;
  return true;
}

static bool reachable(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long ipa, unsigned int depth) {
  APPLE_AGX_GPUVA_G3_NODE *edge;
  if (ipa == graph->RootIpa) return true;
  if (depth > 3u) return false;
  for (edge = graph->Parents; edge; edge = edge->Next)
    if (edge->AuxIpa == ipa && reachable(graph, edge->Ipa, depth + 1u))
      return true;
  return false;
}

static bool retire_table(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *table) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_NODE *edge;
  if (table->Ipa == graph->RootIpa) return false;
  /* VidMm frees a subtree by clearing only its top link, so links held by
   * an unreachable (freed) parent are stale: clear them.  A link from a
   * table still reachable from the root is a real conflict. */
  for (;;) {
    for (edge = graph->Parents; edge; edge = edge->Next)
      if (edge->AuxIpa == table->Ipa) break;
    if (!edge) break;
    if (reachable(graph, edge->Ipa, 0u)) return false;
    if (!AppleAgxGpuvaG3GraphUpdateParent(graph, edge->Ipa, edge->Index,
                                          0ULL)) return false;
  }
  if (table->Level == 2u) {
    while ((edge = graph->Leaves) != 0) {
      for (; edge && edge->Ipa != table->Ipa; edge = edge->Next) {}
      if (!edge) break;
      if (!AppleAgxGpuvaG3GraphUpdateLeaf(graph, table->Ipa, edge->Index,
                                          0ULL, false)) return false;
    }
  } else {
    while ((edge = graph->Parents) != 0) {
      for (; edge && edge->Ipa != table->Ipa; edge = edge->Next) {}
      if (!edge) break;
      if (!AppleAgxGpuvaG3GraphUpdateParent(graph, table->Ipa, edge->Index,
                                            0ULL)) return false;
    }
  }
  request.Command = AGX_GPUVA_V5_REVOKE_TABLE;
  request.TableIpa = table->Ipa;
  request.Index = table->Level;
  if (!call(graph, &request)) return false;
  remove_node(graph, &graph->Tables, table);
  return true;
}

bool AppleAgxGpuvaG3GraphRegisterTable(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long ipa, unsigned int level) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_NODE *item, *existing;
  if (!graph || !graph->Created || graph->Uncertain || !ipa ||
      (ipa & (G3_PAGE - 1u)) || level > 2u) return false;
  for (existing = graph->Tables; existing; existing = existing->Next)
    if (existing->Ipa == ipa) break;
  if (existing && existing->Level == level) return true;
  if (existing && graph->JobInFlight) return false;
  if (existing && !AppleAgxGpuvaG3GraphReleaseRetained(graph)) return false;
  if (existing)
    native_invalidate(graph, 0ULL, APPLE_AGX_GPUVA_G3_TOPOLOGY_REUSE);
  /* VidMm reuses a freed page-table page at another level (EXP846 0x10E/0xB).
   * Retire the old table only when no parent still links it: clear its own
   * entries, revoke it, then register the page at the new level. */
  /* Reserve replacement metadata before destructive retirement. */
  item = node(graph);
  if (!item) return false;
  if (!allocate_slots(graph, item)) {
    put_node(graph, item);
    return false;
  }
  if (existing && !retire_table(graph, existing)) {
    graph->Free(graph->MemoryContext, item->Slots);
    put_node(graph, item);
    return false;
  }
  request.Command = AGX_GPUVA_V5_REGISTER_TABLE;
  request.AuxIpa = ipa;
  request.Index = level;
  if (!call(graph, &request)) {
    /* A replaced table is already retired. Retain KMD lifetime records and
     * forbid retry from treating the old shadow as a fresh table. */
    if (existing) graph->Uncertain = 1u;
    graph->Free(graph->MemoryContext, item->Slots);
    put_node(graph, item);
    return false;
  }
  item->Ipa = ipa;
  item->Level = level;
  push_node(&graph->Tables, item);
  return true;
}

bool AppleAgxGpuvaG3GraphBindRoot(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long ipa) {
  AGX_GPUVA_V5_REQUEST request = {0};
  if (!graph || !graph->Created || graph->Uncertain ||
      !find_table(graph, ipa, 0u) || graph->MappingGeneration == ~0ULL) return false;
  if (graph->RootIpa == ipa) return true;
  if (graph->JobInFlight) return false;
  if (!AppleAgxGpuvaG3GraphReleaseRetained(graph)) return false;
  native_invalidate(graph, 0ULL, APPLE_AGX_GPUVA_G3_TOPOLOGY_ROOT);
  request.Command = AGX_GPUVA_V5_RELOCATE_ROOT;
  request.TableIpa = ipa;
  if (!call(graph, &request)) return false;
  graph->RootIpa = ipa;
  graph->RootTable = find_table(graph, ipa, 0u);
  ++graph->MappingGeneration;
  return true;
}

/* A proof (Proofs[], or one the caller drops in InvalidateNative) was made by a
 * walk that read a present link in every parent slot on its way; a walk that
 * met an empty slot failed and left no proof. A slot can only become empty
 * again by the removal of its link, which drops every proof. So no proof in
 * force has read a slot that is empty now, and filling one changes none of
 * them. Replacing or removing a link can, and drops them all. */
bool AppleAgxGpuvaG3GraphUpdateParent(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    unsigned long long child_ipa) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_NODE *parent, *edge, *new_edge = 0, *child = 0;
  bool keep;
  if (!graph || !graph->Created || graph->Uncertain) return false;
  if (graph->MappingGeneration == ~0ULL) return false;
  parent = find_table(graph, table_ipa, 0u);
  if (!parent) parent = find_table(graph, table_ipa, 1u);
  if (child_ipa && parent)
    child = find_table(graph, child_ipa, parent->Level + 1u);
  if (!parent || index >= (parent->Level == 0u ? 8u : 2048u) ||
      (child_ipa && !child))
    return false;
  edge = find_edge(graph->Parents, table_ipa, index);
  if (graph->LiveAdditive && !child_ipa && !edge) return true;
  if (graph->JobInFlight && (!graph->LiveAdditive || edge || !child_ipa))
    return false;
  if (child_ipa && edge && edge->AuxIpa == child_ipa) return true;
  if (!child_ipa && !edge) return true;
  if (!AppleAgxGpuvaG3GraphReleaseRetained(graph)) return false;
  keep = child_ipa && !edge && !parent->Slots[index] &&
      graph->Registry && graph->Registry->KeepProofsAtLink;
  if (!keep)
    native_invalidate(graph, 0ULL, !child_ipa ?
        APPLE_AGX_GPUVA_G3_TOPOLOGY_UNLINK : edge ?
        APPLE_AGX_GPUVA_G3_TOPOLOGY_REPLACE :
        APPLE_AGX_GPUVA_G3_TOPOLOGY_LINK);
  if (child_ipa && !edge && !(new_edge = node(graph))) return false;
  request.Command = AGX_GPUVA_V5_UPDATE_PARENT;
  request.TableIpa = table_ipa;
  request.Index = index;
  request.AuxIpa = child_ipa;
  if (!call(graph, &request)) {
    if (keep)
      native_invalidate(graph, 0ULL, APPLE_AGX_GPUVA_G3_TOPOLOGY_REFUSED);
    if (new_edge) put_node(graph, new_edge);
    return false;
  }
  if (child_ipa && edge) {
    edge->AuxIpa = child_ipa;
    edge->ChildTable = child;
  } else if (child_ipa) {
    new_edge->Ipa = table_ipa;
    new_edge->AuxIpa = child_ipa;
    new_edge->Index = index;
    new_edge->ChildTable = child;
    push_node(&graph->Parents, new_edge);
    parent->Slots[index] = new_edge;
    if (keep && graph->InvalidateNative)
      graph->InvalidateNative(graph->InvalidateContext, 0ULL,
                              APPLE_AGX_GPUVA_G3_TOPOLOGY_KEPT);
  } else {
    parent->Slots[index] = 0;
    remove_node(graph, &graph->Parents, edge);
  }
  ++graph->MappingGeneration;
  return true;
}

bool AppleAgxGpuvaG3GraphUpdateLeaf(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    unsigned long long guest_ipa, bool writable) {
  return AppleAgxGpuvaG3GraphUpdateLeafBacking(graph, table_ipa, index,
      guest_ipa, writable, AppleAgxGpuvaG3LocalBacking);
}

bool AppleAgxGpuvaG3GraphUpdateLeafBacking(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    unsigned long long guest_ipa, bool writable,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind) {
  return AppleAgxGpuvaG3GraphTryLeafBacking(graph, table_ipa, index,
      guest_ipa, writable, kind, 0);
}

bool AppleAgxGpuvaG3GraphTryLeafBacking(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    unsigned long long guest_ipa, bool writable,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind, bool *unavailable) {
  return AppleAgxGpuvaG3GraphTryLeafBackingEx(graph, table_ipa, index,
      guest_ipa, writable, kind, unavailable, false);
}

/* V1 receipt: site = line | kind << 16 | gpu_private << 20 | unmap << 21 */
static bool release_for_leaf(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind, bool gpu_private, bool unmap) {
  return AppleAgxGpuvaG3GraphReleaseRetainedAt(graph, (unsigned int)__LINE__ |
      ((unsigned int)kind << 16) | ((gpu_private ? 1u : 0u) << 20) |
      ((unmap ? 1u : 0u) << 21));
}

/* A new grant takes the next generation unless its kind shares one. */
static bool counts_generation(const APPLE_AGX_GPUVA_G3_GRAPH *graph,
    const APPLE_AGX_GPUVA_G3_NODE *backing) {
  return backing->Kind == AppleAgxGpuvaG3PrivateBacking ||
         !graph->SharedBackingGeneration;
}

/* Fill a new backing node and the request that registers it. */
static bool plan_grant(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *backing, unsigned long long guest_ipa,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind, AGX_GPUVA_V5_REQUEST *grant) {
  backing->Ipa = guest_ipa;
  backing->Kind = kind;
  if (kind == AppleAgxGpuvaG3SystemBacking) {
    backing->Frame = find_frame(graph, guest_ipa);
    if (!backing->Frame || !backing->Frame->Mappings ||
        backing->Frame->Grants == ~0ULL) return false;
  }
  if (kind == AppleAgxGpuvaG3PrivateBacking && graph->NextGeneration == ~0ULL)
    return false;
  backing->Generation = counts_generation(graph, backing) ?
      ++graph->NextGeneration : graph->SharedBackingGeneration;
  if (backing->Frame) backing->Generation = backing->Frame->Generation;
  grant->Command = kind != AppleAgxGpuvaG3PrivateBacking &&
      (backing->Frame || graph->SharedBackingGeneration) ?
      AGX_GPUVA_V5_REGISTER_SHARED_BACKING :
      AGX_GPUVA_V5_REGISTER_BACKING;
  grant->AuxIpa = guest_ipa;
  grant->AllocationGeneration = backing->Generation;
  return true;
}

/* A published leaf at an empty slot. */
static void link_leaf(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *table, unsigned int index,
    APPLE_AGX_GPUVA_G3_NODE *leaf, APPLE_AGX_GPUVA_G3_NODE *backing,
    bool writable, unsigned int cached) {
  leaf->Ipa = table->Ipa;
  leaf->AuxIpa = backing->Ipa;
  leaf->Kind = backing->Kind;
  leaf->Generation = backing->Generation;
  leaf->Index = index;
  leaf->Writable = writable ? 1u : 0u;
  leaf->PrivateCached = cached;
  push_node(&graph->Leaves, leaf);
  table->Slots[index] = leaf;
  reuse_backing(graph, backing);
  ++backing->References;
}

/* The spare node stays reserved: without memory the single calls take over. */
static APPLE_AGX_GPUVA_G3_NODE *run_node(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  return new_node(graph);
}

/* Take back a planned grant that the broker does not hold, newest first. */
static void drop_planned(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    APPLE_AGX_GPUVA_G3_NODE *backing) {
  if (counts_generation(graph, backing)) --graph->NextGeneration;
  unhash_backing(graph, backing);
  put_node(graph, backing);
}

unsigned int AppleAgxGpuvaG3GraphMapRun(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    const unsigned long long *guest_ipa, unsigned int count, bool writable,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind, bool gpu_private, bool *refused) {
  AGX_GPUVA_V5_REQUEST request = {0}, grant;
  AGX_GPUVA_V5_RESPONSE response = {0};
  /* Planned leaves, newest first through HashNext; until the run is booked,
   * ChildTable is the leaf's backing and References marks a new one. New
   * backings are hashed at once, so a page named twice finds its grant. */
  APPLE_AGX_GPUVA_G3_NODE *planned = 0, *ordered = 0, *leaf, *backing, *table;
  unsigned int n, done = 0u, i;
  if (refused) *refused = false;
  if (!graph || !graph->Client || !graph->Client->RunPages ||
      !graph->Created || graph->Uncertain || graph->JobInFlight ||
      (graph->PrivateCached && gpu_private) || !guest_ipa ||
      (kind != AppleAgxGpuvaG3LocalBacking && kind != AppleAgxGpuvaG3SystemBacking &&
       kind != AppleAgxGpuvaG3PrivateBacking) ||
      !(table = find_table(graph, table_ipa, 2u))) return 0u;
  if (count > graph->Client->RunPages) count = graph->Client->RunPages;
  if (graph->MappingGeneration > ~0ULL - count) return 0u;
  for (n = 0u; n < count; ++n) {
    const unsigned long long ipa = guest_ipa[n];
    if (index >= 2048u - n || !ipa || (ipa & (G3_PAGE - 1u)) ||
        slot(table, index + n) || !(leaf = run_node(graph))) break;
    backing = find_backing(graph, ipa);
    if (backing && backing->Kind != kind) {
      put_node(graph, leaf);
      break;
    }
    if (!backing) {
      backing = run_node(graph);
      if (!backing || !plan_grant(graph, backing, ipa, kind, &grant)) {
        if (backing) put_node(graph, backing);
        put_node(graph, leaf);
        break;
      }
      hash_backing(graph, backing);
      leaf->References = 1u;
      /* One kind registers all its new pages with the same command. */
      if (grant.Command == AGX_GPUVA_V5_REGISTER_SHARED_BACKING)
        request.Flags = AGX_GPUVA_V5_RUN_SHARED;
    }
    leaf->ChildTable = backing;
    leaf->HashNext = planned;
    planned = leaf;
    AppleAgxGpuvaV5ClientRunEntry(graph->Client, n,
        ipa | (leaf->References ? 0ULL : AGX_GPUVA_V5_RUN_REGISTERED),
        backing->Generation);
  }
  if (n >= 2u && release_for_leaf(graph, kind, gpu_private, false)) {
    for (i = 0u; i < n; ++i) native_invalidate(graph, table_ipa, index + i);
    request.Command = AGX_GPUVA_V5_MAP_RUN;
    request.TableIpa = table_ipa;
    request.Index = index;
    request.Token = n;
    request.WritableMask = writable ? 15u : 0u;
    (void)call_with_response(graph, &request, &response);
    if (!graph->Uncertain &&
        (response.Reserved[0] > n ||
         (response.Reserved[0] == n) != (graph->LastStatus == 0u))) {
      graph->Uncertain = 1u;
      ++graph->Client->UncertainCalls;
    }
    if (!graph->Uncertain) {
      done = (unsigned int)response.Reserved[0];
      if (refused) *refused = graph->LastStatus != 0u;
      if (done) ++graph->Client->Runs;
      graph->Client->RunMappedPages += done;
      graph->Client->RunFallbackPages += n - done;
    }
    /* Uncertain: the broker may hold every grant. Keep them all, as after a
     * lost UPDATE_LEAF. */
  }
  for (i = n; i > 0u; --i) {
    leaf = planned;
    planned = leaf->HashNext;
    if (i > done && !(graph->Uncertain && request.Command)) {
      if (leaf->References) drop_planned(graph, leaf->ChildTable);
      put_node(graph, leaf);
    } else {
      leaf->HashNext = ordered;
      ordered = leaf;
    }
  }
  for (i = 0u; ordered; ++i) {
    leaf = ordered;
    ordered = leaf->HashNext;
    backing = leaf->ChildTable;
    if (leaf->References) {
      if (backing->Frame) ++backing->Frame->Grants;
      push_node(&graph->Backings, backing);
    }
    leaf->HashNext = 0;
    leaf->ChildTable = 0;
    leaf->References = 0u;
    if (graph->Uncertain) {
      put_node(graph, leaf);
      continue;
    }
    link_leaf(graph, table, index + i, leaf, backing, writable, 0u);
    ++graph->MappingGeneration;
  }
  return done;
}

bool AppleAgxGpuvaG3GraphTryLeafBackingEx(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long table_ipa, unsigned int index,
    unsigned long long guest_ipa, bool writable,
    APPLE_AGX_GPUVA_G3_BACKING_KIND kind, bool *unavailable, bool gpu_private) {
  AGX_GPUVA_V5_REQUEST request = {0};
  /* GC: cached only when the graph opted in and the leaf maps memory. */
  const unsigned cached = graph && graph->PrivateCached && gpu_private && guest_ipa ? 1u : 0u;
  APPLE_AGX_GPUVA_G3_NODE *leaf, *new_leaf = 0, *backing = 0;
  APPLE_AGX_GPUVA_G3_NODE *old_backing = 0, *table;
  bool new_backing = false;
  if (unavailable) *unavailable = false;
  if (!graph || !graph->Created || graph->Uncertain ||
      graph->MappingGeneration == ~0ULL ||
      (kind != AppleAgxGpuvaG3LocalBacking && kind != AppleAgxGpuvaG3SystemBacking &&
       kind != AppleAgxGpuvaG3PrivateBacking) ||
      !(table = find_table(graph, table_ipa, 2u)) || index >= 2048u ||
      (guest_ipa && (guest_ipa & (G3_PAGE - 1u)))) return false;
  /* table->Slots[index] is the Leaves edge (table_ipa, index): set on insert,
   * cleared before removal, freed only with the retired table. */
  leaf = slot(table, index);
  if (graph->LiveAdditive && !guest_ipa && !leaf) return true;
  if (graph->JobInFlight && (!graph->LiveAdditive || leaf || !guest_ipa))
    return false;
  if (guest_ipa && leaf && leaf->AuxIpa == guest_ipa &&
      leaf->Writable == (unsigned)writable && leaf->Kind == kind &&
      leaf->PrivateCached == cached) return true;
  if (!guest_ipa && !leaf) return true;
  if (!release_for_leaf(graph, kind, gpu_private, !guest_ipa)) return false;
  native_invalidate(graph, table_ipa, index);
  if (guest_ipa) {
    if (!leaf) {
      new_leaf = node(graph);
      if (!new_leaf) return false;
    } else {
      old_backing = find_backing(graph, leaf->AuxIpa);
      if (!old_backing || !old_backing->References) return false;
    }
    backing = find_backing(graph, guest_ipa);
    if (backing && backing->Kind != kind) {
      if (new_leaf) put_node(graph, new_leaf);
      return false;
    }
    if (!backing) {
      AGX_GPUVA_V5_REQUEST grant = {0};
      backing = node(graph);
      if (!backing) {
        if (new_leaf) put_node(graph, new_leaf);
        return false;
      }
      if (!plan_grant(graph, backing, guest_ipa, kind, &grant)) {
        put_node(graph, backing);
        if (new_leaf) put_node(graph, new_leaf);
        return false;
      }
      if (!call(graph, &grant)) {
        /* v5 OWNERSHIP=4 / CAPACITY=7 are acknowledged registration
         * refusals, with no grant or leaf store. Do not infer this from a
         * stale LastStatus at any other failure site. */
        if (unavailable && kind == AppleAgxGpuvaG3SystemBacking &&
            !graph->Uncertain &&
            (graph->LastStatus == 4u || graph->LastStatus == 7u))
          *unavailable = true;
        put_node(graph, backing);
        if (new_leaf) put_node(graph, new_leaf);
        return false;
      }
      new_backing = true;
      if (backing->Frame) ++backing->Frame->Grants;
      push_node(&graph->Backings, backing);
      hash_backing(graph, backing);
    }
  } else {
    backing = find_backing(graph, leaf->AuxIpa);
    if (!backing || !backing->References) return false;
  }
  request.Command = AGX_GPUVA_V5_UPDATE_LEAF;
  request.TableIpa = table_ipa;
  request.Index = index;
  request.Flags = 15u | (cached ? AGX_GPUVA_V5_LEAF_PRIVATE_CACHED : 0u);
  if (guest_ipa) {
    request.AllocationGeneration = backing->Generation;
    request.ValidMask = 15u;
    request.WritableMask = writable ? 15u : 0u;
    for (unsigned i = 0; i < 4u; ++i)
      request.LogicalIpa[i] = guest_ipa + i * 0x1000ULL;
  }
  if (!call(graph, &request)) {
    unsigned int rejected_status = graph->LastStatus;
    if (new_backing) {
      AGX_GPUVA_V5_REQUEST revoke = {0};
      revoke.Command = AGX_GPUVA_V5_REVOKE_BACKING;
      revoke.AuxIpa = guest_ipa;
      revoke.AllocationGeneration = backing->Generation;
      if (graph->Uncertain || !call(graph, &revoke)) graph->Uncertain = 1u;
      else release_grant(graph, backing);
    }
    graph->LastStatus = rejected_status;
    if (new_leaf) put_node(graph, new_leaf);
    return false;
  }
  if (guest_ipa) {
    if (leaf) {
      if (old_backing != backing) {
        --old_backing->References;
        reuse_backing(graph, backing);
        ++backing->References;
      }
      leaf->AuxIpa = guest_ipa;
      leaf->Kind = kind;
      leaf->Generation = backing->Generation;
      leaf->Writable = writable ? 1u : 0u;
      leaf->PrivateCached = cached;
      if (old_backing != backing &&
          !revoke_unused_backing(graph, old_backing)) return false;
    } else {
      link_leaf(graph, table, index, new_leaf, backing, writable, cached);
    }
  } else {
    table->Slots[index] = 0;
    remove_node(graph, &graph->Leaves, leaf);
    --backing->References;
    if (!revoke_unused_backing(graph, backing)) return false;
  }
  ++graph->MappingGeneration;
  return true;
}

bool AppleAgxGpuvaG3GraphFlush(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long start_va, unsigned long long end_va) {
  AGX_GPUVA_V5_REQUEST request = {0};
  if (!graph || !graph->Created || graph->Uncertain) return false;
  request.Command = AGX_GPUVA_V5_FLUSH_TLB;
  request.TableIpa = graph->RootIpa;
  request.LogicalIpa[0] = start_va;
  request.LogicalIpa[1] = end_va;
  return call(graph, &request);
}

const APPLE_AGX_GPUVA_G3_NODE *AppleAgxGpuvaG3GraphLeaf(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long table_ipa,
    unsigned int index) {
  if (!graph || index >= 2048u) return 0;
  return slot(find_table(graph, table_ipa, 2u), index);
}

bool AppleAgxGpuvaG3GraphTranslateVa(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long va, unsigned long long *guest_ipa) {
  APPLE_AGX_GPUVA_G3_NODE *root_edge, *middle_edge, *leaf;
  if (!graph || !graph->Created || graph->Uncertain || !guest_ipa ||
      va >= (1ULL << 39)) return false;
  root_edge = slot(graph->RootTable, (unsigned int)((va >> 36) & 7u));
  if (!root_edge) return false;
  middle_edge = slot(root_edge->ChildTable,
                     (unsigned int)((va >> 25) & 2047u));
  if (!middle_edge) return false;
  leaf = slot(middle_edge->ChildTable,
              (unsigned int)((va >> 14) & 2047u));
  if (!leaf || !leaf->AuxIpa) return false;
  *guest_ipa = leaf->AuxIpa + (va & (G3_PAGE - 1u));
  return true;
}

bool AppleAgxGpuvaG3GraphLeafTableIpa(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long va, unsigned long long *table_ipa) {
  APPLE_AGX_GPUVA_G3_NODE *root, *middle;
  if (!graph || !graph->Created || graph->Uncertain || !table_ipa ||
      va >= (1ULL << 39)) return false;
  root = slot(graph->RootTable, (unsigned int)((va >> 36) & 7u));
  if (!root) return false;
  middle = slot(root->ChildTable, (unsigned int)((va >> 25) & 2047u));
  if (!middle) return false;
  *table_ipa = middle->AuxIpa;
  return true;
}

bool AppleAgxGpuvaG3GraphContainsRange(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned long long start_va, unsigned int bytes) {
  return AppleAgxGpuvaG3GraphContainsRangeAccess(
      graph, start_va, bytes, false);
}

/* Optional evidence follows the same walk and never influences acceptance. */
static bool missing_range(APPLE_AGX_GPUVA_G3_WALK_FAILURE *failure,
    unsigned long long start, unsigned long long page, unsigned int level,
    unsigned int index, unsigned int reason) {
  if (failure) {
    failure->Level = level;
    failure->Index = index;
    failure->Va = page < start ? start : page;
    failure->ComponentReason = reason;
    failure->Reason = page > (start & ~(G3_PAGE - 1u)) ?
        AppleAgxG3WalkTailShort : reason;
  }
  return false;
}

bool AppleAgxGpuvaG3GraphInspectRangeAccess(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long start_va,
    unsigned int bytes, bool write, APPLE_AGX_GPUVA_G3_WALK_FAILURE *failure) {
  unsigned long long va, end;
  APPLE_AGX_GPUVA_G3_NODE *root_edge, *middle_edge, *leaf;
  if (failure) {
    memset(failure, 0, sizeof(*failure));
    failure->Level = failure->Index = ~0u;
  }
  if (!bytes || start_va >= (1ULL << 39) ||
      bytes > (1ULL << 39) - start_va || !graph || !graph->Created ||
      graph->Uncertain) return false;
  end = start_va + bytes;
  for (va = start_va & ~(G3_PAGE - 1u); va < end; va += G3_PAGE) {
    unsigned int ri = (unsigned int)((va >> 36) & 7u);
    unsigned int mi = (unsigned int)((va >> 25) & 2047u);
    unsigned int li = (unsigned int)((va >> 14) & 2047u);
    root_edge = slot(graph->RootTable, ri);
    if (!root_edge) return missing_range(failure, start_va, va, 0u, ri,
                                         AppleAgxG3WalkNoRoot);
    middle_edge = slot(root_edge->ChildTable, mi);
    if (!middle_edge) return missing_range(failure, start_va, va, 1u, mi,
                                           AppleAgxG3WalkNoTable);
    leaf = slot(middle_edge->ChildTable, li);
    if (!leaf) return missing_range(failure, start_va, va, 2u, li,
                                    AppleAgxG3WalkLeafAbsent);
    if (!leaf->AuxIpa || (write && !leaf->Writable))
      return missing_range(failure, start_va, va, 2u, li,
                           AppleAgxG3WalkLeafNotPublished);
  }
  return true;
}

bool AppleAgxGpuvaG3GraphContainsRangeAccess(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long start_va,
    unsigned int bytes, bool write) {
  return AppleAgxGpuvaG3GraphInspectRangeAccess(graph, start_va, bytes, write, NULL);
}

bool AppleAgxGpuvaG3GraphContainsRangeAccessCached(
    APPLE_AGX_GPUVA_G3_GRAPH *graph, unsigned long long start_va,
    unsigned int bytes, bool write) {
  APPLE_AGX_GPUVA_G3_RANGE_PROOF candidate;
  unsigned long long va, end;
  unsigned int i;
  if (!bytes || start_va >= (1ULL << 39) ||
      bytes > (1ULL << 39) - start_va || !graph || !graph->Created ||
      graph->Uncertain) return false;
  end = start_va + bytes;
  if (((end + G3_PAGE - 1u) & ~(G3_PAGE - 1u)) - (start_va & ~(G3_PAGE - 1u)) <
      (unsigned long long)APPLE_AGX_GPUVA_G3_PROOF_MIN_PAGES * G3_PAGE)
    return AppleAgxGpuvaG3GraphInspectRangeAccess(graph, start_va, bytes, write, NULL);
  for (i = 0; i < APPLE_AGX_GPUVA_G3_PROOF_ENTRIES; ++i) {
    const APPLE_AGX_GPUVA_G3_RANGE_PROOF *p = &graph->Proofs[i];
    if (p->Valid && p->Va == start_va && p->Bytes == bytes &&
        p->RootIpa == graph->RootIpa && (p->Write || !write))
      return true;
  }
  memset(&candidate, 0, sizeof(candidate));
  candidate.Valid = 1u;
  for (va = start_va & ~(G3_PAGE - 1u); va < end; va += G3_PAGE) {
    unsigned int ri = (unsigned int)((va >> 36) & 7u);
    unsigned int mi = (unsigned int)((va >> 25) & 2047u);
    unsigned int li = (unsigned int)((va >> 14) & 2047u);
    APPLE_AGX_GPUVA_G3_NODE *root_edge = slot(graph->RootTable, ri);
    APPLE_AGX_GPUVA_G3_NODE *middle_edge, *leaf;
    if (!root_edge) return false;
    middle_edge = slot(root_edge->ChildTable, mi);
    if (!middle_edge) return false;
    leaf = slot(middle_edge->ChildTable, li);
    if (!leaf || !leaf->AuxIpa || (write && !leaf->Writable)) return false;
    /* the leaf table of this page (consecutive pages share it) */
    /* L3-P1b: a new segment per (leaf table, 32 MiB VA base) pair */
    if (!candidate.TableCount ||
        candidate.LeafTables[candidate.TableCount - 1u] != middle_edge->AuxIpa ||
        candidate.LeafVaBase[candidate.TableCount - 1u] != (va & ~((1ULL << 25) - 1u))) {
      if (candidate.TableCount == APPLE_AGX_GPUVA_G3_PROOF_TABLES)
        candidate.Valid = 0u;
      else {
        candidate.LeafVaBase[candidate.TableCount] = va & ~((1ULL << 25) - 1u);
        candidate.LeafTables[candidate.TableCount++] = middle_edge->AuxIpa;
      }
    }
  }
  if (candidate.Valid) {
    candidate.Va = start_va;
    candidate.Bytes = bytes;
    candidate.RootIpa = graph->RootIpa;
    candidate.Write = write ? 1u : 0u;
    /* an invalidated entry first; otherwise the oldest insertion */
    for (i = 0; i < APPLE_AGX_GPUVA_G3_PROOF_ENTRIES; ++i)
      if (!graph->Proofs[i].Valid) break;
    if (i == APPLE_AGX_GPUVA_G3_PROOF_ENTRIES)
      i = graph->NextProof++ % APPLE_AGX_GPUVA_G3_PROOF_ENTRIES;
    graph->Proofs[i] = candidate;
  }
  return true;
}

/* A private leaf is grafted into the actual current shadow root. VidMm may
 * supply the middle table; only the reserved leaf slot belongs to the KMD. */
bool AppleAgxGpuvaG3GraphAttachPrivate(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long va, unsigned long long middle, unsigned long long leaf) {
  APPLE_AGX_GPUVA_G3_NODE *root_edge, *leaf_edge;
  unsigned ri=(unsigned)(va>>36), mi=(unsigned)((va>>25)&2047u);
  bool new_leaf;
  if (!g) return false;
  g->AttachFailure =
      !g->Created || g->Uncertain ? 1u :
      va<(1ULL<<25) || va>=(1ULL<<39) || (va&0x1ffffffULL) ? 4u :
      !find_table(g,middle,1u) ? 5u : !find_table(g,leaf,2u) ? 6u : 0u;
  if (g->AttachFailure) return false;
  root_edge=find_edge(g->Parents,g->RootIpa,ri);
  if (root_edge) middle=root_edge->AuxIpa;
  leaf_edge=find_edge(g->Parents,middle,mi);
  /* SetRootPageTable is per context and VOID: another context of this
   * process may be running.  An existing exact link needs no publication,
   * so it does not wait for process quiescence (EXP1053 DWM poison). */
  if (root_edge && leaf_edge && leaf_edge->AuxIpa==leaf) return true;
  if (!AppleAgxGpuvaG3GraphReleaseRetained(g)) { g->AttachFailure=3u; return false; }
  if (g->JobInFlight || g->LeaseToken) {
    g->AttachFailure = g->JobInFlight ? 2u : 3u;
    return false;
  }
  if (leaf_edge && leaf_edge->AuxIpa!=leaf) { g->AttachFailure=7u; return false; }
  new_leaf=leaf_edge==0;
  if (!AppleAgxGpuvaG3GraphUpdateParent(g,middle,mi,leaf)) {
    g->AttachFailure=8u;
    return false;
  }
  if (!root_edge && !AppleAgxGpuvaG3GraphUpdateParent(g,g->RootIpa,ri,middle)) {
    g->AttachFailure=9u;
    if (new_leaf && !g->Uncertain &&
        !AppleAgxGpuvaG3GraphUpdateParent(g,middle,mi,0)) g->Uncertain=1u;
    return false;
  }
  return true;
}

/* Root parking must ignore only our own private branch, and must preserve
 * every ordinary mapping as a real nonempty-root conflict. rc80: the branch
 * may hold more private leaves (the TVB window) below the same middle table;
 * entry 0 is the private window's leaf and must be linked, the others may be
 * absent (they are re-linked after the move). */
bool AppleAgxGpuvaG3GraphCanDetachPrivateRootSet(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long root, const unsigned long long *vas,
    const unsigned long long *leaves, unsigned count) {
  APPLE_AGX_GPUVA_G3_NODE *edge, *private_edge;
  unsigned ri, i;
  if (!g || !vas || !leaves || !count || g->Uncertain || g->JobInFlight ||
      g->LeaseToken) return false;
  ri=(unsigned)(vas[0]>>36);
  for (i=0;i<count;++i)
    if (vas[i]<(1ULL<<25) || vas[i]>=(1ULL<<39) || (vas[i]&0x1ffffffULL) ||
        (unsigned)(vas[i]>>36)!=ri || !leaves[i]) return false;
  private_edge=find_edge(g->Parents,root,ri);
  if (!private_edge) {
    for (edge=g->Parents;edge;edge=edge->Next)
      if (edge->Ipa==root) return false;
    return true;
  }
  for (edge=g->Parents;edge;edge=edge->Next) {
    if (edge->Ipa==root && edge!=private_edge) return false;
    if (edge->Ipa==private_edge->AuxIpa) {
      for (i=0;i<count;++i)
        if (edge->Index==(unsigned)((vas[i]>>25)&2047u) &&
            edge->AuxIpa==leaves[i]) break;
      if (i==count) return false;
    }
  }
  edge=find_edge(g->Parents,private_edge->AuxIpa,(unsigned)((vas[0]>>25)&2047u));
  if (!edge || edge->AuxIpa!=leaves[0]) return false;
  return true;
}

bool AppleAgxGpuvaG3GraphCanDetachPrivateRoot(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long va, unsigned long long root, unsigned long long leaf) {
  return AppleAgxGpuvaG3GraphCanDetachPrivateRootSet(g,root,&va,&leaf,1u);
}

bool AppleAgxGpuvaG3GraphDetachPrivateRootSet(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long root, const unsigned long long *vas,
    const unsigned long long *leaves, unsigned count) {
  if (!AppleAgxGpuvaG3GraphReleaseRetained(g) ||
      !AppleAgxGpuvaG3GraphCanDetachPrivateRootSet(g,root,vas,leaves,count))
    return false;
  return AppleAgxGpuvaG3GraphUpdateParent(g,root,(unsigned)(vas[0]>>36),0);
}

bool AppleAgxGpuvaG3GraphDetachPrivateRoot(APPLE_AGX_GPUVA_G3_GRAPH *g,
    unsigned long long va, unsigned long long root, unsigned long long leaf) {
  return AppleAgxGpuvaG3GraphDetachPrivateRootSet(g,root,&va,&leaf,1u);
}

/* V1: BeginJob of a graph attached to an enabled slot table. A held lease
 * needs JOB_BEGIN only. Otherwise lease a slot the table picks; a slot the
 * broker refuses as occupied (BUSY) or not clean (OWNERSHIP) is quarantined
 * and the next one tried, at most Count times. */
static bool begin_retained(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  APPLE_AGX_GPUVA_G3_SLOTS *table = graph->SlotTable;
  AGX_GPUVA_V5_REQUEST request = {0};
  AGX_GPUVA_V5_RESPONSE response = {0};
  unsigned int attempt, slot;
  if (!graph->Created || graph->Uncertain || graph->JobInFlight) return false;
  if (graph->LeaseToken) {
    if (!slot_in_table(table, graph->Slot) ||
        table->Owner[graph->Slot] != graph) return false;
    ++table->Reuses;
  }
  for (attempt = 0u; !graph->LeaseToken; ++attempt) {
    if (attempt >= table->Count || !(slot = slot_pick(graph))) return false;
    request = (AGX_GPUVA_V5_REQUEST){0};
    request.Command = AGX_GPUVA_V5_LEASE;
    request.Slot = slot;
    if (!call_with_response(graph, &request, &response) || !response.Token) {
      if (!graph->Uncertain && graph->LastStatus == 0u) graph->Uncertain = 1u;
      if (graph->Uncertain || (graph->LastStatus != 3u && graph->LastStatus != 4u))
        return false;
      slot_quarantine(table, slot);
      continue;
    }
    graph->LeaseToken = response.Token;
    graph->Slot = slot;
    graph->PreferredSlot = slot;
    table->Owner[slot] = graph;
    ++table->Leases;
  }
  request = (AGX_GPUVA_V5_REQUEST){0};
  request.Command = AGX_GPUVA_V5_JOB_BEGIN;
  request.Slot = graph->Slot;
  request.Token = graph->LeaseToken;
  if (!call(graph, &request)) {
    graph->Uncertain = 1u;
    return false;
  }
  graph->JobInFlight = 1u;
  table->LastUse[graph->Slot] = ++table->Clock;
  return true;
}

bool AppleAgxGpuvaG3GraphBeginJob(APPLE_AGX_GPUVA_G3_GRAPH *graph,
    unsigned int slot) {
  AGX_GPUVA_V5_REQUEST request = {0};
  AGX_GPUVA_V5_RESPONSE response = {0};
  if (graph && retained(graph)) return begin_retained(graph);
  if (!graph || !graph->Created || graph->Uncertain || graph->LeaseToken ||
      graph->JobInFlight || slot == 0u || slot >= 63u) return false;
  request.Command = AGX_GPUVA_V5_LEASE;
  request.Slot = slot;
  if (!call_with_response(graph, &request, &response) || !response.Token) {
    if (!graph->Uncertain && graph->LastStatus == 0u)
      graph->Uncertain = 1u;
    return false;
  }
  graph->LeaseToken = response.Token;
  graph->Slot = slot;
  request = (AGX_GPUVA_V5_REQUEST){0};
  request.Command = AGX_GPUVA_V5_JOB_BEGIN;
  request.Slot = slot;
  request.Token = graph->LeaseToken;
  if (!call(graph, &request)) {
    graph->Uncertain = 1u;
    return false;
  }
  graph->JobInFlight = 1u;
  return true;
}

bool AppleAgxGpuvaG3GraphBeginLeasedJob(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  if (!graph || !retained(graph) || !graph->LeaseToken) return false;
  return begin_retained(graph);
}

bool AppleAgxGpuvaG3GraphBeginNestedJob(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  if (!graph || !graph->Created || graph->Uncertain || !graph->LeaseToken ||
      !graph->JobInFlight || graph->JobNested) return false;
  graph->JobNested = 1u;
  return true;
}

bool AppleAgxGpuvaG3GraphEndJob(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  AGX_GPUVA_V5_REQUEST request = {0};
  if (!graph || !graph->JobInFlight || !graph->LeaseToken ||
      graph->Uncertain) return false;
  /* rc102: the older of two jobs ended; the newer keeps the lease. */
  if (graph->JobNested) {
    graph->JobNested = 0u;
    return true;
  }
  request.Command = AGX_GPUVA_V5_JOB_END;
  request.Slot = graph->Slot;
  request.Token = graph->LeaseToken;
  if (!call(graph, &request)) {
    graph->Uncertain = 1u;
    return false;
  }
  graph->JobInFlight = 0u;
  /* V1: the lease stays with the graph (rule R releases it before any
   * translation change; another graph may steal it while idle). */
  if (retained(graph) && graph->Slot <= APPLE_AGX_GPUVA_G3_RETAINED_SLOTS_MAX) {
    graph->SlotTable->LastUse[graph->Slot] = ++graph->SlotTable->Clock;
    return true;
  }
  request.Command = AGX_GPUVA_V5_RELEASE;
  if (!call(graph, &request)) {
    graph->Uncertain = 1u;
    return false;
  }
  graph->LeaseToken = 0ULL;
  graph->Slot = 0u;
  return true;
}

bool AppleAgxGpuvaG3GraphDestroy(APPLE_AGX_GPUVA_G3_GRAPH *graph) {
  AGX_GPUVA_V5_REQUEST request = {0};
  APPLE_AGX_GPUVA_G3_NODE *item;
  unsigned int level;
  if (graph && graph->Created && !AppleAgxGpuvaG3GraphReleaseRetained(graph))
    return false;
  if (!graph || !graph->Created || graph->Uncertain ||
      graph->LeaseToken || graph->JobInFlight) return false;
  proof_invalidate(graph, 0ULL, ~0u);
  while (graph->Leaves) {
    item = graph->Leaves;
    if (!AppleAgxGpuvaG3GraphUpdateLeaf(graph, item->Ipa,
                                         item->Index, 0ULL, false)) return false;
  }
  while (graph->Backings) {
    item = graph->Backings;
    request = (AGX_GPUVA_V5_REQUEST){0};
    request.Command = AGX_GPUVA_V5_REVOKE_BACKING;
    request.AuxIpa = item->Ipa;
    request.AllocationGeneration = item->Generation;
    if (!call(graph, &request)) return false;
    release_grant(graph, item);
  }
  while (graph->Parents) {
    item = graph->Parents;
    if (!AppleAgxGpuvaG3GraphUpdateParent(graph, item->Ipa,
                                           item->Index, 0ULL)) return false;
  }
  for (level = 3u; level > 0u; --level) {
    APPLE_AGX_GPUVA_G3_NODE *next;
    for (item = graph->Tables; item; item = next) {
      next = item->Next;
      if (item->Level != level - 1u || item->Ipa == graph->RootIpa) continue;
      request = (AGX_GPUVA_V5_REQUEST){0};
      request.Command = AGX_GPUVA_V5_REVOKE_TABLE;
      request.TableIpa = item->Ipa;
      request.Index = item->Level;
      if (!call(graph, &request)) return false;
      remove_node(graph, &graph->Tables, item);
    }
  }
  request = (AGX_GPUVA_V5_REQUEST){0};
  request.Command = AGX_GPUVA_V5_DESTROY;
  if (!call(graph, &request)) return false;
  while (graph->Tables) remove_node(graph, &graph->Tables, graph->Tables);
  if (graph->SpareNode) put_node(graph, graph->SpareNode);
  graph->SpareNode = 0;
  free_slabs(graph);
  /* No backing is left; the index goes back with the process. */
  if (graph->BackingIndex) move_backings(graph, 0, 0u);
  graph->Created = 0u;
  graph->LiveAdditive = 0u;
  graph->RootIpa = 0ULL;
  graph->RootTable = 0;
  return true;
}
