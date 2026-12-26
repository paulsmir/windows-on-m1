#ifndef APPLE_AGX_G3_PRIVATE_STORAGE_H
#define APPLE_AGX_G3_PRIVATE_STORAGE_H
#include "apple_agx_g3_private_pool.h"
#include "apple_agx_g4_submit.h"
#include <string.h>

/* TVB heap blocks are 128 KiB (Asahi buffer.rs BLOCK_SIZE); the process
 * window holds 32, matching AppleAgxG4SceneRequiredBytes. rc80: the KMD
 * continues the heap into its TVB window (apple_agx_g3_tvb.h), backed from
 * slab leases; the lists below already name those blocks. */
#define APPLE_AGX_G3_PRIVATE_HEAP_BLOCK 0x20000u
#define APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS 32u
#define APPLE_AGX_G3_PRIVATE_HEAP_UNITS \
  (APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS*(APPLE_AGX_G3_PRIVATE_HEAP_BLOCK/ \
                                     APPLE_AGX_G3_PRIVATE_UNIT))
/* Enough for a heap whose every unit is a run of its own. */
#define APPLE_AGX_G3_PRIVATE_HEAP_GROWS (APPLE_AGX_G3_PRIVATE_HEAP_UNITS-1u)
typedef struct {
  unsigned long long Owner, Generation, VaBase;
  /* Page list, block list, and the first run of the heap. */
  APPLE_AGX_G3_PRIVATE_EXTENT Extents[3];
  /* Further runs of the heap, VA-contiguous after Extents[2], and later
   * blocks (Asahi buffer.rs ensure_blocks); Blocks of the 32-block window are
   * backed, never fewer. A run need not end where a block does. */
  APPLE_AGX_G3_PRIVATE_EXTENT Grown[APPLE_AGX_G3_PRIVATE_HEAP_GROWS];
  unsigned GrownCount, Blocks;
} APPLE_AGX_G3_PRIVATE_MANAGER;

static inline unsigned AppleAgxG3PrivateManagerExtentCount(
    const APPLE_AGX_G3_PRIVATE_MANAGER *m) {
  return m && m->Generation ? 3u+m->GrownCount : 0u;
}
static inline APPLE_AGX_G3_PRIVATE_EXTENT *AppleAgxG3PrivateManagerExtent(
    APPLE_AGX_G3_PRIVATE_MANAGER *m, unsigned i) {
  if (!m || i>=AppleAgxG3PrivateManagerExtentCount(m)) return 0;
  return i<3u ? &m->Extents[i] : &m->Grown[i-3u];
}
/* Backs and zeroes heap blocks [Blocks, blocks) from as many free runs of the
 * pool as it takes: one if one is long enough, else the longest first. The heap
 * needs contiguous GPU addresses only: Asahi buffer.rs allocates each block by
 * itself, the firmware reads GPU page numbers from the lists, and every 16 KiB
 * page has its own leaf entry (the TVB window, apple_agx_g3_tvb.h, already
 * backs one block from two 64 KiB granules). So free units are not refused for
 * lying apart. 0: refused, pool and manager unchanged. */
