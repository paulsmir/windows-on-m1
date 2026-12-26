/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  After every successful
 * UpdatePageTable VidMm's page must hold exactly the broker's table, as when
 * the whole page was copied each time.  An update copies only its own entries,
 * so a change it does not know of (a retired subtree, a fill of the page, a
 * reused page) would stay wrong in VidMm's page for good. */
static unsigned tc_seed=1;
static UINT tc_random(UINT n) {
  tc_seed=tc_seed*1103515245u+12345u;
  return (tc_seed>>8)%n;
}
/* One allocation of a graph node fails: the update rolls its leaves back. */
static int tc_node_fails;
static void *tc_nodes(void *context,unsigned long long bytes) {
  if(tc_node_fails && --tc_node_fails==0) return NULL;
  return AdmissionG3AllocateNode(context,bytes);
}
static ADMISSION_G3_TABLE_SHADOW *tc_shadow(ADMISSION_G3_PROCESS *p,UINT offset) {
  ADMISSION_G3_TABLE_SHADOW *s=p->TableShadows;
  while(s->OriginalIpa!=local_ipa+offset) s=s->Next;
  return s;
}
static void tc_same(ADMISSION_G3_PROCESS *p,UINT offset) {
  assert(!memcmp(local_cpu+offset,tc_shadow(p,offset)->Memory.CpuAddress,0x4000));
}
static UINT tc_entries(UINT offset) {
  UINT i,n=0; for(i=0;i<2048;++i) n+=((ULONGLONG *)(local_cpu+offset))[i]!=0;
  return n;
}
/* The middle table's entry index names the leaf table at offset, or nothing. */
static void tc_link(ADMISSION_CONTEXT *a,ADMISSION_G3_PROCESS *p,UINT middle,
                    UINT index,UINT offset) {
  DXGK_PTE pte={0};
  if(offset) {pte.Flags=0x41;pte.PageTableAddress=offset>>12;}
  expect_ok("table copy link",sys_update(a,p,local_cpu+middle,1,index,1,&pte,0,0));
  tc_same(p,middle);
}
static NTSTATUS tc_initial(ADMISSION_CONTEXT *a,ADMISSION_G3_PROCESS *p,
                           UINT offset,UINT count) {
  DXGKARG_BUILDPAGINGBUFFER x={0}; DXGK_PTE zero={0};
  x.Operation=DXGK_OPERATION_UPDATE_PAGE_TABLE;
  x.UpdatePageTable.hProcess=p;
  x.UpdatePageTable.PageTableAddress.CpuVirtual=local_cpu+offset;
  x.UpdatePageTable.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
  x.UpdatePageTable.NumPageTableEntries=count;
  x.UpdatePageTable.pPageTableEntries=&zero;
  x.UpdatePageTable.Flags.Repeat=1;
  x.UpdatePageTable.Flags.InitialUpdate=1;
  return AdmissionGpuvaG3BuildPagingBuffer(a,&x);
}
static void tc_fill(ADMISSION_CONTEXT *a,ULONGLONG ipa,UINT bytes) {
  ADMISSION_PAGING_RECORD r={0};
  r.Kind=AdmissionPagingVirtualFill;r.DestinationIpa=ipa;
  r.DestinationSegment=ADMISSION_MEMORY_LOCAL_SEGMENT;r.Bytes=bytes;
  r.FillPattern=0xabababab;
  expect_ok("table copy fill",AdmissionG3ExecuteVirtualPaging(a,&r));
}

