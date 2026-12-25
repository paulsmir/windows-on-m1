#include "apple_agx_gpuva_g3_graph.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct fixture {
  AGX_GPUVA_V5_REQUEST request;
  AGX_GPUVA_V5_RESPONSE response;
  unsigned int commands[32], count, bulk;
};

static bool write64(void *opaque, unsigned offset, unsigned long long value) {
  struct fixture *f = opaque;
  if (offset < AGX_GPUVA_V5_OFFSET ||
      offset + 8u > AGX_GPUVA_V5_OFFSET + sizeof(f->request)) return false;
  memcpy((unsigned char *)&f->request + offset - AGX_GPUVA_V5_OFFSET,
         &value, sizeof(value));
  return true;
}
static bool write32(void *opaque, unsigned offset, unsigned int value) {
  struct fixture *f = opaque;
  if (offset != AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL || value != 1u ||
      f->request.Version != AGX_GPUVA_V5_VERSION ||
      (!f->bulk && f->count >= 32u)) return false;
  if (f->count < 32u) f->commands[f->count] = f->request.Command;
  ++f->count;
  memset(&f->response, 0, sizeof(f->response));
  f->response.Receipt = f->request.Sequence;
  f->response.Epoch = 7u;
  if (f->request.Command == AGX_GPUVA_V5_LEASE)
    f->response.Token = 0x77u;
  return true;
}
static bool read64(void *opaque, unsigned offset, unsigned long long *value) {
  struct fixture *f = opaque;
  if (offset < AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET ||
      offset + 8u > AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET +
                        sizeof(f->response)) return false;
  memcpy(value, (const unsigned char *)&f->response + offset -
      AGX_GPUVA_V5_OFFSET - AGX_GPUVA_V5_RESPONSE_OFFSET, sizeof(*value));
  return true;
}
static void barrier(void *opaque) { (void)opaque; }
static void *allocate(void *opaque, unsigned long long bytes) {
  (void)opaque; return malloc((size_t)bytes);
}
static void release(void *opaque, void *ptr) { (void)opaque; free(ptr); }

static unsigned long long update_visits;
static unsigned long long scaling_visits(unsigned int leaves) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  unsigned long long ipa = 0, visits;
  f.bulk = 1u;
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10004000ULL, 1u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10000000ULL, 0u,
                                          0x10004000ULL));
  for (unsigned int t = 0; t < (leaves + 2047u) / 2048u; ++t) {
    unsigned long long table = 0x10008000ULL + t * 0x4000ULL;
    assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, table, 2u));
    assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10004000ULL, t, table));
    for (unsigned int i = 0; i < 2048u && t * 2048u + i < leaves; ++i)
      assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph, table, i,
          0x20000000ULL + (t * 2048u + i) * 0x4000ULL, true));
  }
  AppleAgxGpuvaG3LookupStatsReset();
  assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, 0u, &ipa));
  assert(ipa == 0x20000000ULL);
  visits = AppleAgxGpuvaG3LookupStatsVisits();
  /* Remap, unmap and remap one leaf: leaf, backing and list lookups must not
   * walk the other mappings of the process. */
  AppleAgxGpuvaG3LookupStatsReset();
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph, 0x10008000ULL, 0u,
                                        0x60000000ULL, true));
  assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, 0u, &ipa));
  assert(ipa == 0x60000000ULL);
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph, 0x10008000ULL, 0u,
                                        0ULL, false));
  update_visits = AppleAgxGpuvaG3LookupStatsVisits();
  assert(!AppleAgxGpuvaG3GraphTranslateVa(&graph, 0u, &ipa));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10020000ULL, 0u));
  assert(AppleAgxGpuvaG3GraphBindRoot(&graph, 0x10020000ULL));
  assert(!AppleAgxGpuvaG3GraphTranslateVa(&graph, 0u, &ipa));
  assert(AppleAgxGpuvaG3GraphBindRoot(&graph, 0x10000000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph, 0x10008000ULL, 0u,
                                        0x20000000ULL, true));
  assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, 0u, &ipa));
  assert(ipa == 0x20000000ULL);
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
  return visits;
}

