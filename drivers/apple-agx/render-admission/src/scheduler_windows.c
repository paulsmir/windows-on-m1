#include "render_admission.h"
#include "render_preempt_trace.h"

/* Fault diagnostics: first nonzero transition stores file tag 1 and
 * source line. Consumers retain zero/nonzero semantics; reset clears it. */

#define ADMISSION_SCHEDULER_NODE 0u
#define ADMISSION_SCHEDULER_ENGINE 0u

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AdmissionDdiQueryDependentEngineGroup)
#pragma alloc_text(PAGE, AdmissionDdiQueryEngineStatus)
#pragma alloc_text(PAGE, AdmissionDdiResetEngine)
#endif

typedef struct _ADMISSION_PREEMPTION_NOTIFICATION {
  ADMISSION_CONTEXT *Context;
  APPLE_AGX_PREEMPTION Preemption;
  ULONG Node;
} ADMISSION_PREEMPTION_NOTIFICATION;

typedef struct _ADMISSION_SCHEDULER_DEBUG_SNAPSHOT {
  ULONG Version;
  ULONG Size;
  ULONG CompletedFence;
  ULONG LastSubmittedFence;
  ULONG ActiveFence;
  ULONG PreemptionPhase;
  ULONG ContextCount;
  ULONG Flags;
  /* Version 2 (G4-r3): the EXP1296 minidump blackbox held only the Faulted
   * flag; the code names its setter (file tag << 16 | line). */
  ULONG SchedulerFaultedCode;
  ULONG RenderPacketState;
  ULONG RenderPacketFence;
  ULONG PlatformState; /* AdmissionPlatformRuntimeDebugState */
  ULONG Resets, ResetsSucceeded;
} ADMISSION_SCHEDULER_DEBUG_SNAPSHOT;

#define ADMISSION_SCHEDULER_DEBUG_VERSION 2u
#define ADMISSION_SCHEDULER_DEBUG_V1_SIZE (8u * sizeof(ULONG))
#define ADMISSION_SCHEDULER_DEBUG_FAULTED (1u << 0)
#define ADMISSION_SCHEDULER_DEBUG_PAGING_PENDING (1u << 1)

static BOOLEAN AdmissionNotifyPreemptionAtInterrupt(_In_ PVOID Opaque) {
  ADMISSION_PREEMPTION_NOTIFICATION *notification =
      (ADMISSION_PREEMPTION_NOTIFICATION *)Opaque;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  ADMISSION_CONTEXT *context;

  if (notification == NULL || notification->Context == NULL)
    return FALSE;
  context = notification->Context;
  if (!context->InterfaceValid ||
      context->Interface.DxgkCbNotifyInterrupt == NULL ||
      context->Interface.DxgkCbQueueDpc == NULL)
    return FALSE;
  RtlZeroMemory(&data, sizeof(data));
  data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
  data.DmaPreempted.PreemptionFenceId =
      notification->Preemption.PreemptionFence;
  data.DmaPreempted.LastCompletedFenceId =
      notification->Preemption.LastCompletedFence;
  data.DmaPreempted.NodeOrdinal = notification->Node;
  data.DmaPreempted.EngineOrdinal = ADMISSION_SCHEDULER_ENGINE;
  /* EXP2215: before dxgkrnl can see the notification, mark the claimed
   * boundary delivered, so the next PreemptCommand (possible as soon as
   * VidSch processed it, before this caller's commit) commits it instead of
   * refusing. Interlocked: the reader holds SchedulerLock on another CPU. */
  if (notification->Preemption.PreemptionFence != 0u)
    (void)InterlockedExchange((volatile LONG *)(notification->Node
        ? &context->PagingScheduler.DeliveredPreemptionFence
        : &context->Scheduler.DeliveredPreemptionFence),
        (LONG)notification->Preemption.PreemptionFence);
  context->Interface.DxgkCbNotifyInterrupt(
      context->Interface.DeviceHandle, &data);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceNotified(context, notification->Node,
      notification->Preemption.PreemptionFence,
      notification->Preemption.LastCompletedFence);
#endif
  InterlockedExchange(&context->SchedulerDpcPending, 1);
  (void)context->Interface.DxgkCbQueueDpc(
      context->Interface.DeviceHandle);
  return TRUE;
}

static BOOLEAN AdmissionSchedulerTryNotifyPreemption(
    _Inout_ ADMISSION_CONTEXT *Context, ULONG Node) {
  ADMISSION_PREEMPTION_NOTIFICATION notification;
  BOOLEAN synchronized = FALSE;
  BOOLEAN claimed;
  APPLE_AGX_PREEMPTION_PHASE phase;
  NTSTATUS status;
  KIRQL oldIrql;
  APPLE_AGX_SCHEDULER *scheduler;

  if (Context == NULL || !Context->InterfaceValid ||
      Context->Interface.DxgkCbSynchronizeExecution == NULL ||
      Context->Interface.DxgkCbNotifyInterrupt == NULL ||
      Context->Interface.DxgkCbQueueDpc == NULL)
    return FALSE;
  RtlZeroMemory(&notification, sizeof(notification));
  notification.Context = Context;
  notification.Node = Node;
  scheduler = Node ? &Context->PagingScheduler : &Context->Scheduler;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  if (!Node && Context->GdiLostReporting != 0) {
    /* That fence is reported first; the DPC of its report comes back. */
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    return TRUE;
  }
  /* A discarded queued render can still own a delayed IO work item.
   * Do not offer its slot back to Windows until that callback has retired. */
  if ((!Node && AdmissionPlatformRenderWorkerScheduled(Context)) ||
      (Context->PagingActiveNode == Node &&
       (InterlockedCompareExchange(&Context->PagingWorkersActive, 0, 0) != 0 ||
        (InterlockedCompareExchange(&Context->PagingPending, 0, 0) != 0 &&
         InterlockedCompareExchange(&Context->PagingDpcPending, 0, 0) == 0)))) {
#if defined(ADMISSION_PREEMPT_TRACE_ON)
    AdmissionPreemptTraceDefer(Context, Node, ADMISSION_PREEMPT_WHY_BUSY);
#endif
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    return TRUE; /* Accepted and deferred; WorkerFinished retries. */
  }
  /* Callers decide to retry under this lock, then release it before coming
   * here. Another caller may already own or have completed that notification;
   * a new boundary may even be waiting. These are accepted no-op/deferred
   * attempts, not evidence that the scheduler failed. */
  phase = AppleAgxSchedulerPreemptionPhase(scheduler);
  if (phase == AppleAgxPreemptionIdle ||
      phase == AppleAgxPreemptionNotificationClaimed ||
      phase == AppleAgxPreemptionWaitCurrentBoundary) {
#if defined(ADMISSION_PREEMPT_TRACE_ON)
    AdmissionPreemptTraceDefer(Context, Node, ADMISSION_PREEMPT_WHY_PHASE(phase));
#endif
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    return TRUE;
  }
  /* RC63 (EXP1982b): a faulted scheduler never dispatches again before an
   * engine reset (AdmissionDispatchQueuedWork), and since rc59 it still
   * accepts and holds every paging packet. Reporting DMA_PREEMPTED here tells
   * VidSch the engine stopped at a boundary and can take the resubmission;
   * VidSch then resubmits into the frozen queue, every later preemption
   * succeeds again, its TDR timer never expires, and nothing ever calls
   * DxgkDdiResetEngine (EXP1982b: no Wom1GpuReset in 300 s, paging waits and
   * the ordered reboot hung). Microsoft TDR: the timeout is a preemption
   * that does not complete within TdrDelay. Leave the boundary ready and
   * unreported, so that timeout fires; AppleAgxSchedulerResetEngine clears
   * it, the reset clears SchedulerFaulted, and VidSch resubmits. */
  if (InterlockedCompareExchange(&Context->SchedulerFaulted, 0, 0) != 0) {
#if defined(ADMISSION_PREEMPT_TRACE_ON)
    AdmissionPreemptTraceDefer(Context, Node, ADMISSION_PREEMPT_DEFER_FAULTED);
#endif
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    return TRUE; /* Deferred to the TDR engine reset; not a new fault. */
  }
  claimed = AppleAgxSchedulerClaimBoundaryPreemption(
                scheduler, &notification.Preemption)
                ? TRUE
                : FALSE;
  /* This report completes every fence up to LastCompletedFence, also a GDI
   * fence lost after the preemption began: no report of its own. */
  if (claimed && !Node && Context->GdiLostFence != 0u &&
      (LONG)(notification.Preemption.LastCompletedFence -
             Context->GdiLostFence) >= 0)
    Context->GdiLostFence = 0u;
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  if (!claimed)
    AdmissionPreemptTraceDefer(Context, Node, ADMISSION_PREEMPT_DEFER_NO_CLAIM);
#endif
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  if (!claimed)
    return FALSE;
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceClaim(Context, Node,
      notification.Preemption.PreemptionFence);
#endif

  status = Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionNotifyPreemptionAtInterrupt,
      &notification, 0u, &synchronized);
  if (!NT_SUCCESS(status) || !synchronized) {
    InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
    return FALSE;
  }

  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  claimed = AppleAgxSchedulerCommitBoundaryPreemption(
                scheduler,
                notification.Preemption.PreemptionFence)
                ? TRUE
                : FALSE;
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  if (claimed)
    AdmissionPreemptTraceCommitted(Context, Node,
        notification.Preemption.PreemptionFence);
