/* Wom1PrivateSceneFit end to end: the actual ACQUIRE/RELEASE escape with its
 * scene cache, tables and heap growth, the real graph and broker client, and
 * the real m1n1 wire, dispatch and v5 broker (which itself refuses every table
 * change of a process with a job). Windows services and memory are modeled by
 * g3_vidmm_replay_shim.h.
 *
 * WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * - a table or broker change while a job runs;
 * - a lease whose storage is too small, not zeroed, or whose own submission is
 *   refused because the scene still names the old size;
 * - a scene lent twice, to another context, from a poisoned process, or while
 *   it still belongs to a job; an old lease that stays valid;
 * - mip chains that still push the full-size scene out of the cache;
 * - layered rendering: a scene of one layer lent to a render of six, a
 *   submission of another layer count accepted, or a render that can never
 *   fit evicting every cached scene before it is refused;
 * - anything left mapped or owned after a teardown right behind the job. */
static ADMISSION_CONTEXT a;
static ADMISSION_G3_STATE state;
static REPLAY_BROKER broker;
static ADMISSION_DEVICE device;
static ADMISSION_RENDER_CONTEXT context, other;
static ADMISSION_G3_PROCESS process;
static APPLE_AGX_G3_PRIVATE_REQUEST last;
static unsigned layers=1;

static int escape(ADMISSION_RENDER_CONTEXT *c, APPLE_AGX_G3_PRIVATE_REQUEST *q) {
  DXGKARG_ESCAPE e={.hDevice=&device,.hContext=c,.hKmdProcessHandle=&process};
  e.pPrivateDriverData=q;e.PrivateDriverDataSize=sizeof(*q);
  return NT_SUCCESS(AdmissionGpuvaG3PrivateEscape(&a,&e));
}
static APPLE_AGX_G3_PRIVATE_REQUEST request(unsigned op) {
  APPLE_AGX_G3_PRIVATE_REQUEST q={0};
  q.Magic=APPLE_AGX_G3_PRIVATE_MAGIC;q.Version=APPLE_AGX_G3_PRIVATE_VERSION;
  q.Bytes=sizeof(q);q.Operation=op;return q;
}
static int acquire_as(ADMISSION_RENDER_CONTEXT *c, unsigned w, unsigned h,
    unsigned uw, unsigned uh) {
  last=request(APPLE_AGX_G3_PRIVATE_ACQUIRE);
  last.Width=w;last.Height=h;last.UtileWidth=uw;last.UtileHeight=uh;
  last.Layers=layers;last.Samples=1;
  return escape(c,&last);
}
static int acquire(unsigned w, unsigned h) { return acquire_as(&context,w,h,32,32); }
static ADMISSION_G3_PRIVATE_SCENE *leased(void) {
  ADMISSION_G3_PRIVATE_SCENE *s=process.PrivateScenes;
  while(s && s->Storage.Generation!=last.SceneId) s=s->Next;
  assert(s && !s->Cached);return s;
}
/* The lease's own checks: every range large enough, mapped, writable, zeroed;
 * the submission of this size is accepted and one of another size is not. */
