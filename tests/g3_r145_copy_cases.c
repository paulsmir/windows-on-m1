static ADMISSION_OPEN_ALLOCATION *r145_open;
static BOOLEAN r145_mismatch;
static PVOID r145_acquire(const DXGKARGCB_GETHANDLEDATA *q,HANDLE *ref) {
  assert(q->Type==DXGK_HANDLE_ALLOCATION && q->Flags.DeviceSpecific);
  if(!r145_open || q->hObject!=r145_open->RuntimeAllocation) return NULL;
  *ref=r145_open;++r145_references;
  if(r145_mismatch) ++r145_open->RuntimeAllocation;
  return r145_open;
}
static VOID r145_release(DXGKARGCB_RELEASEHANDLEDATA ref) {
  assert(ref.ReleaseHandle==r145_open && r145_references==1);--r145_references;
}
static ADMISSION_G3_STATE *r157_state;
static ADMISSION_G3_PROCESS *r157_process;
static void r161_drain(void) { replay_paging_pending=0; }
static void r157_complete(void) {
  if (r157_state) r157_state->ActiveProcess=NULL;
  if (r157_process) { r157_process->Graph.JobInFlight=0; r157_process->Graph.LeaseToken=0; }
}
static void r145_copy_cases(void) {
  ADMISSION_CONTEXT a={0};ADMISSION_G3_STATE state={0};REPLAY_BROKER b={0};
  APPLE_AGX_GPUVA_V5_IO io={&b,ReplayWrite64,ReplayRead64,ReplayWrite32,ReplayBarrier, 0};
  assert(posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes)==0);
  memset(local_cpu,0,(size_t)local_bytes);
  ReplayBrokerInit(&b);InitializeListHead(&state.Processes);
  assert(AppleAgxGpuvaV5ClientInit(&state.Client,&io));
  { AGX_GPUVA_V5_REQUEST r={0};AGX_GPUVA_V5_RESPONSE reply={0};
    r.Command=AGX_GPUVA_V5_CREATE;assert(AppleAgxGpuvaV5ClientCall(&state.Client,&r,&reply)); }
  a.Started=TRUE;a.PhysicalDeviceObject=(PDEVICE_OBJECT)1;a.GpuvaG3State=&state;state.Adapter=&a;
  ADMISSION_G3_PROCESS *p=sys_process(&a,0x10000,0);
  ADMISSION_DEVICE d={0};ADMISSION_RENDER_CONTEXT c={0};
  d.Object.Adapter=&a.ObjectAdapter;d.Object.Magic=ADMISSION_OBJECT_DEVICE_MAGIC;
  c.Object.Device=&d.Object;c.Object.Magic=ADMISSION_OBJECT_CONTEXT_MAGIC;
  c.Win32Transport=TRUE;c.GpuvaG3Process=p;p->Contexts=&c;
  ADMISSION_ALLOCATION_HANDLE allocation={0};ADMISSION_OPEN_ALLOCATION opened={0};
  allocation.Object.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
  allocation.Object.Description.Size=0x10000;
  allocation.Object.Description.Type=ADMISSION_WIN32_ALLOCATION_GPU_LOCAL;
  allocation.Win32ClassId=1;allocation.Win32Flags=15;
  opened.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC;opened.Device=&d;
  opened.Allocation=&allocation.Object;opened.RuntimeAllocation=0x81234071u;
  opened.Win32ClassId=1;opened.Win32Flags=15;r145_open=&opened;
  a.Interface.DxgkCbAcquireHandleData=r145_acquire;
  a.Interface.DxgkCbReleaseHandleData=r145_release;
  DXGKARG_BUILDPAGINGBUFFER x={0};DXGK_PTE ptes[16]={0};
  for(UINT i=0;i<16;++i){ptes[i].Flags=0x41;ptes[i].PageAddress=0x100+i;}
  x.Operation=DXGK_OPERATION_UPDATE_PAGE_TABLE;x.UpdatePageTable.hProcess=p;
  x.UpdatePageTable.PageTableAddress.CpuVirtual=local_cpu+0x18000;
  x.UpdatePageTable.hAllocation=&allocation;
  x.UpdatePageTable.StartIndex=ADMISSION_GPUVA_G1B_PAGE_PROFILE==64?1:16;
  x.UpdatePageTable.NumPageTableEntries=ADMISSION_GPUVA_G1B_PAGE_PROFILE==64?1:16;
  x.UpdatePageTable.Flags.Use64KBPages=ADMISSION_GPUVA_G1B_PAGE_PROFILE==64;
  x.UpdatePageTable.FirstPteVirtualAddress=0x10000;
  x.UpdatePageTable.pPageTableEntries=ptes;
  expect_ok("R145 local publication",AdmissionGpuvaG3BuildPagingBuffer(&a,&x));
  APPLE_AGX_G3_COPY_REQUEST *q=calloc(1,sizeof(*q));assert(q);
  q->Magic=APPLE_AGX_G3_COPY_MAGIC;q->Version=1;q->Bytes=sizeof(*q);
  q->Allocation=0x81234071u;q->GpuVa=0x10000;
  DXGKARG_ESCAPE escape={0};escape.hDevice=&d;escape.hContext=&c;
  escape.hKmdProcessHandle=p;escape.Flags.Value=1;
  escape.pPrivateDriverData=q;escape.PrivateDriverDataSize=sizeof(*q);
  /* A runtime allocation token is not the pointer returned by KMD Create.
   * Missing QUERY failure attribution must fail even after a successful replay. */
  assert((ULONGLONG)opened.RuntimeAllocation!=(ULONGLONG)(ULONG_PTR)&allocation);
  escape.Flags.Value=2;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
  assert(a.G3CopyQueryFailureClaim==2 && a.G3CopyQueryFailurePredicate==4 &&
         a.G3CopyQueryFailureStatus==(ULONG)STATUS_INVALID_PARAMETER);
  assert(query_registry_writes==1 && query_registry_flushes==1 &&
         query_registry_receipt[0]==3 && query_registry_receipt[1]==168 &&
         query_registry_receipt[2]==4 &&
         query_registry_receipt[3]==(ULONG)STATUS_INVALID_PARAMETER);
  /* Guard 4 precedes request copy and handle acquisition: v3 must not invent
   * a request identity or inspect allocation storage on this early path. */
  assert(!(a.G3CopyQueryFailure.Flags & AppleAgxG3QueryCanonicalAllocationAvailable));
  assert(!a.G3CopyQueryFailure.RequestAllocationHandle &&
         !a.G3CopyQueryFailure.CanonicalAllocationIdentity &&
         !a.G3CopyQueryFailure.CanonicalAllocationBytes);
  escape.Flags.Value=1;
  q->Allocation=0x81234072u;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_HANDLE);
  assert(a.G3CopyQueryFailurePredicate==4 && query_registry_writes==1); /* first survives */
  q->Allocation=0x81234071u;
  a.G3CopyQueryFailureClaim=0;a.G3CopyQueryFailurePredicate=0;
  /* Each mutation reaches the real predicate; external registry IO alone is
   * shimmed. Returning a different status or losing first attribution fails. */
