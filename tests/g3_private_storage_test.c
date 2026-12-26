#include "apple_agx_g3_private_storage.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
/* Heap runs: [0, Blocks) of the window backed once, in VA order, zeroed, every
 * unit held by this owner. */
static void heap_backed(const APPLE_AGX_G3_PRIVATE_POOL *q, unsigned owner,
    const unsigned char *cpu, APPLE_AGX_G3_PRIVATE_MANAGER *m) {
  unsigned va=APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET;
  for(unsigned i=2;i<AppleAgxG3PrivateManagerExtentCount(m);++i) {
    const APPLE_AGX_G3_PRIVATE_EXTENT *e=AppleAgxG3PrivateManagerExtent(m,i);
    unsigned first,count;
    assert(AppleAgxG3PrivateOwned(q,owner,e,&first,&count) && e->VaOffset==va);
    for(unsigned j=0;j<e->Bytes;++j) assert(cpu[e->Offset+j]==0);
    va+=e->Bytes;
  }
  assert(va==APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET+m->Blocks*APPLE_AGX_G3_PRIVATE_HEAP_BLOCK);
}
/* Free runs of the given lengths, the rest of the pool held by others. */
static void in_pieces(APPLE_AGX_G3_PRIVATE_POOL *q, const unsigned *runs, unsigned count) {
  APPLE_AGX_G3_PRIVATE_EXTENT gap[512], e;
  unsigned used=APPLE_AGX_G3_PRIVATE_UNITS, i;
  memset(q,0,sizeof(*q));
  for(i=0;i<count;++i) used-=runs[i];
  for(i=0;i<=count;++i) {
    unsigned hold=used/(count+1-i);
    used-=hold;
    assert(hold);
    for(unsigned part;hold;hold-=part) {
      part=hold<100 ? hold : 100;
      assert(AppleAgxG3PrivateAllocate(q,1000+i,part<<16,&e));
    }
    if(i<count) assert(AppleAgxG3PrivateAllocate(q,5000+i,runs[i]<<16,&gap[i]));
  }
  assert(!used);
  for(i=0;i<count;++i) assert(AppleAgxG3PrivateFree(q,5000+i,&gap[i]));
}
static void heap_from_pieces(unsigned char *cpu) {
  static APPLE_AGX_G3_PRIVATE_POOL q, old;
  static unsigned single[512];
  const unsigned exp3386[]={11,46,46,46,46,46,46,46,46};
  const unsigned long long va=1ULL<<36;
  APPLE_AGX_G3_PRIVATE_POOL_STATS st;
  APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC why;
  APPLE_AGX_G4_NATIVE_RENDER full={0}, small;
  APPLE_AGX_G3_PRIVATE_EXTENT *grown;
  full.WidthPx=2560;full.HeightPx=1600;full.Layers=full.Samples=1;
  full.UtileWidthPx=32;full.UtileHeightPx=16;
  small=full;small.WidthPx=1280;small.HeightPx=800;
  /* EXP3386 s5a: the first render of a new process, 2560x1600 with 4 samples:
   * 645 of 1024 units used, 379 free, longest run 46, a heap of 64. */
  {
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}; APPLE_AGX_G3_PRIVATE_SCENE s={0};
    in_pieces(&q,exp3386,9);q.Clusters=1;
    AppleAgxG3PrivatePoolStats(&q,1,&st);
    assert(st.GlobalUnits==645 && st.LargestFreeUnits==46);
    memset(cpu,0xa5,APPLE_AGX_G3_PRIVATE_UNITS*APPLE_AGX_G3_PRIVATE_UNIT);
    assert(AppleAgxG3PrivatePrepareObserved(&q,1,cpu,va,&full,&m,&s,&why));
    assert(m.Blocks==32 && m.GrownCount==1);
    heap_backed(&q,1,cpu,&m);
    AppleAgxG3PrivatePoolStats(&q,1,&st);
    assert(st.OwnerUnits==2+64+7);
  }
  /* A run that is long enough is still taken whole. */
  {
    const unsigned runs[]={20,40,90};
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}; APPLE_AGX_G3_PRIVATE_SCENE s={0};
    in_pieces(&q,runs,3);q.Clusters=1;
    assert(AppleAgxG3PrivatePrepare(&q,1,cpu,va,&full,&m,&s) && !m.GrownCount);
  }
  /* Worst case: no two free units touch. The heap still fits, first at once
   * and then as a small heap that grows. */
  for(unsigned i=0;i<512;++i) single[i]=1;
  small.UtileHeightPx=32;
  for(unsigned grow=0;grow<2;++grow) {
    APPLE_AGX_G3_PRIVATE_MANAGER m={0};
    unsigned need=grow ? 8 : 32;
    in_pieces(&q,single,200);
    memset(cpu,0xa5,APPLE_AGX_G3_PRIVATE_UNITS*APPLE_AGX_G3_PRIVATE_UNIT);
    m.Owner=1;m.VaBase=va;m.Generation=1; /* the heap alone, no lists */
    assert(AppleAgxG3PrivateBackHeap(&q,1,cpu,&m,need));
    if(grow) {
      heap_backed(&q,1,cpu,&m);
      assert(AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,32,&grown) && grown==&m.Grown[15]);
    }
    assert(m.Blocks==32 && m.GrownCount==APPLE_AGX_G3_PRIVATE_HEAP_GROWS);
    heap_backed(&q,1,cpu,&m);
  }
  /* One unit short: refused, nothing changed, neither pool nor manager. */
  {
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}, mold;
    in_pieces(&q,single,63);
    m.Owner=1;m.VaBase=va;m.Generation=1;
    assert(AppleAgxG3PrivateBackHeap(&q,1,cpu,&m,8));
    old=q;mold=m;
    assert(!AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,32,&grown) && !grown);
    assert(!memcmp(&old,&q,sizeof(q)) && !memcmp(&mold,&m,sizeof(m)));
  }
  /* The same for a new process: the scene fits, the heap lacks a unit. */
  {
    const unsigned runs[]={24,24,24};
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}, none={0}; APPLE_AGX_G3_PRIVATE_SCENE s={0};
    in_pieces(&q,runs,3);q.Clusters=1;old=q; /* 72 of the 73 it needs */
    assert(!AppleAgxG3PrivatePrepareObserved(&q,1,cpu,va,&full,&m,&s,&why));
    assert(why.Predicate==3 && why.FailedRange==2);
    assert(!memcmp(old.Blocks,q.Blocks,sizeof(q.Blocks)) && !memcmp(&m,&none,sizeof(m)));
  }
  /* A refusal between two runs gives the first one back. */
  {
    const unsigned runs[]={30,30,30,30};
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}, mold;
    in_pieces(&q,runs,4);
    m.Owner=1;m.VaBase=va;m.Generation=1;mold=m;
    q.NextGeneration=~0ULL-1ULL;old=q; /* one more allocation, then none */
    assert(!AppleAgxG3PrivateBackHeap(&q,1,cpu,&m,32));
    assert(q.NextGeneration!=old.NextGeneration);
    assert(!memcmp(old.Blocks,q.Blocks,sizeof(q.Blocks)) && !memcmp(&mold,&m,sizeof(m)));
  }
  /* The limit of a process counts the whole heap, not its runs. */
  {
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}; APPLE_AGX_G3_PRIVATE_EXTENT held[2];
    memset(&q,0,sizeof(q));
    assert(AppleAgxG3PrivateAllocate(&q,1,120<<16,&held[0]) &&
           AppleAgxG3PrivateAllocate(&q,1,63<<16,&held[1]));
    m.Owner=1;m.VaBase=va;m.Generation=1;old=q;
    assert(!AppleAgxG3PrivateBackHeap(&q,1,cpu,&m,32));
    assert(!memcmp(&old,&q,sizeof(q)) && !m.Blocks);
  }
}
int main(void) {
  const unsigned pool_bytes=APPLE_AGX_G3_PRIVATE_UNITS*APPLE_AGX_G3_PRIVATE_UNIT;
  unsigned char *cpu=malloc(pool_bytes);
  APPLE_AGX_G3_PRIVATE_POOL pool={0};
  APPLE_AGX_G3_PRIVATE_MANAGER manager={0};
  APPLE_AGX_G3_PRIVATE_SCENE scenes[8]={{0}};
  /* A 66-unit manager plus 27-unit scenes (2560x1600, 16x16 utiles). */
  const unsigned fit=(APPLE_AGX_G3_PROCESS_UNITS-66u)/27u;
  APPLE_AGX_G4_NATIVE_RENDER r={0};
  r.WidthPx=2560;r.HeightPx=1600;r.Layers=1;r.Samples=1;
  r.UtileWidthPx=r.UtileHeightPx=16;
  memset(cpu,0xa5,pool_bytes);
  assert(AppleAgxG3PrivatePrepare(&pool,1,cpu,1ULL<<36,&r,&manager,&scenes[0]));
  for(unsigned i=0;i<9;++i) {
    const APPLE_AGX_G3_PRIVATE_EXTENT *e=i<3 ? &manager.Extents[i] : &scenes[0].Extents[i-3];
    for(unsigned j=0;j<e->Bytes;++j) {
      /* rc80: the lists name the floor and the TVB window's blocks. */
      if(i==0 && j<APPLE_AGX_G4_TVB_HEAP_BLOCKS*16u) continue;
      if(i==1 && j<APPLE_AGX_G4_TVB_HEAP_BLOCKS*8u && (j%8)<4) continue;
      assert(cpu[e->Offset+j]==0);
    }
  }
  /* The heap range is the fixed 32-block window; 2560x1600 backs all of it. */
  assert(scenes[0].Ranges[2].Va==(1ULL<<36)+APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET);
  assert(scenes[0].Ranges[2].Bytes==32u*0x20000u);
  assert(manager.Blocks==32u && manager.Extents[2].Bytes==32u*0x20000u);
  unsigned base=(unsigned)(scenes[0].Ranges[2].Va>>15);
  unsigned *pages=(unsigned *)(cpu+manager.Extents[0].Offset);
  unsigned *blocks=(unsigned *)(cpu+manager.Extents[1].Offset);
  for(unsigned i=0;i<128;++i) assert(pages[i]==base+i);
  for(unsigned i=0;i<32;++i) assert(blocks[2*i]==base+4*i && blocks[2*i+1]==0);
  /* rc80: VA order continues past the private window into the TVB window,
   * so a grown manager never rewrites these firmware-owned lists. */
  assert(scenes[0].Ranges[2].Va+32u*0x20000u==(1ULL<<36)+APPLE_AGX_G3_PRIVATE_VA_BYTES);
  for(unsigned i=128;i<APPLE_AGX_G4_TVB_HEAP_BLOCKS*4u;++i) assert(pages[i]==base+i);
  for(unsigned i=32;i<APPLE_AGX_G4_TVB_HEAP_BLOCKS;++i)
    assert(blocks[2*i]==base+4*i && blocks[2*i+1]==0);
  /* Firmware-owned manager contents survive a second scene prepare. */
  pages[0]=0x1234;
  assert(AppleAgxG3PrivatePrepare(&pool,1,cpu,1ULL<<36,&r,&manager,&scenes[1]));
  assert(pages[0]==0x1234);
  for(unsigned i=3;i<9;++i)
    assert(scenes[0].Ranges[i].Va!=scenes[1].Ranges[i].Va);
  assert(fit>=2u && fit<8u);
  for(unsigned i=2;i<fit;++i)
    assert(AppleAgxG3PrivatePrepare(&pool,1,cpu,1ULL<<36,&r,&manager,&scenes[i]));
  APPLE_AGX_G3_PRIVATE_POOL before=pool;
  assert(!AppleAgxG3PrivatePrepare(&pool,1,cpu,1ULL<<36,&r,&manager,&scenes[fit]));
  for(unsigned i=0;i<APPLE_AGX_G3_PRIVATE_UNITS;++i) assert(!memcmp(&before.Blocks[i],&pool.Blocks[i],sizeof(pool.Blocks[i])));
  assert(!scenes[fit].Generation);
  /* The existing quota refusal must be observed before its partial allocations
   * are rolled back; observing it must not change the restored pool. */
  {
    APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC diagnostic={0};
    APPLE_AGX_G3_PRIVATE_POOL_STATS restored;
    assert(!AppleAgxG3PrivatePrepareObserved(&pool,1,cpu,1ULL<<36,&r,
        &manager,&scenes[fit],&diagnostic));
    assert(diagnostic.Predicate==3u && diagnostic.FailedRange<9u);
    AppleAgxG3PrivatePoolStats(&pool,1,&restored);
    assert(diagnostic.Stats.OwnerUnits>restored.OwnerUnits);
    assert(diagnostic.Stats.GlobalUnits>restored.GlobalUnits);
    for(unsigned i=0;i<APPLE_AGX_G3_PRIVATE_UNITS;++i)
      assert(!memcmp(&before.Blocks[i],&pool.Blocks[i],sizeof(pool.Blocks[i])));
  }
  /* Failed construction of a new manager rolls back every extent. */
  for(unsigned free_units=1;free_units<93;++free_units) {
    APPLE_AGX_G3_PRIVATE_POOL q={0};
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}; APPLE_AGX_G3_PRIVATE_SCENE s={0};
    APPLE_AGX_G3_PRIVATE_EXTENT used[2];
    /* Other owners take everything except free_units units. */
    for(unsigned owner=4;owner<2+APPLE_AGX_G3_PRIVATE_UNITS/128u;++owner) {
      APPLE_AGX_G3_PRIVATE_EXTENT other;
      assert(AppleAgxG3PrivateAllocate(&q,owner,8u<<20,&other));
    }
    assert(AppleAgxG3PrivateAllocate(&q,2,8u<<20,&used[0]));
    assert(AppleAgxG3PrivateAllocate(&q,3,(128-free_units)*0x10000,&used[1]));
    APPLE_AGX_G3_PRIVATE_POOL old=q;
    assert(!AppleAgxG3PrivatePrepare(&q,1,cpu,1ULL<<36,&r,&m,&s));
    assert(!m.Generation && !s.Generation);
    for(unsigned i=0;i<APPLE_AGX_G3_PRIVATE_UNITS;++i) assert(!memcmp(&old.Blocks[i],&q.Blocks[i],sizeof(q.Blocks[i])));
  }
  /* R164 (EXP884): the shared pool must host the buffer managers of the
   * desktop's concurrent D3D processes (DWM, Explorer, shell hosts). A
   * 4 MiB manager per process left only three processes renderable. */
  {
    APPLE_AGX_G3_PRIVATE_POOL q={0};
    APPLE_AGX_G4_NATIVE_RENDER small={0};
    small.WidthPx=16;small.HeightPx=16;small.Layers=1;small.Samples=1;
    small.UtileWidthPx=small.UtileHeightPx=32;
    memset(cpu,0xa5,pool_bytes);
    for(unsigned long long owner=1;owner<=7;++owner) {
      APPLE_AGX_G3_PRIVATE_MANAGER m={0}; APPLE_AGX_G3_PRIVATE_SCENE sc={0};
      assert(AppleAgxG3PrivatePrepare(&q,owner,cpu,owner<<36,&small,&m,&sc));
    }
  }
  /* EXP887: the eighth concurrent manager is refused by the global pool,
   * although its own quota is empty. Global backing must grow without using
   * its physical offset as an offset beyond a process's 32 MiB reservation. */
  {
    APPLE_AGX_G3_PRIVATE_POOL q={0};
    APPLE_AGX_G3_PRIVATE_MANAGER managers[9]={{0}};
    APPLE_AGX_G3_PRIVATE_SCENE sc[9]={{0}};
    APPLE_AGX_G4_NATIVE_RENDER small={0};
    const unsigned long long base=APPLE_AGX_G3_PRIVATE_VA_BYTES;
    unsigned high_backing=0;
    /* Full-screen renders back the whole 32-block heap of every manager. */
    small.WidthPx=2560;small.HeightPx=1600;small.Layers=small.Samples=1;
    small.UtileWidthPx=small.UtileHeightPx=32;
    for(unsigned owner=1;owner<=9;++owner) {
      assert(AppleAgxG3PrivatePrepare(&q,owner,cpu,base,&small,
          &managers[owner-1],&sc[owner-1]));
      for(unsigned i=0;i<9;++i) {
        APPLE_AGX_G4_PROCESS_RANGE range=sc[owner-1].Ranges[i];
        assert(range.Va>=base && range.Va+range.Bytes<=base+APPLE_AGX_G3_PRIVATE_VA_BYTES);
        const APPLE_AGX_G3_PRIVATE_EXTENT *e=i<3 ?
            &managers[owner-1].Extents[i] : &sc[owner-1].Extents[i-3];
        if(e->Offset>=32u<<20) high_backing=1;
        for(unsigned prior=1;prior<owner;++prior)
          for(unsigned j=0;j<9;++j) {
            const APPLE_AGX_G3_PRIVATE_EXTENT *other=j<3 ?
                &managers[prior-1].Extents[j] : &sc[prior-1].Extents[j-3];
            assert(e->Offset+e->Bytes<=other->Offset || other->Offset+other->Bytes<=e->Offset);
          }
      }
    }
    assert(high_backing);
  }
  /* Dynamic TVB heap (Asahi buffer.rs ensure_blocks/new_scene): the 32-block
   * window sits at the top of the process VA; a manager backs only its first
   * render's min_tvb_blocks and grows by whole blocks, never shrinking. */
  {
    APPLE_AGX_G3_PRIVATE_POOL q={0};
    APPLE_AGX_G3_PRIVATE_MANAGER m={0};
    APPLE_AGX_G3_PRIVATE_SCENE s1={0}, s2={0}, s3={0};
    APPLE_AGX_G3_PRIVATE_EXTENT *grown=(APPLE_AGX_G3_PRIVATE_EXTENT *)1;
    APPLE_AGX_G3_PRIVATE_POOL_STATS st;
    APPLE_AGX_G4_NATIVE_RENDER small={0}, full={0};
    const unsigned long long va=1ULL<<36;
    small.WidthPx=1280;small.HeightPx=800;small.Layers=small.Samples=1;
    small.UtileWidthPx=small.UtileHeightPx=32;
    full=small;full.WidthPx=2560;full.HeightPx=1600;
    assert(AppleAgxG4MinTvbBlocks(1280,800)==8u && AppleAgxG4MinTvbBlocks(2560,1600)==32u);
    assert(AppleAgxG4MinTvbBlocks(1707,1067)==16u && AppleAgxG4MinTvbBlocks(0,5)==0u);
    memset(cpu,0xa5,pool_bytes);
    assert(AppleAgxG3PrivatePrepare(&q,1,cpu,va,&small,&m,&s1));
    assert(m.Blocks==8u && m.GrownCount==0u);
    assert(m.Extents[2].Bytes==8u*0x20000u &&
        m.Extents[2].VaOffset==APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET);
    assert(s1.Ranges[2].Va==va+APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET &&
        s1.Ranges[2].Bytes==32u*0x20000u);
    for(unsigned j=0;j<m.Extents[2].Bytes;++j) assert(cpu[m.Extents[2].Offset+j]==0);
    {
      unsigned base=(unsigned)((va+APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET)>>15);
      unsigned *pages=(unsigned *)(cpu+m.Extents[0].Offset);
      unsigned *blocks=(unsigned *)(cpu+m.Extents[1].Offset);
      for(unsigned i=0;i<128;++i) assert(pages[i]==base+i);
      for(unsigned i=0;i<32;++i) assert(blocks[2*i]==base+4*i);
    }
    AppleAgxG3PrivatePoolStats(&q,1,&st);
    assert(st.OwnerUnits==2u+16u+8u);
    /* A larger render on this manager is refused until the heap grows. */
    assert(!AppleAgxG3PrivatePrepare(&q,1,cpu,va,&full,&m,&s2) && !s2.Generation);
    assert(AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,32u,&grown));
    assert(grown==&m.Grown[0] && m.Blocks==32u && m.GrownCount==1u);
    assert(grown->VaOffset==APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET+8u*0x20000u &&
        grown->Bytes==24u*0x20000u);
    for(unsigned j=0;j<grown->Bytes;++j) assert(cpu[grown->Offset+j]==0);
    assert(AppleAgxG3PrivateManagerExtentCount(&m)==4u &&
        AppleAgxG3PrivateManagerExtent(&m,3u)==grown &&
        AppleAgxG3PrivateManagerExtent(&m,2u)==&m.Extents[2] &&
        !AppleAgxG3PrivateManagerExtent(&m,4u));
    assert(AppleAgxG3PrivatePrepare(&q,1,cpu,va,&full,&m,&s2));
    assert(s2.Ranges[2].Va==s1.Ranges[2].Va && s2.Ranges[2].Bytes==s1.Ranges[2].Bytes);
    /* Never shrinks; a smaller need is a no-op without an extent. */
    assert(AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,8u,&grown) && !grown && m.Blocks==32u);
    assert(!AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,33u,&grown) && m.Blocks==32u);
    assert(!AppleAgxG3PrivateGrowHeap(&q,2,cpu,&m,32u,&grown));
    (void)s3;
  }
  /* A refused growth leaves pool and manager unchanged. */
  {
    APPLE_AGX_G3_PRIVATE_POOL q={0}, old;
    APPLE_AGX_G3_PRIVATE_MANAGER m={0}, mold;
    APPLE_AGX_G3_PRIVATE_SCENE s={0};
    APPLE_AGX_G3_PRIVATE_EXTENT other, *grown;
    APPLE_AGX_G4_NATIVE_RENDER small={0};
    small.WidthPx=1280;small.HeightPx=800;small.Layers=small.Samples=1;
    small.UtileWidthPx=small.UtileHeightPx=32;
    assert(AppleAgxG3PrivatePrepare(&q,1,cpu,1ULL<<36,&small,&m,&s));
    {
      unsigned owner=2;
      while(AppleAgxG3PrivateAllocate(&q,owner,8u<<20,&other)) ++owner;
      while(AppleAgxG3PrivateAllocate(&q,owner,0x10000u,&other)) {}
    }
    old=q;mold=m;
    assert(!AppleAgxG3PrivateGrowHeap(&q,1,cpu,&m,32u,&grown) && !grown);
    assert(!memcmp(&old,&q,sizeof(q)) && !memcmp(&mold,&m,sizeof(m)));
  }
  /* Fixed-VA allocation: inside the window, no overlap; general allocations
   * stay below the window. */
  {
    APPLE_AGX_G3_PRIVATE_POOL q={0};
    APPLE_AGX_G3_PRIVATE_EXTENT e, f;
    assert(!AppleAgxG3PrivateAllocateAt(&q,5,0x20000u,APPLE_AGX_G3_PRIVATE_VA_BYTES-0x10000u,&e));
    assert(!AppleAgxG3PrivateAllocateAt(&q,5,0x20000u,APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET+0x8000u,&e));
    assert(AppleAgxG3PrivateAllocateAt(&q,5,0x20000u,APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET,&e));
    assert(e.VaOffset==APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET);
    assert(!AppleAgxG3PrivateAllocateAt(&q,5,0x10000u,APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET+0x10000u,&f));
    for(unsigned i=0;i<126u;++i) {
      assert(AppleAgxG3PrivateAllocate(&q,5,0x10000u,&f));
      assert(f.VaOffset<APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET);
    }
  }
  /* Wom1PrivateSceneFit: storage made for one size serves another exactly when
   * every range is at least as large as that size's own; too few backed heap
   * blocks refuse. */
  {
    static const unsigned short dims[]={1,8,32,33,128,512,513,720,1024,1080,1280,1920,2560,4096,16384};
    static const unsigned char utiles[3][2]={{32,32},{32,16},{16,16}};
    const unsigned count=sizeof(dims)/sizeof(dims[0]);
    unsigned seen[3]={0};
    for(unsigned made=0;made<count*count*3;++made) {
      APPLE_AGX_G3_PRIVATE_POOL q={0};
      APPLE_AGX_G3_PRIVATE_MANAGER m={0};
      APPLE_AGX_G3_PRIVATE_SCENE s={0};
      APPLE_AGX_G4_NATIVE_RENDER a={0}, b={0};
      a.Layers=a.Samples=1;a.WidthPx=dims[made%count];a.HeightPx=dims[made/count%count];
      a.UtileWidthPx=utiles[made/count/count][0];a.UtileHeightPx=utiles[made/count/count][1];
      q.Clusters=made&1u; /* unknown, and one */
      if(!AppleAgxG3PrivatePrepare(&q,1,cpu,1ULL<<36,&a,&m,&s)) continue;
      assert(AppleAgxG3PrivateSceneFits(&s,&a,m.Blocks,q.Clusters)==1);
      for(unsigned asked=0;asked<count*count*3;++asked) {
        unsigned need[9], ok=1, same=1, fits;
        b.Layers=b.Samples=1;b.WidthPx=dims[asked%count];b.HeightPx=dims[asked/count%count];
        b.UtileWidthPx=utiles[asked/count/count][0];b.UtileHeightPx=utiles[asked/count/count][1];
        assert(AppleAgxG4SceneRequiredBytes(&b,q.Clusters,need));
        for(unsigned i=0;i<9;++i) {
          if(s.Ranges[i].Bytes<need[i]) ok=0;
          if(i>=3 && s.Ranges[i].Bytes!=need[i]) same=0;
        }
        fits=AppleAgxG3PrivateSceneFits(&s,&b,32u,q.Clusters);
        assert(fits==(ok ? same ? 1u : 2u : 0u));++seen[fits];
        if(AppleAgxG4MinTvbBlocks(b.WidthPx,b.HeightPx)>m.Blocks)
          assert(!AppleAgxG3PrivateSceneFits(&s,&b,m.Blocks,q.Clusters));
        else assert(AppleAgxG3PrivateSceneFits(&s,&b,m.Blocks,q.Clusters)==fits);
      }
      b.Samples=2;assert(!AppleAgxG3PrivateSceneFits(&s,&b,32u,q.Clusters));
      s.Generation=0;assert(!AppleAgxG3PrivateSceneFits(&s,&a,32u,q.Clusters));
    }
    assert(seen[0] && seen[1] && seen[2]);
  }
  heap_from_pieces(cpu);
  free(cpu);
  return 0;
}
