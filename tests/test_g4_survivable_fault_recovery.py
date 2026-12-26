"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A dropped firmware job must retire as an aborted fence and notify Windows of
an error exactly once, advancing the WDDM completed boundary to FaultedFenceId without reporting
success or poisoning a second context. A query or preemption must never regress
behind the page-fault notification (EXP1966 0x119). Valid fault VA/write/level must be attached only to the matching
fence/context; stale or unread register data must stay unknown. Exercise the production completion callbacks and scheduler;
only WDK services, image/graph release and the packet container are modeled.
A failed RC40 timestamp capture/publication must leave the success fence active;
the dropped-job path must continue reporting its fault without publishing.
A dropped job of a GDI context (its GDI jobs and its presents) must complete:
Windows stops with bugcheck 0x119 when such a job fails. It is counted as lost,
the context stays good and the fault record stays as captured.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from test_notifier_flight import retire_source

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
RENDER = ROOT / 'drivers/apple-agx/render-admission'


class SurvivableFaultRecovery(unittest.TestCase):
    def test_real_backend_aborts_and_reports_only_the_culprit(self):
        source = (RENDER / 'src/backend_platform_windows.c').read_text()
        notification = re.search(r'typedef struct _ADMISSION_COMPLETION_NOTIFICATION \{.*?'
                                 r'} ADMISSION_COMPLETION_NOTIFICATION;', source, re.S)[0]
        program = SHIM + notification + '\n' + '\n'.join(
            re.search(r'static (?:BOOLEAN|APPLE_AGX_BACKEND_BOOL) ' + name + r'\(.*?^}',
                      source, re.S | re.M)[0] for name in (
                'AdmissionNotifyCompletionAtInterrupt', 'AdmissionBackendComplete')) + CASES
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'recovery.c'
            path.write_text(program)
            binary = Path(tmp) / 'recovery'
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-fsanitize=address,undefined', '-I', str(SHARED / 'include'),
                            '-I', str(RENDER / 'include'), str(path),
                            str(SHARED / 'src/apple_agx_scheduler.c'),
                            str(SHARED / 'src/apple_agx_submission.c'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


SHIM = retire_source() + r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "apple_agx_scheduler.h"
#include "apple_agx_submission.h"
#include "apple_agx_backend_runtime.h"
#include "render_gpu_fault.h"
#include "render_gdi_job.h"
#include "render_objects.h"
#include "render_job_window.h"
#include "render_rc_progress.h"
/* rc102: the receipt of the wired depth-2 window (no successor here). */
void AdmissionJobWindowReceiptReported(ADMISSION_JOB_WINDOW_RECEIPT *Receipt,
                                       unsigned int Count) { (void)Receipt; (void)Count; }
#define APPLE_AGX_GPUVA_G3_QUALIFICATION 1
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(x) ((x) >= 0)
#define RtlZeroMemory memset_zero
#define DXGK_INTERRUPT_DMA_COMPLETED 1
#define DXGK_INTERRUPT_DMA_PAGE_FAULTED 9
#define DXGK_RENDER_PIPELINE_STAGE_UNKNOWN 0
#define DXGK_PAGE_FAULT_WRITE 1
#define AdmissionRenderPacketActive 2
#define AdmissionJobPhaseComplete 1
#define AdmissionJobPhaseJobEnd 2
#define AdmissionJobPhaseNotify 3
typedef int BOOLEAN, NTSTATUS, KIRQL;
typedef int32_t LONG;
typedef unsigned UINT, ULONG, DXGK_PAGE_FAULT_FLAGS;
typedef uint64_t UINT64, ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void *PVOID;
typedef struct {
  unsigned InterruptType;
  struct { unsigned SubmissionFenceId, NodeOrdinal, EngineOrdinal; } DmaCompleted;
  struct {
    unsigned FaultedFenceId;
    UINT64 FaultedPrimitiveAPISequenceNumber;
    unsigned FaultedPipelineStage, FaultedBindTableEntry, PageFaultFlags;
    UINT64 FaultedVirtualAddress;
    unsigned NodeOrdinal, EngineOrdinal, PageTableLevel;
    struct { unsigned IsDeviceSpecificCode, DeviceSpecificCode; } FaultErrorCode;
    void *FaultedProcessHandle;
  } DmaPageFaulted;
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
typedef struct {
  struct { unsigned FenceOutstanding, Flags; } Object;
  BOOLEAN GpuvaG3Poisoned;
  void *GpuvaG3Process;
} ADMISSION_RENDER_CONTEXT;
typedef struct {
  unsigned State;
  struct { unsigned Fence; UINT64 ContextToken; } Description;
} PACKET;
typedef struct {
  BOOLEAN InterfaceValid;
  struct {
    void *DeviceHandle;
    void (*DxgkCbNotifyInterrupt)(void *, DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
    BOOLEAN (*DxgkCbQueueDpc)(void *);
    NTSTATUS (*DxgkCbSynchronizeExecution)(void *, BOOLEAN (*)(PVOID), PVOID, unsigned, BOOLEAN *);
  } Interface;
  APPLE_AGX_SCHEDULER Scheduler;
  unsigned SchedulerLock, BackendImage, BackendSnapshot;
  PACKET RenderPacket;
  LONG RenderDpcFence, SchedulerDpcPending;
  LONG GdiJobs[AdmissionGdiJobCounters];
  LONG SubmitReportedFence; /* SubmitPath v2: reported, retire pending */
  ULONG SubmitRequeue; /* F-A2: Wom1SubmitRequeue, off here */
} ADMISSION_CONTEXT;
/* F-A2: SlotEvent after the context retire, only with the switch */
static unsigned slot_changed_calls;
static void AdmissionPlatformRuntimeSlotChanged(ADMISSION_CONTEXT *c) { (void)c; ++slot_changed_calls; }
typedef struct {
  ADMISSION_CONTEXT *Adapter;
  APPLE_AGX_COMPLETION_TRANSACTION Completion;
  ADMISSION_RENDER_CONTEXT *CompletionContext;
  APPLE_AGX_BACKEND_RUNTIME Backend;
  unsigned LastFirmwareRecoveryKind;
  ADMISSION_GPU_FAULT_RECEIPT GpuFault;
  /* rc90 build-ahead (backend_platform_windows.c) */
  unsigned AheadReleasedFence, AheadFinishedFence;
  void *AheadManager;
  BOOLEAN AheadG4Native, AheadFinishedDropped;
  /* rc102 depth-2 window (none kicked in this replay) */
  unsigned Depth2KickedFence, Depth2BatchedFence, Depth2LastReported;
  unsigned JobDiagnostics; /* default-off: recovery must not depend on receipts */
  ADMISSION_JOB_WINDOW_RECEIPT Depth2Receipt;
  struct { APPLE_AGX_RENDER_SHARED_MEMORY_OWNER RenderSharedMemory; } Initdata;
  ADMISSION_RC_SAMPLE RcCurrent;
} ADMISSION_PLATFORM_RUNTIME;
/* Read-only GPU diagnostic is tested with real mapped words in test_render_rc_progress. */
static void AdmissionRcSampleWindows(ADMISSION_PLATFORM_RUNTIME *r, unsigned stage,
                                     unsigned fence, unsigned status) {
 (void)r; (void)stage; (void)fence; (void)status;
}
static unsigned notifications, dpcs, released, lock_depth, sync_fail;
static unsigned timestamp_source_ok=1, timestamp_publish_ok=1;
static DXGKARGCB_NOTIFY_INTERRUPT_DATA observed;
static void memset_zero(void *p, size_t n) { memset(p, 0, n); }
static void KeAcquireSpinLock(unsigned *l, KIRQL *irql) { (void)l; *irql=0; assert(!lock_depth++); }
static void KeReleaseSpinLock(unsigned *l, KIRQL irql) { (void)l; (void)irql; assert(lock_depth--==1); }
static LONG InterlockedExchange(LONG *p, LONG v) { LONG old=*p; *p=v; return old; }
static LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
static unsigned gdi_records;
static void AdmissionRecordGdiJobs(ADMISSION_CONTEXT *c) { (void)c; ++gdi_records; }
static UINT64 KeQueryInterruptTime(void) { return 1; }
static unsigned AdmissionRenderPacketState(PACKET *p) { return p->State; }
static int AdmissionRenderPacketComplete(PACKET *p, unsigned f) {
  assert(p->State==2 && p->Description.Fence==f); p->State=0; return 1;
}
static void AdmissionContextRetireFence(ADMISSION_RENDER_CONTEXT *c, unsigned f) {
  assert(c->Object.FenceOutstanding==f); c->Object.FenceOutstanding=0;
}
static void AdmissionJobTimingMarkWindows(void *r, unsigned f, unsigned phase) { (void)r; (void)f; (void)phase; }
/* Timestamp capture is telemetry only; the real ring/capture has its own replay. */
static void AdmissionGpuCompletionCaptureWindows(ADMISSION_PLATFORM_RUNTIME *r, unsigned f,
    APPLE_AGX_BACKEND_COMPLETION_STATUS status) { (void)r; (void)f; (void)status; }
static void AdmissionJobTimingFirmwareWindows(void *r, unsigned f) { (void)r; (void)f; }
static void AdmissionGpuPerfSampleWindows(void *r) { (void)r; }
static void AdmissionJobTimingCpuWindows(void *r, unsigned f, int c) { (void)r; (void)f; (void)c; }
/* rc83 receipt v3: the arena-release stamp */
#define AdmissionJobSubReleased 7
static unsigned long long AdmissionJobQpc(void) { return 1u; }
static void AdmissionJobTimingSubAtWindows(void *r, unsigned f, unsigned s, unsigned long long q) {
  (void)r; (void)f; (void)s; (void)q; }
static int AdmissionSaveG4Manager(void *r, unsigned f, APPLE_AGX_BACKEND_COMPLETION_STATUS status) { (void)r; (void)f; (void)status; return 1; }
/* Real graph publication is exercised in the RC40 replay; here its return
 * status verifies that the real completion callback never reports early. */
static int AdmissionGpuTimestampEndNanoseconds(ADMISSION_PLATFORM_RUNTIME *r, ULONGLONG *ns) {
  (void)r; *ns=42; return timestamp_source_ok;
}
static int AdmissionGpuvaG3CompleteJobTimestamp(void *a, void *c, unsigned f,
    ULONGLONG va, ULONGLONG ns) {
  (void)a; (void)c; (void)f;
  if (va) { assert(ns==42); return timestamp_publish_ok; }
  assert(!ns); return 1;
}
static int AdmissionDynamicOverlayReleaseActive(void *r, unsigned f) { (void)r; (void)f; return 1; }
static int AdmissionBackendImageReleaseSubmissionRestore(void *a, void *s, unsigned f) {
  (void)a; (void)s; (void)f; ++released; return 1;
}
static int AdmissionGpuvaG3PrivateReported(void *a, void *c, unsigned f) { (void)a; (void)c; (void)f; return 1; }
static void AdmissionRenderCorrelationNotifyAtInterruptWindows(void *a, unsigned f, UINT64 t, BOOLEAN q) {
  (void)a; (void)f; (void)t; (void)q;
}
static void AdmissionRenderCorrelationSynchronizeWindows(void *a, unsigned f, NTSTATUS s, BOOLEAN r) {
  (void)a; (void)f; (void)s; (void)r;
}
static void AdmissionGdiReceiptCompleteWindows(void *a, unsigned f, ULONG s, BOOLEAN r) {
  (void)a; (void)f; (void)s; (void)r;
}
static void notify(void *a, DXGKARGCB_NOTIFY_INTERRUPT_DATA *data) {
  (void)a; observed=*data; ++notifications;
}
static BOOLEAN dpc(void *a) { (void)a; ++dpcs; return TRUE; }
static NTSTATUS sync_callback(void *a, BOOLEAN (*fn)(PVOID), PVOID p, unsigned n, BOOLEAN *result) {
  (void)a; (void)n; assert(!lock_depth); if (sync_fail) return -1; *result=fn(p); return 0;
}
'''

CASES = r'''
int main(void) {
  const unsigned prior_fences[] = {40u, 0x161du, 0xfffffffeu};
  unsigned sample, before, mode, rejected, ahead, gdi;
  /* rc90: ahead = the image was released right after the kick; the
   * completion must not release it again, and records the finished fence
   * the worker may chain from. */
  for (gdi=0; gdi<2; ++gdi)
  for (ahead=0; ahead<2; ++ahead)
  for (sample=0; sample<3; ++sample)
  for (before=0; before<2; ++before)
  for (mode=0; mode<11; ++mode)
  for (rejected=0; rejected<2; ++rejected) {
    const unsigned prior = prior_fences[sample], failed = prior + 1u;
    const unsigned reported = rejected ? (failed == 0xffffffffu ? 1u : failed + 1u) : failed;
    const unsigned next = reported == 0xffffffffu ? 1u : reported + 1u;
    APPLE_AGX_PREEMPTION preemption;
    ADMISSION_CONTEXT a={0};
    ADMISSION_PLATFORM_RUNTIME r={0};
    ADMISSION_RENDER_CONTEXT culprit={0}, other={0};
    APPLE_AGX_U32 aborted;
    APPLE_AGX_BACKEND_COMPLETION_STATUS status = mode==0
        ? AppleAgxBackendCompletionSuccess : AppleAgxBackendCompletionDropped;
    const unsigned expect_release = ahead ? 0u : 1u;
    const unsigned faulted = mode!=0 && !gdi, lost = mode!=0 && gdi;
    ADMISSION_GPU_FAULT_RECEIPT evidence;
    notifications=dpcs=released=lock_depth=sync_fail=gdi_records=0;
    r.Adapter=&a; r.LastFirmwareRecoveryKind=4;
    if (ahead) r.AheadReleasedFence=failed;
    a.InterfaceValid=1; a.Interface.DxgkCbNotifyInterrupt=notify;
    a.Interface.DxgkCbQueueDpc=dpc; a.Interface.DxgkCbSynchronizeExecution=sync_callback;
    AppleAgxSchedulerInitialize(&a.Scheduler);
    a.Scheduler.CompletedFence=a.Scheduler.LastSubmittedFence=prior;
    assert(AppleAgxSchedulerQueueFence(&a.Scheduler,0,0,failed));
    assert(AppleAgxSchedulerActivateFence(&a.Scheduler,0,0,failed));
    if (rejected) assert(AppleAgxSchedulerRejectFence(&a.Scheduler,0,0,reported));
    assert(AppleAgxSchedulerQueueFence(&a.Scheduler,0,0,next));
    a.RenderPacket.State=2; a.RenderPacket.Description.Fence=failed;
    a.RenderPacket.Description.ContextToken=(UINT64)(uintptr_t)&culprit;
    culprit.Object.FenceOutstanding=failed; other.Object.FenceOutstanding=next;
    culprit.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING|(gdi ? ADMISSION_CONTEXT_GDI : 0u);
    other.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING|(gdi ? 0u : ADMISSION_CONTEXT_GDI);
    if (mode>=3) {
      ADMISSION_GPU_FAULT_EVENT *fault=&r.GpuFault.Last;
      fault->Fence=failed; fault->ContextToken=(UINT64)(uintptr_t)&culprit;
      fault->Flags=ADMISSION_GPU_FAULT_INFO_READ|ADMISSION_GPU_FAULT_INFO_VALID|
                   ADMISSION_GPU_FAULT_JOB_KNOWN;
      fault->FaultInfo=((0x1113ba0000ULL>>6)<<30)|1u|(2u<<7);
      if (mode!=4) fault->FaultInfo|=1u<<4; /* read */
      if (mode==5) fault->Fence=prior;
      if (mode==6) fault->ContextToken=(UINT64)(uintptr_t)&other;
      if (mode==7) fault->FaultInfo&=~1ULL;
      if (mode==8) fault->Flags=0; /* opt-in read absent: never decode sentinel */
      if (mode==10) fault->FaultInfo=ADMISSION_GPU_FAULT_INFO_NOT_READ;
      if (mode==9) fault->FaultInfo=((0x8000000040ULL>>6)<<30)|1u|(1u<<4);
    }
    evidence=r.GpuFault;
    if (before)
      assert(AppleAgxSchedulerBeginBoundaryPreemption(&a.Scheduler,0,0,77,next,failed));
    /* No success notification or image release before timestamp publication. */
    r.Backend.PendingJob.TimestampPublishVa=0x1234500008ULL;
    if (mode==0) {
      culprit.GpuvaG3Process=&a;
      r.Backend.TaComplete=r.Backend.D3Complete=r.Backend.ComputeComplete=1;
      timestamp_source_ok=0;
      assert(!AdmissionBackendComplete(&r,failed,0,0,status));
      assert(!notifications && !released && culprit.Object.FenceOutstanding==failed);
      timestamp_source_ok=1;timestamp_publish_ok=0;
      assert(!AdmissionBackendComplete(&r,failed,0,0,status));
      assert(!notifications && !released && culprit.Object.FenceOutstanding==failed);
      timestamp_publish_ok=1;
    }
    if (mode==2) {
      sync_fail=1;
      assert(!AdmissionBackendComplete(&r,failed,0,0,status));
      assert(!notifications && released==expect_release &&
             a.Scheduler.LastAbortedFence==(faulted ? failed : 0u));
      assert(!a.GdiJobs[AdmissionGdiJobLost]);
      sync_fail=0; /* retry must not complete the aborted fence or release twice */
    }
    assert(AdmissionBackendComplete(&r,failed,0,0,status));
    assert(notifications==1 && dpcs==1 && released==expect_release && !lock_depth);
    assert(!r.AheadReleasedFence && !r.AheadManager);
    assert(r.AheadFinishedFence==failed && r.AheadFinishedDropped==(mode!=0));
    assert(!culprit.Object.FenceOutstanding && other.Object.FenceOutstanding==next);
    assert(!other.GpuvaG3Poisoned && culprit.GpuvaG3Poisoned==(int)faulted);
    assert(a.GdiJobs[AdmissionGdiJobLost]==(int)lost && gdi_records==lost);
    assert(a.GdiJobs[AdmissionGdiJobLostWhy]==(lost ? (int)ADMISSION_GDI_LOST_DROPPED : 0));
    assert(r.LastFirmwareRecoveryKind==4 && !memcmp(&evidence,&r.GpuFault,sizeof(evidence)));
    if (!faulted) {
      assert(observed.InterruptType==DXGK_INTERRUPT_DMA_COMPLETED);
      assert(observed.DmaCompleted.SubmissionFenceId==failed);
      assert(a.Scheduler.CompletedFence==reported && !a.Scheduler.LastAbortedFence);
    } else {
      assert(observed.InterruptType==DXGK_INTERRUPT_DMA_PAGE_FAULTED);
      assert(observed.DmaPageFaulted.FaultedFenceId==failed);
      assert(observed.DmaPageFaulted.PageFaultFlags==(mode==4 ? DXGK_PAGE_FAULT_WRITE : 0));
      assert(observed.DmaPageFaulted.FaultedVirtualAddress==
          (mode==3 || mode==4 ? 0x1113ba0000ULL : mode==9 ? 0xffffff8000000040ULL : 0));
      assert(observed.DmaPageFaulted.PageTableLevel==(mode==3 || mode==4 ? 2u : 0u));
      assert(observed.DmaPageFaulted.FaultedPrimitiveAPISequenceNumber==~(UINT64)0);
      assert(observed.DmaPageFaulted.FaultedBindTableEntry==~(UINT)0);
      assert(observed.DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCode==1);
      assert(observed.DmaPageFaulted.FaultErrorCode.DeviceSpecificCode==4);
      assert(a.Scheduler.CompletedFence==reported && a.Scheduler.LastAbortedFence==failed);
    }
    /* WDDM requires the same boundary after both success and known-fence
     * page fault, including a preemption already waiting for this packet. */
    assert(AppleAgxSchedulerCurrentFence(&a.Scheduler,0,0)==reported);
    if (!before)
      assert(AppleAgxSchedulerBeginBoundaryPreemption(&a.Scheduler,0,0,77,next,0));
    assert(AppleAgxSchedulerClaimBoundaryPreemption(&a.Scheduler,&preemption));
    assert(preemption.PreemptionFence==77 && preemption.LastCompletedFence==reported);
    assert(AppleAgxSchedulerCommitBoundaryPreemption(&a.Scheduler,77));
    assert(!AdmissionBackendComplete(&r,failed,0,0,status));
    assert(notifications==1 && released==expect_release && gdi_records==lost);
    assert(AppleAgxSchedulerResetEngine(&a.Scheduler,0,0,&aborted));
    assert(aborted==reported && a.Scheduler.CompletedFence==reported);
    assert(AppleAgxSchedulerQueueResubmittedPagingFence(&a.Scheduler,0,0,next));
    assert(AppleAgxSchedulerActivateFence(&a.Scheduler,0,0,next));
    /* A reset abort is different: no PAGE_FAULTED was reported for next. */
    assert(AppleAgxSchedulerAbortActiveFence(&a.Scheduler,0,0,next));
    assert(AppleAgxSchedulerCurrentFence(&a.Scheduler,0,0)==reported);
  }
  return 0;
}
'''