static unsigned long long frame_visits(unsigned int frames) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  static APPLE_AGX_GPUVA_G3_REGISTRY registry;
  unsigned long long visits;
  memset(&registry, 0, sizeof(registry));
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  graph.Registry = &registry;
  for (unsigned int i = 0; i < frames; ++i)
    assert(AppleAgxGpuvaG3MappingAcquire(&graph,
        0x40000000ULL + (unsigned long long)i * 0x4000ULL));
  AppleAgxGpuvaG3LookupStatsReset();
  /* A new frame, a repeat reference and both releases. */
  assert(AppleAgxGpuvaG3MappingAcquire(&graph, 0x30000000ULL));
  assert(AppleAgxGpuvaG3MappingAcquire(&graph, 0x30001000ULL));
  AppleAgxGpuvaG3MappingRelease(&graph, 0x30001000ULL);
  AppleAgxGpuvaG3MappingRelease(&graph, 0x30000000ULL);
  visits = AppleAgxGpuvaG3LookupStatsVisits();
  assert(!graph.Uncertain);
  for (unsigned int i = 0; i < frames; ++i)
    AppleAgxGpuvaG3MappingRelease(&graph,
        0x40000000ULL + (unsigned long long)i * 0x4000ULL);
  assert(!graph.Uncertain && registry.Frames == 0);
  return visits;
}

static void lookup_scale(void) {
  unsigned long long small = scaling_visits(64u), small_update;
  unsigned long long large, large_update;
  small_update = update_visits;
  large = scaling_visits(8192u);
  large_update = update_visits;
  assert(large <= small + 3u);
  assert(large_update <= small_update + 16u);
  assert(frame_visits(8192u) <= frame_visits(64u) + 16u);
}

/* Growing index. Real bugs: an entry lost or doubled by a move (a frame or a
 * backing registered twice, a reference never released), chains that still
 * grow with the mapped memory, a switch-off that keeps the memory or loses an
 * entry, a refused allocation that breaks the lookup, a leak at teardown. */
struct counted { unsigned long long live; unsigned int refuse; };
static void *allocate_counted(void *opaque, unsigned long long bytes) {
  struct counted *c = opaque;
  if (c->refuse && bytes >= 0x8000u * sizeof(void *)) return 0;
  ++c->live;
  return malloc((size_t)bytes);
}
static void release_counted(void *opaque, void *ptr) {
  struct counted *c = opaque;
  if (ptr) { assert(c->live); --c->live; }
  free(ptr);
}
#define INDEX_LEAVES 34816u /* 17 tables: past the second growth at 32768 */
static unsigned long long index_page(unsigned int i) {
  /* A permutation with holes, so that no order of the entries helps. */
  return 0x100000000ULL + (unsigned long long)(i * 7919u % 65536u) * 0x4000ULL;
}
static void index_leaf(APPLE_AGX_GPUVA_G3_GRAPH *g, unsigned int i, bool map) {
  const unsigned long long table = 0x10008000ULL + (i / 2048u) * 0x4000ULL;
  if (map) assert(AppleAgxGpuvaG3MappingAcquire(g, index_page(i)));
  assert(AppleAgxGpuvaG3GraphUpdateLeafBacking(g, table, i % 2048u,
      map ? index_page(i) : 0ULL, map, AppleAgxGpuvaG3SystemBacking));
  if (!map) AppleAgxGpuvaG3MappingRelease(g, index_page(i));
  assert(!g->Uncertain);
}
static unsigned int index_check(APPLE_AGX_GPUVA_G3_GRAPH *g) {
  APPLE_AGX_GPUVA_G3_REGISTRY *r = g->Registry;
  APPLE_AGX_GPUVA_G3_FRAME *f;
  APPLE_AGX_GPUVA_G3_NODE *n;
  unsigned int i, count = 0u;
  for (i = 0u; i < (r->FrameIndex ? 1u << r->FrameIndexBits : 4096u); ++i)
    for (f = r->FrameIndex ? r->FrameIndex[i] : r->FrameBuckets[i]; f;
         f = f->HashNext) ++count;
  assert(count == r->FrameCount);
  if (r->FrameIndex)
    for (i = 0u; i < 4096u; ++i) assert(!r->FrameBuckets[i]);
  for (f = r->Frames; f; f = f->Next) { assert(f->Mappings == 1u && f->Grants == 1u); --count; }
  assert(!count);
  for (i = 0u; i < (g->BackingIndex ? 1u << g->BackingIndexBits : 4096u); ++i)
    for (n = g->BackingIndex ? g->BackingIndex[i] : g->BackingBuckets[i]; n;
         n = n->HashNext) ++count;
  assert(count == g->BackingCount);
  if (g->BackingIndex)
    for (i = 0u; i < 4096u; ++i) assert(!g->BackingBuckets[i]);
  for (n = g->Backings; n; n = n->Next) { assert(n->References == 1u); --count; }
  assert(!count);
  return (unsigned int)r->FrameCount;
}
/* mode 0: off, 1: on, 2: on, memory refused, 3: on, then off half way.
 * Returns the broker calls of the whole life, which no mode may change. */