static inline int AppleAgxG3PrivateBackHeap(APPLE_AGX_G3_PRIVATE_POOL *pool,
    unsigned long long owner, unsigned char *cpu,
    APPLE_AGX_G3_PRIVATE_MANAGER *m, unsigned blocks) {
  const unsigned per_block=APPLE_AGX_G3_PRIVATE_HEAP_BLOCK/APPLE_AGX_G3_PRIVATE_UNIT;
  const unsigned before=m->Blocks ? 1u+m->GrownCount : 0u;
  unsigned at=m->Blocks*per_block, left=(blocks-m->Blocks)*per_block, runs=before;
  unsigned decision=AppleAgxG3PrivateDecide(pool,owner,left);
  APPLE_AGX_G3_PRIVATE_POOL_STATS s;
  AppleAgxG3PrivatePoolStats(pool,owner,&s);
  if (left>APPLE_AGX_G3_PRIVATE_UNITS-s.GlobalUnits ||
      (decision!=APPLE_AGX_G3_POOL_DECISION_BASE &&
       decision!=APPLE_AGX_G3_POOL_DECISION_GREW)) return 0;
  while (left && runs<=APPLE_AGX_G3_PRIVATE_HEAP_GROWS) {
    APPLE_AGX_G3_PRIVATE_EXTENT *e=runs ? &m->Grown[runs-1u] : &m->Extents[2];
    unsigned count;
    AppleAgxG3PrivatePoolStats(pool,owner,&s);
    count=left<s.LargestFreeUnits ? left : s.LargestFreeUnits;
    if (!count || !AppleAgxG3PrivateAllocateAt(pool,owner,
            count*APPLE_AGX_G3_PRIVATE_UNIT,APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET+
                at*APPLE_AGX_G3_PRIVATE_UNIT,e)) break;
    memset(cpu+e->Offset,0,e->Bytes);
    at+=count; left-=count; ++runs;
  }
  if (left) {
    while (runs>before) {
      APPLE_AGX_G3_PRIVATE_EXTENT *e;
      --runs;
      e=runs ? &m->Grown[runs-1u] : &m->Extents[2];
      (void)AppleAgxG3PrivateFree(pool,owner,e);
      memset(e,0,sizeof(*e));
    }
    return 0;
  }
  m->GrownCount=runs-1u;
  m->Blocks=blocks;
  return 1;
}

typedef struct {
  unsigned long long Generation;
  APPLE_AGX_G3_PRIVATE_EXTENT Extents[6];
  APPLE_AGX_G4_PROCESS_RANGE Ranges[9];
} APPLE_AGX_G3_PRIVATE_SCENE;

/* CPU-only construction. Caller owns the Normal/WC pool mapping and mutex.
 * No grant, leaf, GPU lease or public token exists until this succeeds and
 * the caller orders stores before graph publication. Existing manager lists
 * may be firmware-owned and must never be rewritten by a new scene. */
typedef struct {
  unsigned Predicate, FailedRange;
  APPLE_AGX_G3_PRIVATE_POOL_STATS Stats;
} APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC;

static inline void AppleAgxG3PrivatePrepareFailure(
    APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC *diagnostic,
    const APPLE_AGX_G3_PRIVATE_POOL *pool, unsigned long long owner,
    unsigned predicate, unsigned range) {
  if (!diagnostic) return;
  diagnostic->Predicate=predicate;
  diagnostic->FailedRange=range;
  AppleAgxG3PrivatePoolStats(pool,owner,&diagnostic->Stats);
}

/* P2a: the limit this render asks of its process: manager (page list, block
 * list, the 32-block heap window) + APPLE_AGX_G3_SCENE_WINDOW x this scene's
 * ranges. The scene ranges follow the tile count, so they follow the sample
 * count through the utile. 0 when the render has no valid shape. */
static inline unsigned AppleAgxG3PrivateSceneLimitUnits(
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned clusters,
    unsigned *scene_units) {
  unsigned required[9], scene=0, manager;
  if (scene_units) *scene_units=0;
  if (!render || !AppleAgxG4SceneRequiredBytes(render,clusters,required)) return 0;
  for (unsigned i=3;i<9;++i)
    scene+=(required[i]+APPLE_AGX_G3_PRIVATE_UNIT-1u)/APPLE_AGX_G3_PRIVATE_UNIT;
  manager=(required[0]+APPLE_AGX_G3_PRIVATE_UNIT-1u)/APPLE_AGX_G3_PRIVATE_UNIT+
      (required[1]+APPLE_AGX_G3_PRIVATE_UNIT-1u)/APPLE_AGX_G3_PRIVATE_UNIT+
      APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS*APPLE_AGX_G3_PRIVATE_HEAP_BLOCK/
          APPLE_AGX_G3_PRIVATE_UNIT;
  if (scene_units) *scene_units=scene;
  return manager+APPLE_AGX_G3_SCENE_WINDOW*scene;
}