static ADMISSION_G3_PRIVATE_SCENE *check(unsigned w, unsigned h, unsigned uw, unsigned uh) {
  ADMISSION_G3_PRIVATE_SCENE *s=leased();
  APPLE_AGX_G4_NATIVE_RENDER r={0};
  APPLE_AGX_G4_SUBMIT_VIEW view={0};
  unsigned need[9];
  r.WidthPx=(unsigned short)w;r.HeightPx=(unsigned short)h;r.Layers=(unsigned short)layers;r.Samples=1;
  r.UtileWidthPx=(unsigned char)uw;r.UtileHeightPx=(unsigned char)uh;
  assert(AppleAgxG4ProcessRequiredBytes(&r,need));
  for(unsigned i=0;i<9;++i) {
    assert(last.Ranges[i].Bytes>=need[i]);
    if(i<3) continue;
    const APPLE_AGX_G3_PRIVATE_EXTENT *e=&s->Storage.Extents[i-3];
    assert(e->Bytes==last.Ranges[i].Bytes);
    for(unsigned at=0;at<e->Bytes;at+=0x4000u) {
      ULONGLONG ipa=0;
      assert(AppleAgxGpuvaG3GraphTranslateVa(&process.Graph,last.Ranges[i].Va+at,&ipa));
      assert(ipa==local_ipa+vidmm_local_bytes+e->Offset+at);
    }
    for(unsigned at=0;at<e->Bytes;++at) assert(!local_cpu[vidmm_local_bytes+e->Offset+at]);
    memset(local_cpu+vidmm_local_bytes+e->Offset,0x5a,e->Bytes); /* GPU writes */
  }
  assert(AppleAgxG4MinTvbBlocks(w,h)<=process.PrivateManager.Blocks);
  view.Render=(const void *)&r;view.RenderBytes=sizeof(r);
  memcpy(view.Process,last.Ranges,sizeof(view.Process));
  assert(AdmissionG4PrivateGeometry(s,&view));
  r.WidthPx^=1;assert(!AdmissionG4PrivateGeometry(s,&view));
  r.WidthPx^=1;r.Layers^=2;assert(!AdmissionG4PrivateGeometry(s,&view));
  return s;
}
/* The scene's job completed and was reported; the UMD returns the lease. */
static void give_back(ADMISSION_G3_PRIVATE_SCENE *s) {
  APPLE_AGX_G3_PRIVATE_REQUEST q=request(APPLE_AGX_G3_PRIVATE_RELEASE);
  q.ManagerId=process.Graph.ProcessId;q.ManagerGeneration=process.PrivateManager.Generation;
  q.SceneId=q.SceneGeneration=s->Storage.Generation;s->Reported=1;
  assert(escape(s->Context,&q) && s->Cached);
}
static void start(void) {
  APPLE_AGX_GPUVA_V5_IO io={&broker,ReplayWrite64,ReplayRead64,ReplayWrite32,ReplayBarrier,0};
  AGX_GPUVA_V5_REQUEST q={0};AGX_GPUVA_V5_RESPONSE reply={0};
  assert(!posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes));
  memset(local_cpu,0,(size_t)local_bytes);
  ReplayBrokerInit(&broker);InitializeListHead(&state.Processes);
  assert(AppleAgxGpuvaV5ClientInit(&state.Client,&io));
  q.Command=AGX_GPUVA_V5_CREATE;assert(AppleAgxGpuvaV5ClientCall(&state.Client,&q,&reply));
  a.Started=TRUE;a.GpuvaG3State=&state;state.Adapter=&a;a.ObjectAdapter=&a;
  process.State=&state;process.Magic=ADMISSION_G3_PROCESS_MAGIC;
  process.PrivateVa=APPLE_AGX_G4_PRIVATE_VA_BASE;
  assert(NT_SUCCESS(AdmissionG3BootstrapRoot(&process)));
  assert(AppleAgxGpuvaG3GraphInit(&process.Graph,&state.Client,1,1,
      AdmissionG3AllocateNode,AdmissionG3FreeNode,NULL));
  process.Graph.SharedBackingGeneration=local_ipa;process.Graph.Registry=&state.Registry;
  assert(AppleAgxGpuvaG3GraphCreate(&process.Graph,process.BootstrapIpa,0));
  InsertTailList(&state.Processes,&process.Link);state.ProcessCount=1;
  device.Object.Magic=ADMISSION_OBJECT_DEVICE_MAGIC;device.Object.Adapter=&a.ObjectAdapter;
  device.GpuvaG3Process=&process;
  ADMISSION_RENDER_CONTEXT *both[2]={&context,&other};
  for(unsigned i=0;i<2;++i) {
    both[i]->Object.Magic=ADMISSION_OBJECT_CONTEXT_MAGIC;both[i]->Object.Device=&device.Object;
    both[i]->Win32Transport=TRUE;both[i]->GpuvaG3Process=&process;
    both[i]->GpuvaG3NextContext=process.Contexts;process.Contexts=both[i];
  }
}
/* A start like an application's: a full-size render, two mip chains, the full
 * size again, all while idle. Returns the ACQUIREs that had to map. */