#endif
  if (!claimed)
    InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
  else {
    /* A DPC may already have queued work while delivery still held the
     * dispatch gate. Opening the gate must also supply its missed wakeup;
     * the same for a GDI fence lost meanwhile. */
    if (Context->GdiLostFence != 0u) AdmissionSchedulerEndLostFence(Context);
    AdmissionDispatchQueuedWork(Context);
  }
  return claimed;
}

_Use_decl_annotations_ VOID AdmissionSchedulerWorkerFinished(
    ADMISSION_CONTEXT *Context) {
  BOOLEAN retry;
  KIRQL oldIrql;
  if (Context == NULL ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0)
    return;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  retry = AppleAgxSchedulerPreemptionPhase(&Context->Scheduler) ==
              AppleAgxPreemptionReadyToNotify &&
      Context->DispatchedFence == 0u &&
      (InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0 ||
       InterlockedCompareExchange(&Context->PagingDpcPending, 0, 0) != 0 ||
       InterlockedCompareExchange(&Context->PagingDpcsActive, 0, 0) != 0);
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  if (retry) AdmissionPreemptTraceRetry(Context, ADMISSION_PREEMPT_RETRY_WORKER);
#endif
  if (retry)
    (void)AdmissionSchedulerTryNotifyPreemption(Context, 0u);
  if (Context->LiveAdditivePaging)
    (void)AdmissionSchedulerTryNotifyPreemption(Context, 1u);
}

_Use_decl_annotations_ NTSTATUS AdmissionSchedulerStart(
    ADMISSION_CONTEXT *Context) {
  if (Context == NULL ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) != 0)
    return STATUS_INVALID_DEVICE_STATE;
  KeInitializeSpinLock(&Context->SchedulerLock);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  KeInitializeSpinLock(&Context->GdiReceiptLock);
  AdmissionGdiReceiptInitialize(&Context->GdiReceipt);
  InterlockedExchange(&Context->GdiReceiptClaimed, 0);
  InterlockedExchange(&Context->GdiSubmitTraceClaimed, 0);
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  if (!NT_SUCCESS(AdmissionRenderCorrelationStartWindows(Context)))
    return STATUS_INSUFFICIENT_RESOURCES;
#elif defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* A diagnostic collector must not change StartDevice's result. */
  (void)AdmissionRenderCorrelationStartWindows(Context);