/* Wom1PrivateSceneFit: may storage prepared for one render size serve another?
 * 0 no, 1 every extent has exactly the size this render needs, 2 all are
 * large enough. Sizes come from AppleAgxG4SceneRequiredBytes, the rule of
 * construction, for the GPU's clusters; blocks is what the manager has
 * backed, which construction requires too (AppleAgxG3PrivatePrepareObserved). */
static inline unsigned AppleAgxG3PrivateSceneFits(
    const APPLE_AGX_G3_PRIVATE_SCENE *scene,
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned blocks,
    unsigned clusters) {
  unsigned required[9], need, fit=1u;
  if (!scene || !scene->Generation || !render || render->Layers!=1 ||
      render->Samples!=1 || !AppleAgxG4SceneRequiredBytes(render,clusters,required))
    return 0;
  need=AppleAgxG4MinTvbBlocks(render->WidthPx,render->HeightPx);
  if (!need || need>blocks) return 0;
  for (unsigned i=0;i<9;++i) {
    if (scene->Ranges[i].Bytes<required[i]) return 0;
    if (i<3) continue;
    if (scene->Extents[i-3].Bytes<required[i]) return 0;
    if (scene->Extents[i-3].Bytes>required[i]) fit=2u;
  }
  return fit;
}

static inline int AppleAgxG3PrivatePrepareObserved(APPLE_AGX_G3_PRIVATE_POOL *pool,
    unsigned long long owner, unsigned char *cpu, unsigned long long va,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    APPLE_AGX_G3_PRIVATE_MANAGER *manager, APPLE_AGX_G3_PRIVATE_SCENE *scene,
    APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC *diagnostic) {
  APPLE_AGX_G3_PRIVATE_SCENE s={0};
  unsigned required[9], managers=0, scratch=0, need;
  int fresh;
  if (diagnostic) memset(diagnostic,0,sizeof(*diagnostic));
  if (!pool || !owner || !cpu || !manager || !scene || scene->Generation ||
      va < (1ULL<<25) || va >= (1ULL<<39) || (va&0x01ffffffULL) ||
      !AppleAgxG4SceneRequiredBytes(render,pool->Clusters,required) ||
      render->Layers!=1 || render->Samples!=1 ||
      required[2]!=APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS*APPLE_AGX_G3_PRIVATE_HEAP_BLOCK ||
      required[0]<APPLE_AGX_G4_TVB_HEAP_BLOCKS*16u ||
      required[1]<APPLE_AGX_G4_TVB_HEAP_BLOCKS*8u)
  {
    AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,1u,~0u);
    return 0;
  }
  need=AppleAgxG4MinTvbBlocks(render->WidthPx,render->HeightPx);
  fresh=manager->Generation==0;
  if (!fresh && (manager->Owner!=owner || manager->VaBase!=va)) {
    AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,2u,~0u);
    return 0;
  }
  /* Asahi queue/render.rs: ensure_blocks(min_tvb_blocks) precedes the
   * scene; an existing manager is grown by the caller while idle. */
  if (!need || need>APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS ||
      (!fresh && need>manager->Blocks)) {
    AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,6u,2u);
    return 0;
  }
  /* Built in place, it is large: no manager until it has its Generation. */
  if (fresh) memset(manager,0,sizeof(*manager));
  for (unsigned n=0;n<9;++n) {
    /* The heap last: it takes what lies apart, the others need one run each. */
    const unsigned i=n<2 ? n : n==8 ? 2u : n+1u;
    APPLE_AGX_G3_PRIVATE_EXTENT *e;
    if (i<3) {
      e=&manager->Extents[i];
      if (fresh) {
        if (i<2 ? !AppleAgxG3PrivateAllocate(pool,owner,required[i],e) :
            !AppleAgxG3PrivateBackHeap(pool,owner,cpu,manager,need)) {
          AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,3u,i);
          goto Fail;
        }
        if (i<2) ++managers;
      }
    } else {
      e=&s.Extents[i-3];
      if (!AppleAgxG3PrivateAllocate(pool,owner,required[i],e)) {
        AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,3u,i);
        goto Fail;
      }
      ++scratch;
    }
    if ((fresh && i<2) || i>=3) memset(cpu+e->Offset,0,e->Bytes);
    s.Ranges[i]=i==2 ? (APPLE_AGX_G4_PROCESS_RANGE){
        va+APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET,required[2],0} :
        (APPLE_AGX_G4_PROCESS_RANGE){va+e->VaOffset,e->Bytes,0};
  }
  /* rc80: the lists name every block the heap can ever hold -- the 32-block
   * range, then the KMD's TVB window that continues it -- in VA order; Info
   * names only the backed prefix (g4_patch_buffer_manager), so growth never
   * rewrites firmware-owned lists. */
  if (fresh) {
    unsigned long long number=s.Ranges[2].Va>>15;
    unsigned blocks=APPLE_AGX_G4_TVB_HEAP_BLOCKS;
    unsigned *page_list=(unsigned *)(cpu+manager->Extents[0].Offset);
    unsigned *block_list=(unsigned *)(cpu+manager->Extents[1].Offset);
    if (number+4ULL*blocks>0xffffffffULL) {
      AppleAgxG3PrivatePrepareFailure(diagnostic,pool,owner,4u,2u);
      goto Fail;
    }
    for (unsigned i=0;i<blocks;++i) {
      block_list[2*i]=(unsigned)(number+4ULL*i);
      for (unsigned j=0;j<4;++j) page_list[4*i+j]=(unsigned)(number+4ULL*i+j);
    }
    manager->Owner=owner; manager->VaBase=va;
    manager->Generation=manager->Extents[0].Generation;
  }
  s.Generation=s.Extents[0].Generation;
  *scene=s;
  return 1;