static unsigned mip_chains(void) {
  const ULONGLONG before=state.PrivateStats[ADMISSION_G3_PRIVATE_STAT_MISS];
  assert(acquire(1280,720));give_back(check(1280,720,32,32));
  for(unsigned w=512;w;w>>=1) { assert(acquire(w,w));give_back(check(w,w,32,32)); }
  for(unsigned w=256;w>1;w>>=1) { assert(acquire(w,w/2));give_back(check(w,w/2,32,32)); }
  assert(acquire(1280,720));give_back(check(1280,720,32,32));
  return (unsigned)(state.PrivateStats[ADMISSION_G3_PRIVATE_STAT_MISS]-before);
}
static int acquire_layers(unsigned w, unsigned h, unsigned n) {
  layers=n;return acquire(w,h);
}
static void layered(void) {
  ADMISSION_G3_PRIVATE_SCENE *one, *six, *job;
  ULONGLONG misses, reused;
  UINT commands;
  assert(acquire_layers(2048,2048,1));one=check(2048,2048,32,32);give_back(one);
  assert(acquire_layers(2048,2048,6));six=check(2048,2048,32,32);give_back(six);
  assert(six!=one);
  /* Each count finds its own scene again, nothing is mapped. */
  misses=state.PrivateStats[ADMISSION_G3_PRIVATE_STAT_MISS];
  assert(acquire_layers(2048,2048,1) && check(2048,2048,32,32)==one);give_back(one);
  assert(acquire_layers(2048,2048,6) && check(2048,2048,32,32)==six);give_back(six);
  assert(state.PrivateStats[ADMISSION_G3_PRIVATE_STAT_MISS]==misses);
  /* Never possible: refused at once, the cache and the process stay. */
  commands=broker.commands;
  /* 8192 would first grow the heap, for nothing. */
  assert(!acquire_layers(8192,8192,2048));
  assert(!acquire_layers(1024,1024,2048) && !acquire_layers(64,64,0) &&
         !acquire_layers(64,64,2049) && !acquire_layers(64,64,65537));
  assert(broker.commands==commands && one->Cached && six->Cached && !process.Poisoned);
  /* The most D3D allows, at a size that fits. */
  assert(acquire_layers(512,512,2048));
  {
    ADMISSION_G3_PRIVATE_SCENE *full=check(512,512,32,32);
    ADMISSION_BACKEND_MEMORY_VIEW view;
    assert(NT_SUCCESS(AdmissionMemoryRuntimePrivateView(&a,&view)));
    assert(AdmissionG3PrivateReleaseScene(&process,full,&view));
  }
  assert(AdmissionGpuvaG3PrivateRetireContext(&context));context.GpuvaG3Closing=0;
  assert(acquire_layers(2048,2048,1));one=check(2048,2048,32,32);
  assert(acquire_layers(2048,2048,6));six=check(2048,2048,32,32);
  assert(acquire_layers(128,128,1));job=check(128,128,32,32);
  give_back(one);
  /* Beside a job, any size: six layers never get one layer's storage, two get six's. */
  job->Queued=1;job->Fence=42;context.GpuvaG3PrivateFence=42;
  assert(AppleAgxGpuvaG3GraphBeginJob(&process.Graph,ADMISSION_GPUVA_G3_JOB_VM_SLOT));
  job->Started=1;state.SceneFit.On=1;reused=state.SceneFit.Reused[1];
  assert(!acquire_layers(2048,2048,64) && one->Cached);
  give_back(six);
  assert(acquire_layers(2000,2048,6) && check(2000,2048,32,32)==six);
  assert(state.SceneFit.Reused[1]==reused+1);
  give_back(six);
  assert(AppleAgxGpuvaG3GraphEndJob(&process.Graph));job->GpuDone=1;
  assert(AdmissionGpuvaG3PrivateReported(&a,&context,42) && job->Reported);
  layers=1;
}
int main(int argc, char **argv) {
  const char *mode=argc>1 ? argv[1] : "end";
  ADMISSION_G3_PRIVATE_SCENE *big, *little, *job;
  ULONGLONG waits, reused, mapping;
  UINT commands;
  start();
  if(!strcmp(mode,"layers")) { layered();goto Teardown; }
  if(!strcmp(mode,"chains")) {
    const unsigned off=mip_chains();
    assert(off==20u && !state.SceneFit.Reused[0]); /* The 8-entry cache is pushed out. */
    assert(AdmissionGpuvaG3PrivateRetireContext(&context));
    context.GpuvaG3Closing=0;state.SceneFit.On=1;
    const unsigned on=mip_chains();
    assert(on==2u && state.SceneFit.Misses==2u && state.SceneFit.Reused[0]);
    /* Off again: exact sizes only, and what was reshaped stays correct. */
    state.SceneFit.On=0;reused=state.SceneFit.Reused[0];
    assert(acquire(333,77));give_back(check(333,77,32,32));
    assert(acquire(1280,720));give_back(check(1280,720,32,32));
    assert(state.SceneFit.Reused[0]==reused && !state.SceneFit.Reused[1]);
    printf("mapped %u without, %u with\n",off,on);
    goto Teardown;
  }
  /* 1280x720 and 128x128 cached, one more scene for the job. */
  assert(acquire(1280,720));big=check(1280,720,32,32);
  assert(acquire(128,128));little=check(128,128,32,32);
  assert(acquire(1920,1080));job=check(1920,1080,32,32);
  give_back(big);
  /* Idle: a larger scene is not lent, the size gets its own. */
  state.SceneFit.On=1;commands=broker.commands;
  assert(acquire(64,32) && leased()!=big && broker.commands!=commands);
  {
    ADMISSION_G3_PRIVATE_SCENE *own=check(64,32,32,32);
    ADMISSION_BACKEND_MEMORY_VIEW view;
    assert(NT_SUCCESS(AdmissionMemoryRuntimePrivateView(&a,&view)));
    assert(AdmissionG3PrivateReleaseScene(&process,own,&view));
  }
  give_back(little);
  job->Queued=1;job->Fence=42;context.GpuvaG3PrivateFence=42;
  assert(AppleAgxGpuvaG3GraphBeginJob(&process.Graph,ADMISSION_GPUVA_G3_JOB_VM_SLOT));
  job->Started=1;
  commands=broker.commands;mapping=process.Graph.MappingGeneration;
  {
    /* The broker knows of the job: table work of this process is refused. */
    AGX_GPUVA_V5_REQUEST q={0};AGX_GPUVA_V5_RESPONSE reply={0};
    q.Command=AGX_GPUVA_V5_FLUSH_TLB;q.ProcessId=1;q.ProcessGeneration=1;
    q.TableIpa=process.Graph.RootIpa;
    (void)AppleAgxGpuvaV5ClientCall(&state.Client,&q,&reply);
    assert(reply.Status==HV_AGX_GPUVA_V5_BUSY);
    commands=broker.commands;
  }
  /* Off: exact sizes only; the acquire waits 3 s and is refused. */
  state.SceneFit.On=0;waits=state.SceneFit.Waits[0];
  assert(!acquire(64,32));
  assert(state.SceneFit.Waits[0]==waits+1 && state.SceneFit.WaitTicks[0]>=3000ULL*10000ULL);
  state.SceneFit.On=1;
  assert(!acquire_as(&other,64,32,32,32)); /* Another context's scenes stay its own. */
  assert(state.SceneFit.Waits[0]==waits+2 && !state.SceneFit.Reused[1]);
  /* The equal storage first although the larger scene fits too; no wait. */
  const ULONGLONG old=little->Storage.Generation;
  assert(acquire(64,32) && check(64,32,32,32)==little && big->Cached);
  assert(state.SceneFit.Reused[1]==1 && state.SceneFit.Waits[0]==waits+2);
  {
    APPLE_AGX_G3_PRIVATE_REQUEST stale=request(APPLE_AGX_G3_PRIVATE_RELEASE);
    stale.ManagerId=1;stale.ManagerGeneration=process.PrivateManager.Generation;
    stale.SceneId=stale.SceneGeneration=old;
    assert(!escape(&context,&stale) && !little->ReleaseRequested);
  }
  /* Then the larger one, once; the job's own scene is never lent. */
  assert(acquire(16,16) && check(16,16,32,32)==big && state.SceneFit.Reused[1]==2);
  assert(!acquire(8,8) && !acquire(1920,1080));
  /* Small storage never serves a size that needs more. */
  give_back(little);
  assert(!acquire(1280,720) && !acquire_as(&context,1280,720,16,16) && little->Cached);
  assert(acquire(300,500) && check(300,500,32,32)==little);
  give_back(little);
  assert(broker.commands==commands && process.Graph.MappingGeneration==mapping);
  assert(!process.Poisoned && process.Graph.JobInFlight);
  if(!strcmp(mode,"fail")) {
    /* The job dies without a stop proof while a lent scene is out. */
    assert(!AdmissionGpuvaG3PrivateReset(&a));
    assert(job->Quarantined && process.Poisoned);
    assert(!acquire(64,64) && little->Cached);
    assert(!AdmissionGpuvaG3PrivateRetireContext(&context));
    assert(broker.commands==commands && process.PrivateScenes);
    puts("private scene fit: PASS");return 0;
  }
  assert(AppleAgxGpuvaG3GraphEndJob(&process.Graph));
  job->GpuDone=1;
  assert(AdmissionGpuvaG3PrivateReported(&a,&context,42) && job->Reported);
Teardown:
  /* Right behind the job, with one lent scene still out. */
  assert(AdmissionGpuvaG3PrivateRetireContext(&context));
  assert(AdmissionGpuvaG3PrivateRetireContext(&other));
  assert(!process.PrivateScenes && !process.PrivateManager.Generation && !process.Poisoned);
  assert(AppleAgxGpuvaG3GraphDestroy(&process.Graph));
  assert(AdmissionG3PrivateDestroyStorage(&process));
  for(unsigned i=0;i<APPLE_AGX_G3_PRIVATE_UNITS;++i) assert(!state.PrivatePool.Blocks[i].Owner);
  puts("private scene fit: PASS");
  return 0;
}