#endif
  AppleAgxSchedulerInitialize(&Context->Scheduler);
  AppleAgxSchedulerInitialize(&Context->PagingScheduler);
  AdmissionRenderPacketInitialize(&Context->RenderPacket);
  InterlockedExchange(&Context->SchedulerFaulted, 0);
  InterlockedExchange(&Context->PagingAdapterResetting, 0);
  InterlockedExchange(&Context->SchedulerDpcPending, 0);
  InterlockedExchange(&Context->RenderDpcFence, 0);
  InterlockedExchange(&Context->SchedulerInitialized, 1);
  (void)InterlockedOr(&Context->FeatureReadyMask,
                      APPLE_AGX_WDDM_READY_ONE_NODE_TOPOLOGY);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionSchedulerStop(
    ADMISSION_CONTEXT *Context) {
  if (Context == NULL)
    return STATUS_INVALID_PARAMETER;
  if (InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_SUCCESS;
  if (Context->PagingScheduler.ContextCount != 0u ||
      Context->PagingNodeCount != 0u ||
      AppleAgxSchedulerHasOutstandingFence(&Context->PagingScheduler, 0u, 0u) ||
      Context->Scheduler.ContextCount != 0u ||
      AdmissionRenderPacketState(&Context->RenderPacket) !=
          AdmissionRenderPacketEmpty ||
      Context->G4PendingCount != 0u ||
      AppleAgxSchedulerHasOutstandingFence(
          &Context->Scheduler, ADMISSION_SCHEDULER_NODE,
          ADMISSION_SCHEDULER_ENGINE) ||
      Context->CpuQueueCount != 0u ||
      InterlockedCompareExchange(&Context->PagingCallbacksActive, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->PagingPending, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->PagingWorkersActive, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->PagingDpcsActive, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->SchedulerDpcPending, 0, 0) != 0)
    return STATUS_DEVICE_BUSY;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (!NT_SUCCESS(AdmissionRenderCorrelationStopWindows(Context)))
    return STATUS_DEVICE_BUSY;
#endif
  (void)InterlockedAnd(&Context->FeatureReadyMask,
                       ~((LONG)APPLE_AGX_WDDM_READY_ONE_NODE_TOPOLOGY));
  InterlockedExchange(&Context->SchedulerInitialized, 0);
  RtlZeroMemory(&Context->Scheduler, sizeof(Context->Scheduler));
  RtlZeroMemory(&Context->PagingScheduler, sizeof(Context->PagingScheduler));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ BOOLEAN AdmissionSchedulerRecordCompletion(
    ADMISSION_CONTEXT *Context, UINT Fence) {
  BOOLEAN completed;
  KIRQL oldIrql;

  if (Context == NULL || Fence == 0u ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0)
    return FALSE;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  completed = AppleAgxSchedulerCompleteActiveFence(
                  &Context->Scheduler, ADMISSION_SCHEDULER_NODE,
                  ADMISSION_SCHEDULER_ENGINE, Fence)
                  ? TRUE
                  : FALSE;
  if (completed && Context->DispatchedFence == Fence)
    Context->DispatchedFence = 0u;
  if (completed &&
      AppleAgxSchedulerPreemptionPhase(&Context->Scheduler) ==
          AppleAgxPreemptionWaitCurrentBoundary)
    completed = AppleAgxSchedulerObserveBoundaryCompletion(
                    &Context->Scheduler, ADMISSION_SCHEDULER_NODE,
                    ADMISSION_SCHEDULER_ENGINE, Fence)
                    ? TRUE
                    : FALSE;
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  if (!completed)
    InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
  return completed;
}

_Use_decl_annotations_ BOOLEAN AdmissionSchedulerSubmitFence(
    ADMISSION_CONTEXT *Context, UINT Fence) {
  BOOLEAN submitted = FALSE;

  if (Context == NULL || Fence == 0u ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0)
    return FALSE;
  KeAcquireSpinLockAtDpcLevel(&Context->SchedulerLock);
  if (AppleAgxSchedulerQueueFence(
          &Context->Scheduler, ADMISSION_SCHEDULER_NODE,
          ADMISSION_SCHEDULER_ENGINE, Fence) &&
      AppleAgxSchedulerActivateFence(
          &Context->Scheduler, ADMISSION_SCHEDULER_NODE,
          ADMISSION_SCHEDULER_ENGINE, Fence))
    submitted = TRUE;
  KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
  if (!submitted)
    InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
  return submitted;
}

typedef struct _ADMISSION_LOST_FENCE_NOTIFICATION {
  ADMISSION_CONTEXT *Context;
  ULONG Fence;
} ADMISSION_LOST_FENCE_NOTIFICATION;

static BOOLEAN AdmissionNotifyLostFenceAtInterrupt(_In_ PVOID Opaque) {
  const ADMISSION_LOST_FENCE_NOTIFICATION *notification =
      (const ADMISSION_LOST_FENCE_NOTIFICATION *)Opaque;
  ADMISSION_CONTEXT *context = notification->Context;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  /* An engine reset came first: the fence ended with the engine. */
  if ((ULONG)InterlockedCompareExchange(&context->GdiLostReporting, 0, 0) !=
      notification->Fence)
    return TRUE;
  RtlZeroMemory(&data, sizeof(data));
  data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
  data.DmaCompleted.SubmissionFenceId = notification->Fence;
  data.DmaCompleted.NodeOrdinal = 0u;
  data.DmaCompleted.EngineOrdinal = ADMISSION_SCHEDULER_ENGINE;
  context->Interface.DxgkCbNotifyInterrupt(
      context->Interface.DeviceHandle, &data);
  /* Whatever was held back meanwhile starts from the DPC queued after this. */
  InterlockedCompareExchange(&context->GdiLostReporting, 0,
                             (LONG)notification->Fence);
  InterlockedExchange(&context->SchedulerDpcPending, 1);
  (void)context->Interface.DxgkCbQueueDpc(context->Interface.DeviceHandle);
  return TRUE;
}

/* Fences have to be reported in order, so this one waits while the end of an
 * earlier one is known here and not yet to Windows: DispatchedFence and
 * PagingPending stay set until then, and the DPC of that report comes back
 * here. GdiLostReporting keeps later reports behind this one: whoever finds
 * it set returns at once, and the DPC of this report does that work. A job
 * already kicked behind the last one needs no dispatch and could be reported
 * first: then nothing is sent here, its own report covers this fence. */
_Use_decl_annotations_ void AdmissionSchedulerEndLostFence(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_LOST_FENCE_NOTIFICATION notification;
  BOOLEAN synchronized = FALSE;
  ULONG completed;
  KIRQL oldIrql;
  if (!Context->InterfaceValid ||
      Context->Interface.DxgkCbSynchronizeExecution == NULL ||
      Context->Interface.DxgkCbNotifyInterrupt == NULL ||
      Context->Interface.DxgkCbQueueDpc == NULL)
    return;
  notification.Context = Context;
  notification.Fence = 0u;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  completed = AppleAgxSchedulerCurrentFence(&Context->Scheduler, 0u, 0u);
  if (Context->GdiLostFence != 0u && Context->GdiLostReporting == 0 &&
      (LONG)(completed - Context->GdiLostFence) >= 0) {
    if (completed != Context->GdiLostFence) {
      Context->GdiLostFence = 0u; /* the report of a later one covers it */
    } else if (AppleAgxSchedulerPreemptionPhase(&Context->Scheduler) ==
                   AppleAgxPreemptionIdle &&
               AppleAgxSchedulerKickedFence(&Context->Scheduler) == 0u &&
               Context->DispatchedFence == 0u &&
               (Context->PagingActiveNode != 0u ||
                InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0)) {
      notification.Fence = Context->GdiLostFence;
      InterlockedExchange(&Context->GdiLostReporting, (LONG)notification.Fence);
      Context->GdiLostFence = 0u;
    }
  }
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  if (notification.Fence == 0u) return;
  if (!NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionNotifyLostFenceAtInterrupt,
          &notification, 0u, &synchronized)) || !synchronized) {
    InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
    InterlockedCompareExchange(&Context->GdiLostReporting, 0,
                               (LONG)notification.Fence);
  }
}