Fail:
  while (scratch) {
    APPLE_AGX_G3_PRIVATE_EXTENT *e=&s.Extents[--scratch];
    memset(cpu+e->Offset,0,e->Bytes);
    (void)AppleAgxG3PrivateFree(pool,owner,e);
  }
  if (fresh) {
    /* The heap runs are zeroed and never held data. */
    for (unsigned i=0;manager->Blocks && i<=manager->GrownCount;++i)
      (void)AppleAgxG3PrivateFree(pool,owner,
          i ? &manager->Grown[i-1u] : &manager->Extents[2]);
    while (managers) {
      APPLE_AGX_G3_PRIVATE_EXTENT *e=&manager->Extents[--managers];
      memset(cpu+e->Offset,0,e->Bytes);
      (void)AppleAgxG3PrivateFree(pool,owner,e);
    }
    memset(manager,0,sizeof(*manager));
  }
  return 0;
}

/* Asahi buffer.rs ensure_blocks: back heap blocks [Blocks, blocks) at their
 * window VA. CPU-only: the caller maps the new runs, *grown and what follows
 * it up to GrownCount (NULL when nothing was needed), before a render names the
 * new blocks, and grows only an idle manager.
 * A failure leaves pool and manager unchanged. */
static inline int AppleAgxG3PrivateGrowHeap(APPLE_AGX_G3_PRIVATE_POOL *pool,
    unsigned long long owner, unsigned char *cpu,
    APPLE_AGX_G3_PRIVATE_MANAGER *m, unsigned blocks,
    APPLE_AGX_G3_PRIVATE_EXTENT **grown) {
  unsigned before;
  if (grown) *grown=0;
  if (!pool || !cpu || !m || !grown || !owner || !m->Generation ||
      m->Owner!=owner || !m->Blocks ||
      blocks>APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS) return 0;
  if (blocks<=m->Blocks) return 1;
  before=m->GrownCount;
  if (!AppleAgxG3PrivateBackHeap(pool,owner,cpu,m,blocks)) return 0;
  *grown=&m->Grown[before];
  return 1;
}

static inline int AppleAgxG3PrivatePrepare(APPLE_AGX_G3_PRIVATE_POOL *pool,
    unsigned long long owner, unsigned char *cpu, unsigned long long va,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    APPLE_AGX_G3_PRIVATE_MANAGER *manager, APPLE_AGX_G3_PRIVATE_SCENE *scene) {
  return AppleAgxG3PrivatePrepareObserved(pool,owner,cpu,va,render,manager,
      scene,NULL);
}
#endif
