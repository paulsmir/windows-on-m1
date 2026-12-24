#include "apple_agx_backend_runtime.h"
#include "render_gpu_fault.h"
typedef struct {
  ADMISSION_CONTEXT *Adapter;
  struct { unsigned TaComplete,D3Complete,ComputeComplete;
           struct { unsigned Kind; ULONGLONG TimestampPublishVa; } PendingJob; } Backend;
  APPLE_AGX_COMPLETION_TRANSACTION Completion;
  ADMISSION_RENDER_CONTEXT *CompletionContext;
  /* Always idle here: no build-ahead, depth-2 window or firmware fault. */
  ADMISSION_GPU_FAULT_RECEIPT GpuFault;
  ULONG LastFirmwareRecoveryKind,JobDiagnostics,AheadReleasedFence,AheadFinishedFence;
  ULONG Depth2KickedFence,Depth2BatchedFence,Depth2LastReported;
  BOOLEAN AheadFinishedDropped; void *AheadManager;
  struct { ULONG RFence,CFence; } RcCurrent;
  struct { int RenderSharedMemory; } Initdata;
  int Depth2Receipt;
} ADMISSION_PLATFORM_RUNTIME;
typedef struct { ADMISSION_PLATFORM_RUNTIME *Runtime; ULONG Fence,Node,Engine; BOOLEAN Dropped; ULONG DroppedEventKind; } ADMISSION_COMPLETION_NOTIFICATION;
enum { AdmissionRenderPacketActive=2, AppleAgxPreemptionWaitCurrentBoundary=1, DXGK_INTERRUPT_DMA_COMPLETED=1,
  DXGK_INTERRUPT_DMA_PAGE_FAULTED=2, DXGK_RENDER_PIPELINE_STAGE_UNKNOWN=0, DXGK_PAGE_FAULT_WRITE=1, AdmissionJobSubReleased=0, ADMISSION_RC_REPORTED=0 };
typedef unsigned DXGK_PAGE_FAULT_FLAGS;
static unsigned replay_active_fence,replay_notify_count,replay_sync_fail;
/* Legacy combined cases carry no timestamp request; actual publication is
 * exercised by test_d3d12_query_timestamp_publication. */
static int AdmissionGpuTimestampEndNanoseconds(ADMISSION_PLATFORM_RUNTIME *r, ULONGLONG *ns) {
  (void)r; (void)ns; assert(0 && "unexpected timestamp in legacy combined fixture"); return 0;
}
static unsigned AdmissionRenderPacketState(const REPLAY_PACKET *p) {return p->State;}
static unsigned AppleAgxSchedulerActiveFence(int *s,unsigned n,unsigned e) {(void)s;(void)n;(void)e;return replay_active_fence;}
static int AppleAgxSchedulerCompleteActiveFence(int *s,unsigned n,unsigned e,unsigned f) {(void)s;(void)n;(void)e;if(f!=replay_active_fence)return 0;replay_active_fence=0;return 1;}
/* The replayed jobs all end with success; a fault path is a failure. */
static int AppleAgxSchedulerFaultActiveFence(int *s,unsigned n,unsigned e,unsigned f) {(void)s;(void)n;(void)e;(void)f;assert(0 && "unexpected dropped job");return 0;}
static VOID AdmissionPlatformRuntimeSlotChanged(ADMISSION_CONTEXT *a) {(void)a;assert(0 && "SubmitRequeue is off");}
static ULONGLONG AdmissionJobQpc(void) {return (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;}
/* Receipts and firmware-memory bookkeeping outside the private lifetime. */
#define AdmissionGpuCompletionCaptureWindows(r,f,s) ((void)0)
#define AdmissionGpuPerfSampleWindows(r) ((void)0)
#define AdmissionJobTimingSubAtWindows(r,f,p,q) ((void)(q))
#define AdmissionRcSampleWindows(r,k,f,s) ((void)0)
#define AppleAgxRenderFlightRetire(m,f) ((void)0)
#define AdmissionJobWindowReceiptReported(r,n) ((void)0)
static int AdmissionDynamicOverlayReleaseActive(ADMISSION_PLATFORM_RUNTIME *r,unsigned f) {(void)r;(void)f;return 1;}
static int AdmissionBackendImageReleaseSubmission(ADMISSION_BACKEND_IMAGE *i,unsigned f) {(void)f;memset(i,0,sizeof(*i));return 1;}
static int AdmissionBackendImageReleaseSubmissionRestore(ADMISSION_BACKEND_IMAGE *i,ADMISSION_BACKEND_IMAGE_SNAPSHOT *s,unsigned f) {(void)s;return AdmissionBackendImageReleaseSubmission(i,f);}
static int AdmissionRenderPacketComplete(REPLAY_PACKET *p,unsigned f) {if(p->Description.Fence!=f)return 0;memset(p,0,sizeof(*p));return 1;}
static int AppleAgxSchedulerPreemptionPhase(int *s) {(void)s;return 0;}
static int AppleAgxSchedulerObserveBoundaryCompletion(int *s,unsigned n,unsigned e,unsigned f) {(void)s;(void)n;(void)e;(void)f;return 0;}
#define AdmissionRenderCorrelationNotifyAtInterruptWindows(a,f,t,q) ((void)0)
#define AdmissionRenderCorrelationSynchronizeWindows(a,f,s,r) ((void)0)
#define AdmissionGdiReceiptCompleteWindows(a,f,s,r) ((void)0)
static NTSTATUS replay_sync(HANDLE h,BOOLEAN (*fn)(PVOID),PVOID arg,ULONG m,BOOLEAN *reported) {
  (void)h;(void)m;if(replay_sync_fail){*reported=FALSE;return STATUS_DEVICE_BUSY;}
  *reported=fn(arg);return STATUS_SUCCESS;
}
static VOID replay_notify(HANDLE h,const DXGKARGCB_NOTIFY_INTERRUPT_DATA *d) {(void)h;assert(d->DmaCompleted.SubmissionFenceId==41);++replay_notify_count;}
static BOOLEAN replay_queue_dpc(HANDLE h) {(void)h;return TRUE;}