static unsigned int index_life(unsigned int mode, unsigned long long *visits) {
  struct fixture f = {0};
  struct counted memory = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  static APPLE_AGX_GPUVA_G3_GRAPH graph;
  static APPLE_AGX_GPUVA_G3_REGISTRY registry;
  unsigned int i;
  f.bulk = 1u;
  memory.refuse = mode == 2u;
  memset(&registry, 0, sizeof(registry));
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate_counted, release_counted, &memory));
  graph.Registry = &registry;
  AppleAgxGpuvaG3RegistrySetIndexGrow(&registry, mode != 0u, release_counted, &memory);
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10004000ULL, 1u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10000000ULL, 0u, 0x10004000ULL));
  for (i = 0u; i < INDEX_LEAVES; ++i) {
    if (i % 2048u == 0u) {
      const unsigned long long table = 0x10008000ULL + (i / 2048u) * 0x4000ULL;
      assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, table, 2u));
      assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10004000ULL, i / 2048u, table));
    }
    if (mode == 3u && i == INDEX_LEAVES - 1000u) {
      assert(registry.FrameIndex && graph.BackingIndex);
      AppleAgxGpuvaG3RegistrySetIndexGrow(&registry, false, release_counted, &memory);
      assert(!registry.FrameIndex && graph.BackingIndex);
    }
    index_leaf(&graph, i, true);
  }
  assert(index_check(&graph) == INDEX_LEAVES);
  if (mode == 1u) {
    assert(registry.FrameIndexBits == 18u && graph.BackingIndexBits == 18u);
    assert(registry.IndexGrows == 4u && !registry.IndexFailures);
    assert(registry.IndexBytes == 2u * (1ULL << 18) * sizeof(void *));
  } else {
    assert(!registry.FrameIndex && !graph.BackingIndex && !registry.IndexBytes);
    assert((registry.IndexFailures != 0u) == (mode == 2u));
  }
  /* One more page, mapped and unmapped. */
  AppleAgxGpuvaG3LookupStatsReset();
  assert(AppleAgxGpuvaG3MappingAcquire(&graph, 0x300000000ULL));
  AppleAgxGpuvaG3MappingRelease(&graph, 0x300000000ULL);
  for (i = 0u; i < 1024u; ++i) index_leaf(&graph, i * 16u, false);
  *visits = AppleAgxGpuvaG3LookupStatsVisits();
  (void)index_check(&graph);
  for (i = 0u; i < 1024u; ++i) index_leaf(&graph, i * 16u, true);
  assert(index_check(&graph) == INDEX_LEAVES);
  for (i = 0u; i < INDEX_LEAVES; ++i) index_leaf(&graph, i, false);
  assert(!registry.Frames && !registry.FrameCount && !graph.BackingCount);
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
  AppleAgxGpuvaG3RegistrySetIndexGrow(&registry, false, release_counted, &memory);
  assert(!registry.IndexBytes && !memory.live);
  return f.count;
}
static void index_growth(void) {
  unsigned long long off, on, refused, back;
  const unsigned int calls = index_life(0u, &off);
  assert(index_life(1u, &on) == calls);
  assert(index_life(2u, &refused) == calls);
  assert(index_life(3u, &back) == calls);
  assert(on * 2u < off);
  assert(refused > on && back > on);
}

/* Node slab. Real bugs: a slab node given to the allocator's free or a pool
 * node kept (every pointer the allocator gets back must be one it gave), a
 * node handed out twice, stale fields in a reused node, chunks that outlive
 * the process or a refused creation, a refused chunk that fails the map, and
 * any change of a broker call or a lookup result. */
