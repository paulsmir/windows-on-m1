/* Real KMD DDI + graph + wire + broker; only OS memory/CPU and stage-2 I/O
 * are host models. Expectations are independent descriptor/ref-count facts. */
static void *sys_no_nodes(void *p,unsigned long long n) {(void)p;(void)n;return NULL;}
/* The hAllocation VidMm names in the next update (NULL: no allocation) and
 * the allocation offset of its first PTE. */
static void *sys_allocation;
static ULONGLONG sys_allocation_offset;
static NTSTATUS sys_update(ADMISSION_CONTEXT *a, ADMISSION_G3_PROCESS *p,
    void *table, UINT level, UINT start, UINT count, DXGK_PTE *ptes,
    UINT wide, UINT repeat) {
  DXGKARG_BUILDPAGINGBUFFER x={0};
  x.Operation=DXGK_OPERATION_UPDATE_PAGE_TABLE;
  x.UpdatePageTable.hProcess=p;
  x.UpdatePageTable.hAllocation=sys_allocation;
  x.UpdatePageTable.AllocationOffsetInBytes=sys_allocation_offset;
  x.UpdatePageTable.PageTableAddress.CpuVirtual=table;
  x.UpdatePageTable.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
  x.UpdatePageTable.PageTableLevel=level;
  x.UpdatePageTable.StartIndex=start;
  x.UpdatePageTable.NumPageTableEntries=count;
  x.UpdatePageTable.FirstPteVirtualAddress=(ULONGLONG)start*(wide?0x10000:0x1000);
  x.UpdatePageTable.pPageTableEntries=ptes;
  x.UpdatePageTable.Flags.Use64KBPages=wide;
  x.UpdatePageTable.Flags.Repeat=repeat;
  return AdmissionGpuvaG3BuildPagingBuffer(a,&x);
}
static ADMISSION_G3_PROCESS *sys_process(ADMISSION_CONTEXT *a, UINT offset,
                                        UINT paging) {
  DXGKARG_CREATEPROCESS create={0}; DXGK_PTE pte={0};
  a->Interface=(DXGKRNL_INTERFACE){(HANDLE)0x1234,ReplayReserveVa};
  create.Flags.SystemProcess=paging;
  expect_ok("R132 create",AdmissionDdiCreateProcess(a,&create));
  ADMISSION_G3_PROCESS *p=create.hKmdProcess;
  expect_ok("R132 empty leaf",sys_update(a,p,local_cpu+offset+0x8000,0,0,1,&pte,0,0));
  pte.Flags=0x41; pte.PageTableAddress=(offset+0x8000)>>12;
  expect_ok("R132 middle",sys_update(a,p,local_cpu+offset+0x4000,1,0,1,&pte,0,0));
  pte.PageTableAddress=(offset+0x4000)>>12;
  expect_ok("R132 root",sys_update(a,p,local_cpu+offset,2,0,1,&pte,0,0));
  ADMISSION_G3_TABLE_SHADOW *s=p->TableShadows;
  while(s->OriginalIpa!=local_ipa+offset) s=s->Next;
  assert(AppleAgxGpuvaG3GraphBindRoot(&p->Graph,s->BrokerIpa));
  return p;
}
static APPLE_AGX_GPUVA_G3_FRAME *sys_frame(ADMISSION_G3_STATE *s,ULONGLONG ipa) {
  APPLE_AGX_GPUVA_G3_FRAME *f=s->Registry.Frames;
  while(f && f->Ipa!=ipa) f=f->Next;
  return f;
}
/* M2-f2: segment-3 (KMD-populated pool) PTEs resolve against the pool,
 * publish as System backings with registry frames, and release on unmap;
 * without the pool they are refused. Runs inside R134 (same broker). */
static void m2f2_pool_segment_cases(ADMISSION_CONTEXT *a, ADMISSION_G3_STATE *state,
                                    ADMISSION_G3_PROCESS *p, void *leaf) {
  DXGK_PTE four[4]={0}, pte={0}, zero={0};
  const ULONGLONG pool_ipa=system_ipa+0x1000000ULL;
  ULONGLONG before[8];
  sys_allocation=NULL;
  for(UINT i=0;i<4;++i) {four[i].Valid=1;four[i].Segment=ADMISSION_MEMORY_POOL_SEGMENT;four[i].PageAddress=(0x8000ULL>>12)+i;}
  /* No pool: a segment-3 PTE is not translatable. */
  replay_pool_bytes=0;
  assert(!NT_SUCCESS(sys_update(a,p,leaf,0,64,4,four,0,0)));
  replay_pool_ipa=pool_ipa;replay_pool_bytes=0x100000ULL;
  memcpy(before,state->SystemGroups,sizeof(before));
  expect_ok("M2-f2 pool 4K group",sys_update(a,p,leaf,0,64,4,four,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,0x40000ULL,0x4000,true));
  assert(sys_frame(state,pool_ipa+0x8000ULL));
  assert(state->UnpublishedGroups[ADMISSION_MEMORY_POOL_SEGMENT]==0u);
  /* Pool groups are not system-memory groups. */
  assert(!memcmp(before,state->SystemGroups,sizeof(before)));
  /* Past the pool end nothing is translatable. */
  for(UINT i=0;i<4;++i) four[i].PageAddress=((0x100000ULL-0x2000ULL)>>12)+i;
  assert(!NT_SUCCESS(sys_update(a,p,leaf,0,68,4,four,0,0)));
  /* One 64 KB pool PTE: four published groups. */
  pte.Valid=1;pte.Segment=ADMISSION_MEMORY_POOL_SEGMENT;pte.PageAddress=0x20000ULL>>12;
  expect_ok("M2-f2 pool 64K",sys_update(a,p,leaf,0,8,1,&pte,1,0));
  assert(AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,0x80000ULL,0x10000,true));
  for(UINT i=0;i<4;++i) assert(sys_frame(state,pool_ipa+0x20000ULL+(ULONGLONG)i*0x4000ULL));
  /* Unmapping releases the frames. */
  expect_ok("M2-f2 pool unmap 64K",sys_update(a,p,leaf,0,8,1,&zero,1,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x80000ULL,0x10000));
  memset(four,0,sizeof(four));
  expect_ok("M2-f2 pool unmap 4K",sys_update(a,p,leaf,0,64,4,four,0,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x40000ULL,0x4000));
  /* M2-f2 receipt: pool groups are tallied in their own shape (trait 0x10):
   * one published 4K group, four published 64K groups, none unpublished. */
  { UINT k, found=0u;
    for(k=0u;k<ADMISSION_G3_SYSTEM_SHAPE_COUNT;++k)
      if(state->SystemShapes[k].Traits==(0x40000000u|0x10u|8u)) {
        assert(state->SystemShapes[k].Groups[0]==1u && state->SystemShapes[k].Groups[1]==0u &&
               state->SystemShapes[k].Groups[2]==4u && state->SystemShapes[k].Groups[3]==0u);
        ++found;
      }
    assert(found==1u); }
  replay_pool_ipa=replay_pool_bytes=0;
  puts("M2-f2 pool segment: PASS");
}
/* M2-f3: segment-3 PTEs drive the real granule state machine through the
 * real UpdatePageTable DDI. The release model is m1n1's rule: a window page
 * with a published backing frame is busy. */
