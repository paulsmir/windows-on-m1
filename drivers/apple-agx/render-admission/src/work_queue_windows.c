#include "render_admission.h"
#include "render_preempt_trace.h"

_Use_decl_annotations_ NTSTATUS AdmissionCpuQueueSubmit(
    ADMISSION_CONTEXT *Context, const DXGKARG_SUBMITCOMMAND *Args,
    ULONG Kind, const VOID *Data, UINT Bytes) {
  ADMISSION_CPU_PACKET *packet;
  APPLE_AGX_SCHEDULER *scheduler;
  ADMISSION_CPU_PACKET *queue;
  ULONG *head, *count, node;
  ADMISSION_RENDER_CONTEXT *presentContext = NULL;
  ADMISSION_PRESENT_BLT_COMMAND presentCommand;
  KIRQL oldIrql;
  BOOLEAN queued, preempted, paging, gdi;
  if (Context == NULL || Args == NULL ||
      (Kind == ADMISSION_CPU_PACKET_NOP ? (Data != NULL || Bytes != 0u)
       : Kind == ADMISSION_CPU_PACKET_GDI
           ? Bytes != (Data != NULL ? sizeof(ADMISSION_GDI_SUBMISSION) : 0u)
           : (Data == NULL || Bytes == 0u)) ||
      (Kind != ADMISSION_CPU_PACKET_PAGING && Kind != ADMISSION_CPU_PACKET_PRESENT &&
       Kind != ADMISSION_CPU_PACKET_NOP && Kind != ADMISSION_CPU_PACKET_GDI) ||
      (Kind == ADMISSION_CPU_PACKET_PRESENT && Bytes > ADMISSION_PRESENT_BLT_DMA_MAX) ||
      (Kind == ADMISSION_CPU_PACKET_PAGING && Bytes % sizeof(ADMISSION_PAGING_RECORD) != 0u) ||
      Bytes > sizeof(Context->CpuQueue[0].Data) || Context->PagingWorkItem == NULL)
    return STATUS_INVALID_PARAMETER;
  if (Kind == ADMISSION_CPU_PACKET_PRESENT &&
      Bytes >= sizeof(presentCommand)) {
    RtlCopyMemory(&presentCommand, Data, sizeof(presentCommand));
    if (presentCommand.Magic == ADMISSION_PRESENT_BLT_MAGIC &&
        presentCommand.Version == ADMISSION_PRESENT_BLT_GPUVA_VERSION) {
      presentContext = (ADMISSION_RENDER_CONTEXT *)Args->hContext;
      if (presentContext == NULL ||
          presentCommand.ContextToken != (ULONGLONG)(ULONG_PTR)presentContext)
        return STATUS_INVALID_PARAMETER;
    }
  }
  node = Kind == ADMISSION_CPU_PACKET_PAGING && Context->LiveAdditivePaging ? 1u : 0u;
  if (Args->NodeOrdinal != node) return STATUS_INVALID_PARAMETER;
  scheduler = node ? &Context->PagingScheduler : &Context->Scheduler;
  queue = node ? Context->PagingNodeQueue : Context->CpuQueue;
  head = node ? &Context->PagingNodeHead : &Context->CpuQueueHead;
  count = node ? &Context->PagingNodeCount : &Context->CpuQueueCount;
  KeAcquireSpinLock(&Context->PagingLock, &oldIrql);
  KeAcquireSpinLockAtDpcLevel(&Context->SchedulerLock);
  queued = preempted = FALSE;
  paging = Kind == ADMISSION_CPU_PACKET_PAGING ? TRUE : FALSE;
  gdi = Kind == ADMISSION_CPU_PACKET_GDI ? TRUE : FALSE;
  /* RC59 (EXP1969/1976/1978/1980 dumps): dxgmms2 submits system paging
   * packets with allow-failure clear, so any refusal here becomes 0x119/2
   * (VidSchiSubmitPagingCommand -> VidSchiSendToExecutionQueue). A frozen
   * (SchedulerFaulted) scheduler therefore still accepts a valid paging
   * packet: it is held, never dispatched (AdmissionDispatchQueuedWork stops
   * while faulted), and the engine reset that dxgkrnl's TDR issues for the
   * unfinished fence retires the queue and keeps the fence resubmittable.
   * A GDI submission has the same rule (render_gdi_job.h).
   * Present/NOP refusals stay fallible device errors. */
  if (InterlockedCompareExchange(&Context->PagingStopping, 0, 0) == 0 &&
      (paging || gdi ||
       InterlockedCompareExchange(&Context->SchedulerFaulted, 0, 0) == 0) &&
      (presentContext == NULL || presentContext->Object.FenceOutstanding == 0u) &&
      *count < APPLE_AGX_SCHEDULER_QUEUE_CAPACITY) {
    if (paging && Args->Flags.Resubmission)
      queued = AppleAgxSchedulerQueueResubmittedPagingFence(
          scheduler, 0u, 0u, Args->SubmissionFenceId);
    if (!queued)
      queued = AppleAgxSchedulerQueueFence(scheduler, 0u, 0u,
                                           Args->SubmissionFenceId);
    /* An unclaimed boundary preemption refuses admission; the packet joins
     * that preemption instead and Windows resubmits it after DMA_PREEMPTED. */
    if (!queued && paging)
      preempted = AppleAgxSchedulerAdmitPagingFenceAsPreempted(
          scheduler, 0u, 0u, Args->SubmissionFenceId,
          Args->Flags.Resubmission ? TRUE : FALSE);
    /* Windows repeats a render under a new fence: always a new entry. */
    if (!queued && gdi)
      preempted = AppleAgxSchedulerAdmitPagingFenceAsPreempted(
          scheduler, 0u, 0u, Args->SubmissionFenceId, FALSE);
  }
  if (gdi && preempted)
    InterlockedIncrement(&Context->GdiJobs[AdmissionGdiJobDeferred]);
  if (gdi && !queued && !preempted) {
    /* The last resort, not expected: the fence ends with the one before it,
     * or at once. Windows took it for submitted and waits for its own
     * completion interrupt: AdmissionSchedulerEndLostFence sends it. */
    if (AppleAgxSchedulerRejectFence(scheduler, 0u, 0u,
                                     Args->SubmissionFenceId))
      Context->GdiLostFence = Args->SubmissionFenceId;
    InterlockedIncrement(&Context->GdiJobs[AdmissionGdiJobLost]);
    InterlockedExchange(&Context->GdiJobs[AdmissionGdiJobLostWhy],
                        ADMISSION_GDI_LOST_QUEUE);
    KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
    KeReleaseSpinLock(&Context->PagingLock, oldIrql);
    AdmissionSchedulerEndLostFence(Context);
    return STATUS_SUCCESS;
  }
  if (preempted) {
    /* No packet is stored: its records stay unsubmitted (R161 quiescence)
     * until the resubmission queues them. */
    KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
    KeReleaseSpinLock(&Context->PagingLock, oldIrql);
    return STATUS_SUCCESS;
  }
  if (!queued) {
    KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
    KeReleaseSpinLock(&Context->PagingLock, oldIrql);
    return STATUS_DEVICE_BUSY;
  }
  packet = &queue[(*head + *count) %
      APPLE_AGX_SCHEDULER_QUEUE_CAPACITY];
  packet->Fence = Args->SubmissionFenceId;
  packet->SubmitQpc = KeQueryPerformanceCounter(NULL).QuadPart;
  packet->Kind = Kind;
  packet->Bytes = Bytes;
  packet->PresentContext = presentContext;
  if (presentContext != NULL)
    presentContext->Object.FenceOutstanding = Args->SubmissionFenceId;
  if (Bytes != 0u) RtlCopyMemory(&packet->Data, Data, Bytes);
  ++*count;
  if (Kind == ADMISSION_CPU_PACKET_PAGING) {
    LONG records = 0;
    LONG before, after;
    UINT i;
    /* A record an adapter reset already wrote off is not counted again. */
    for (i = 0u; i < Bytes / sizeof(ADMISSION_PAGING_RECORD); ++i) {
      ULONGLONG seq = packet->Data.Paging[i].Seq;
      if (seq == 0ULL || seq > Context->PagingDiscardedSeq) ++records;
    }
    do {
      before = Context->PagingRecordsUnsubmitted;
      after = before > records ? before - records : 0;
    } while (InterlockedCompareExchange(&Context->PagingRecordsUnsubmitted,
                                        after, before) != before);
  }
  KeClearEvent(&Context->PagingIdle);
  KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
  KeReleaseSpinLock(&Context->PagingLock, oldIrql);
  AdmissionDispatchQueuedWork(Context);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ void AdmissionDispatchQueuedWork(ADMISSION_CONTEXT *Context) {
  ADMISSION_CPU_PACKET *packet;
  KIRQL oldIrql;
  ULONG fence, attempt = 0u;
  BOOLEAN cpu = FALSE, render = FALSE;
  ULONG node = 0u;
  APPLE_AGX_SCHEDULER *scheduler;
  ADMISSION_CPU_PACKET *queue;
  ULONG *head, *count, *dispatched;
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  /* P1 receipt only (render_preempt_trace.h v2): this pass's decision. */
  ULONG traceOutcome, traceReserved;
  ULONGLONG traceQpc;
  BOOLEAN submitted;
#endif
  if (Context == NULL || !Context->Started ||
      InterlockedCompareExchange(&Context->SchedulerInitialized, 0, 0) == 0 ||
      InterlockedCompareExchange(&Context->SchedulerFaulted, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->PagingAdapterResetting, 0, 0) != 0)
    return;
Retry:
  cpu = render = FALSE;
  KeAcquireSpinLock(&Context->PagingLock, &oldIrql);
  KeAcquireSpinLockAtDpcLevel(&Context->SchedulerLock);
  /* One CPU slot owns records/present storage until worker and DPC retire.
   * Node1 can retire paging while node0 GPU work remains active. */
  node = Context->LiveAdditivePaging && Context->PagingNodeCount != 0u &&
      InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0 &&
      InterlockedCompareExchange(&Context->PagingWorkersActive, 0, 0) == 0 ? 1u : 0u;
  scheduler = node ? &Context->PagingScheduler : &Context->Scheduler;
  queue = node ? Context->PagingNodeQueue : Context->CpuQueue;
  head = node ? &Context->PagingNodeHead : &Context->CpuQueueHead;
  count = node ? &Context->PagingNodeCount : &Context->CpuQueueCount;
  dispatched = node ? &Context->PagingNodeDispatchedFence : &Context->DispatchedFence;
  fence = AppleAgxSchedulerQueuedFence(scheduler, 0u, 0u);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  /* The first failing predicate of the condition below, in its order. */
  traceReserved = *dispatched;
  traceOutcome = fence == 0u ? ADMISSION_PREEMPT_DISPATCH_EMPTY
      : *dispatched != 0u ? ADMISSION_PREEMPT_DISPATCH_RESERVED
      : InterlockedCompareExchange(&Context->PagingPending, 0, 0) != 0 &&
            Context->PagingActiveNode == node
          ? ADMISSION_PREEMPT_DISPATCH_PAGING
      : AppleAgxSchedulerActiveFence(scheduler, 0u, 0u) != 0u
          ? ADMISSION_PREEMPT_DISPATCH_ACTIVE
      : AppleAgxSchedulerDispatchBlocked(scheduler)
          ? ADMISSION_PREEMPT_DISPATCH_PHASE
          : ADMISSION_PREEMPT_DISPATCH_HEAD;
#endif
  if (fence != 0u && *dispatched == 0u &&
      (node != 0u || Context->GdiLostReporting == 0) &&
      (InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0 ||
       Context->PagingActiveNode != node) &&
      AppleAgxSchedulerActiveFence(scheduler, 0u, 0u) == 0u &&
      !AppleAgxSchedulerDispatchBlocked(scheduler)) {
    packet = *count != 0u ? &queue[*head] : NULL;
    if (packet != NULL && packet->Fence == fence &&
        InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0 &&
        InterlockedCompareExchange(&Context->PagingWorkersActive, 0, 0) == 0 &&
        InterlockedCompareExchange(&Context->PagingDpcsActive, 0, 0) == 0 &&
        AppleAgxSchedulerActivateFence(scheduler, 0u, 0u, fence)) {
      Context->PagingRecordCount = 0u;
      Context->PresentCopyBytes = 0u;
      Context->PresentCopyContext = NULL;
      Context->GdiCpuBytes = 0u;
      if (packet->Kind == ADMISSION_CPU_PACKET_PRESENT) {
        RtlCopyMemory(Context->PresentCopyCommand, packet->Data.Present, packet->Bytes);
        Context->PresentCopyBytes = packet->Bytes;
        Context->PresentCopyContext = packet->PresentContext;
      } else if (packet->Kind == ADMISSION_CPU_PACKET_PAGING) {
        RtlCopyMemory(Context->PagingRecords, packet->Data.Paging, packet->Bytes);
        Context->PagingRecordCount = packet->Bytes / sizeof(ADMISSION_PAGING_RECORD);
      } else if (packet->Kind == ADMISSION_CPU_PACKET_GDI && packet->Bytes != 0u) {
        Context->GdiCpuJob = packet->Data.Gdi;
        Context->GdiCpuBytes = packet->Bytes;
      }
      Context->PagingDispatchQpc = KeQueryPerformanceCounter(NULL).QuadPart;
      if (packet->Kind == ADMISSION_CPU_PACKET_PAGING)
        AdmissionPagingProfileAdd(Context->PagingProfile.QueueToDispatch,
                                  Context->PagingDispatchQpc - packet->SubmitQpc);
      *head = (*head + 1u) % APPLE_AGX_SCHEDULER_QUEUE_CAPACITY;
      --*count;
      Context->PagingActiveNode = node;
      Context->PagingFence = fence;
      Context->PagingCompletionStatus = STATUS_PENDING;
      *dispatched = fence;
      InterlockedExchange(&Context->PagingPending, 1);
      cpu = TRUE;
    } else if (!node && ((AdmissionRenderPacketState(&Context->RenderPacket) == AdmissionRenderPacketQueued &&
                Context->RenderPacket.Description.Fence == fence) ||
               /* Phase 5a: the worker binds a pending head into the empty slot. */
               (AdmissionRenderPacketState(&Context->RenderPacket) == AdmissionRenderPacketEmpty &&
                Context->G4PendingCount != 0u &&
                Context->G4Pending[Context->G4PendingHead].State == AdmissionG4PendingQueued &&
                Context->G4Pending[Context->G4PendingHead].Fence == fence))) {
      Context->DispatchedFence = fence;
      render = TRUE;
    }
  }
  KeReleaseSpinLockFromDpcLevel(&Context->SchedulerLock);
  KeReleaseSpinLock(&Context->PagingLock, oldIrql);
  if (cpu)
    AdmissionPagingQueueActive(Context);
#if defined(ADMISSION_PREEMPT_TRACE_ON)
  traceQpc = AdmissionPreemptTraceNow(Context);
  submitted = render && AdmissionPlatformRuntimeSubmit(Context) ? TRUE : FALSE;
  if (cpu) traceOutcome = ADMISSION_PREEMPT_DISPATCH_CPU;
  else if (render) traceOutcome = ADMISSION_PREEMPT_DISPATCH_RENDER;
  AdmissionPreemptTraceDispatch(Context, traceQpc, fence, traceReserved,
      traceOutcome | (submitted ? ADMISSION_PREEMPT_DISPATCH_SUBMITTED : 0u) |
      (attempt != 0u ? ADMISSION_PREEMPT_DISPATCH_RETRY : 0u) |
      (node != 0u ? ADMISSION_PREEMPT_DISPATCH_NODE1 : 0u));
  if (render && !submitted) {
#else
  if (render && !AdmissionPlatformRuntimeSubmit(Context)) {
#endif
    /* The preceding backend worker may still be returning after completion.
     * Its finished path retries dispatch after releasing WorkScheduled. */
    KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
    if (Context->DispatchedFence == fence)
      Context->DispatchedFence = 0u;
    KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
    /* Close the lost-wakeup window if the preceding worker finished between
     * the rejected enqueue and releasing this dispatch reservation. */
    if (attempt == 0u && AdmissionPlatformRuntimeReady(Context)) {
      attempt = 1u;
      goto Retry;
    }
  }
}

_Use_decl_annotations_ BOOLEAN AdmissionGdiCpuHoldsContext(
    ADMISSION_CONTEXT *Context, const VOID *RenderContext) {
  const ULONGLONG token = (ULONGLONG)(ULONG_PTR)RenderContext;
  BOOLEAN held;
  KIRQL oldIrql;
  ULONG i;
  KeAcquireSpinLock(&Context->SchedulerLock, &oldIrql);
  held = Context->GdiCpuBytes != 0u && Context->GdiCpuJob.ContextToken == token;
  for (i = 0u; !held && i < Context->CpuQueueCount; ++i) {
    const ADMISSION_CPU_PACKET *packet = &Context->CpuQueue[
        (Context->CpuQueueHead + i) % APPLE_AGX_SCHEDULER_QUEUE_CAPACITY];
    held = packet->Kind == ADMISSION_CPU_PACKET_GDI && packet->Bytes != 0u &&
        packet->Data.Gdi.ContextToken == token;
  }
  KeReleaseSpinLock(&Context->SchedulerLock, oldIrql);
  return held;
}

_Use_decl_annotations_ void AdmissionPagingNoteEncoded(ADMISSION_CONTEXT *Context,
                                                       UINT Records) {
  if (Context != NULL && Records != 0u)
    InterlockedExchangeAdd(&Context->PagingRecordsUnsubmitted, (LONG)Records);
}

/* R161: UPDATE_PAGE_TABLE changes the logical mapping when it is built, while
 * FILL/TRANSFER records run later in the paging worker. A CPU copy through the
 * logical mapping is ordered only after every built paging record ran. */
_Use_decl_annotations_ BOOLEAN AdmissionPagingQuiescent(ADMISSION_CONTEXT *Context) {
  BOOLEAN quiescent;
  KIRQL oldIrql;
  KeAcquireSpinLock(&Context->PagingLock, &oldIrql);
  quiescent = Context->PagingRecordsUnsubmitted == 0 &&
      Context->CpuQueueCount == 0u && Context->PagingNodeCount == 0u &&
      InterlockedCompareExchange(&Context->PagingCallbacksActive, 0, 0) == 0 &&
      InterlockedCompareExchange(&Context->PagingPending, 0, 0) == 0 &&
      InterlockedCompareExchange(&Context->PagingWorkersActive, 0, 0) == 0;
  KeReleaseSpinLock(&Context->PagingLock, oldIrql);
  return quiescent;
}

/* An adapter-wide reset (TDR) loses the paging work built before it, and
 * Windows builds evictions in the cleanup before DxgkDdiRestartFromTimeout
 * whose content is already lost; it need not submit either. EXP3273: 909 such
 * records stayed counted, so AdmissionPagingQuiescent was FALSE for the rest
 * of the boot and every CPU copy waited 3 s and was refused (predicate 62).
 * Called at the end of the reset, when Windows runs no other driver call and
 * no paging worker is active (the reset refuses otherwise), and at the
 * restart, when Windows has ended its cleanup. The records are only not
 * waited for: nothing is freed or unmapped here, and the CPU, not the GPU,
 * runs them. If Windows submits one after all, it still runs; a CPU copy
 * waits for it from its submission on, not before. */
_Use_decl_annotations_ void AdmissionPagingDiscardUnsubmitted(
    ADMISSION_CONTEXT *Context, BOOLEAN Restart) {
  ADMISSION_PAGING_DISCARD_RECEIPT *receipt = &Context->PagingDiscard;
  ULONG dropped;
  KIRQL oldIrql;
  KeAcquireSpinLock(&Context->PagingLock, &oldIrql);
  dropped = (ULONG)InterlockedExchange(&Context->PagingRecordsUnsubmitted, 0);
  Context->PagingDiscardedSeq = (ULONGLONG)Context->PagingRecordSeq;
  receipt->Version = 1u;
  receipt->Bytes = sizeof(*receipt);
  if (Restart) {
    ++receipt->Restarts;
    receipt->LastAtRestart = dropped;
  } else {
    ++receipt->Resets;
    receipt->LastAtReset = dropped;
  }
  receipt->Total += dropped;
  receipt->Seq = Context->PagingDiscardedSeq;
  receipt->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  KeReleaseSpinLock(&Context->PagingLock, oldIrql);
}