struct tracked { void *live[8192]; unsigned int count, calls, refuse, chunks; };
static void *allocate_tracked(void *opaque, unsigned long long bytes) {
  struct tracked *t = opaque;
  const bool chunk = bytes == APPLE_AGX_GPUVA_G3_SLAB_BYTES;
  void *p;
  /* 1: every chunk, 2: every second chunk */
  if (chunk && (t->refuse == 1u || (t->refuse == 2u && (++t->chunks & 1u))))
    return 0;
  p = malloc((size_t)bytes);
  assert(p && t->count < 8192u);
  memset(p, 0xa5, (size_t)bytes);
  t->live[t->count++] = p;
  ++t->calls;
  return p;
}
static void release_tracked(void *opaque, void *ptr) {
  struct tracked *t = opaque;
  unsigned int i = t->count;
  while (i && t->live[i - 1u] != ptr) --i;
  assert(i); /* never the inside of a chunk, never twice */
  t->live[i - 1u] = t->live[--t->count];
  free(ptr);
}
static unsigned long long slab_page(unsigned int i) {
  return 0x100000000ULL + (unsigned long long)i * 0x4000ULL;
}
static void slab_check(APPLE_AGX_GPUVA_G3_GRAPH *g, unsigned int leaves) {
  const APPLE_AGX_GPUVA_G3_NODE *n;
  unsigned int count = 0u;
  for (n = g->Leaves; n; n = n->Next, ++count)
    assert(n->FromSlab <= 1u && !n->Slots && n->AuxIpa && !n->SystemRetired);
  assert(count == leaves);
  for (n = g->Backings; n; n = n->Next, --count)
    assert(n->References == 1u && !n->Slots && !n->AuxIpa);
  assert(!count);
}
#define SLAB_LEAVES 2048u
static unsigned int slab_life(bool on, unsigned int refuse,
                              unsigned int *allocator_calls) {
  static struct tracked memory;
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  static APPLE_AGX_GPUVA_G3_GRAPH graph;
  static APPLE_AGX_GPUVA_G3_REGISTRY registry;
  const unsigned long long table = 0x10008000ULL;
  unsigned long long ipa, chunks;
  unsigned int i, round;
  f.bulk = 1u;
  memset(&memory, 0, sizeof(memory));
  memory.refuse = refuse;
  memset(&registry, 0, sizeof(registry));
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate_tracked, release_tracked, &memory));
  graph.Registry = &registry;
  graph.NodeSlab = on;
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphReserveNode(&graph));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10004000ULL, 1u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10000000ULL, 0u, 0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, table, 2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph, 0x10004000ULL, 0u, table));
  for (i = 0u; i < SLAB_LEAVES; ++i)
    assert(AppleAgxGpuvaG3GraphUpdateLeafBacking(&graph, table, i,
        slab_page(i), true, AppleAgxGpuvaG3LocalBacking));
  slab_check(&graph, SLAB_LEAVES);
  chunks = registry.SlabChunks;
  /* Unmapped pages feed the next ones: the same memory again and again. */
  for (round = 1u; round < 4u; ++round) {
    for (i = round; i < SLAB_LEAVES; i += 3u)
      assert(AppleAgxGpuvaG3GraphUpdateLeafBacking(&graph, table, i, 0ULL,
          false, AppleAgxGpuvaG3LocalBacking));
    for (i = round; i < SLAB_LEAVES; i += 3u)
      assert(AppleAgxGpuvaG3GraphUpdateLeafBacking(&graph, table, i,
          slab_page(i + round * SLAB_LEAVES), i & 1u, AppleAgxGpuvaG3LocalBacking));
    slab_check(&graph, SLAB_LEAVES);
    for (i = round; i < SLAB_LEAVES; i += 3u) {
      assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, i * 0x4000ULL + 5u, &ipa));
      assert(ipa == slab_page(i + round * SLAB_LEAVES) + 5u);
    }
  }
  if (!refuse) assert(registry.SlabChunks == chunks);
  assert(registry.SlabChunkPeak >= chunks);
  assert((registry.SlabNodes != 0u) == (on && refuse != 1u));
  assert((registry.SlabRefused != 0u) == (on && refuse != 0u));
  if (on && !refuse)
    assert(chunks == (2u * SLAB_LEAVES + 6u + APPLE_AGX_GPUVA_G3_SLAB_NODES - 1u) /
                         APPLE_AGX_GPUVA_G3_SLAB_NODES);
  *allocator_calls = memory.calls;
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
  assert(!memory.count && !registry.SlabChunks && !graph.Slabs && !graph.FreeNodes);
  /* A creation that the broker refuses gives everything back as well. */
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 2u, 1u,
                                  allocate_tracked, release_tracked, &memory));
  graph.Registry = &registry;
  graph.NodeSlab = on;
  round = f.count;
  f.bulk = 0u;
  f.count = 32u; /* the doorbell fails */
  assert(!AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(!memory.count && !registry.SlabChunks);
  return round;
}
static void node_slab(void) {
  unsigned int off, on, refused, mixed;
  const unsigned int calls = slab_life(false, 0u, &off);
  assert(slab_life(true, 0u, &on) == calls);
  assert(slab_life(true, 1u, &refused) == calls);
  assert(slab_life(true, 2u, &mixed) == calls);
  assert(sizeof(APPLE_AGX_GPUVA_G3_SLAB) + (APPLE_AGX_GPUVA_G3_SLAB_NODES - 1u) *
             sizeof(APPLE_AGX_GPUVA_G3_NODE) <= APPLE_AGX_GPUVA_G3_SLAB_BYTES);
  /* Leaves, backings: only tables' slots and chunks are left. */
  assert(refused == off && on < 32u && mixed < off);
}