#define QUERY_REJECT(change, restore, id, code) do { \
    ULONG writes=query_registry_writes; \
    a.G3CopyQueryFailureClaim=0; a.G3CopyQueryFailurePredicate=0; \
    change; \
    NTSTATUS got=AdmissionDdiEscape(&a,&escape); \
    restore; \
    assert(got==(code) && a.G3CopyQueryFailureClaim==2 && \
        a.G3CopyQueryFailurePredicate==(id) && \
        a.G3CopyQueryFailureStatus==(ULONG)(code)); \
    assert(query_registry_writes==writes+1 && query_registry_receipt[2]==(id) && \
        query_registry_receipt[3]==(ULONG)(code) && !r145_references && \
        replay_irql==PASSIVE_LEVEL && local_cpu[0x100000]==0); \
  } while(0)
  QUERY_REJECT(a.Started=FALSE,a.Started=TRUE,1,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(escape.PrivateDriverDataSize--,escape.PrivateDriverDataSize++,5,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(a.Interface.DxgkCbAcquireHandleData=NULL,a.Interface.DxgkCbAcquireHandleData=r145_acquire,7,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(a.GpuvaG3State=NULL,a.GpuvaG3State=&state,8,STATUS_INVALID_DEVICE_STATE);
  /* Wrong magic never reaches COPY dispatch, so test the handler separately. */
  q->Magic=0;a.G3CopyQueryFailureClaim=0;
  assert(AdmissionGpuvaG3CopyEscape(&a,&escape)==STATUS_INVALID_PARAMETER && a.G3CopyQueryFailurePredicate==10);
  q->Magic=APPLE_AGX_G3_COPY_MAGIC;
  QUERY_REJECT(replay_pool_fail=TRUE,replay_pool_fail=FALSE,9,STATUS_INSUFFICIENT_RESOURCES);
  QUERY_REJECT(q->Version=2,q->Version=1,11,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->Bytes--,q->Bytes++,12,STATUS_INVALID_PARAMETER);
  /* c2453dd40: bit 0 (UMD proof) and the outcome bits are valid, 0x400 asks
   * not to wait; no other is. */
  QUERY_REJECT(q->Reserved=2,q->Reserved=0,13,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->Reserved=0x800,q->Reserved=0,13,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->Reserved2=1,q->Reserved2=0,13,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->Allocation=0,q->Allocation=0x81234071u,15,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->GpuVa=0,q->GpuVa=0x10000,16,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->GpuVa++,q->GpuVa--,17,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->GpuVa=1ULL<<39,q->GpuVa=0x10000,18,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->TransferBytes=65537,q->TransferBytes=0,19,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->ProcessGeneration=1,q->ProcessGeneration=0,20,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->Allocation=0x81234072u,q->Allocation=0x81234071u,22,STATUS_INVALID_HANDLE);
  QUERY_REJECT(escape.hKmdProcessHandle=NULL,escape.hKmdProcessHandle=p,23,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(p->Poisoned=1,p->Poisoned=0,24,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(p->Graph.Uncertain=1,p->Graph.Uncertain=0,25,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(p->Graph.Created=0,p->Graph.Created=1,26,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(escape.hContext=NULL,escape.hContext=&c,27,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(c.Win32Transport=FALSE,c.Win32Transport=TRUE,28,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(c.GpuvaG3Closing=TRUE,c.GpuvaG3Closing=FALSE,29,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(c.GpuvaG3Poisoned=TRUE,c.GpuvaG3Poisoned=FALSE,30,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(c.Object.Device=NULL,c.Object.Device=&d.Object,31,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(escape.hDevice=NULL,escape.hDevice=&d,32,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(d.Object.Adapter=NULL,d.Object.Adapter=&a.ObjectAdapter,33,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(opened.Magic=0,opened.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC,34,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(opened.Device=NULL,opened.Device=&d,35,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(opened.Allocation=NULL,opened.Allocation=&allocation.Object,36,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(r145_mismatch=TRUE,(r145_mismatch=FALSE,--opened.RuntimeAllocation),37,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(allocation.Object.Magic=0,allocation.Object.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC,38,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(allocation.Win32ClassId=0,allocation.Win32ClassId=1,39,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(allocation.Object.Description.CpuVisible=1,allocation.Object.Description.CpuVisible=0,40,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(allocation.Object.Description.Type=0,allocation.Object.Description.Type=ADMISSION_WIN32_ALLOCATION_GPU_LOCAL,41,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(state.ActiveProcess=p,state.ActiveProcess=NULL,42,STATUS_DEVICE_BUSY);
  QUERY_REJECT(p->Graph.JobInFlight=1,p->Graph.JobInFlight=0,43,STATUS_DEVICE_BUSY);
  if (getenv("G3_REPLAY_HISTORICAL")) {
    QUERY_REJECT(p->Graph.LeaseToken=1,p->Graph.LeaseToken=0,44,STATUS_DEVICE_BUSY);
  } else {
    /* bc72e1f5f: a lease without a running job is not busy. */
    p->Graph.LeaseToken=1; replay_delay_calls=0;
    a.G3CopyQueryFailureClaim=0; a.G3CopyQueryFailurePredicate=0;
    expect_ok("copy QUERY beside an idle lease",AdmissionDdiEscape(&a,&escape));
    assert(!replay_delay_calls && !a.G3CopyQueryFailureClaim && !r145_references);
    p->Graph.LeaseToken=0; q->ProcessGeneration=0; q->MappingGeneration=0;
  }
  /* R157 (EXP871): copies arriving while a native job runs are waited out
   * (lock released) instead of refused with busy; the hook plays the
   * concurrent joined completion. The bounded path above still refuses. */
  r157_state=&state; r157_process=p; replay_delay_hook=r157_complete; replay_delay_calls=0;
  state.ActiveProcess=p; p->Graph.JobInFlight=1; p->Graph.LeaseToken=1;
  a.G3CopyQueryFailureClaim=0; a.G3CopyQueryFailurePredicate=0;
  { NTSTATUS got=AdmissionDdiEscape(&a,&escape);
    assert(got==STATUS_SUCCESS && replay_delay_calls>=1);
    assert(!state.ActiveProcess && !p->Graph.JobInFlight && !p->Graph.LeaseToken &&
        replay_irql==PASSIVE_LEVEL && !r145_references); }
  replay_delay_hook=NULL; r157_state=NULL; r157_process=NULL;
  /* EXP1002: canonical copies are process-private and run under the G3
   * lock; another process's in-flight job must not delay or refuse them.
   * The historical handler (before 8bb7c2943) still refuses them. */
  q->ProcessGeneration=0; q->MappingGeneration=0;
  if (!getenv("G3_REPLAY_HISTORICAL")) { ADMISSION_G3_PROCESS other; memset(&other,0,sizeof(other));
    state.ActiveProcess=&other; replay_delay_calls=0;
    a.G3CopyQueryFailureClaim=0; a.G3CopyQueryFailurePredicate=0;
    NTSTATUS got=AdmissionDdiEscape(&a,&escape);
    assert(got==STATUS_SUCCESS && replay_delay_calls==0);
    state.ActiveProcess=NULL; }
  q->ProcessGeneration=0; q->MappingGeneration=0;
  QUERY_REJECT(allocation.Object.Description.Size=0,allocation.Object.Description.Size=0x10000,48,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(allocation.Object.Description.Size=1ULL<<32,allocation.Object.Description.Size=0x10000,49,STATUS_INVALID_PARAMETER);
  QUERY_REJECT((q->GpuVa=(1ULL<<39)-65536,allocation.Object.Description.Size=131072),(q->GpuVa=65536,allocation.Object.Description.Size=65536),52,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(q->GpuVa=0x4000000,q->GpuVa=0x10000,
      getenv("G3_REPLAY_HISTORICAL") ? 53 : 56,STATUS_INVALID_PARAMETER);
  if (!getenv("G3_REPLAY_HISTORICAL"))
    assert(a.G3CopyQueryFailure.MissingLevel==1u &&
           a.G3CopyQueryFailure.MissingIndex==2u &&
           a.G3CopyQueryFailure.MissingReason==AppleAgxG3WalkNoTable &&
           a.G3CopyQueryFailure.MissingVa==0x4000000ULL);
  QUERY_REJECT(replay_local_view_status=STATUS_INVALID_DEVICE_STATE,replay_local_view_status=STATUS_SUCCESS,54,STATUS_INVALID_DEVICE_STATE);
  unsigned char *saved_local_cpu=local_cpu;
  /* local_cpu is also checked by the macro, after restore. */
  QUERY_REJECT(local_cpu=NULL,local_cpu=saved_local_cpu,55,STATUS_INVALID_PARAMETER);
  ADMISSION_G3_TABLE_SHADOW *receipt_shadow=p->TableShadows;
  while(receipt_shadow && receipt_shadow->OriginalIpa!=local_ipa+0x18000) receipt_shadow=receipt_shadow->Next;
  assert(receipt_shadow && receipt_shadow->ResidentPtes);
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *saved_resident=receipt_shadow->ResidentPtes;
  QUERY_REJECT(receipt_shadow->ResidentPtes=NULL,receipt_shadow->ResidentPtes=saved_resident,56,STATUS_INVALID_PARAMETER);
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *rp=&receipt_shadow->ResidentPtes[16];
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE original=*rp;
  QUERY_REJECT(rp->Flags=0,*rp=original,57,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(rp->SegmentId=0,*rp=original,58,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(rp->Allocation=(ULONGLONG)opened.RuntimeAllocation,*rp=original,59,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(rp->AllocationOffset=4096,*rp=original,60,STATUS_INVALID_PARAMETER);
  QUERY_REJECT(rp->GuestIpa=local_ipa+local_bytes,*rp=original,61,STATUS_INVALID_PARAMETER);
#undef QUERY_REJECT
  /* No complete Operation tag: reject without inventing QUERY attribution. */
  a.G3CopyQueryFailureClaim=0;
  for(UINT bytes=4;bytes<16;++bytes) {
    escape.PrivateDriverDataSize=bytes;
    assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
    assert(a.G3CopyQueryFailureClaim==0 && !r145_references);
  }
  escape.PrivateDriverDataSize=sizeof(*q);
  ULONG writes_before_success=query_registry_writes;
  a.G3CopyQueryFailureClaim=0;a.G3CopyQueryFailurePredicate=0;
  expect_ok("R145 copy query",AdmissionDdiEscape(&a,&escape));
  assert(q->MappingGeneration==p->Graph.MappingGeneration && q->ProcessGeneration);
  assert(a.G3CopyQueryFailureClaim==0 && query_registry_writes==writes_before_success);
  /* M2-f2: a CPU copy into a page of the segment-3 pool goes through the
   * pool's view; without the pool (58) or outside it (61) it is refused.
   * Historical KMD revisions predate segment 3. */
  if (!getenv("G3_REPLAY_HISTORICAL")) {
    unsigned char *pool_cpu;
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE saved_first=*rp;
    assert(posix_memalign((void **)&pool_cpu,0x4000,0x10000)==0);
    memset(pool_cpu,0,0x10000);
    rp->SegmentId=ADMISSION_MEMORY_POOL_SEGMENT;
    rp->GuestIpa=system_ipa+0x1000000ULL+0x2000ULL;
    q->Operation=APPLE_AGX_G3_COPY_UPLOAD;q->Offset=0;q->TransferBytes=0x100;
    q->ProcessGeneration=p->Graph.ProcessGeneration;
    q->MappingGeneration=p->Graph.MappingGeneration;
    memset(q->Data,0x77,q->TransferBytes);
    assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
    replay_pool_cpu=pool_cpu;replay_pool_ipa=system_ipa+0x1000000ULL;replay_pool_bytes=0x10000ULL;
    unsigned char local_before=local_cpu[saved_first.GuestIpa-local_ipa];
    expect_ok("M2-f2 pool copy upload",AdmissionDdiEscape(&a,&escape));
    for(UINT i=0;i<0x100u;++i) assert(pool_cpu[0x2000+i]==0x77);
    assert(pool_cpu[0x1fff]==0 && pool_cpu[0x2100]==0);
    assert(local_cpu[saved_first.GuestIpa-local_ipa]==local_before);
    rp->GuestIpa=system_ipa+0x1000000ULL+0x10000ULL;
    assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
    *rp=saved_first;
    replay_pool_cpu=NULL;replay_pool_ipa=replay_pool_bytes=0;
    free(pool_cpu);
    q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
    q->ProcessGeneration=0;q->MappingGeneration=0;
    a.G3CopyQueryFailureClaim=0;a.G3CopyQueryFailurePredicate=0;
    expect_ok("R145 copy query again",AdmissionDdiEscape(&a,&escape));
    puts("M2-f2 pool copy escape: PASS");
  }
  if (ADMISSION_GPUVA_G1B_PAGE_PROFILE==16 && !getenv("G3_REPLAY_HISTORICAL")) {
    ULONGLONG saved_page=ptes[1].PageAddress;
    ptes[1].PageAddress=0x300;
    expect_ok("R185 scattered resident publication",AdmissionGpuvaG3BuildPagingBuffer(&a,&x));
    assert(!AppleAgxGpuvaG3GraphContainsRangeAccess(&p->Graph,q->GpuVa,
        (UINT)allocation.Object.Description.Size,FALSE));
    assert(AdmissionG3CopyPte(p,q->GpuVa+0x1000ULL)->Flags&APPLE_AGX_GPUVA_G3_VALID);
    q->ProcessGeneration=0;q->MappingGeneration=0;
    expect_ok("R185 scattered resident copy query",AdmissionDdiEscape(&a,&escape));
    q->Operation=APPLE_AGX_G3_COPY_UPLOAD;q->Offset=0x1000;q->TransferBytes=0x1000;
    memset(q->Data,0x85,q->TransferBytes);
    expect_ok("R185 scattered resident upload",AdmissionDdiEscape(&a,&escape));
    assert(local_cpu[0x300000]==0x85 && local_cpu[0x101000]!=0x85);
    q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
    ptes[1].PageAddress=saved_page;
    expect_ok("R185 contiguous restore",AdmissionGpuvaG3BuildPagingBuffer(&a,&x));
    q->ProcessGeneration=0;q->MappingGeneration=0;
    expect_ok("R185 restored copy query",AdmissionDdiEscape(&a,&escape));
  }
  q->Operation=APPLE_AGX_G3_COPY_UPLOAD;q->Offset=0xff9;q->TransferBytes=0x4009;
  for(UINT i=0;i<q->TransferBytes;++i) q->Data[i]=(unsigned char)(i*37+9);
  expect_ok("R145 partial upload",AdmissionDdiEscape(&a,&escape));
  assert(!memcmp(local_cpu+0x100000+q->Offset,q->Data,q->TransferBytes));
  assert(local_cpu[0x100000+q->Offset-1]==0 && local_cpu[0x100000+q->Offset+q->TransferBytes]==0);
  q->Operation=APPLE_AGX_G3_COPY_DOWNLOAD;memset(q->Data,0,sizeof(q->Data));
  expect_ok("R145 readback",AdmissionDdiEscape(&a,&escape));
  for(UINT i=0;i<q->TransferBytes;++i) assert(q->Data[i]==(unsigned char)(i*37+9));
  q->Operation=APPLE_AGX_G3_COPY_UPLOAD;memset(q->Data,0xab,sizeof(q->Data));
  /* R159 (EXP871/872): an unrelated mapping update advances the process
   * mapping generation between QUERY and UPLOAD; the per-page validation
   * under the lock (53, 56-61) still proves this range, so the copy proceeds. */
  ++p->Graph.MappingGeneration;
  for(UINT i=0;i<q->TransferBytes;++i) q->Data[i]=(unsigned char)(i*37+9);
  expect_ok("R159 upload after unrelated mapping change",AdmissionDdiEscape(&a,&escape));
  assert(!memcmp(local_cpu+0x100000+q->Offset,q->Data,q->TransferBytes));
  --p->Graph.MappingGeneration;memset(q->Data,0xab,sizeof(q->Data));
  ++q->ProcessGeneration;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));--q->ProcessGeneration;
  p->Graph.JobInFlight=1;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));p->Graph.JobInFlight=0;
  q->Allocation=0x81234072u;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));q->Allocation=0x81234071u;
  opened.Device=NULL;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));opened.Device=&d;
  opened.ReadOnly=TRUE;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));opened.ReadOnly=FALSE;
  q->Offset=0xffff;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));q->Offset=0xff9;
  assert(local_cpu[0x100ff9]==9 && !r145_references);
  /* Wrong tail provenance must be rejected before any earlier page is stored. */
  ADMISSION_G3_TABLE_SHADOW *shadow=p->TableShadows;
  while(shadow && shadow->OriginalIpa!=local_ipa+0x18000) shadow=shadow->Next;
  assert(shadow && shadow->ResidentPtes);
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE saved=shadow->ResidentPtes[20];
  /* EXP942: retain the failed data call itself, not an unrelated QUERY.
   * A bad tail page must leave every earlier destination byte unchanged. */
  APPLE_AGX_G3_COPY_TRANSFER_FAILURE transfer_first={0};
  if (!getenv("G3_REPLAY_HISTORICAL")) {
  a.G3CopyTransferFailureClaim=0;
  transfer_registry_writes=0;
  shadow->ResidentPtes[20].Flags=0;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
  assert(local_cpu[0x100ff9]==9 && !r145_references);
  assert(a.G3CopyTransferFailureClaim==2 && transfer_registry_writes==1);
  transfer_first=transfer_registry_receipt;
  assert(transfer_first.Version==1 && transfer_first.Bytes==sizeof(transfer_first));
  assert(transfer_first.Operation==APPLE_AGX_G3_COPY_UPLOAD &&
         transfer_first.Predicate==57 && transfer_first.Status==STATUS_INVALID_PARAMETER);
  assert(transfer_first.GpuVa==q->GpuVa && transfer_first.Offset==q->Offset &&
         transfer_first.TransferBytes==q->TransferBytes && transfer_first.FailedPage==0x14000);
  assert(transfer_first.Allocation==q->Allocation &&
         transfer_first.Context==(ULONGLONG)(ULONG_PTR)escape.hContext &&
         transfer_first.RequestProcessGeneration==q->ProcessGeneration &&
         transfer_first.RequestMappingGeneration==q->MappingGeneration &&
         transfer_first.CurrentProcessGeneration==p->Graph.ProcessGeneration &&
         transfer_first.CurrentMappingGeneration==p->Graph.MappingGeneration);
  }
  shadow->ResidentPtes[20]=saved;
  shadow->ResidentPtes[20].Allocation=0;
  assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)) && local_cpu[0x100ff9]==9);
  if (!getenv("G3_REPLAY_HISTORICAL")) assert(transfer_registry_writes==1 &&
         !memcmp(&transfer_first,&transfer_registry_receipt,sizeof(transfer_first)));
  shadow->ResidentPtes[20]=saved;shadow->ResidentPtes[20].AllocationOffset+=4096;
  assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)) && local_cpu[0x100ff9]==9);
  shadow->ResidentPtes[20]=saved;shadow->ResidentPtes[20].SegmentId=0;
  assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)) && local_cpu[0x100ff9]==9);
  shadow->ResidentPtes[20]=saved;
  escape.Flags.Value=2;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));escape.Flags.Value=1;
  c.GpuvaG3Closing=TRUE;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));c.GpuvaG3Closing=FALSE;
  state.ActiveProcess=p;assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)));state.ActiveProcess=NULL;
  assert(a.G3CopyQueryFailureClaim==0 && query_registry_writes==writes_before_success);
  /* A real eviction update invalidates the saved copy generation. */
  memset(ptes,0,sizeof(ptes));expect_ok("R145 eviction",AdmissionGpuvaG3BuildPagingBuffer(&a,&x));
  assert(!NT_SUCCESS(AdmissionDdiEscape(&a,&escape)) && !r145_references);
  /* Re-residency: same VA/owner, different local backing and generation. */
  memcpy(local_cpu+0x200000,local_cpu+0x100000,0x10000);
  for(UINT i=0;i<16;++i){ptes[i].Flags=0x41;ptes[i].PageAddress=0x200+i;}
  expect_ok("R145 re-residency",AdmissionGpuvaG3BuildPagingBuffer(&a,&x));
  /* R159: the range is re-resolved under the lock, so a transfer after
   * migration targets the allocation's current local backing. */
  for(UINT i=0;i<q->TransferBytes;++i) q->Data[i]=(unsigned char)(i*37+9);
  expect_ok("R159 transfer after re-residency",AdmissionDdiEscape(&a,&escape));
  assert(!memcmp(local_cpu+0x200000+q->Offset,q->Data,q->TransferBytes));
  /* R161 (EXP874): UPDATE_PAGE_TABLE is applied at build time but the
   * FILL/TRANSFER that populates the new placement still waits in the paging
   * worker. An UPLOAD must wait for it, or the transfer overwrites the data. */
  replay_paging_pending=1; replay_delay_hook=r161_drain; replay_delay_calls=0;
  for(UINT i=0;i<q->TransferBytes;++i) q->Data[i]=(unsigned char)(i*11+3);
  expect_ok("R161 upload waits for pending paging",AdmissionDdiEscape(&a,&escape));
  assert(replay_delay_calls>=1 && !replay_paging_pending);
  assert(!memcmp(local_cpu+0x200000+q->Offset,q->Data,q->TransferBytes));