static void table_copy_cases(void) {
  static const UINT leaves[2]={0x28000,0x38000};
  ADMISSION_CONTEXT a={0}; ADMISSION_G3_STATE state={0}; REPLAY_BROKER b={0};
  APPLE_AGX_GPUVA_V5_IO io={&b,ReplayWrite64,ReplayRead64,ReplayWrite32,ReplayBarrier,0};
  static DXGK_PTE ptes[8192];
  UINT i,step,failed=0,retired=0,rolled=0;
  volatile LONG64 *epoch=(volatile LONG64 *)&state.LeafWork.CopyEpoch;
  LONG64 before;
  assert(posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes)==0);
  memset(local_cpu,0,(size_t)local_bytes);
  ReplayBrokerInit(&b);InitializeListHead(&state.Processes);
  assert(AppleAgxGpuvaV5ClientInit(&state.Client,&io));
  { AGX_GPUVA_V5_REQUEST r={0};AGX_GPUVA_V5_RESPONSE reply={0};r.Command=AGX_GPUVA_V5_CREATE;
    assert(AppleAgxGpuvaV5ClientCall(&state.Client,&r,&reply)); }
  a.Started=TRUE;a.GpuvaG3State=&state;state.Adapter=&a;a.ObjectAdapter=&a;
  state.LeafWork.On=getenv("G3_REPLAY_LEAF_BUFFER")?1u:0u;
  ADMISSION_G3_PROCESS *p=sys_process(&a,0x20000,0);
  tc_link(&a,p,0x24000,1,leaves[1]);
  p->Graph.Allocate=tc_nodes;
  for(i=0;i<2;++i) replay_device_page[i]=tc_shadow(p,leaves[i])->Memory.CpuAddress;
  for(i=0;i<4;++i) {ptes[i].Flags=0x41;ptes[i].PageAddress=0x100+i;}

  /* Only the update's own entries are read and written. */
  expect_ok("table copy map",sys_update(&a,p,local_cpu+leaves[0],0,8,4,ptes,0,0));
  tc_same(p,leaves[0]);
  /* The receipt's counts: three invalid PTEs, one copy back in part. */
  { const APPLE_AGX_GPUVA_G3_LEAF_WORK was=state.LeafWork;
    DXGK_PTE none[3]={0};
    assert(was.ValidPtes==4);
    expect_ok("table copy count",sys_update(&a,p,local_cpu+leaves[0],0,40,3,none,0,0));
    assert(state.LeafWork.ValidPtes==4 && state.LeafWork.InvalidPtes==was.InvalidPtes+3);
    assert(state.LeafWork.Copies[0]==was.Copies[0] && state.LeafWork.Copies[1]==was.Copies[1]+1); }
  ((ULONGLONG *)(local_cpu+leaves[0]))[100]=~0ULL;
  expect_ok("table copy one group",sys_update(&a,p,local_cpu+leaves[0],0,16,4,ptes,0,0));
  assert(((ULONGLONG *)(local_cpu+leaves[0]))[100]==~0ULL);
  assert(((ULONGLONG *)(local_cpu+leaves[0]))[4]!=0ULL);
  ((ULONGLONG *)(local_cpu+leaves[0]))[100]=0ULL;
  tc_same(p,leaves[0]);
  /* A fill elsewhere changes nothing; one that only ends in a table does. */
  expect_ok("table copy second",sys_update(&a,p,local_cpu+leaves[1],0,8,4,ptes,0,0));
  before=*epoch;tc_fill(&a,local_ipa+0x500000,0x1000);assert(*epoch==before);
  tc_fill(&a,local_ipa+leaves[1]-0x800,0x1000);assert(*epoch!=before);
  assert(tc_entries(leaves[1])>250);
  expect_ok("table copy after fill",sys_update(&a,p,local_cpu+leaves[1],0,16,4,ptes,0,0));
  tc_same(p,leaves[1]);
  /* Leaf, middle, leaf again through links alone; the root moves in between.
   * The broker's table was emptied twice, VidMm's page still has the leaves. */
  { DXGK_PTE none={0};
    expect_ok("table copy level middle",sys_update(&a,p,local_cpu+0x4c000,1,0,1,&none,0,0));
    expect_ok("table copy level root",sys_update(&a,p,local_cpu+0x50000,2,0,1,&none,0,0));
    expect_ok("table copy level leaf",sys_update(&a,p,local_cpu+0x48000,0,8,4,ptes,0,0));
    none.Flags=0x41;none.PageTableAddress=0x48000>>12;
    expect_ok("table copy as middle",sys_update(&a,p,local_cpu+0x50000,2,3,1,&none,0,0));
    assert(AppleAgxGpuvaG3GraphBindRoot(&p->Graph,tc_shadow(p,0x20000)->BrokerIpa));
    expect_ok("table copy as leaf",sys_update(&a,p,local_cpu+0x4c000,1,5,1,&none,0,0));
    expect_ok("table copy level again",sys_update(&a,p,local_cpu+0x48000,0,80,4,ptes,0,0));
    tc_same(p,0x48000); }
  /* The page held something else; VidMm initializes it again, in parts. */
  memset(local_cpu+leaves[0],0x5a,0x4000);
  expect_ok("table copy reuse",tc_initial(&a,p,leaves[0],256));
  tc_same(p,leaves[0]);

  for(step=0;step<6000;++step) {
    const UINT leaf=leaves[tc_random(2)],op=tc_random(40);
    const UINT wide=tc_random(4)==0,limit=wide?512u:8192u;
    UINT count=tc_random(6)==0?1u+tc_random(limit):1u+tc_random(24);
    const UINT start=tc_random(limit-count+1u),repeat=tc_random(4)==0;
    const UINT kind=tc_random(4);
    static unsigned char old[0x4000];
    NTSTATUS status;
    if(op==0) {
      const UINT index=leaf==leaves[1];
      UINT entries=tc_entries(leaf);
      tc_link(&a,p,0x24000,index,0);
      /* VidMm unlinks a table: the driver clears its system leaves. */
      retired+=entries && memcmp(local_cpu+leaf,tc_shadow(p,leaf)->Memory.CpuAddress,0x4000)!=0;
      tc_link(&a,p,0x24000,index,leaf);
      continue;
    }
    if(op==1) {tc_fill(&a,local_ipa+leaf+tc_random(4)*0x1000,0x1000);continue;}
    if(op==2) {
      memset(local_cpu+leaf,0x5a,0x4000);
      expect_ok("table copy initial",tc_initial(&a,p,leaf,1u+tc_random(8192)));
      tc_same(p,leaf);continue;
    }
    for(i=0;i<(repeat?1u:count);++i) {
      memset(&ptes[i],0,sizeof(ptes[i]));
      if(kind==0 || (kind==1 && tc_random(8)==0)) continue;
      ptes[i].Valid=1;ptes[i].ReadOnly=kind==3;
      ptes[i].Segment=kind==2?0:ADMISSION_MEMORY_LOCAL_SEGMENT;
      ptes[i].PageAddress=(kind==2?system_ipa>>12:0x400ULL)+
          (start%4u+i)*(wide?16u:1u)%1024u;
      if(wide) ptes[i].PageAddress&=~15ULL;
    }
    if(op==3 && !repeat) {ptes[count-1u].Flags=0x41;ptes[count-1u].PageAddress=~0ULL>>12;}
    if(op==4) tc_node_fails=1+(int)tc_random(12);
    memcpy(old,local_cpu+leaf,sizeof(old));
    status=sys_update(&a,p,local_cpu+leaf,0,start,count,ptes,wide,repeat);
    rolled+=op==4 && !NT_SUCCESS(status);
    tc_node_fails=0;
    assert(!p->Poisoned);
    if(NT_SUCCESS(status)) tc_same(p,leaf);
    else {++failed;assert(!memcmp(old,local_cpu+leaf,sizeof(old)));}
  }
  assert(failed>50 && rolled>20 && retired>5);
  replay_device_page[0]=replay_device_page[1]=NULL;
  printf("table copy: PASS failed=%u rolled=%u retired=%u\n",failed,rolled,retired);
}