static void level_reuse(void) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  unsigned int before;
  static const unsigned int retire[] = {
      AGX_GPUVA_V5_UPDATE_LEAF, AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_REVOKE_TABLE, AGX_GPUVA_V5_REGISTER_TABLE};
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10004000ULL,1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10008000ULL,2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10000000ULL,0u,
                                          0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10004000ULL,0u,
                                          0x10008000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20000000ULL,true));
  /* Still reachable from the root: a level change is a real conflict. */
  before = f.count;
  assert(!AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10008000ULL,1u));
  assert(f.count == before);
  /* EXP847: VidMm frees the subtree by clearing only the root link; the
   * freed level-1 table still holds its stale link to the leaf page. */
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10000000ULL,0u,0ULL));
  before = f.count;
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10008000ULL,1u));
  assert(f.commands[before] == AGX_GPUVA_V5_UPDATE_PARENT);
  before++;
  assert(f.count - before == sizeof(retire)/sizeof(retire[0]));
  for (unsigned i = 0; i < f.count - before; i++)
    assert(f.commands[before + i] == retire[i]);
  assert(f.request.Index == 1u);
  /* The reused page is now a level-1 table the root may link. */
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10000000ULL,1u,
                                          0x10008000ULL));
  /* The root is never retired. */
  assert(!AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10000000ULL,1u));
}

/* SetRootPageTable is per context and cannot fail; another context of the
 * same process may be executing.  Re-attaching the already linked private
 * branch changes nothing and must not depend on process quiescence, while a
 * real link change still requires it. */
static void private_attach_is_idempotent_while_busy(void) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  const unsigned long long va = 1ULL << 36;
  f.bulk = 1u;
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10004000ULL, 1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x10008000ULL, 2u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph, 0x1000c000ULL, 2u));
  graph.JobInFlight = 1u;
  assert(!AppleAgxGpuvaG3GraphAttachPrivate(&graph, va, 0x10004000ULL,
                                            0x10008000ULL));
  assert(graph.AttachFailure == 2u);
  graph.JobInFlight = 0u;
  assert(AppleAgxGpuvaG3GraphAttachPrivate(&graph, va, 0x10004000ULL,
                                           0x10008000ULL));
  unsigned int commands = f.count;
  graph.JobInFlight = 1u;
  assert(AppleAgxGpuvaG3GraphAttachPrivate(&graph, va, 0x10004000ULL,
                                           0x10008000ULL));
  assert(f.count == commands && graph.AttachFailure == 0u);
  assert(!AppleAgxGpuvaG3GraphAttachPrivate(&graph, va, 0x10004000ULL,
                                            0x1000c000ULL));
  graph.LeaseToken = 9u;
  graph.JobInFlight = 0u;
  assert(AppleAgxGpuvaG3GraphAttachPrivate(&graph, va, 0x10004000ULL,
                                           0x10008000ULL));
  assert(f.count == commands);
  graph.LeaseToken = 0u;
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Permission is per created owner, never inherited after destroy/recreate;
 * live graphs may add only previously absent native entries. */