#if defined(APPLE_AGX_LATE_COPY_RETRY)
  /* EXP967: a new paging record may appear after the first quiescence
   * check but before the final guard. Retry until it drains, preserving the
   * R161 ordering rule instead of failing the whole DWM batch immediately. */
  replay_quiescence_flip_after_success=1; replay_delay_hook=r161_drain;
  replay_delay_calls=0;
  expect_ok("R168 upload retries quiescence race",AdmissionDdiEscape(&a,&escape));
  assert(replay_delay_calls>=1 && !replay_paging_pending);
  /* EXP968: another build can arrive between the retry branch's successful
   * quiescence sample and the final guard. That guard must retry too. */
  replay_quiescence_calls=0; replay_quiescence_flip_on_call=2;
  replay_delay_hook=r161_drain; replay_delay_calls=0;
  expect_ok("R169 upload retries final-check race",AdmissionDdiEscape(&a,&escape));
  assert(replay_delay_calls>=1 && !replay_paging_pending);
#endif
  replay_paging_pending=1; replay_delay_hook=NULL; replay_delay_calls=0;
  memset(q->Data,0xcd,sizeof(q->Data));
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_DEVICE_BUSY && replay_delay_calls==3000u);
  assert(local_cpu[0x200000+q->Offset]==3 && !r145_references);
  q->Operation=APPLE_AGX_G3_COPY_DOWNLOAD; replay_delay_calls=0;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_DEVICE_BUSY && q->Data[0]==0xcd);
  if (!getenv("G3_REPLAY_HISTORICAL")) { /* Older handlers know no busy answer. */
  /* Asked for the busy answer: the same refusal, as data, nothing copied. */
  q->Reserved=APPLE_AGX_G3_COPY_FLAG_BUSY_ANSWER; replay_delay_calls=0;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_SUCCESS && replay_delay_calls==3000u);
  assert(q->Reserved==APPLE_AGX_G3_COPY_RESULT_BUSY && q->Data[0]==0xcd && !r145_references);
  /* and at once when the caller cannot wait. */
  q->Reserved=APPLE_AGX_G3_COPY_FLAG_BUSY_ANSWER|APPLE_AGX_G3_COPY_FLAG_NOWAIT; replay_delay_calls=0;
  a.G3CopyTransferFailureClaim=0; /* such a poll takes no one-shot failure receipt */
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_SUCCESS && !replay_delay_calls);
  assert(q->Reserved==APPLE_AGX_G3_COPY_RESULT_BUSY && q->Data[0]==0xcd && !r145_references);
  assert(!a.G3CopyTransferFailureClaim);
  /* The request comes from user mode: a bit without a meaning is refused. */
  { static const UINT unknown[]={0x2u,0x80u,0x800u,0x10000u,0x80000000u};
    replay_paging_pending=0;
    for(UINT i=0;i<sizeof(unknown)/sizeof(unknown[0]);++i) {
      q->Reserved=APPLE_AGX_G3_COPY_FLAG_BUSY_ANSWER|unknown[i];
      assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
    }
    q->Reserved=0; q->Reserved2=1;
    assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
    q->Reserved2=0; assert(q->Data[0]==0xcd && !r145_references); }
  /* A permanent refusal stays a failure. */
  q->Reserved=APPLE_AGX_G3_COPY_FLAG_BUSY_ANSWER; ++q->ProcessGeneration; replay_paging_pending=0;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
  --q->ProcessGeneration; q->Reserved=0; replay_paging_pending=1;
  }
  q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
  q->MappingGeneration=q->ProcessGeneration=0; replay_delay_calls=0;
  expect_ok("R161 query does not wait for paging",AdmissionDdiEscape(&a,&escape));
  assert(replay_delay_calls==0); replay_paging_pending=0;
  for(UINT i=0;i<0x4009u;++i) local_cpu[0x200000+0xff9+i]=(unsigned char)(i*37+9);
  q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
  q->MappingGeneration=q->ProcessGeneration=0;
  expect_ok("R145 new generation",AdmissionDdiEscape(&a,&escape));
  q->Operation=APPLE_AGX_G3_COPY_DOWNLOAD;q->Offset=0xff9;q->TransferBytes=0x4009;
  expect_ok("R145 migrated readback",AdmissionDdiEscape(&a,&escape));
  for(UINT i=0;i<q->TransferBytes;++i) assert(q->Data[i]==(unsigned char)(i*37+9));
  /* EXP1060 (EXP1059 receipt: predicate 39): a GPU-local presentation
   * allocation is classless and typed by its surface, yet an app may update
   * it from the CPU (UpdateSubresourceUP). Its owner may copy it; a
   * read-only open may not upload, and a CPU-visible one still goes via
   * staging. */
  allocation.Win32ClassId=0;allocation.Win32Flags=0;
  opened.Win32ClassId=0;opened.Win32Flags=0;
  allocation.Object.Description.Type=ADMISSION_WIN32_ALLOCATION_GPU_LOCAL+1u;
  if (!getenv("G3_REPLAY_HISTORICAL")) { /* Older handlers admit no presentation. */
  allocation.Presentation=1;
  q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
  q->MappingGeneration=q->ProcessGeneration=0;
  expect_ok("EXP1060 presentation query",AdmissionDdiEscape(&a,&escape));
  q->Operation=APPLE_AGX_G3_COPY_UPLOAD;q->Offset=0x2000;q->TransferBytes=0x1000;
  memset(q->Data,0x5a,q->TransferBytes);
  expect_ok("EXP1060 presentation upload",AdmissionDdiEscape(&a,&escape));
  assert(local_cpu[0x202000]==0x5a && local_cpu[0x202fff]==0x5a);
  q->Operation=APPLE_AGX_G3_COPY_DOWNLOAD;memset(q->Data,0,q->TransferBytes);
  expect_ok("EXP1060 presentation readback",AdmissionDdiEscape(&a,&escape));
  assert(q->Data[0]==0x5a && q->Data[0xfff]==0x5a);
  q->Operation=APPLE_AGX_G3_COPY_UPLOAD;opened.ReadOnly=TRUE;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);opened.ReadOnly=FALSE;
  allocation.Object.Description.CpuVisible=1;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER);
  allocation.Object.Description.CpuVisible=0;
  }
  allocation.Presentation=0;q->Operation=APPLE_AGX_G3_COPY_QUERY;q->Offset=0;q->TransferBytes=0;
  q->MappingGeneration=q->ProcessGeneration=0;a.G3CopyQueryFailureClaim=0;
  assert(AdmissionDdiEscape(&a,&escape)==STATUS_INVALID_PARAMETER &&
         a.G3CopyQueryFailurePredicate==39);
  allocation.Object.Description.Type=ADMISSION_WIN32_ALLOCATION_GPU_LOCAL;
  allocation.Win32ClassId=1;allocation.Win32Flags=15;opened.Win32ClassId=1;opened.Win32Flags=15;
  p->Contexts=NULL;expect_ok("R145 cleanup",AdmissionDdiDestroyProcess(&a,p));
  free(q);free(local_cpu);local_cpu=NULL;r145_open=NULL;
  puts("R145 local copy: PASS");
}