static ADMISSION_G3_STATE *m2f3_state;
static ULONGLONG m2f3_pool_ipa;
static UINT m2f3_commits, m2f3_releases;
static BOOLEAN m2f3_published(unsigned long long index) {
  for(UINT k=0;k<4;++k)
    if(sys_frame(m2f3_state,m2f3_pool_ipa+index*0x10000ULL+k*0x4000ULL)) return TRUE;
  return FALSE;
}
static int m2f3_commit(void *c,unsigned long long first,unsigned long long count) {
  (void)c;
  /* Committed before any PTE naming the granule is published. */
  for(unsigned long long i=first;i<first+count;++i) assert(!m2f3_published(i));
  m2f3_commits+=(UINT)count;
  return 1;
}
static ADMISSION_POOL_RELEASE m2f3_release(void *c,unsigned long long index) {
  (void)c;
  if(m2f3_published(index)) return AdmissionPoolReleaseBusy;
  ++m2f3_releases;
  return AdmissionPoolReleased;
}
static void m2f3_demand_pool_cases(ADMISSION_CONTEXT *a, ADMISSION_G3_STATE *state,
                                   ADMISSION_G3_PROCESS *p, void *leaf) {
  static ADMISSION_POOL_GRANULE granules[16];
  static unsigned long long candidates[16];
  const ADMISSION_POOL_DEMAND_OPS ops={0,m2f3_commit,m2f3_release};
  ADMISSION_POOL_DEMAND demand;
  ADMISSION_ALLOCATION_HANDLE bo={0}, bo2={0};
  ADMISSION_ALLOCATION_DESCRIPTION shape;
  DXGK_PTE four[4]={0}, pte={0}, zero={0};
  const ULONGLONG pool_ipa=system_ipa+0x1000000ULL;
  memset(granules,0,sizeof(granules));
  memset(candidates,0,sizeof(candidates));
  assert(AdmissionPoolDemandInit(&demand,granules,candidates,16u,&ops));
  m2f3_state=state; m2f3_pool_ipa=pool_ipa; m2f3_commits=m2f3_releases=0u;
  replay_pool_ipa=pool_ipa; replay_pool_bytes=0x100000ULL;
  a->PoolDemand=&demand; a->PoolIpa=pool_ipa; replay_pool_demand=&demand;
  /* A 128 KiB BO placed at segment offset 0x40000: its first 16 KiB, mapped
   * with 4K PTEs, commits the whole placement (two granules). */
  assert(AdmissionAllocationDescribe(0x20000u,1u,1u,2u,28u,1u,&shape));
  assert(AdmissionAllocationCreate(&shape,&bo.Object));
  sys_allocation=&bo; sys_allocation_offset=0;
  for(UINT i=0;i<4;++i) {four[i].Valid=1;four[i].Segment=ADMISSION_MEMORY_POOL_SEGMENT;four[i].PageAddress=(0x40000ULL>>12)+i;}
  expect_ok("M2-f3 place",sys_update(a,p,leaf,0,64,4,four,0,0));
  assert(bo.PoolPlacement.Base==0x40000ULL && bo.PoolPlacement.Bytes==0x20000ULL);
  assert(m2f3_commits==2u && granules[4].Owner==&bo.PoolPlacement &&
         granules[5].Owner==&bo.PoolPlacement && m2f3_published(4));
  /* Its second half as one 64K PTE: the same placement, nothing new. */
  sys_allocation_offset=0x10000ULL;
  pte.Valid=1;pte.Segment=ADMISSION_MEMORY_POOL_SEGMENT;pte.PageAddress=0x50000ULL>>12;
  expect_ok("M2-f3 same placement",sys_update(a,p,leaf,0,8,1,&pte,1,0));
  assert(m2f3_commits==2u && demand.Stats.Places==1u && m2f3_published(5));
  /* PTEs that disagree on the base pin their own pages. */
  sys_allocation_offset=0;
  memset(four,0,sizeof(four));
  four[0].Valid=four[1].Valid=1;
  four[0].Segment=four[1].Segment=ADMISSION_MEMORY_POOL_SEGMENT;
  four[0].PageAddress=0x60000ULL>>12; four[1].PageAddress=0x90000ULL>>12;
  expect_ok("M2-f3 inconsistent",sys_update(a,p,leaf,0,72,4,four,0,0));
  assert(demand.Stats.Unaligned==1u && granules[6].Pinned && granules[9].Pinned &&
         m2f3_commits==4u && bo.PoolPlacement.Bytes==0x20000ULL);
  /* The user process maps the BO in system memory: it left segment 3. */
  pte.Flags=0;pte.Valid=1;pte.Segment=0;pte.PageAddress=system_ipa>>12;
  expect_ok("M2-f3 move out",sys_update(a,p,leaf,0,9,1,&pte,1,0));
  assert(bo.PoolPlacement.Bytes==0u && !granules[4].Owner && !granules[5].Owner);
  /* Its old PTEs still publish both granules: the window refuses. */
  assert(AdmissionPoolDemandReclaim(&demand)==0u && demand.Stats.BusyRetries==2u &&
         m2f3_releases==0u);
  expect_ok("M2-f3 unmap 64K",sys_update(a,p,leaf,0,8,1,&zero,1,0));
  memset(four,0,sizeof(four));
  expect_ok("M2-f3 unmap 4K",sys_update(a,p,leaf,0,64,4,four,0,0));
  /* A refused granule is not retried before newer paging ran (121a83bbc). */
  assert(AdmissionPoolDemandReclaim(&demand)==0u && demand.Stats.BusyRetries==2u &&
         m2f3_releases==0u && granules[4].Committed && granules[5].Committed);
  AdmissionPoolDemandExecuted(&demand,1u);
  assert(AdmissionPoolDemandReclaim(&demand)==2u && m2f3_releases==2u &&
         !granules[4].Committed && !granules[5].Committed && granules[6].Committed);
  expect_ok("M2-f3 unmap system",sys_update(a,p,leaf,0,9,1,&zero,1,0));
  /* The paging process's PTEs hold their granule after the BO is gone. */
  ADMISSION_G3_PROCESS *pp=sys_process(a,0x20000,1);
  void *paging_leaf=local_cpu+0x28000;
  assert(AdmissionAllocationCreate(&shape,&bo2.Object));
  sys_allocation=&bo2;
  for(UINT i=0;i<4;++i) {four[i].Valid=1;four[i].Segment=ADMISSION_MEMORY_POOL_SEGMENT;four[i].PageAddress=(0xa0000ULL>>12)+i;}
  expect_ok("M2-f3 paging map",sys_update(a,pp,paging_leaf,0,16,4,four,0,0));
  assert(bo2.PoolPlacement.Base==0xa0000ULL && granules[10].PagingRefs==4u &&
         granules[11].PagingRefs==0u && m2f3_commits==6u);
  AdmissionPoolDemandUnplace(&demand,&bo2.PoolPlacement); /* DestroyAllocation */
  assert(AdmissionPoolDemandReclaim(&demand)==1u && !granules[11].Committed &&
         granules[10].Committed);
  memset(four,0,sizeof(four));
  expect_ok("M2-f3 paging unmap",sys_update(a,pp,paging_leaf,0,16,4,four,0,0));
  assert(granules[10].PagingRefs==0u && AdmissionPoolDemandReclaim(&demand)==1u &&
         !granules[10].Committed && demand.Stats.RefUnderflows==0u);
  expect_ok("M2-f3 paging destroy",AdmissionDdiDestroyProcess(a,pp));
  sys_allocation=NULL; sys_allocation_offset=0;
  a->PoolDemand=NULL; a->PoolIpa=0; replay_pool_demand=NULL;
  replay_pool_ipa=replay_pool_bytes=0;
  puts("M2-f3 demand pool: PASS");
}
/* Eviction tracking: a granule's UserRefs must equal the valid segment-3 PTEs
 * that user processes' records hold (pending ones included), after every way
 * an entry can end. One lost decrement keeps memory for good; one lost
 * increment calls a mapped granule free. */