_Use_decl_annotations_ VOID AdmissionSchedulerDpc(
    ADMISSION_CONTEXT *Context) {
  APPLE_AGX_PREEMPTION_PHASE phase;
  KIRQL oldIrql;
  ULONG renderFence;
  ULONG reservedFence;
  BOOLEAN cpuUnreported;
  BOOLEAN notified;

  if (Context == NULL ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0)
    return;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  phase = AppleAgxSchedulerPreemptionPhase(&Context->Scheduler);
  reservedFence = Context->DispatchedFence;
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  renderFence = (ULONG)InterlockedExchange(&Context->RenderDpcFence, 0);
  cpuUnreported = InterlockedCompareExchange(&Context->PagingPending, 0, 0) != 0 &&
      InterlockedCompareExchange(&Context->PagingDpcPending, 0, 0) == 0 &&
      InterlockedCompareExchange(&Context->PagingDpcsActive, 0, 0) == 0;
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  if (phase == AppleAgxPreemptionReadyToNotify && !cpuUnreported &&
      (reservedFence == 0u || renderFence == reservedFence))
    AdmissionPreemptTraceRetry(Context, ADMISSION_PREEMPT_RETRY_DPC);
#endif
  if (phase == AppleAgxPreemptionReadyToNotify && !cpuUnreported &&
      (reservedFence == 0u || renderFence == reservedFence))
    (void)AdmissionSchedulerTryNotifyPreemption(Context, 0u);
  if (Context->LiveAdditivePaging)
    (void)AdmissionSchedulerTryNotifyPreemption(Context, 1u);
  notified = InterlockedExchange(&Context->SchedulerDpcPending, 0) != 0;
  if (notified && renderFence != 0u)
    AdmissionGdiReceiptDpcWindows(Context, renderFence);
  if (notified && renderFence != 0u)
    AdmissionTerminalReceiptDpcWindows(Context, renderFence);
  if (renderFence != 0u) {
    KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
    if (Context->DispatchedFence == renderFence)
      Context->DispatchedFence = 0u;
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  }
  if (Context->GdiLostFence != 0u) AdmissionSchedulerEndLostFence(Context);
  if (notified && renderFence != 0u)
    AdmissionPlatformRecordPostDpcHealth(Context, renderFence);
  AdmissionDispatchQueuedWork(Context);
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryCurrentFence(
    HANDLE Adapter, DXGKARG_QUERYCURRENTFENCE *CurrentFence) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  KIRQL oldIrql;

  if (context == NULL || CurrentFence == NULL ||
      CurrentFence->NodeOrdinal > context->LiveAdditivePaging ||
      CurrentFence->EngineOrdinal != ADMISSION_SCHEDULER_ENGINE ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_INVALID_PARAMETER;
  KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
  CurrentFence->CurrentFence = AppleAgxSchedulerCurrentFence(
      CurrentFence->NodeOrdinal ? &context->PagingScheduler : &context->Scheduler, 0u,
      CurrentFence->EngineOrdinal);
  KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
  AdmissionRenderCorrelationQueryFenceWindows(
      context, CurrentFence->CurrentFence);
  return STATUS_SUCCESS;
}

static VOID AdmissionCpuQueueReleaseContextsLocked(ADMISSION_CONTEXT *Context) {
  ULONG index;
  for (index = 0u; index < Context->CpuQueueCount; ++index) {
    ADMISSION_CPU_PACKET *packet = &Context->CpuQueue[
        (Context->CpuQueueHead + index) % APPLE_AGX_SCHEDULER_QUEUE_CAPACITY];
    if (packet->PresentContext != NULL)
      AdmissionContextRetireFence(packet->PresentContext, packet->Fence);
    packet->PresentContext = NULL;
  }
}

/* EXP1899N receipt-only: the first refused boundary preemption (VidSch then
 * waits for a preemption that never completes and resets the engine). Under
 * the scheduler lock; AdmissionRecordGpuReset publishes it. */
static VOID AdmissionSchedulerRecordPreemptRefusalLocked(
    ADMISSION_CONTEXT *Context, const DXGKARG_PREEMPTCOMMAND *PreemptCommand,
    UINT CutoffFence, UINT ActiveFence, UINT QueuedFence) {
  struct _ADMISSION_PREEMPT_REFUSAL *r = &Context->PreemptRefusal;
  const APPLE_AGX_SCHEDULER *s = &Context->Scheduler;
  LONG refusals = InterlockedIncrement(&Context->PreemptRefusals);
  if (InterlockedCompareExchange(&Context->PreemptRefusalClaim, 1, 0) != 0) {
    r->Refusals = (ULONG)refusals;
    return;
  }
  RtlZeroMemory(r, sizeof(*r));
  r->Version = 1u;
  r->Bytes = sizeof(*r);
  r->Refusals = (ULONG)refusals;
  r->EntryMs = (ULONG)(KeQueryInterruptTime() / 10000ull);
  r->PreemptionFence = PreemptCommand->PreemptionFenceId;
  r->CutoffFence = CutoffFence;
  r->ActiveFence = ActiveFence;
  r->QueuedFence = QueuedFence;
  r->CompletedFence = s->CompletedFence;
  r->LastSubmittedFence = s->LastSubmittedFence;
  r->SchedulerQueuedFence = s->QueuedFence;
  r->QueueCount = s->QueueCount;
  r->SchedulerActiveFence = s->ActiveFence;
  r->PendingPreemptionFence = s->PendingPreemptionFence;
  r->PreemptionCutoffFence = s->PreemptionCutoffFence;
  r->PreemptionActiveFence = s->PreemptionActiveFence;
  r->PreemptionLastCompletedFence = s->PreemptionLastCompletedFence;
  r->PreemptionPending = (ULONG)s->PreemptionPending;
  r->Phase = (ULONG)s->PreemptionPhase;
  r->Responsive = (ULONG)s->Responsive;
  r->DispatchedFence = Context->DispatchedFence;
  r->PacketState = (ULONG)AdmissionRenderPacketState(&Context->RenderPacket);
  r->PagingPending = (ULONG)InterlockedCompareExchange(&Context->PagingPending, 0, 0);
  r->PagingDpcPending = (ULONG)InterlockedCompareExchange(&Context->PagingDpcPending, 0, 0);
  r->PagingDpcsActive = (ULONG)InterlockedCompareExchange(&Context->PagingDpcsActive, 0, 0);
  r->SchedulerDpcPending = (ULONG)InterlockedCompareExchange(&Context->SchedulerDpcPending, 0, 0);
  r->RenderWorkerScheduled = AdmissionPlatformRenderWorkerScheduled(Context) ? 1u : 0u;
  r->BeganMs = Context->PreemptBeganMs;
  r->BeganFence = Context->PreemptBeganFence;
  InterlockedExchange(&Context->PreemptRefusalClaim, 2);
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiPreemptCommand(
    HANDLE Adapter, const DXGKARG_PREEMPTCOMMAND *PreemptCommand) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  BOOLEAN notifyNow;
  UINT cutoffFence;
  UINT activeFence;
  UINT queuedFence;
  ADMISSION_RENDER_CONTEXT *queuedContext = NULL;

  if (context == NULL || PreemptCommand == NULL ||
      PreemptCommand->Flags.Value != 0u ||
      PreemptCommand->NodeOrdinal > context->LiveAdditivePaging ||
      PreemptCommand->EngineOrdinal != ADMISSION_SCHEDULER_ENGINE ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_INVALID_PARAMETER;
  if (PreemptCommand->NodeOrdinal == 1u) {
    BOOLEAN began;
    KeAcquireSpinLockAtDpcLevel(&context->PagingLock);
    KeAcquireSpinLockAtDpcLevel(&context->SchedulerLock);
    cutoffFence = AppleAgxSchedulerLastSubmittedFence(&context->PagingScheduler, 0u, 0u);
    activeFence = AppleAgxSchedulerActiveFence(&context->PagingScheduler, 0u, 0u);
    began = AppleAgxSchedulerBeginBoundaryPreemption(&context->PagingScheduler,
        0u, 0u, PreemptCommand->PreemptionFenceId, cutoffFence, activeFence) ? TRUE : FALSE;
    if (began) {
      context->PagingNodeHead = context->PagingNodeCount = 0u;
      AdmissionPagingUpdateIdleLocked(context);
    } else {
      InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
    }
    KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
    KeReleaseSpinLockFromDpcLevel(&context->PagingLock);
    if (began) (void)AdmissionSchedulerTryNotifyPreemption(context, 1u);
    return STATUS_SUCCESS;
  }
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceEnter(context, PreemptCommand->PreemptionFenceId);
#endif
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* EXP1210 receipt-only: does a preemption request arrive while a
   * DxgkDdiSubmitCommandVirtual call is still inside the driver? */
  {
    LONG preemptions = InterlockedIncrement(&context->G4PreemptOverlap.Preemptions);
    BOOLEAN publish = (preemptions & 63) == 1;
    if (InterlockedCompareExchange(&context->G4SubmitVirtualInFlight, 0, 0) > 0) {
      LONG fence = InterlockedCompareExchange(&context->G4SubmitVirtualFence, 0, 0);
      LONG flags = InterlockedCompareExchange(&context->G4SubmitVirtualFlags, 0, 0);
      InterlockedIncrement(&context->G4PreemptOverlap.Overlaps);
      if (InterlockedCompareExchange(&context->G4PreemptOverlapClaim, 1, 0) == 0) {
        context->G4PreemptOverlap.FirstPreemptionFence = PreemptCommand->PreemptionFenceId;
        context->G4PreemptOverlap.FirstSubmitFence = (ULONG)fence;
        context->G4PreemptOverlap.FirstSubmitFlags = (ULONG)flags;
      }
      InterlockedExchange(&context->G4PreemptOverlap.LastPreemptionFence,
                          (LONG)PreemptCommand->PreemptionFenceId);
      InterlockedExchange(&context->G4PreemptOverlap.LastSubmitFence, fence);
      InterlockedExchange(&context->G4PreemptOverlap.LastSubmitFlags, flags);
      publish = TRUE;
    }
    if (publish) {
      InterlockedExchange(&context->G4PreemptOverlapDirty, 1);
      AdmissionRenderCorrelationSubmitFailureWindows(context);
    }
  }
#endif
  KeAcquireSpinLockAtDpcLevel(&context->PagingLock);
  KeAcquireSpinLockAtDpcLevel(&context->SchedulerLock);
  cutoffFence = AppleAgxSchedulerLastSubmittedFence(
      &context->Scheduler, PreemptCommand->NodeOrdinal,
      PreemptCommand->EngineOrdinal);
  activeFence = AppleAgxSchedulerActiveFence(
      &context->Scheduler, PreemptCommand->NodeOrdinal,
      PreemptCommand->EngineOrdinal);
  queuedFence = 0u;
  if (AdmissionRenderPacketState(&context->RenderPacket) ==
          AdmissionRenderPacketQueued) {
    queuedFence = context->RenderPacket.Description.Fence;
    queuedContext = (ADMISSION_RENDER_CONTEXT *)(ULONG_PTR)
        context->RenderPacket.Description.ContextToken;
  }
  if (!AppleAgxSchedulerBeginBoundaryPreemption(
          &context->Scheduler, PreemptCommand->NodeOrdinal,
          PreemptCommand->EngineOrdinal, PreemptCommand->PreemptionFenceId,
          cutoffFence, activeFence)) {
    InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
    AdmissionSchedulerRecordPreemptRefusalLocked(context, PreemptCommand,
        cutoffFence, activeFence, queuedFence);
    KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
    KeReleaseSpinLockFromDpcLevel(&context->PagingLock);
    return STATUS_SUCCESS;
  }
  context->PreemptBeganMs = (ULONG)(KeQueryInterruptTime() / 10000ull);
  context->PreemptBeganFence = PreemptCommand->PreemptionFenceId;
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceBeginLocked(context, PreemptCommand->PreemptionFenceId,
      cutoffFence, activeFence, queuedFence);
#endif
  AdmissionCpuQueueReleaseContextsLocked(context);
  context->CpuQueueHead = context->CpuQueueCount = 0u;
  /* The preemption report completes it, or Windows repeats its job. */
  context->GdiLostFence = 0u;
  if (activeFence == 0u && queuedFence != 0u && context->DispatchedFence == queuedFence)
    context->DispatchedFence = 0u;
  AdmissionPagingUpdateIdleLocked(context);
  if (queuedFence != 0u &&
      (!AdmissionRenderPacketDiscardQueued(
           &context->RenderPacket, cutoffFence) ||
       queuedContext == NULL ||
       queuedContext->Object.FenceOutstanding != queuedFence ||
       !AdmissionBackendImageReleaseSubmission(
           &context->BackendImage, queuedFence))) {
    InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
  } else if (queuedContext != NULL) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    AdmissionGpuvaG3PrivatePreempt(queuedContext,queuedFence);
#endif
    AdmissionContextRetireFence(queuedContext, queuedFence);
  }
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* Phase 5a: pending submissions were never started; VidSch resubmits. */
  AdmissionG4PendingDropLocked(context, TRUE);
#endif
  notifyNow = AppleAgxSchedulerPreemptionPhase(&context->Scheduler) ==
                  AppleAgxPreemptionReadyToNotify && context->DispatchedFence == 0u &&
      (InterlockedCompareExchange(&context->PagingPending, 0, 0) == 0 ||
       InterlockedCompareExchange(&context->PagingDpcPending, 0, 0) != 0 ||
       InterlockedCompareExchange(&context->PagingDpcsActive, 0, 0) != 0);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceDecideLocked(context, notifyNow);
#endif
  KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
  KeReleaseSpinLockFromDpcLevel(&context->PagingLock);
  if (notifyNow && !AdmissionSchedulerTryNotifyPreemption(context, 0u))
    InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  AdmissionPreemptTraceExit(context, PreemptCommand->PreemptionFenceId);
#endif
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryDependentEngineGroup(
    HANDLE Adapter, DXGKARG_QUERYDEPENDENTENGINEGROUP *DependentGroup) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  PAGED_CODE();
  if (context == NULL || DependentGroup == NULL ||
      DependentGroup->NodeOrdinal > context->LiveAdditivePaging ||
      DependentGroup->EngineOrdinal != ADMISSION_SCHEDULER_ENGINE ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_INVALID_PARAMETER;
  DependentGroup->DependentNodeOrdinalMask = context->LiveAdditivePaging ? 3ULL : 1ULL;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryEngineStatus(
    HANDLE Adapter, DXGKARG_QUERYENGINESTATUS *EngineStatus) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  PAGED_CODE();
  if (context == NULL || EngineStatus == NULL ||
      EngineStatus->NodeOrdinal > context->LiveAdditivePaging ||
      EngineStatus->EngineOrdinal != ADMISSION_SCHEDULER_ENGINE ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_INVALID_PARAMETER;
  EngineStatus->EngineStatus.Value = 0u;
  EngineStatus->EngineStatus.Responsive =
      AdmissionPlatformRuntimeResponsive(context)
          ? 1u
          : 0u;
  return STATUS_SUCCESS;
}

/* G4-r3 (EXP1296 0x116): no host operation stops a running AGX job. The
 * retained firmware ends hung or faulting work itself (Timeout/Fault event,
 * halt) and drops it when resumed (Asahi gpu.rs handle_timeout, recover), and
 * no reset path restarts a stopped firmware (whether that works in the same
 * boot was never tested: EXP589 was built and never run; the mechanism is
 * AdmissionPlatformRuntimeRestart, drill-only until hardware stage H1 of
 * TDR-FIRMWARE-RESTART-RECOVERY.md). So the reset waits, bounded, for the
 * firmware to end the active job through the ordinary completion path; that
 * end is the proof that the GPU no longer accesses the job's memory, and the
 * job's fence becomes LastAbortedFenceId (Microsoft: TDR in Windows 8 and
 * later, packet completed before the engine reset). The owning context is
 * faulted first; dispatch stays frozen (SchedulerFaulted) until the reset
 * succeeds. */
static NTSTATUS AdmissionResetQuiesceActive(ADMISSION_CONTEXT *Context,
                                            ULONG *Unsubmitted) {
  ULONG fence, kicked;
  NTSTATUS status;
  KIRQL oldIrql;
  *Unsubmitted = 0u;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  /* rc102: a successor kicked behind the active job (or left running
   * after the active job was reported) is with the firmware too. */
  kicked = AppleAgxSchedulerKickedFence(&Context->Scheduler);
  if (AdmissionRenderPacketState(&Context->RenderPacket) !=
          AdmissionRenderPacketActive && kicked == 0u) {
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    return STATUS_SUCCESS;
  }
  fence = AdmissionRenderPacketState(&Context->RenderPacket) ==
          AdmissionRenderPacketActive
      ? Context->RenderPacket.Description.Fence : kicked;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (AdmissionRenderPacketState(&Context->RenderPacket) ==
      AdmissionRenderPacketActive) {
    ADMISSION_RENDER_CONTEXT *owner = (ADMISSION_RENDER_CONTEXT *)(ULONG_PTR)
        Context->RenderPacket.Description.ContextToken;
    if (owner != NULL && owner->Object.FenceOutstanding == fence)
      owner->GpuvaG3Poisoned = TRUE;
  }
  if (kicked != 0u && Context->G4PendingCount != 0u &&
      Context->G4Pending[Context->G4PendingHead].Fence == kicked &&
      Context->G4Pending[Context->G4PendingHead].Context != NULL)
    Context->G4Pending[Context->G4PendingHead].Context->GpuvaG3Poisoned = TRUE;
#endif
  InterlockedCompareExchange(&Context->SchedulerFaulted, 0x10000L | __LINE__, 0);
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  status = AdmissionPlatformRuntimeQuiesceActive(
      Context, fence, ADMISSION_RESET_QUIESCE_TIMEOUT_MS, &Context->GpuReset);
  /* rc102 (EXP2039): the active job never reached the firmware. */
  if (NT_SUCCESS(status) &&
      Context->GpuReset.Quiesce == (ULONG)AdmissionGpuResetQuiesceUnsubmitted)
    *Unsubmitted = fence;
  return status;
}

/* Lock-bearing code stays in .text even when the PASSIVE wrapper is pageable.
 * noinline prevents optimization from moving these sections back into PAGE. */
static __declspec(noinline) NTSTATUS AdmissionResetEngineInternal(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  APPLE_AGX_U32 lastAborted = 0u;
  ADMISSION_RENDER_CONTEXT *packetContext = NULL;
  ADMISSION_RENDER_PACKET_STATE packetState;
  APPLE_AGX_U32 packetFence = 0u;
  ULONG unsubmitted = 0u;
  ADMISSION_RENDER_CONTEXT *unsubmittedContext = NULL;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  APPLE_AGX_U32 kickedAborted = 0u;
#endif
  BOOLEAN reset;
  KIRQL oldIrql;

  if (context != NULL)
    context->GpuReset.Stage = AdmissionGpuResetStageValidate;
  if (context == NULL || ResetEngine == NULL ||
      ResetEngine->NodeOrdinal > context->LiveAdditivePaging ||
      ResetEngine->EngineOrdinal != ADMISSION_SCHEDULER_ENGINE ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0)
    return STATUS_INVALID_PARAMETER;
  if (ResetEngine->NodeOrdinal == 1u) {
    KeAcquireSpinLock(&context->PagingLock, &oldIrql);
    if (context->PagingActiveNode == 1u &&
        (InterlockedCompareExchange(&context->PagingPending, 0, 0) != 0 ||
         InterlockedCompareExchange(&context->PagingWorkersActive, 0, 0) != 0 ||
         InterlockedCompareExchange(&context->PagingDpcsActive, 0, 0) != 0)) {
      KeReleaseSpinLock(&context->PagingLock, oldIrql);
      return STATUS_DEVICE_BUSY;
    }
    KeAcquireSpinLockAtDpcLevel(&context->SchedulerLock);
    reset = AppleAgxSchedulerResetEngine(&context->PagingScheduler, 0u, 0u,
                                         &lastAborted) ? TRUE : FALSE;
    if (reset) {
      context->PagingNodeHead = context->PagingNodeCount = context->PagingNodeDispatchedFence = 0u;
      AdmissionPagingUpdateIdleLocked(context);
    }
    KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
    KeReleaseSpinLock(&context->PagingLock, oldIrql);
    ResetEngine->LastAbortedFenceId = lastAborted;
    return reset ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
  }
  context->GpuReset.Stage = AdmissionGpuResetStageQuiesce;
  if (!NT_SUCCESS(AdmissionResetQuiesceActive(context, &unsubmitted)))
    return STATUS_DEVICE_HARDWARE_ERROR;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* rc102: the unsubmitted job's graph job ends unrun and its scene was
   * never touched by the GPU, so the private reset need not quarantine it. */
  if (unsubmitted != 0u) AdmissionGpuvaG3AbortJob(context, unsubmitted);
  /* rc102 (EXP2045): so does a kicked successor whose SubmitSuccessor was
   * refused (BeginSuccessorJob had joined it to the running job's lease
   * and started its scene; nothing handed it to the firmware). */
  {
    ULONG unheld = AdmissionPlatformRuntimeUnheldKicked(context);
    if (unheld != 0u) AdmissionGpuvaG3AbortJob(context, unheld);
  }
#endif
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  {
    BOOLEAN privateReset;
    context->GpuReset.Stage = AdmissionGpuResetStagePrivate;
    privateReset = AdmissionGpuvaG3PrivateReset(context);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    AdmissionDwmFrameRecordPrivateReset(context, privateReset);
#endif
    if (!privateReset) return STATUS_DEVICE_HARDWARE_ERROR;
  }
#endif
  context->GpuReset.Stage = AdmissionGpuResetStagePaging;
  KeAcquireSpinLock(&context->PagingLock, &oldIrql);
  if (InterlockedCompareExchange(&context->PagingPending, 0, 0) != 0 ||
      InterlockedCompareExchange(&context->PagingWorkersActive, 0, 0) != 0 ||
      InterlockedCompareExchange(&context->PagingDpcsActive, 0, 0) != 0) {
    KeReleaseSpinLock(&context->PagingLock, oldIrql);
    return STATUS_DEVICE_BUSY;
  }
  KeAcquireSpinLockAtDpcLevel(&context->SchedulerLock);
  packetState = AdmissionRenderPacketState(&context->RenderPacket);
  context->GpuReset.Stage = AdmissionGpuResetStagePacketActive;
  /* rc102 (EXP2039): the quiescence proved that the active job never
   * reached the firmware (its backend submit failed): its packet ends here
   * and the engine reset aborts its fence (LastAbortedFenceId); it is not
   * resubmitted (its context is faulted, its submit may fail again). */
  if (packetState == AdmissionRenderPacketActive && unsubmitted != 0u &&
      context->RenderPacket.Description.Fence == unsubmitted &&
      AppleAgxSchedulerActiveFence(&context->Scheduler, 0u, 0u) == unsubmitted) {
    unsubmittedContext = (ADMISSION_RENDER_CONTEXT *)(ULONG_PTR)
        context->RenderPacket.Description.ContextToken;
    context->GpuReset.Stage = AdmissionGpuResetStageBackendRelease;
    if (!AdmissionBackendImageReleaseSubmission(&context->BackendImage,
                                               unsubmitted) ||
        !AdmissionRenderPacketReset(&context->RenderPacket, unsubmitted, 1u)) {
      InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
      KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
      KeReleaseSpinLock(&context->PagingLock, oldIrql);
      return STATUS_INVALID_DEVICE_STATE;
    }
    packetState = AdmissionRenderPacketState(&context->RenderPacket);
  }
  if (packetState == AdmissionRenderPacketActive) {
    /* Activated after the quiescence proof above: nothing proves its end. */
    InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
    KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
    KeReleaseSpinLock(&context->PagingLock, oldIrql);
    return STATUS_DEVICE_HARDWARE_ERROR;
  }
  if (packetState == AdmissionRenderPacketQueued) {
    packetFence = context->RenderPacket.Description.Fence;
    packetContext = (ADMISSION_RENDER_CONTEXT *)(ULONG_PTR)
        context->RenderPacket.Description.ContextToken;
    context->GpuReset.Stage = AdmissionGpuResetStagePacketReset;
    if (!AdmissionRenderPacketReset(
            &context->RenderPacket, packetFence, 0u)) {
      KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
      KeReleaseSpinLock(&context->PagingLock, oldIrql);
      return STATUS_INVALID_DEVICE_STATE;
    }
    context->GpuReset.Stage = AdmissionGpuResetStageBackendRelease;
    if (!AdmissionBackendImageReleaseSubmission(
            &context->BackendImage, packetFence)) {
      InterlockedCompareExchange(&context->SchedulerFaulted, 0x10000L | __LINE__, 0);
      KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
      KeReleaseSpinLock(&context->PagingLock, oldIrql);
      return STATUS_INVALID_DEVICE_STATE;
    }
  }
  context->GpuReset.Stage = AdmissionGpuResetStageScheduler;
  /* rc102: a kicked fence still not adopted (the backend never handed it
   * to the firmware, or the quiescence proved its end without one) is
   * aborted with the engine: newest, never resubmitted. */
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  kickedAborted = AppleAgxSchedulerKickedFence(&context->Scheduler);
#endif
  reset = AppleAgxSchedulerResetEngine(
              &context->Scheduler, ResetEngine->NodeOrdinal,
              ResetEngine->EngineOrdinal, &lastAborted)
              ? TRUE
              : FALSE;
  if (reset) {
    /* Nothing may remain queued once the reset returns (DxgkDdiResetEngine).
     * VidSch resubmits these packets with their data: paging packets with
     * their original fences, which the scheduler reset kept resubmittable,
     * and renders with new fences, so a never-started render keeps its
     * private scene as after a preemption (EXP1303: a cancelled scene made
     * that resubmission fail). */
    AdmissionCpuQueueReleaseContextsLocked(context);
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    if (kickedAborted != 0u) AdmissionG4PendingAbortKickedLocked(context);
    AdmissionG4PendingDropLocked(context, TRUE);
#endif
    context->CpuQueueHead = context->CpuQueueCount = context->DispatchedFence = 0u;
    context->GdiLostFence = 0u; /* aborted with the engine */
    InterlockedExchange(&context->GdiLostReporting, 0);
    InterlockedExchange(&context->RenderDpcFence, 0);
    AdmissionPagingUpdateIdleLocked(context);
  }
  KeReleaseSpinLockFromDpcLevel(&context->SchedulerLock);
  KeReleaseSpinLock(&context->PagingLock, oldIrql);
  if (!reset)
    return STATUS_INVALID_DEVICE_STATE;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (kickedAborted != 0u) AdmissionGpuvaG3AbortJob(context, kickedAborted);
#endif
  if (unsubmittedContext != NULL &&
      unsubmittedContext->Object.FenceOutstanding == unsubmitted) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    AdmissionGpuvaG3PrivateCancel(unsubmittedContext, unsubmitted, FALSE);
#endif
    KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
    AdmissionContextRetireFence(unsubmittedContext, unsubmitted);
    KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
  }
  ResetEngine->LastAbortedFenceId = lastAborted;
  if (packetContext != NULL &&
      packetContext->Object.FenceOutstanding == packetFence) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    AdmissionGpuvaG3PrivatePreempt(packetContext, packetFence);
#endif
    KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
    AdmissionContextRetireFence(packetContext, packetFence);
    KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
  }
  InterlockedExchange(&context->SchedulerFaulted, 0);
  context->GpuReset.Stage = AdmissionGpuResetStageComplete;
  return STATUS_SUCCESS;
}

/* G4-r3 (EXP1296): Wom1GpuReset records every reset, the state it found and
 * its result; flushed before a failed adapter reset bugchecks. */
static __declspec(noinline) NTSTATUS AdmissionResetEngineRecorded(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine, ULONG Entry) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  ADMISSION_GPU_RESET_RECEIPT *receipt;
  NTSTATUS status;
  KIRQL oldIrql;
  if (context == NULL)
    return AdmissionResetEngineInternal(Adapter, ResetEngine);
  receipt = &context->GpuReset;
  receipt->Version = ADMISSION_GPU_RESET_RECEIPT_VERSION;
  receipt->Bytes = sizeof(*receipt);
  ++receipt->Resets;
  receipt->Entry = Entry;
  receipt->SchedulerFaulted =
      (ULONG)InterlockedCompareExchange(&context->SchedulerFaulted, 0, 0);
  KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
  receipt->PacketState =
      (ULONG)AdmissionRenderPacketState(&context->RenderPacket);
  receipt->PacketFence = context->RenderPacket.Description.Fence;
  receipt->ContextToken = context->RenderPacket.Description.ContextToken;
  receipt->ActiveFence = context->Scheduler.ActiveFence;
  receipt->CompletedFence = context->Scheduler.CompletedFence;
  receipt->LastSubmittedFence = context->Scheduler.LastSubmittedFence;
  receipt->PreemptionPhase = (ULONG)context->Scheduler.PreemptionPhase;
  KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
  receipt->Quiesce = (ULONG)AdmissionGpuResetQuiesceNone;
  receipt->WaitMs = 0u;
  receipt->Stage = AdmissionGpuResetStageNone;
  receipt->ReservedV3 = 0u;
  RtlZeroMemory(&receipt->RetirementBefore, sizeof(receipt->RetirementBefore));
  RtlZeroMemory(&receipt->RetirementAfter, sizeof(receipt->RetirementAfter));
  /* v5: the class belongs to this attempt; Restart is not a reset's. */
  receipt->FailureClass = ADMISSION_GPU_RESET_CLASS_NONE;
  receipt->HaltCount = receipt->RtkitCrashed = 0u;
  receipt->MailboxValid = receipt->InboxControl = receipt->OutboxControl = 0u;
  receipt->EntryMs = receipt->JobAgeMs = 0u;
  receipt->PollAgeMs = MAXULONG;
  AdmissionPlatformRuntimeResetState(context, receipt);
  status = AdmissionResetEngineInternal(Adapter, ResetEngine);
  receipt->Status = (ULONG)status;
  /* TDR-3H-R1: a host-halt resume at ResetFromTimeout entry is classified
   * by the adapter reset that follows it; all-zero (switch off) stays. */
  receipt->HaltRecover.Outcome = AdmissionTdrHaltRecoverOutcome(
      &receipt->HaltRecover, Entry, NT_SUCCESS(status) ? 1u : 0u);
  receipt->LastAbortedFence =
      NT_SUCCESS(status) ? ResetEngine->LastAbortedFenceId : 0u;
  if (NT_SUCCESS(status))
    ++receipt->Succeeded;
  {
    ADMISSION_GPU_RESET_ENTRY *entry = &receipt->History[
        (receipt->Resets - 1u) % ADMISSION_GPU_RESET_HISTORY];
    receipt->HistoryStage[(receipt->Resets - 1u) % ADMISSION_GPU_RESET_HISTORY] =
        receipt->Stage;
    entry->EntryMs = receipt->EntryMs;
    entry->Entry = Entry;
    entry->Status = receipt->Status;
    entry->Quiesce = receipt->Quiesce;
    entry->WaitMs = receipt->WaitMs;
    entry->PacketState = receipt->PacketState;
    entry->PacketFence = receipt->PacketFence;
    entry->LastAbortedFence = receipt->LastAbortedFence;
    entry->SchedulerFaulted = receipt->SchedulerFaulted;
    entry->JobAgeMs = receipt->JobAgeMs;
    entry->PollAgeMs = receipt->PollAgeMs;
    entry->FirmwareRecoveries = receipt->FirmwareRecoveries;
    if (receipt->HistoryCount < ADMISSION_GPU_RESET_HISTORY)
      ++receipt->HistoryCount;
  }
  AdmissionRecordGpuReset(context);
  return status;
}