static void live_negotiation_lifecycle(void) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH g;
  f.bulk = 1u;
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&g, &client, 1, 1, allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&g, 0x10000000ULL, false));
  assert(!g.LiveAdditive);
  assert(AppleAgxGpuvaG3GraphRegisterTable(&g, 0x10004000ULL, 1));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&g, 0x10008000ULL, 2));
  g.JobInFlight = 1;
  assert(!AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10000000ULL, 0, 0x10004000ULL));
  assert(!AppleAgxGpuvaG3GraphNegotiateLive(&g, true));
  g.JobInFlight = 0;
  assert(AppleAgxGpuvaG3GraphNegotiateLive(&g, true));
  assert(f.request.Command == AGX_GPUVA_V5_NEGOTIATE_LIVE && f.request.Token == 2 &&
         f.request.AllocationGeneration == 1 && !f.request.Flags);
  g.JobInFlight = 1;
  assert(AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10000000ULL, 0, 0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10004000ULL, 0, 0x10008000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&g, 0x10008000ULL, 0, 0x20000000ULL, true));
  assert(!AppleAgxGpuvaG3GraphUpdateLeaf(&g, 0x10008000ULL, 0, 0, false));
  assert(!AppleAgxGpuvaG3GraphUpdateLeaf(&g, 0x10008000ULL, 0, 0x20004000ULL, true));
  assert(!AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10004000ULL, 0, 0));
  assert(!AppleAgxGpuvaG3GraphRegisterTable(&g, 0x10008000ULL, 1));
  g.JobInFlight = 0;
  assert(AppleAgxGpuvaG3GraphDestroy(&g));
  assert(!g.LiveAdditive);
  assert(AppleAgxGpuvaG3GraphCreate(&g, 0x10000000ULL, false));
  assert(!g.LiveAdditive);
  assert(AppleAgxGpuvaG3GraphDestroy(&g));
}

int main(void) {
  live_negotiation_lifecycle();
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  static const unsigned int order[] = {
      AGX_GPUVA_V5_CREATE, AGX_GPUVA_V5_REGISTER_TABLE,
      AGX_GPUVA_V5_REGISTER_TABLE, AGX_GPUVA_V5_UPDATE_PARENT,
      AGX_GPUVA_V5_UPDATE_PARENT, AGX_GPUVA_V5_REGISTER_BACKING,
      AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REGISTER_BACKING, AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_REGISTER_BACKING, AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_FLUSH_TLB,
      AGX_GPUVA_V5_LEASE, AGX_GPUVA_V5_JOB_BEGIN,
      AGX_GPUVA_V5_JOB_END, AGX_GPUVA_V5_RELEASE,
      AGX_GPUVA_V5_UPDATE_LEAF, AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_UPDATE_PARENT, AGX_GPUVA_V5_UPDATE_PARENT,
      AGX_GPUVA_V5_REVOKE_TABLE, AGX_GPUVA_V5_REVOKE_TABLE,
      AGX_GPUVA_V5_DESTROY};
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10004000ULL,1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10008000ULL,2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10000000ULL,0u,
                                          0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10004000ULL,0u,
                                          0x10008000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20000000ULL,true));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20004000ULL,false));
  assert(AppleAgxGpuvaG3GraphContainsRangeAccess(
      &graph, 0x20000u, 0x4000u, false));
  assert(!AppleAgxGpuvaG3GraphContainsRangeAccess(
      &graph, 0x20000u, 0x4000u, true));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20000000ULL,true));
  assert(AppleAgxGpuvaG3GraphContainsRangeAccess(
      &graph, 0x20000u, 0x4000u, true));
  assert(!AppleAgxGpuvaG3GraphContainsRangeAccess(
      &graph, 0x23fffu, 2u, true));
  assert(!AppleAgxGpuvaG3GraphContainsRangeAccess(
      &graph, (1ULL << 39) - 1u, 2u, false));
  assert(AppleAgxGpuvaG3GraphFlush(&graph,0u,0u));
  assert(AppleAgxGpuvaG3GraphContainsRange(&graph, 0x20000u, 0x1000u));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&graph, 0x24000u, 0x1000u));
  {
    unsigned long long ipa = 0;
    assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, 0x21234u, &ipa));
    assert(ipa == 0x20001234ULL);
  }
  assert(AppleAgxGpuvaG3GraphBeginJob(&graph, 1u));
  assert(!AppleAgxGpuvaG3GraphDestroy(&graph));
  assert(AppleAgxGpuvaG3GraphEndJob(&graph));
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
  assert(f.count == sizeof(order)/sizeof(order[0]));
  for (unsigned i=0;i<f.count;i++) assert(f.commands[i] == order[i]);
  level_reuse();
  lookup_scale();
  index_growth();
  node_slab();
  private_attach_is_idempotent_while_busy();
  return 0;
}