static void evict_refs_agree_at(ADMISSION_G3_STATE *state,const ADMISSION_POOL_EVICT *track,UINT total,int line) {
  UINT refs[16]={0},sum=0;
  for(PLIST_ENTRY l=state->Processes.Flink;l!=&state->Processes;l=l->Flink) {
    ADMISSION_G3_PROCESS *p=CONTAINING_RECORD(l,ADMISSION_G3_PROCESS,Link);
    for(ADMISSION_G3_TABLE_SHADOW *s=p->TableShadows;s;s=s->Next) for(UINT set=0;set<2;++set) {
      const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *e=set?s->PendingPtes:s->ResidentPtes;
      for(UINT i=0;e && i<8192u;++i)
        if(e[i].Flags && e[i].SegmentId==ADMISSION_MEMORY_POOL_SEGMENT) ++refs[(e[i].GuestIpa-m2f3_pool_ipa)>>16];
    }
  }
  for(UINT i=0;i<16;++i) {
    if(track[i].UserRefs!=refs[i]) fprintf(stderr,"line %d granule %u: counted %u, in tables %u\n",line,i,track[i].UserRefs,refs[i]);
    assert(track[i].UserRefs==refs[i]);sum+=refs[i];}
  if(sum!=total) fprintf(stderr,"line %d: %u entries, expected %u\n",line,sum,total);
  assert(sum==total);
}
#define evict_refs_agree(s,t,n) evict_refs_agree_at(s,t,n,__LINE__)
static void evict_user_ref_cases(ADMISSION_CONTEXT *a,ADMISSION_G3_STATE *state,ADMISSION_G3_PROCESS *p,
                                 void *leaf,REPLAY_BROKER *b) {
  static ADMISSION_POOL_GRANULE granules[16];
  static unsigned long long candidates[16];
  static ADMISSION_POOL_EVICT track[16];
  const ADMISSION_POOL_DEMAND_OPS ops={0,m2f3_commit,m2f3_release};
  ADMISSION_POOL_DEMAND demand;
  ADMISSION_ALLOCATION_HANDLE bo={0};
  ADMISSION_ALLOCATION_DESCRIPTION shape;
  DXGK_PTE four[8]={0},zero={0},parent={0};
  assert(AdmissionPoolDemandInit(&demand,granules,candidates,16u,&ops));
  /* The cases before left entries; the driver tracks from its start. */
  expect_ok("evict clean table",sys_update(a,p,leaf,0,0,8192,&zero,0,1));
  AdmissionPoolEvictStart(&demand,track);
  m2f3_state=state;m2f3_pool_ipa=system_ipa+0x1000000ULL;
  replay_pool_ipa=m2f3_pool_ipa;replay_pool_bytes=0x100000ULL;
  a->PoolDemand=&demand;a->PoolIpa=m2f3_pool_ipa;replay_pool_demand=&demand;a->PoolEvictTrack=TRUE;
  assert(AdmissionAllocationDescribe(0x20000u,1u,1u,2u,28u,1u,&shape));
  assert(AdmissionAllocationCreate(&shape,&bo.Object));
  sys_allocation=&bo;sys_allocation_offset=0;
  for(UINT i=0;i<8;++i){four[i].Valid=1;four[i].Segment=ADMISSION_MEMORY_POOL_SEGMENT;four[i].PageAddress=(0x40000ULL>>12)+i;}
  /* Success: new, the same again, 64K over 4K, part of it, all of it. */
  expect_ok("evict map",sys_update(a,p,leaf,0,64,8,four,0,0)); evict_refs_agree(state,track,8);
  assert(bo.PoolPlacement.Id && track[4].Id==bo.PoolPlacement.Id);
  expect_ok("evict map again",sys_update(a,p,leaf,0,64,8,four,0,0)); evict_refs_agree(state,track,8);
  expect_ok("evict map 64K",sys_update(a,p,leaf,0,4,1,four,1,0)); evict_refs_agree(state,track,16);
  expect_ok("evict unmap part",sys_update(a,p,leaf,0,66,3,&zero,0,1)); evict_refs_agree(state,track,13);
  expect_ok("evict unmap",sys_update(a,p,leaf,0,64,16,&zero,0,1)); evict_refs_agree(state,track,0);
  /* Failure: the second group is refused after the first was published. */
  expect_ok("evict map grant",sys_update(a,p,leaf,0,64,8,four,0,0));
  b->bad_subpage=m2f3_pool_ipa+0x44000ULL;
  assert(!NT_SUCCESS(sys_update(a,p,leaf,0,96,8,four,0,0)) && !p->Graph.Uncertain);
  b->bad_subpage=0; evict_refs_agree(state,track,8);
  /* The paging process is not a user. */
  { ADMISSION_G3_PROCESS *pp=sys_process(a,0x20000,1);
    expect_ok("evict paging",sys_update(a,pp,local_cpu+0x28000,0,64,8,four,0,0));
    evict_refs_agree(state,track,8);
    expect_ok("evict paging destroy",AdmissionDdiDestroyProcess(a,pp)); }
  /* The branch above the table is detached, then linked again. */
  expect_ok("evict detach",sys_update(a,p,local_cpu+0x14000,1,0,1,&zero,0,0)); evict_refs_agree(state,track,0);
  parent.Flags=0x41;parent.PageAddress=0x18;
  expect_ok("evict attach",sys_update(a,p,local_cpu+0x14000,1,0,1,&parent,0,0));
  expect_ok("evict map after attach",sys_update(a,p,leaf,0,64,8,four,0,0)); evict_refs_agree(state,track,8);
  /* A table with entries that nothing links becomes a table of another level. */
  { ADMISSION_G3_PROCESS *q=sys_process(a,0x30000,0);void *loose=local_cpu+0x38000;
    expect_ok("evict unlink",sys_update(a,q,local_cpu+0x34000,1,0,1,&zero,0,0));
    expect_ok("evict loose map",sys_update(a,q,loose,0,64,8,four,0,0)); evict_refs_agree(state,track,16);
    expect_ok("evict table reuse",sys_update(a,q,loose,1,0,1,&zero,0,0)); evict_refs_agree(state,track,8);
    expect_ok("evict loose map 2",sys_update(a,q,loose,0,64,8,four,0,0)); evict_refs_agree(state,track,16);
    /* A process ends with entries. */
    expect_ok("evict destroy",AdmissionDdiDestroyProcess(a,q)); evict_refs_agree(state,track,8); }
  assert(demand.EvictStats.UserRefUnderflows==0u && demand.EvictStats.ReturnedNoIn==0u &&
         demand.EvictStats.UncertainLeaves==0u);
  /* The table write is not acknowledged: old and new entries both stay. */
  { ADMISSION_G3_PROCESS *q=sys_process(a,0x40000,0);void *lost=local_cpu+0x48000;
    expect_ok("evict before loss",sys_update(a,q,lost,0,64,4,four,0,0)); evict_refs_agree(state,track,12);
    b->sync_failures=1u;sys_allocation_offset=0x4000ULL;
    assert(!NT_SUCCESS(sys_update(a,q,lost,0,68,4,four+4,0,0)) && q->Graph.Uncertain);
    b->sync_failures=0u;sys_allocation_offset=0;
    evict_refs_agree(state,track,16); assert(demand.EvictStats.UncertainLeaves==1u);
    RemoveEntryList(&q->Link); }
  expect_ok("evict end",sys_update(a,p,leaf,0,64,8,&zero,0,1));
  sys_allocation=NULL;a->PoolEvictTrack=FALSE;
  a->PoolDemand=NULL;a->PoolIpa=0;replay_pool_demand=NULL;replay_pool_ipa=replay_pool_bytes=0;
  puts("evict user refs: PASS");
}
static void r134_system_64k_cases(void) {
  ADMISSION_CONTEXT a={0}; ADMISSION_G3_STATE state={0}; REPLAY_BROKER b={0};
  APPLE_AGX_GPUVA_V5_IO io={&b,ReplayWrite64,ReplayRead64,ReplayWrite32,ReplayBarrier, 0};
  DXGK_PTE pte={0}, four[4]={0}, zero={0};
  assert(ADMISSION_GPUVA_G1B_PAGE_PROFILE==16);
  assert(posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes)==0);
  memset(local_cpu,0,(size_t)local_bytes);
  ReplayBrokerInit(&b); InitializeListHead(&state.Processes);
  assert(AppleAgxGpuvaV5ClientInit(&state.Client,&io));
  { AGX_GPUVA_V5_REQUEST r={0}; AGX_GPUVA_V5_RESPONSE reply={0};
    r.Command=AGX_GPUVA_V5_CREATE;
    assert(AppleAgxGpuvaV5ClientCall(&state.Client,&r,&reply)); }
  a.Started=TRUE;a.GpuvaG3State=&state;state.Adapter=&a;
  ADMISSION_G3_PROCESS *p=sys_process(&a,0x10000,0);
  void *leaf=local_cpu+0x18000;
  /* The handle exactly as DxgkDdiCreateAllocation builds it (EXP1243: a
   * receipt that compared the description magic saw no allocation). */
  ADMISSION_ALLOCATION_HANDLE bo={0};
  ADMISSION_ALLOCATION_DESCRIPTION shape;
  assert(AdmissionAllocationDescribe(0x10000u,1u,1u,2u,28u,1u,&shape));
  assert(AdmissionAllocationCreate(&shape,&bo.Object));
  bo.Win32ClassId=2u; bo.Win32Flags=0x10101u;
  sys_allocation=&bo;
  pte.Flags=1; pte.PageAddress=system_ipa>>12;
  expect_ok("R134 system 64K",sys_update(&a,p,leaf,0,1,1,&pte,1,0));
  assert(state.Leaf64KPtes[0]==1u && state.Leaf64KPtes[2]==0u);
  /* One 64K PTE: four published system groups. */
  assert(state.SystemGroups[4]==4u && state.SystemGroups[5]==0u &&
         state.SystemGroups[6]==0u);
  /* M2 receipt: attributed to the update's allocation shape. */
  assert(state.SystemShapes[0].Traits==(0x40000000u|1u) &&
         state.SystemShapes[0].ClassId==2u &&
         state.SystemShapes[0].Win32Flags==0x10101u &&
         state.SystemShapes[0].SizeLog2==16u &&
         state.SystemShapes[0].Groups[2]==4u &&
         state.SystemShapes[0].Groups[0]==0u &&
         state.SystemShapes[0].Groups[1]==0u &&
         state.SystemShapes[0].Groups[3]==0u &&
         state.SystemShapes[1].Traits==0u);
  for(UINT i=0;i<4;++i) {
    ULONGLONG va=0x10000ULL+(ULONGLONG)i*0x4000ULL;
    assert(AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,va,0x4000,true));
    assert(sys_frame(&state,system_ipa+(ULONGLONG)i*0x4000ULL));
  }
  /* A malformed backing base stays logical but never becomes a GPU leaf. */
  pte.PageAddress=(system_ipa+0x1000ULL)>>12;
  expect_ok("R134 misaligned system base",sys_update(&a,p,leaf,0,1,1,&pte,1,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x10000,0x10000));
  /* Four unpublished 64K groups; the first one's VA and IPA are kept. */
  assert(state.SystemShapes[0].Groups[3]==4u &&
         state.SystemShapes[0].UnpublishedVa==0x10000ULL &&
         state.SystemShapes[0].UnpublishedIpa==system_ipa+0x1000ULL);
  /* A handle that is not an allocation has its own shape. */
  sys_allocation=NULL;
  pte.PageAddress=system_ipa>>12;
  b.bad_subpage=system_ipa+0x4000ULL;
  expect_ok("R134 protected system frame",sys_update(&a,p,leaf,0,1,1,&pte,1,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x14000,0x4000));
  b.bad_subpage=0;
  for(UINT i=0;i<4;++i) {four[i].Flags=1;four[i].PageAddress=(system_ipa>>12)+i;}
  four[2].ReadOnly=1;
  expect_ok("R134 mixed 4K rights",sys_update(&a,p,leaf,0,16,4,four,0,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x10000,0x4000));
  four[2].ReadOnly=0;
  expect_ok("R134 4K after 64K",sys_update(&a,p,leaf,0,16,4,four,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x10000,0x4000));
  expect_ok("R134 64K after 4K",sys_update(&a,p,leaf,0,1,1,&pte,1,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x10000,0x10000));
  ADMISSION_G3_TABLE_SHADOW *s=p->TableShadows;
  while(s->OriginalIpa!=local_ipa+0x18000) s=s->Next;
  assert(s->LogicalPtes[16].GuestIpa==system_ipa &&
         s->LogicalPtes[31].GuestIpa==system_ipa+0xf000ULL);
  expect_ok("R134 unmap",sys_update(&a,p,leaf,0,1,1,&zero,1,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x10000,0x10000));
  /* R131: a 64K unmap leaves no CPU envelope to trust. */
  for(UINT j=16;j<32;++j) assert(!s->LogicalPtes[j].Flags);
  m2f2_pool_segment_cases(&a,&state,p,leaf);
  m2f3_demand_pool_cases(&a,&state,p,leaf);
  evict_user_ref_cases(&a,&state,p,leaf,&b);
  expect_ok("R134 destroy",AdmissionDdiDestroyProcess(&a,p));
  free(local_cpu);local_cpu=NULL;
  puts("R134 system 64K outer DDI: PASS");
}
static void system_lifetime_cases(void) {
  ADMISSION_CONTEXT a={0}; ADMISSION_G3_STATE state={0}; REPLAY_BROKER b={0};
  APPLE_AGX_GPUVA_V5_IO io={&b,ReplayWrite64,ReplayRead64,ReplayWrite32,ReplayBarrier, 0};
  DXGK_PTE pte[32]={0},zero={0};
  assert(posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes)==0);
  memset(local_cpu,0,(size_t)local_bytes);
  ReplayBrokerInit(&b); InitializeListHead(&state.Processes);
  assert(AppleAgxGpuvaV5ClientInit(&state.Client,&io));
  { AGX_GPUVA_V5_REQUEST r={0}; AGX_GPUVA_V5_RESPONSE reply={0};
    r.Command=AGX_GPUVA_V5_CREATE;
    assert(AppleAgxGpuvaV5ClientCall(&state.Client,&r,&reply));
    assert(reply.Epoch==7); }
  a.Started=TRUE;a.GpuvaG3State=&state;state.Adapter=&a;
  ADMISSION_G3_PROCESS *p=sys_process(&a,0x10000,0);
  ADMISSION_G3_PROCESS *q=sys_process(&a,0x20000,0);
  ADMISSION_G3_PROCESS *paging=sys_process(&a,0x30000,1);
  void *leaf=local_cpu+0x18000;
  for(UINT i=0;i<32;++i) {pte[i].Flags=1;pte[i].PageAddress=(system_ipa>>12)+i;}
  /* Every partial-arrival permutation. Incomplete groups hold residency but
   * never publish a leaf. Null hAllocation is the normal fixture. */
  for(UINT i=0;i<4;++i) for(UINT j=0;j<4;++j) if(j!=i)
    for(UINT k=0;k<4;++k) if(k!=i && k!=j) {
      UINT order[4]={i,j,k,6-i-j-k};
      for(UINT n=0;n<4;++n) {
        UINT x=order[n];
        expect_ok("R132 partial",sys_update(&a,p,leaf,0,4+x,1,&pte[x],0,0));
        assert(AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,0x4000,0x4000,true)==(n==3));
      }
      assert(sys_frame(&state,system_ipa)->Mappings==4);
      assert(sys_frame(&state,system_ipa)->Grants==1);
      expect_ok("R132 clear",sys_update(&a,p,leaf,0,4,4,&zero,0,1));
      assert(!sys_frame(&state,system_ipa));
    }
  expect_ok("R132 map",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  ULONGLONG generation=sys_frame(&state,system_ipa)->Generation;
  { APPLE_AGX_GPUVA_G3_NODE *native=p->Graph.Leaves;assert(native);
    UINT t=0;for(;t<HV_AGX_GPUVA_V5_TABLES;++t)
      if(gpuva_v5.tables[t].live && gpuva_v5.tables[t].ipa==native->Ipa) break;
    assert(t<HV_AGX_GPUVA_V5_TABLES);
    assert((gpuva_v5.tables[t].entries[native->Index]&0xffffffc000ULL)==system_ipa+0x10000000ULL);
  }
  expect_ok("R132 same-owner alias",sys_update(&a,p,leaf,0,12,4,pte,0,0));
  expect_ok("R132 second-root",sys_update(&a,q,local_cpu+0x28000,0,4,4,pte,0,0));
  /* The system paging process is CPU-only: no mapping reference, no grant. */
  expect_ok("R132 paging alias",sys_update(&a,paging,local_cpu+0x38000,0,4,4,pte,0,0));
  assert(sys_frame(&state,system_ipa)->Mappings==12 && sys_frame(&state,system_ipa)->Grants==2);
  assert(sys_frame(&state,system_ipa)->Generation==generation);
  assert(AppleAgxGpuvaG3GraphBeginJob(&p->Graph,1));
  assert(sys_update(&a,p,leaf,0,4,4,&zero,0,1)==STATUS_DEVICE_BUSY);
  assert(AdmissionDdiDestroyProcess(&a,p)==STATUS_DEVICE_BUSY);
  assert(sys_frame(&state,system_ipa)->Mappings==12);
  assert(AppleAgxGpuvaG3GraphEndJob(&p->Graph));
  expect_ok("R132 reverse destroy paging",AdmissionDdiDestroyProcess(&a,paging));
  expect_ok("R132 reverse destroy q",AdmissionDdiDestroyProcess(&a,q));
  assert(sys_frame(&state,system_ipa)->Mappings==8 && sys_frame(&state,system_ipa)->Grants==1);
  expect_ok("R132 invalidate one alias",sys_update(&a,p,leaf,0,5,1,&zero,0,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,1));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0xc000,1));
  expect_ok("R132 clear both",sys_update(&a,p,leaf,0,4,12,&zero,0,1));
  assert(!sys_frame(&state,system_ipa));
  expect_ok("R132 PFN reuse",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  assert(sys_frame(&state,system_ipa)->Generation>generation);
  /* Mixed permissions and repeated 4K PFNs cannot become a wider RW leaf. */
  pte[2].ReadOnly=1;
  expect_ok("R132 mixed rights",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,1));
  pte[2].ReadOnly=0;
  expect_ok("R132 Repeat PFN",sys_update(&a,p,leaf,0,4,4,pte,0,1));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,1));
  for(UINT i=0;i<4;++i) pte[i].ReadOnly=1;
  expect_ok("R132 RO",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,0x4000));
  assert(!AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,0x4000,1,true));
  for(UINT i=0;i<4;++i) pte[i].ReadOnly=0;
  /* M2-a: the 64K replacement carries sixteen 4K CPU-envelope entries over
   * R131's old shadow (overwritten, not trusted) and 16 resident subpages. */
  expect_ok("R132 64K",sys_update(&a,p,leaf,0,0,1,pte,1,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0,0x10000));
  ADMISSION_G3_TABLE_SHADOW *s=p->TableShadows;
  while(s->OriginalIpa!=local_ipa+0x18000) s=s->Next;
  for(UINT j=0;j<16;++j)
    assert(s->LogicalPtes[j].Flags==(APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE) &&
           s->LogicalPtes[j].GuestIpa==system_ipa+(ULONGLONG)j*0x1000ULL &&
           s->LogicalPtes[j].SegmentId==0u);
  expect_ok("R132 64K to 4K",sys_update(&a,p,leaf,0,5,1,&zero,0,0));
  assert(!s->LogicalPtes[5].Flags && s->LogicalPtes[8].Flags);
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,1));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x8000,1));
  UINT commands=b.commands;
  pte[0].PageAddress=~0ULL;
  assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,0,1,pte,0,0)));
  assert(b.commands==commands);
  assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,8191,2,pte,0,0)));
  pte[0].PageAddress=system_ipa>>12;
  /* Reject attributes and generation exhaustion before touching the graph. */
  for (UINT bit=1;bit<64;++bit) {
    if(bit==3 || (bit>=5 && bit<=9)) continue;
    pte[0].Flags=1ULL|(1ULL<<bit); commands=b.commands;
    assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,4,1,pte,0,0)));
    assert(b.commands==commands);
  }
  pte[0].Flags=1;
  ULONGLONG saved_generation=p->Graph.MappingGeneration;
  p->Graph.MappingGeneration=~0ULL-1;
  commands=b.commands;
  assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,4,4,pte,0,0)));
  assert(p->Graph.MappingGeneration==~0ULL-1 && b.commands==commands);
  p->Graph.MappingGeneration=saved_generation;
  /* Actual production translator checks every subpage, including endpoints. */
  assert(ReplayTranslate(&b,system_ipa)==system_ipa+0x10000000ULL);
  for(UINT sub=0;sub<4;++sub) {
    b.bad_subpage=system_ipa+sub*0x1000ULL;
    /* This frame already has a grant: changed stage-2 translation during
     * its lifetime is a genuine inconsistency, not an optional grant refusal. */
    assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,32,4,pte,0,0)));
    assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x20000,1));
    b.bad_subpage=0;
  }
  assert(!ReplayTranslate(&b,0x300000000ULL)); /* MMIO/no stage-2 RAM */
  root_base=system_ipa+0x10000000ULL;root_length=0x4000;
  assert(!ReplayTranslate(&b,system_ipa));root_base=root_length=0;
  /* M1: a preloaded ramdisk is denied through its published region; the
   * layout window alone is ordinary guest RAM. */
  J313_AUTONOMOUS_LAYOUT.ramdisk_base=system_ipa+0x10000000ULL;
  J313_AUTONOMOUS_LAYOUT.ramdisk_max_size=0x4000;
  assert(ReplayTranslate(&b,system_ipa));
  J313_AUTONOMOUS_LAYOUT.ramdisk_base=J313_AUTONOMOUS_LAYOUT.ramdisk_max_size=0;
  b.memory.region_count=3;
  b.memory.regions[2].kind=HV_CONTRACT_REGION_RAMDISK;
  b.memory.regions[2].base=system_ipa+0x10000000ULL;
  b.memory.regions[2].size=0x4000;
  assert(!ReplayTranslate(&b,system_ipa));b.memory.region_count=2;
  b.memory.region_count=3;
  b.memory.regions[2].kind=HV_CONTRACT_REGION_DART_TABLES;
  b.memory.regions[2].base=system_ipa+0x10000000ULL;
  b.memory.regions[2].size=0x4000;
  assert(!ReplayTranslate(&b,system_ipa));b.memory.region_count=2;
  /* A table cannot be registered as backing; this reaches real ownership checks. */
  DXGK_PTE conflict[4]={0};
  for(UINT i=0;i<4;++i){conflict[i].Flags=1;conflict[i].PageAddress=(s->BrokerIpa>>12)+i;}
  expect_ok("R133 table backing stays unpublished",sys_update(&a,p,leaf,0,32,4,conflict,0,0));
  assert(sys_frame(&state,s->BrokerIpa)->Mappings==4);
  assert(!sys_frame(&state,s->BrokerIpa)->Grants);
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x20000,1));
  expect_ok("R133 ungrantable retirement",sys_update(&a,p,leaf,0,32,4,&zero,0,1));
  assert(!sys_frame(&state,s->BrokerIpa));
  /* Moving a child link within one parent update keeps its live backing. */
  DXGK_PTE moved[2]={0};moved[1].Flags=0x41;moved[1].PageAddress=0x18;
  expect_ok("R132 move parent link",sys_update(&a,p,local_cpu+0x14000,1,0,2,moved,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x2000000,1));
  moved[0]=moved[1];moved[1]=zero;
  expect_ok("R132 restore parent link",sys_update(&a,p,local_cpu+0x14000,1,0,2,moved,0,0));
  /* Diamond table alias: the first detach preserves the other path; after
   * both detach, stale descendant edges must not retain ownership. */
  expect_ok("R132 diamond middle",sys_update(&a,p,local_cpu+0x1c000,1,0,1,moved,0,0));
  moved[0].PageAddress=0x1c;
  expect_ok("R132 diamond root",sys_update(&a,p,local_cpu+0x10000,2,1,1,moved,0,0));
  expect_ok("R132 first top detach",sys_update(&a,p,local_cpu+0x10000,2,0,1,&zero,0,0));
  assert(state.Registry.Frames);
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,1ULL<<36,1));
  DXGK_PTE failed_parent[2]={0};failed_parent[1].Flags=0x41;failed_parent[1].PageAddress=0x10;
  assert(!NT_SUCCESS(sys_update(&a,p,local_cpu+0x14000,1,0,2,failed_parent,0,0)));
  assert(!p->Graph.Uncertain); /* Clean rollback must preserve retired aliases. */
  expect_ok("R132 final top detach",sys_update(&a,p,local_cpu+0x10000,2,1,1,&zero,0,0));
  assert(!state.Registry.Frames);
  assert(!s->ResidentPtes || !s->ResidentPtes[0].Flags);
  /* Table level reuse must discard shadow provenance, including partial PTEs. */
  expect_ok("R132 leaf becomes middle",sys_update(&a,p,leaf,1,0,1,&zero,0,0));
  expect_ok("R132 middle becomes leaf partial",sys_update(&a,p,leaf,0,1,1,&pte[1],0,0));
  assert(!p->Graph.Leaves);
  assert(sys_frame(&state,system_ipa)->Mappings==1);
  expect_ok("R132 clear partial",sys_update(&a,p,leaf,0,1,1,&zero,0,0));
  assert(!state.Registry.Frames);
  /* Explicit detach also retires a populated subtree that was never rooted. */
  DXGK_PTE parent={0};parent.Flags=0x41;parent.PageAddress=0x18;
  expect_ok("R132 unrooted parent",sys_update(&a,p,local_cpu+0x1c000,1,0,1,&parent,0,0));
  expect_ok("R132 unrooted map",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  expect_ok("R132 unrooted middle reuse",sys_update(&a,p,local_cpu+0x1c000,0,0,1,&zero,0,0));
  assert(!state.Registry.Frames);
  expect_ok("R132 unrooted parent again",sys_update(&a,p,local_cpu+0x1c000,1,0,1,&parent,0,0));
  expect_ok("R132 unrooted map again",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  expect_ok("R132 unrooted detach",sys_update(&a,p,local_cpu+0x1c000,1,0,1,&zero,0,0));
  assert(!state.Registry.Frames);
  expect_ok("R132 destroy",AdmissionDdiDestroyProcess(&a,p));
  assert(!state.Registry.Frames && !state.ProcessCount);
  /* Real BeginJob reparses the current GPU ranges and pins the graph
   * under the same lock. Queue admission itself is covered by the production
   * SubmitCommandVirtual replay; here no graph/lease operation is mocked. */
  p=sys_process(&a,0x80000,0);leaf=local_cpu+0x88000;
  DXGK_PTE *large=calloc(4096,sizeof(*large));assert(large);
  for(UINT i=0;i<4096;++i){large[i].Flags=1;large[i].PageAddress=(system_ipa>>12)+i;}
  expect_ok("R132 BeginJob mappings",sys_update(&a,p,leaf,0,16,4096,large,0,0));
  struct {APPLE_AGX_G4_NATIVE_HEADER ah;APPLE_AGX_G4_ATTACHMENT attachment;
    APPLE_AGX_G4_NATIVE_HEADER rh;APPLE_AGX_G4_NATIVE_RENDER render;} command={0};
  command.ah.Type=APPLE_AGX_G4_FRAGMENT_ATTACHMENTS;command.ah.Size=sizeof(command.attachment);
  command.ah.VdmBarrier=command.ah.CdmBarrier=0xffff;
  command.attachment.Pointer=0x14000;command.attachment.Size=4096;
  command.rh.Type=APPLE_AGX_G4_RENDER;command.rh.Size=sizeof(command.render);
  command.render.VdmCtrlStreamBase=0x18000;command.render.WidthPx=32;
  command.render.HeightPx=32;command.render.Layers=1;
  command.render.IspScissorBase=command.render.IspDbiasBase=0x18000;
  command.render.UtileWidthPx=command.render.UtileHeightPx=32;
  command.render.Samples=1;command.render.SampleSizeBytes=8;command.render.Flags=1u<<2;
  a.BackendImage.G4Native=1;a.BackendImage.BoundFence=91;
  a.BackendImage.G4CommandBytes=sizeof(command);
  APPLE_AGX_G4_PRIVATE_HEADER_V2 *h=&a.BackendImage.G4Header;
  h->Base.Magic=APPLE_AGX_G4_PRIVATE_MAGIC;h->Base.Version=2;
  h->Base.Reserved=APPLE_AGX_G4_COLOR_BGRA8;h->Base.HeaderBytes=sizeof(*h);h->Base.CommandBytes=sizeof(command);h->Base.CommandVa=0x10000;
  UINT needed[9];assert(AppleAgxG4ProcessRequiredBytes(&command.render,needed));
  ULONGLONG cursor=0x20000;
  for(UINT i=0;i<9;++i){h->Process[i].Va=cursor;h->Process[i].Bytes=(needed[i]+0xffffu)&~0xffffu;
    cursor+=(needed[i]+0xffffULL)&~0xffffULL;}
  assert(cursor<0x1010000);
  memcpy(a.BackendImage.Commands,&command,sizeof(command));
  ADMISSION_RENDER_CONTEXT context={0};context.GpuvaG3Process=p;
  context.GpuvaG3RootIpa=p->Graph.RootIpa;context.GpuvaG3DmaBufferVa=0x10000;
  context.GpuvaG3DmaBufferBytes=sizeof(command);
  context.GpuvaG3MappingGeneration=p->Graph.MappingGeneration;
  assert(cursor < 4000ULL * 4096ULL);
  expect_ok("R154 unrelated queued unmap",sys_update(&a,p,leaf,0,4000,1,&zero,0,0));
  assert(context.GpuvaG3MappingGeneration < p->Graph.MappingGeneration);
  expect_ok("R154 revalidate after unrelated unmap",AdmissionGpuvaG3BeginJob(&a,&context,91));
  assert(context.GpuvaG3MappingGeneration == p->Graph.MappingGeneration);
  assert(state.ActiveProcess==p && p->Graph.JobInFlight);
  assert(AdmissionDdiDestroyProcess(&a,p)==STATUS_DEVICE_BUSY);
  assert(sys_update(&a,p,leaf,0,24,1,&zero,0,0)==STATUS_DEVICE_BUSY);
  assert(AdmissionGpuvaG3CompleteJob(&a,91));
  expect_ok("R132 queued invalidate",sys_update(&a,p,leaf,0,24,1,&zero,0,0));
  assert(!NT_SUCCESS(AdmissionGpuvaG3BeginJob(&a,&context,91)));
  expect_ok("R132 queued same-PFN remap",sys_update(&a,p,leaf,0,24,1,&large[8],0,0));
  expect_ok("R154 restored mapping revalidated",AdmissionGpuvaG3BeginJob(&a,&context,91));
  assert(context.GpuvaG3MappingGeneration == p->Graph.MappingGeneration);
  assert(AdmissionGpuvaG3CompleteJob(&a,91));
  ULONGLONG old_root=p->Graph.RootIpa;
  assert(AppleAgxGpuvaG3GraphBindRoot(&p->Graph,p->BootstrapIpa));
  assert(!NT_SUCCESS(AdmissionGpuvaG3BeginJob(&a,&context,91)));
  assert(AppleAgxGpuvaG3GraphBindRoot(&p->Graph,old_root));
  expect_ok("R154 restored root revalidated",AdmissionGpuvaG3BeginJob(&a,&context,91));
  assert(context.GpuvaG3MappingGeneration == p->Graph.MappingGeneration);
  assert(AdmissionGpuvaG3CompleteJob(&a,91));
  a.BackendImage.G4Native=0;
  expect_ok("R132 BeginJob cleanup",AdmissionDdiDestroyProcess(&a,p));free(large);
  assert(!state.Registry.Frames);
  /* Replacement metadata allocation must fail before destructive retirement;
   * a retry of the new level cannot inherit the old leaf shadow lifetime. */
  p=sys_process(&a,0x90000,0);leaf=local_cpu+0x98000;
  expect_ok("R132 prepare detached leaf",sys_update(&a,p,local_cpu+0x90000,2,0,1,&zero,0,0));
  expect_ok("R132 unrooted old mapping",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  APPLE_AGX_GPUVA_G3_ALLOC saved_alloc=p->Graph.Allocate;
  p->Graph.Allocate=sys_no_nodes;
  assert(!NT_SUCCESS(sys_update(&a,p,leaf,1,0,1,&zero,0,0)));
  assert(!p->Graph.Uncertain && state.Registry.Frames);
  p->Graph.Allocate=saved_alloc;
  expect_ok("R132 allocation retry new level",sys_update(&a,p,leaf,1,0,1,&zero,0,0));
  assert(!state.Registry.Frames);
  expect_ok("R132 allocation retry cleanup",AdmissionDdiDestroyProcess(&a,p));
  /* Capacity refusal preserves preceding leaves and logical-only residency. */
  p=sys_process(&a,0x40000,0);leaf=local_cpu+0x48000;
  q=sys_process(&a,0x50000,1);
  /* The pre-M2-d bound (8192 pages) as the system-page limit. */
  assert(hv_agx_gpuva_v5_configure_system_backings(&gpuva_v5,8192u)==
         HV_AGX_GPUVA_V5_OK);
  for(UINT i=0;i<8192u-1u;++i)
    assert(hv_agx_gpuva_v5_register_shared_backing(&gpuva_v5,q->Graph.ProcessId,
        q->Graph.ProcessGeneration,777,system_ipa+0x100000+i*0x4000ULL)==HV_AGX_GPUVA_V5_OK);
  expect_ok("R133 capacity stays unpublished",sys_update(&a,p,leaf,0,4,8,pte,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x4000,0x4000));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x8000,1));
  assert(sys_frame(&state,system_ipa)->Grants==1);
  assert(sys_frame(&state,system_ipa+0x4000)->Mappings==4);
  assert(sys_frame(&state,system_ipa+0x4000)->Grants==0);
  assert(!p->Graph.Uncertain);
  for(UINT i=0;i<8192u-1u;++i)
    assert(hv_agx_gpuva_v5_revoke_backing(&gpuva_v5,q->Graph.ProcessId,
        q->Graph.ProcessGeneration,777,system_ipa+0x100000+i*0x4000ULL)==HV_AGX_GPUVA_V5_OK);
  expect_ok("R133 capacity retry",sys_update(&a,p,leaf,0,8,4,pte+4,0,0));
  assert(AppleAgxGpuvaG3GraphContainsRange(&p->Graph,0x8000,0x4000));
  expect_ok("R133 capacity retirement",sys_update(&a,p,leaf,0,4,8,&zero,0,1));
  assert(!state.Registry.Frames);
  expect_ok("R132 capacity q cleanup",AdmissionDdiDestroyProcess(&a,q));
  /* Wire epoch/process/backing generations and shared/exclusive collisions. */
  expect_ok("R132 post-capacity map",sys_update(&a,p,leaf,0,4,4,pte,0,0));
  generation=sys_frame(&state,system_ipa)->Generation;
  assert(hv_agx_gpuva_v5_revoke_backing(&gpuva_v5,p->Graph.ProcessId,
      p->Graph.ProcessGeneration,generation,system_ipa)==HV_AGX_GPUVA_V5_BUSY);
  assert(hv_agx_gpuva_v5_revoke_backing(&gpuva_v5,p->Graph.ProcessId,
      p->Graph.ProcessGeneration,generation+1,system_ipa)==HV_AGX_GPUVA_V5_STALE);
  AGX_GPUVA_V5_REQUEST req={0};AGX_GPUVA_V5_RESPONSE reply={0};
  req.Command=AGX_GPUVA_V5_REGISTER_BACKING;req.ProcessId=p->Graph.ProcessId;
  req.ProcessGeneration=p->Graph.ProcessGeneration+1;
  req.AllocationGeneration=generation;req.AuxIpa=system_ipa;
  assert(AppleAgxGpuvaV5ClientCall(&state.Client,&req,&reply));assert(reply.Status==HV_AGX_GPUVA_V5_STALE);
  state.Client.Epoch=6;
  assert(!AppleAgxGpuvaV5ClientCall(&state.Client,&req,&reply));
  state.Client.Epoch=7;
  q=sys_process(&a,0x60000,0);
  assert(hv_agx_gpuva_v5_register_backing(&gpuva_v5,q->Graph.ProcessId,
      q->Graph.ProcessGeneration,generation,system_ipa)==HV_AGX_GPUVA_V5_OWNERSHIP);
  assert(hv_agx_gpuva_v5_register_shared_backing(&gpuva_v5,q->Graph.ProcessId,
      q->Graph.ProcessGeneration,generation+1,system_ipa)==HV_AGX_GPUVA_V5_OWNERSHIP);
  expect_ok("R132 wire q cleanup",AdmissionDdiDestroyProcess(&a,q));
  expect_ok("R132 final p cleanup",AdmissionDdiDestroyProcess(&a,p));
  assert(!state.Registry.Frames);
  /* A post-store synchronization failure taints the KMD even if the broker
   * restored the descriptor. No paging success, release, or BeginJob follows. */
  p=sys_process(&a,0x70000,0);leaf=local_cpu+0x78000;
  UINT fail_count=getenv("G3_REPLAY_R132_SYNC_ONCE") ? 1u : 2u;
  if(getenv("G3_REPLAY_R132_TLB")) {
    req=(AGX_GPUVA_V5_REQUEST){0};req.Command=AGX_GPUVA_V5_LEASE;
    req.ProcessId=p->Graph.ProcessId;req.ProcessGeneration=p->Graph.ProcessGeneration;req.Slot=1;
    assert(AppleAgxGpuvaV5ClientCall(&state.Client,&req,&reply));assert(reply.Status==0 && reply.Token);
    b.invalidate_failures=2;
  } else b.sync_failures=fail_count;
  assert(!NT_SUCCESS(sys_update(&a,p,leaf,0,4,4,pte,0,0)));
  assert(p->Graph.Uncertain && p->Poisoned);
  assert(gpuva_v5.tainted == (fail_count==2));
  assert(!AppleAgxGpuvaG3GraphBeginJob(&p->Graph,1));
  assert(AdmissionDdiDestroyProcess(&a,p)==STATUS_DEVICE_BUSY);
  assert(sys_frame(&state,system_ipa)->Mappings==4 && sys_frame(&state,system_ipa)->Grants==1);
  s=p->TableShadows;while(s->OriginalIpa!=local_ipa+0x78000) s=s->Next;
  assert(s->PendingPtes && !s->ResidentPtes[4].Flags);
  assert(((ULONGLONG *)s->Memory.CpuAddress)[1]==0); /* descriptor restored */
  /* Terminal/poisoned records intentionally live until reboot. Host fixture
   * frees them below without invoking production recovery or claiming teardown. */
  while(state.Processes.Flink != &state.Processes) {
    ADMISSION_G3_PROCESS *dead=CONTAINING_RECORD(state.Processes.Flink,ADMISSION_G3_PROCESS,Link);
    RemoveEntryList(&dead->Link);
    while(dead->TableShadows){ADMISSION_G3_TABLE_SHADOW *t=dead->TableShadows;dead->TableShadows=t->Next;
      free(t->LogicalPtes);free(t->ResidentPtes);free(t->PendingPtes);free(t);}
    APPLE_AGX_GPUVA_G3_NODE **heads[]={&dead->Graph.Tables,&dead->Graph.Parents,&dead->Graph.Leaves,&dead->Graph.Backings};
    for(UINT i=0;i<4;++i)while(*heads[i]){APPLE_AGX_GPUVA_G3_NODE *n=*heads[i];*heads[i]=n->Next;free(n);}
    free(dead);
  }
  while(state.Registry.Frames){APPLE_AGX_GPUVA_G3_FRAME *f=state.Registry.Frames;state.Registry.Frames=f->Next;free(f);}
  free(local_cpu);local_cpu=NULL;
  puts("R132 system lifetime: PASS");
}
