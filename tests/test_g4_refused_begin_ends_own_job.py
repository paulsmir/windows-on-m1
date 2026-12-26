"""A job BeginJob refuses for a reason of its own ends alone.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The scheduler used to stop for every process when one accepted job could not
be started, and only a TDR started it again. One program with a lost mapping
took the whole desktop's GPU with it, and so did the second queued job of a
context whose first job the firmware had dropped.

INVARIANT: the refused fence ends once, in order, as DMA_PAGE_FAULTED with the
refusal's own code and no address; its context is poisoned and its private
scene let go; nothing of another context changes and the next job can run; a
waiting preemption gets its boundary; a job that a reset already claimed is
left to the reset.
A refused GDI job completes instead (Windows stops with bugcheck 0x119 when a
job of its own GDI device fails): it is counted as lost and its context stays
good. An end that cannot be reported stops the scheduler, and the first job
after the reset completes.

The real worker helper, AdmissionGpuvaG3RefuseJob, AdmissionGpuvaG3PrivateReported,
AdmissionBackendComplete, its interrupt notification, the reset quiescence and
the shared scheduler run. Modeled: WDK services, the packet container, scene
reclaim (g3_r137_private_combined.c runs the real one).
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from test_g4_tdr_drill_poisoned_completion import SHIM, RENDER, SHARED, extract


def replaced(text, pairs):
    for old, new in pairs:
        if text.count(old) != 1:
            raise AssertionError((text.count(old), old))
        text = text.replace(old, new)
    return text


MODEL = replaced(SHIM, [
    ('#include "render_gpu_fault.h"\n', '#include "render_gpu_fault.h"\n#include "render_gdi_job.h"\n'),
    ('  unsigned SchedulerLock, BackendImage, BackendSnapshot;',
     '  unsigned SchedulerLock, BackendSnapshot;\n'
     '  struct { int PresentCompute; struct { void *Gdi; } Present; } BackendImage;\n'
     '  LONG GdiJobs[AdmissionGdiJobCounters];'),
    ('struct _ADMISSION_G3_PRIVATE_SCENE *Next; unsigned Queued, Started, Fence, GpuDone;',
     'struct _ADMISSION_G3_PRIVATE_SCENE *Next; void *Context;'
     ' unsigned Queued, Started, Fence, GpuDone, Reported;'),
    ('typedef struct { GRAPH Graph; int Poisoned, CpuOnlyMappings;',
     'struct _G3_STATE;\ntypedef struct { GRAPH Graph; struct _G3_STATE *State;'
     ' unsigned PoisonSite, PoisonBrokerStatus, OsProcessId; int Poisoned, CpuOnlyMappings;'),
    ('typedef struct {\n  FAST_MUTEX Lock; KEVENT JobEvent;',
     'struct _ADMISSION_CONTEXT;\ntypedef struct _G3_STATE {\n'
     '  struct _ADMISSION_CONTEXT *Adapter; FAST_MUTEX Lock; KEVENT JobEvent;'),
    ('  BOOLEAN GpuvaG3Poisoned;\n',
     '  BOOLEAN GpuvaG3Poisoned;\n  LONG GpuvaG3PrivateFence, GpuvaG3PrivateFence2,'
     ' GpuvaG3PreemptFence, GpuvaG3PreemptFence2;\n'),
    ('static int AdmissionGpuvaG3PrivateReported(void *a, void *c, unsigned f)'
     ' { (void)a; (void)c; (void)f; return 1; }\n', ''),
])

CASES = r'''
static ADMISSION_CONTEXT a;
static ADMISSION_PLATFORM_RUNTIME r;
static ADMISSION_G3_STATE s;
static ADMISSION_G3_PROCESS game, dwm;
static ADMISSION_RENDER_CONTEXT refused, other;
static ADMISSION_G3_PRIVATE_SCENE scene;

/* `refused` runs into its refusal with fence 100, `other` waits with 101. */
static void setup(void) {
  memset(&a, 0, sizeof(a)); memset(&r, 0, sizeof(r)); memset(&s, 0, sizeof(s));
  memset(&game, 0, sizeof(game)); memset(&dwm, 0, sizeof(dwm));
  memset(&refused, 0, sizeof(refused)); memset(&other, 0, sizeof(other));
  memset(&scene, 0, sizeof(scene)); memset(&observed, 0, sizeof(observed));
  notifications = lock_depth = reclaimed = gdi_records = 0;
  a.InterfaceValid = 1; a.Interface.DxgkCbNotifyInterrupt = notify;
  a.Interface.DxgkCbQueueDpc = dpc; a.Interface.DxgkCbSynchronizeExecution = sync_callback;
  AppleAgxSchedulerInitialize(&a.Scheduler);
  a.Scheduler.CompletedFence = a.Scheduler.LastSubmittedFence = 99u;
  assert(AppleAgxSchedulerQueueFence(&a.Scheduler, 0, 0, 100u));
  assert(AppleAgxSchedulerQueueFence(&a.Scheduler, 0, 0, 101u));
  assert(AppleAgxSchedulerActivateFence(&a.Scheduler, 0, 0, 100u));
  a.RenderPacket.State = AdmissionRenderPacketActive;
  a.RenderPacket.Description.Fence = 100u;
  a.RenderPacket.Description.ContextToken = (UINT64)(uintptr_t)&refused;
  a.GpuvaG3State = &s; a.PlatformRuntime = &r; s.Adapter = &a; live_state = &s;
  game.State = dwm.State = &s;
  refused.Object.FenceOutstanding = 100u; refused.GpuvaG3Process = &game;
  other.Object.FenceOutstanding = 101u; other.GpuvaG3Process = &dwm;
  r.Adapter = &a; r.BackendStarted = 1; r.WorkIdle.Signaled = 1;
  r.Backend.Phase = AppleAgxBackendRuntimeReady;
  r.Provider.QueueProvider.Phase = AppleAgxG13QueueProviderCreated;
  /* The last firmware recovery, and a fault record that carries this fence. */
  r.LastFirmwareRecoveryKind = 2u;
  r.GpuFault.Last.Fence = 100u;
  r.GpuFault.Last.ContextToken = (UINT64)(uintptr_t)&refused;
  r.GpuFault.Last.Flags = ADMISSION_GPU_FAULT_INFO_READ |
      ADMISSION_GPU_FAULT_INFO_VALID | ADMISSION_GPU_FAULT_JOB_KNOWN;
  r.GpuFault.Last.FaultInfo = (0x1234ULL << 30) | 1ULL;
}
static void ended(void) {
  assert(notifications == 1u && observed.InterruptType == DXGK_INTERRUPT_DMA_PAGE_FAULTED);
  assert(observed.DmaPageFaulted.FaultedFenceId == 100u);
  assert(!observed.DmaPageFaulted.PageFaultFlags && !observed.DmaPageFaulted.FaultedVirtualAddress);
  assert(observed.DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCode == 1u &&
         observed.DmaPageFaulted.FaultErrorCode.DeviceSpecificCode ==
             APPLE_AGX_BACKEND_REFUSED_FAULT_CODE);
  assert(refused.GpuvaG3Poisoned && !refused.Object.FenceOutstanding);
  assert(!refused.GpuvaG3PrivateFence && !refused.GpuvaG3PrivateFence2);
  assert(a.RenderPacket.State == 0u && !a.SchedulerFaulted);
  assert(!AppleAgxSchedulerActiveFence(&a.Scheduler, 0, 0));
  assert(AppleAgxSchedulerCurrentFence(&a.Scheduler, 0, 0) == 100u);
  assert(r.Completion.Phase == AppleAgxCompletionIdle && !r.CompletionContext);
  /* No chaining past a fault: the next job takes the ordinary dispatch. */
  assert(r.AheadFinishedFence == 100u && r.AheadFinishedDropped);
  /* The graph never had this job; its last completed one is untouched. */
  assert(!s.LastCompletedFence && !s.PrivateCompletionFence && !end_calls);
}
static void other_runs(void) {
  assert(!other.GpuvaG3Poisoned && other.Object.FenceOutstanding == 101u && !dwm.Poisoned);
  assert(AppleAgxSchedulerQueuedFence(&a.Scheduler, 0, 0) == 101u);
  assert(AppleAgxSchedulerActivateFence(&a.Scheduler, 0, 0, 101u));
  a.RenderPacket.State = AdmissionRenderPacketActive;
  a.RenderPacket.Description.Fence = 101u;
  a.RenderPacket.Description.ContextToken = (UINT64)(uintptr_t)&other;
  s.ActiveProcess = &dwm; s.ActiveFence = 101u; dwm.Graph.JobInFlight = 1;
  r.Backend.TaComplete = r.Backend.D3Complete = 1;
  assert(AdmissionBackendComplete(&r, 101u, 0, 0, AppleAgxBackendCompletionSuccess));
  assert(notifications == 2u && observed.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED &&
         observed.DmaCompleted.SubmissionFenceId == 101u && !r.AheadFinishedDropped);
  assert(AppleAgxSchedulerCurrentFence(&a.Scheduler, 0, 0) == 101u);
  end_calls = 0;
}

int main(void) {
  ULONG unsubmitted;

  /* Two contexts, no private scene. */
  setup();
  assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
  ended(); other_runs();

  /* A private scene in either fence slot; one the GPU still has stays. */
  for (int second = 0; second < 2; ++second) {
    ADMISSION_G3_PRIVATE_SCENE running = {0};
    setup();
    running.Context = &refused; running.Fence = 98u; running.Queued = running.Started = 1u;
    scene.Context = &refused; scene.Fence = 100u; scene.Queued = 1u; scene.Next = &running;
    game.PrivateScenes = &scene;
    *(second ? &refused.GpuvaG3PrivateFence2 : &refused.GpuvaG3PrivateFence) = 100;
    assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
    ended(); assert(!scene.Queued && !scene.Started && reclaimed);
    assert(running.Queued && running.Started);
    other_runs();
  }

  /* A preemption that waits for this job's boundary gets it. */
  setup();
  assert(AppleAgxSchedulerBeginBoundaryPreemption(&a.Scheduler, 0, 0, 102u, 101u, 100u));
  assert(AppleAgxSchedulerPreemptionPhase(&a.Scheduler) == AppleAgxPreemptionWaitCurrentBoundary);
  assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
  ended(); assert(a.SchedulerDpcPending);
  assert(AppleAgxSchedulerPreemptionPhase(&a.Scheduler) == AppleAgxPreemptionReadyToNotify);
  {
    APPLE_AGX_PREEMPTION n;
    assert(AppleAgxSchedulerClaimBoundaryPreemption(&a.Scheduler, &n));
    assert(n.PreemptionFence == 102u && n.LastCompletedFence == 100u);
  }

  /* A reset came first: it poisoned the job (refusal 5) and stopped the
   * scheduler. The job is the reset's, which finds it never submitted. */
  setup(); a.SchedulerFaulted = 7; refused.GpuvaG3Poisoned = 1;
  assert(!AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
  assert(!notifications && refused.Object.FenceOutstanding == 100u);
  assert(AdmissionResetQuiesceActive(&a, &unsubmitted) == STATUS_SUCCESS && unsubmitted == 100u);
  setup(); r.Resetting = 1;
  assert(!AdmissionPlatformEndRefusedJob(&r, &refused, 100u) && !notifications);
  setup(); r.Stopping = 1;
  assert(!AdmissionPlatformEndRefusedJob(&r, &refused, 100u) && !notifications);

  /* A reset that starts while the end is under way waits for the worker and
   * then has nothing to abort: the fence is not ended a second time. */
  setup(); reset_during_refuse = 1;
  assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
  assert(!reset_during_refuse && r.Resetting && a.SchedulerFaulted == 9 && notifications == 1u);
  r.Resetting = 0;
  assert(AdmissionResetQuiesceActive(&a, &unsubmitted) == STATUS_SUCCESS);
  assert(!unsubmitted && notifications == 1u && other.Object.FenceOutstanding == 101u);

  /* GDI, refused with 3, 4 or 5: the end is the same for each. */
  for (int refusal = 3; refusal <= 5; ++refusal) {
    setup(); a.BackendImage.PresentCompute = 1; a.BackendImage.Present.Gdi = &a;
    game.Poisoned = refusal == 3; refused.GpuvaG3Poisoned = refusal == 5;
    assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
    assert(notifications == 1u && observed.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED &&
           observed.DmaCompleted.SubmissionFenceId == 100u);
    assert(refused.GpuvaG3Poisoned == (refusal == 5) && !refused.Object.FenceOutstanding);
    assert(a.GdiJobs[AdmissionGdiJobLost] == 1 && gdi_records == 1u &&
           a.GdiJobs[AdmissionGdiJobLostWhy] == ADMISSION_GDI_LOST_CONTEXT);
    assert(!a.SchedulerFaulted && a.RenderPacket.State == 0u &&
           r.Completion.Phase == AppleAgxCompletionIdle && !end_calls && !s.LastCompletedFence);
    assert(AppleAgxSchedulerCurrentFence(&a.Scheduler, 0, 0) == 100u);
    other_runs();
  }
  /* A present of a program's own device is no GDI job. */
  setup(); a.BackendImage.PresentCompute = 1;
  assert(AdmissionPlatformEndRefusedJob(&r, &refused, 100u));
  ended(); assert(!a.GdiJobs[AdmissionGdiJobLost]);

  /* An end that cannot be reported stops the scheduler; after the reset the
   * next job completes. */
  for (int gdi = 0; gdi < 2; ++gdi) {
    setup(); a.Interface.DxgkCbSynchronizeExecution = refuse_sync;
    a.BackendImage.PresentCompute = gdi; a.BackendImage.Present.Gdi = gdi ? &a : 0;
    assert(!AdmissionPlatformEndRefusedJob(&r, &refused, 100u) && !notifications);
    assert(a.SchedulerFaulted && !refused.Object.FenceOutstanding && !a.GdiJobs[AdmissionGdiJobLost]);
    assert(AdmissionResetQuiesceActive(&a, &unsubmitted) == STATUS_SUCCESS && !unsubmitted);
    a.SchedulerFaulted = 0; a.Interface.DxgkCbSynchronizeExecution = sync_callback;
    ++notifications; /* other_runs counts from one */
    other_runs();
  }
  return 0;
}
'''

HOOKS = r'''
static LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
static int reset_during_refuse; static unsigned reclaimed, gdi_records;
static void AdmissionRecordGdiJobs(ADMISSION_CONTEXT *c) { (void)c; ++gdi_records; }
static BOOLEAN AdmissionG3PrivateReap(ADMISSION_G3_PROCESS *p) {
  assert(live_state->Lock); (void)p; ++reclaimed;
  if (reset_during_refuse) { /* AdmissionResetQuiesceActive on another CPU */
    ADMISSION_PLATFORM_RUNTIME *runtime = live_state->Adapter->PlatformRuntime;
    reset_during_refuse = 0; live_state->Adapter->SchedulerFaulted = 9; runtime->Resetting = 1;
  }
  return 1;
}
static NTSTATUS refuse_sync(void *x, BOOLEAN (*fn)(PVOID), PVOID p, unsigned n, BOOLEAN *done) {
  (void)x; (void)fn; (void)p; (void)n; *done = 0; return STATUS_INVALID_PARAMETER; }
'''


class RefusedBeginEndsOwnJob(unittest.TestCase):
    def test_only_the_refused_fence_ends(self):
        backend = (RENDER / 'src/backend_platform_windows.c').read_text()
        gpuva = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        scheduler = (RENDER / 'src/scheduler_windows.c').read_text()
        provider = (SHARED / 'src/apple_agx_platform_provider.c').read_text()
        notification = re.search(r'typedef struct _ADMISSION_COMPLETION_NOTIFICATION \{.*?'
                                 r'} ADMISSION_COMPLETION_NOTIFICATION;', backend, re.S)[0]
        program = '\n'.join(
            [MODEL, HOOKS, notification] +
            [extract(provider, n) for n in (
                'AppleAgxPlatformZero', 'AppleAgxPlatformCopy',
                'AppleAgxPlatformTransportValid', 'AppleAgxPlatformProviderDrainEvents',
                'AppleAgxPlatformProviderPoll')] +
            [extract(gpuva, n) for n in (
                'AdmissionG3PublishTimestampLocked', 'AdmissionGpuvaG3CompleteJobTimestamp',
                'AdmissionG3PrivateSlotClear', 'AdmissionGpuvaG3PrivateReported',
                'AdmissionGpuvaG3RefuseJob')] +
            [extract(backend, n) for n in (
                'AdmissionRenderTimestampPair', 'AdmissionGpuTimestampEndNanoseconds',
                'AdmissionNotifyCompletionAtInterrupt',
                'AdmissionBackendComplete', 'AdmissionPlatformEndRefusedJob',
                'AdmissionPostResumePollByte',
                'AdmissionPostResumePollFailure', 'AdmissionPlatformRuntimeQuiesceActive')] +
            [extract(scheduler, 'AdmissionResetQuiesceActive'), CASES])
        with tempfile.TemporaryDirectory(prefix='refused-begin-') as tmp:
            path = Path(tmp) / 'refused.c'
            path.write_text(program)
            binary = Path(tmp) / 'refused'
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                            '-Wno-unused-but-set-variable', '-fsanitize=address,undefined',
                            '-I', str(SHARED / 'include'), '-I', str(RENDER / 'include'),
                            str(path), str(SHARED / 'src/apple_agx_backend_runtime.c'),
                            str(SHARED / 'src/apple_agx_platform_composer.c'),
                            str(SHARED / 'src/apple_agx_scheduler.c'),
                            str(SHARED / 'src/apple_agx_submission.c'),
                            '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