static NTSTATUS AdmissionResetEngineEntry(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine, ULONG Entry) {
  DXGKARG_RESETENGINE local;
  NTSTATUS status;
  if (ResetEngine == NULL)
    return STATUS_INVALID_PARAMETER;
  local = *ResetEngine;
  status = AdmissionResetEngineRecorded(Adapter, &local, Entry);
  if (NT_SUCCESS(status))
    ResetEngine->LastAbortedFenceId = local.LastAbortedFenceId;
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiResetEngine(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine) {
  PAGED_CODE();
  return AdmissionResetEngineEntry(Adapter, ResetEngine,
                                   ADMISSION_GPU_RESET_ENGINE);
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiResetFromTimeout(HANDLE Adapter) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  DXGKARG_RESETENGINE reset;
  NTSTATUS status;
  if (context == NULL)
    return STATUS_INVALID_PARAMETER;
  /* TDR-H0: the opt-in (Wom1TdrHaltObserve = 1) halt observation runs
   * before anything below and leaves it unchanged; off, it returns at once.
   * Its record reaches Wom1GpuReset with the reset's own write. */
  AdmissionPlatformRuntimeTdrHaltObserve(context, &context->GpuReset.HaltObserve);
  RtlZeroMemory(&reset, sizeof(reset));
  if (context->LiveAdditivePaging) InterlockedExchange(&context->PagingAdapterResetting, 1);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  AdmissionDwmFrameRecordTdr(context, STATUS_PENDING, FALSE);
#endif
  /* Adapter-wide reset quiesces the software source; DCP/scanout reserve
   * remain owned by the retained display layer. Restart resumes that phase. */
  status = AdmissionScanoutSetTimelinePaused(context, TRUE);
  if (NT_SUCCESS(status))
    status = AdmissionResetEngineEntry(context, &reset,
                                       ADMISSION_GPU_RESET_ADAPTER);
  if (NT_SUCCESS(status) && context->LiveAdditivePaging) {
    reset.NodeOrdinal = 1u;
    status = AdmissionResetEngineEntry(context, &reset, ADMISSION_GPU_RESET_ADAPTER);
  }
  if (NT_SUCCESS(status)) {
    KIRQL oldIrql;
    /* Microsoft (TDR in Windows 8 and later): an adapter-wide reset advances
     * the last completed fence to the last submitted fence at the reset. */
    KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
    context->Scheduler.CompletedFence = context->Scheduler.LastSubmittedFence;
    context->Scheduler.LastAbortedFence = 0u;
    if (context->LiveAdditivePaging) {
      context->PagingScheduler.CompletedFence = context->PagingScheduler.LastSubmittedFence;
      context->PagingScheduler.LastAbortedFence = 0u;
    }
    KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
    AdmissionPagingDiscardUnsubmitted(context, FALSE);
    InterlockedExchange(&context->PagingAdapterResetting, 0);
  }
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  AdmissionDwmFrameRecordTdr(context, status, TRUE);
#endif
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiRestartFromTimeout(HANDLE Adapter) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  if (context == NULL ||
      InterlockedCompareExchange(&context->SchedulerInitialized, 0, 0) == 0 ||
      InterlockedCompareExchange(&context->SchedulerFaulted, 0, 0) != 0)
    return STATUS_DEVICE_NOT_READY;
  AdmissionPagingDiscardUnsubmitted(context, TRUE);
  AdmissionRecordPagingDiscard(context);
  return AdmissionScanoutSetTimelinePaused(context, FALSE);
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCollectDbgInfo(
    HANDLE Adapter, const DXGKARG_COLLECTDBGINFO *CollectDbgInfo) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  ADMISSION_SCHEDULER_DEBUG_SNAPSHOT snapshot;
  KIRQL oldIrql;

  if (context == NULL || CollectDbgInfo == NULL ||
      (CollectDbgInfo->BufferSize != 0u && CollectDbgInfo->pBuffer == NULL))
    return STATUS_INVALID_PARAMETER;
  if (CollectDbgInfo->BufferSize == 0u)
    return STATUS_SUCCESS;
  RtlZeroMemory(CollectDbgInfo->pBuffer, CollectDbgInfo->BufferSize);
  /* A buffer that held version 1 keeps receiving its prefix. */
  if (CollectDbgInfo->BufferSize < ADMISSION_SCHEDULER_DEBUG_V1_SIZE)
    return STATUS_BUFFER_TOO_SMALL;
  RtlZeroMemory(&snapshot, sizeof(snapshot));
  snapshot.Version = ADMISSION_SCHEDULER_DEBUG_VERSION;
  snapshot.Size = sizeof(snapshot);
  KeAcquireSpinLock(&context->SchedulerLock, &oldIrql);
  snapshot.CompletedFence = context->Scheduler.CompletedFence;
  snapshot.LastSubmittedFence = context->Scheduler.LastSubmittedFence;
  snapshot.ActiveFence = context->Scheduler.ActiveFence;
  snapshot.PreemptionPhase = context->Scheduler.PreemptionPhase;
  snapshot.ContextCount = context->Scheduler.ContextCount;
  snapshot.RenderPacketState =
      (ULONG)AdmissionRenderPacketState(&context->RenderPacket);
  snapshot.RenderPacketFence = context->RenderPacket.Description.Fence;
  KeReleaseSpinLock(&context->SchedulerLock, oldIrql);
  snapshot.SchedulerFaultedCode =
      (ULONG)InterlockedCompareExchange(&context->SchedulerFaulted, 0, 0);
  snapshot.PlatformState = AdmissionPlatformRuntimeDebugState(context);
  snapshot.Resets = context->GpuReset.Resets;
  snapshot.ResetsSucceeded = context->GpuReset.Succeeded;
  if (snapshot.SchedulerFaultedCode != 0u)
    snapshot.Flags |= ADMISSION_SCHEDULER_DEBUG_FAULTED;
  if (InterlockedCompareExchange(&context->PagingPending, 0, 0) != 0)
    snapshot.Flags |= ADMISSION_SCHEDULER_DEBUG_PAGING_PENDING;
  RtlCopyMemory(CollectDbgInfo->pBuffer, &snapshot,
                CollectDbgInfo->BufferSize < sizeof(snapshot)
                    ? CollectDbgInfo->BufferSize : sizeof(snapshot));
  if (CollectDbgInfo->pExtension != NULL) {
    RtlZeroMemory(CollectDbgInfo->pExtension,
                  sizeof(*CollectDbgInfo->pExtension));
    CollectDbgInfo->pExtension->CurrentDmaBufferOffset = 0u;
  }
  return STATUS_SUCCESS;
}
