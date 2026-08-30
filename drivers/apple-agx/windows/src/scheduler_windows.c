#include "apple_agx_driver.h"

#define APPLE_AGX_SUBMISSION_TAG 'qSxA'
#define APPLE_AGX_ASC_PASSIVE_DRAIN_BUDGET \
  APPLE_AGX_ASC_IRQ_INBOX_USABLE
#define APPLE_AGX_PLATFORM_EVENT_POLL_BUDGET 64u

typedef struct _APPLE_AGX_ASC_POP_CONTEXT {
  APPLE_AGX_ADAPTER *Adapter;
  APPLE_AGX_ASC_MESSAGE Message;
  BOOLEAN Popped;
} APPLE_AGX_ASC_POP_CONTEXT;

static VOID AppleAgxSubmissionWorker(_In_ PDEVICE_OBJECT DeviceObject,
                                     _In_opt_ PVOID Context);

static BOOLEAN AppleAgxPopAscInboxAtInterrupt(PVOID Context) {
  APPLE_AGX_ASC_POP_CONTEXT *pop = (APPLE_AGX_ASC_POP_CONTEXT *)Context;
  if (pop == NULL || pop->Adapter == NULL)
    return FALSE;
  pop->Popped = AppleAgxAscIrqInboxPopSynchronized(
                    &pop->Adapter->PlatformOwner.AscIrqInbox,
                    &pop->Message)
                    ? TRUE
                    : FALSE;
  return TRUE;
}

static BOOLEAN AppleAgxProcessAscFirmwareWake(
    _Inout_ APPLE_AGX_ADAPTER *Adapter) {
  APPLE_AGX_ASC_POP_CONTEXT pop;
  APPLE_AGX_BACKEND_U32 completedFence = 0u;
  APPLE_AGX_BACKEND_U32 drainedEvents = 0u;
  BOOLEAN synchronized = FALSE;
  BOOLEAN eventWake = FALSE;
  NTSTATUS status;
  ULONG index;

  if (Adapter == NULL || !Adapter->DxgkInterfaceValid ||
      Adapter->DxgkInterface.DxgkCbSynchronizeExecution == NULL)
    return FALSE;
  for (index = 0u; index < APPLE_AGX_ASC_PASSIVE_DRAIN_BUDGET; ++index) {
    RtlZeroMemory(&pop, sizeof(pop));
    pop.Adapter = Adapter;
    synchronized = FALSE;
    status = Adapter->DxgkInterface.DxgkCbSynchronizeExecution(
        Adapter->DxgkInterface.DeviceHandle,
        AppleAgxPopAscInboxAtInterrupt, &pop, 0, &synchronized);
    if (!NT_SUCCESS(status) || !synchronized)
      return FALSE;
    if (!pop.Popped)
      break;
    if (AppleAgxAscIrqMessageIsEventWake(&pop.Message))
      eventWake = TRUE;
  }
  if (!eventWake)
    return TRUE;
  if (!Adapter->BackendPlatformProvider.Initialized ||
      !AppleAgxPlatformProviderPoll(
          &Adapter->BackendPlatformProvider,
          APPLE_AGX_PLATFORM_EVENT_POLL_BUDGET, &drainedEvents,
          &completedFence))
    return FALSE;
  UNREFERENCED_PARAMETER(drainedEvents);
  UNREFERENCED_PARAMETER(completedFence);
  return TRUE;
}

static VOID AppleAgxSubmissionWorkerIdle(
    _Inout_ APPLE_AGX_ADAPTER *Adapter) {
  InterlockedExchange(&Adapter->SubmissionWorkerScheduled, 0);
  KeSetEvent(&Adapter->SubmissionWorkerIdle, IO_NO_INCREMENT, FALSE);
}

static VOID AppleAgxScheduleSubmissionWorker(
    _Inout_ APPLE_AGX_ADAPTER *Adapter) {
  BOOLEAN queueWorker = FALSE;
  KIRQL oldIrql;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  if (!Adapter->SubmissionWorkerStopping &&
      InterlockedCompareExchange(&Adapter->ResetRequested, 0, 0) == 0 &&
      Adapter->SubmissionWorkItem != NULL &&
      Adapter->SubmissionQueue.Count != 0u &&
      InterlockedCompareExchange(&Adapter->SubmissionWorkerScheduled, 1, 0) ==
          0) {
    KeClearEvent(&Adapter->SubmissionWorkerIdle);
    queueWorker = TRUE;
  }
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (queueWorker)
    IoQueueWorkItem(Adapter->SubmissionWorkItem, AppleAgxSubmissionWorker,
                    DelayedWorkQueue, Adapter);
}

_Use_decl_annotations_ VOID AppleAgxScheduleSubmissionWorkerForFirmwareWake(
    APPLE_AGX_ADAPTER *Adapter) {
  BOOLEAN queueWorker = FALSE;
  KIRQL oldIrql;

  if (Adapter == NULL)
    return;
  InterlockedExchange(&Adapter->AscPassivePollPending, 1);
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  if (!Adapter->SubmissionWorkerStopping &&
      InterlockedCompareExchange(&Adapter->ResetRequested, 0, 0) == 0 &&
      Adapter->SubmissionWorkItem != NULL &&
      InterlockedCompareExchange(&Adapter->SubmissionWorkerScheduled, 1, 0) ==
          0) {
    KeClearEvent(&Adapter->SubmissionWorkerIdle);
    queueWorker = TRUE;
  }
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (queueWorker)
    IoQueueWorkItem(Adapter->SubmissionWorkItem, AppleAgxSubmissionWorker,
                    DelayedWorkQueue, Adapter);
}

_Use_decl_annotations_ NTSTATUS AppleAgxSubmissionResourcesInitialize(
    APPLE_AGX_ADAPTER *Adapter, ULONG RequiredDmaQueueEntry) {
  SIZE_T bytes;
  APPLE_AGX_SUBMISSION_ENTRY *entries;

  if (Adapter == NULL || RequiredDmaQueueEntry == 0u ||
      Adapter->SubmissionEntries != NULL ||
      Adapter->SubmissionEntryCount != 0u ||
      RequiredDmaQueueEntry >
          (MAXSIZE_T / sizeof(APPLE_AGX_SUBMISSION_ENTRY)))
    return STATUS_INVALID_PARAMETER;
  bytes = (SIZE_T)RequiredDmaQueueEntry *
          sizeof(APPLE_AGX_SUBMISSION_ENTRY);
  entries = ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes,
                            APPLE_AGX_SUBMISSION_TAG);
  if (entries == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(entries, bytes);
  if (!AppleAgxSubmissionQueueInitialize(
          &Adapter->SubmissionQueue, entries, RequiredDmaQueueEntry)) {
    ExFreePoolWithTag(entries, APPLE_AGX_SUBMISSION_TAG);
    return STATUS_INVALID_DEVICE_STATE;
  }
  AppleAgxCompletionTransactionInitialize(&Adapter->CompletionTransaction);
  Adapter->SubmissionWorkItem =
      IoAllocateWorkItem(Adapter->PhysicalDeviceObject);
  if (Adapter->SubmissionWorkItem == NULL) {
    RtlZeroMemory(&Adapter->SubmissionQueue,
                  sizeof(Adapter->SubmissionQueue));
    ExFreePoolWithTag(entries, APPLE_AGX_SUBMISSION_TAG);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  KeInitializeEvent(&Adapter->SubmissionWorkerIdle, NotificationEvent, TRUE);
  Adapter->SubmissionWorkerScheduled = 0;
  Adapter->SubmissionWorkerStopping = FALSE;
  InterlockedExchange(&Adapter->ResetRequested, 0);
  Adapter->SubmissionEntries = entries;
  Adapter->SubmissionEntryCount = RequiredDmaQueueEntry;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID AppleAgxSubmissionAdmissionStop(
    APPLE_AGX_ADAPTER *Adapter) {
  BOOLEAN waitForWorker;
  KIRQL oldIrql;

  if (Adapter == NULL)
    return;
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  Adapter->SubmissionWorkerStopping = TRUE;
  waitForWorker = Adapter->SubmissionWorkItem != NULL;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (waitForWorker)
    KeWaitForSingleObject(&Adapter->SubmissionWorkerIdle, Executive,
                          KernelMode, FALSE, NULL);
}

_Use_decl_annotations_ VOID AppleAgxSubmissionResourcesDestroy(
    APPLE_AGX_ADAPTER *Adapter) {
  APPLE_AGX_SUBMISSION_ENTRY *entries;
  PIO_WORKITEM workItem;
  KIRQL oldIrql;

  if (Adapter == NULL)
    return;
  AppleAgxSubmissionAdmissionStop(Adapter);
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  workItem = Adapter->SubmissionWorkItem;
  Adapter->SubmissionWorkItem = NULL;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (workItem != NULL) {
    KeWaitForSingleObject(&Adapter->SubmissionWorkerIdle, Executive,
                          KernelMode, FALSE, NULL);
    IoFreeWorkItem(workItem);
  }

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  entries = Adapter->SubmissionEntries;
  RtlZeroMemory(&Adapter->SubmissionQueue,
                sizeof(Adapter->SubmissionQueue));
  AppleAgxCompletionTransactionInitialize(&Adapter->CompletionTransaction);
  Adapter->SubmissionEntries = NULL;
  Adapter->SubmissionEntryCount = 0u;
  Adapter->SubmissionWorkerScheduled = 0;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (entries != NULL)
    ExFreePoolWithTag(entries, APPLE_AGX_SUBMISSION_TAG);
}

_Use_decl_annotations_ NTSTATUS AppleAgxQueueSubmission(
    APPLE_AGX_ADAPTER *Adapter, const APPLE_AGX_SUBMISSION *Submission,
    APPLE_AGX_CONTEXT *Context,
    const VOID *PrivateData, ULONG PrivateDataBytes, ULONG PrivateDataStart,
    ULONG PrivateDataEnd, ULONG DmaSubmissionStart,
    ULONG DmaSubmissionEnd) {
  BOOLEAN accepted;
  BOOLEAN queueWorker = FALSE;

  if (Adapter == NULL || Submission == NULL)
    return STATUS_INVALID_PARAMETER;
#if !defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  UNREFERENCED_PARAMETER(Context);
#endif
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (Submission->Kind == AppleAgxSubmissionGdi &&
      (Context == NULL || !Context->OneShotTestContext ||
       Adapter->OneShotContext != Context))
    return STATUS_ACCESS_DENIED;
#endif
  KeAcquireSpinLockAtDpcLevel(&Adapter->SchedulerLock);
  if (Adapter->SubmissionWorkerStopping ||
      InterlockedCompareExchange(&Adapter->ResetRequested, 0, 0) != 0 ||
      Adapter->SubmissionWorkItem == NULL) {
    KeReleaseSpinLockFromDpcLevel(&Adapter->SchedulerLock);
    return STATUS_DEVICE_NOT_READY;
  }
  accepted = TRUE;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (Submission->Kind == AppleAgxSubmissionGdi &&
      (Adapter->OneShotPhase != AppleAgxOneShotPatched ||
       Adapter->OneShotFence != Submission->Fence ||
       Adapter->OneShotNodeOrdinal != Submission->NodeOrdinal ||
       Adapter->OneShotEngineOrdinal != Submission->EngineOrdinal))
    accepted = FALSE;
#endif
  if (accepted)
    accepted = AppleAgxSubmissionQueueAccept(
        &Adapter->SubmissionQueue, Submission,
        (APPLE_AGX_U64)(ULONG_PTR)PrivateData, PrivateDataBytes,
        PrivateDataStart, PrivateDataEnd, DmaSubmissionStart,
        DmaSubmissionEnd);
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (accepted && Submission->Kind == AppleAgxSubmissionGdi)
    AppleAgxOneShotRecordAcceptedFence(Adapter, Context, Submission);
#endif
  if (accepted &&
      InterlockedCompareExchange(&Adapter->SubmissionWorkerScheduled, 1, 0) ==
          0) {
    KeClearEvent(&Adapter->SubmissionWorkerIdle);
    queueWorker = TRUE;
  }
  KeReleaseSpinLockFromDpcLevel(&Adapter->SchedulerLock);
  if (!accepted)
    return STATUS_DEVICE_BUSY;
  if (queueWorker)
    IoQueueWorkItem(Adapter->SubmissionWorkItem, AppleAgxSubmissionWorker,
                    DelayedWorkQueue, Adapter);
  return STATUS_SUCCESS;
}

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
_Use_decl_annotations_ VOID AppleAgxOneShotRecordAcceptedFence(
    APPLE_AGX_ADAPTER *Adapter, APPLE_AGX_CONTEXT *Context,
    const APPLE_AGX_SUBMISSION *Submission) {
  if (Adapter == NULL || Context == NULL || Submission == NULL ||
      Adapter->OneShotContext != Context ||
      Adapter->OneShotPhase != AppleAgxOneShotPatched ||
      Adapter->OneShotFence != Submission->Fence) {
    if (Adapter != NULL)
      Adapter->OneShotDiagnosticMismatch = 1;
    return;
  }
  Adapter->OneShotNodeOrdinal = Submission->NodeOrdinal;
  Adapter->OneShotEngineOrdinal = Submission->EngineOrdinal;
  Adapter->OneShotPhase = AppleAgxOneShotInFlight;
  DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_INFO_LEVEL,
             "AppleAgxOneShot: InFlight fence=%lu node=%lu engine=%lu\n",
             Submission->Fence, Submission->NodeOrdinal,
             Submission->EngineOrdinal);
}

static VOID AppleAgxOneShotRecordTerminal(
    APPLE_AGX_ADAPTER *Adapter, ULONG Fence, ULONG NodeOrdinal,
    ULONG EngineOrdinal, APPLE_AGX_ONE_SHOT_PHASE Phase) {
  KIRQL oldIrql;

  if (Adapter == NULL)
    return;
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  if (Adapter->OneShotPhase == AppleAgxOneShotInFlight &&
      Adapter->OneShotFence == Fence &&
      Adapter->OneShotNodeOrdinal == NodeOrdinal &&
      Adapter->OneShotEngineOrdinal == EngineOrdinal)
    Adapter->OneShotPhase = Phase;
  else
    Adapter->OneShotDiagnosticMismatch = 1;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_INFO_LEVEL,
             "AppleAgxOneShot: terminal phase=%lu fence=%lu mismatch=%ld\n",
             (ULONG)Phase, Fence, Adapter->OneShotDiagnosticMismatch);
}

_Use_decl_annotations_ VOID AppleAgxOneShotRecordCompletedFence(
    APPLE_AGX_ADAPTER *Adapter, ULONG Fence, ULONG NodeOrdinal,
    ULONG EngineOrdinal) {
  AppleAgxOneShotRecordTerminal(Adapter, Fence, NodeOrdinal, EngineOrdinal,
                                AppleAgxOneShotWindowsCompleted);
}

_Use_decl_annotations_ VOID AppleAgxOneShotRecordQuiescedRetirement(
    APPLE_AGX_ADAPTER *Adapter, ULONG Fence, ULONG NodeOrdinal,
    ULONG EngineOrdinal) {
  AppleAgxOneShotRecordTerminal(Adapter, Fence, NodeOrdinal, EngineOrdinal,
                                AppleAgxOneShotQuiescedRetired);
}
#endif

static VOID AppleAgxSubmissionWorker(_In_ PDEVICE_OBJECT DeviceObject,
                                     _In_opt_ PVOID Context) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  APPLE_AGX_SUBMISSION_ENTRY entry;
  BOOLEAN haveEntry;
  KIRQL oldIrql;
  NTSTATUS status;

  UNREFERENCED_PARAMETER(DeviceObject);
  if (adapter == NULL)
    return;
  for (;;) {
    if (InterlockedExchange(&adapter->AscPassivePollPending, 0) != 0 &&
        !AppleAgxProcessAscFirmwareWake(adapter)) {
      InterlockedExchange(&adapter->ResetRequested, 1);
    }
    KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
    if (adapter->SubmissionWorkerStopping ||
        InterlockedCompareExchange(&adapter->ResetRequested, 0, 0) != 0) {
      AppleAgxSubmissionWorkerIdle(adapter);
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      return;
    }
    if (adapter->BackendRuntime.Phase == AppleAgxBackendRuntimeSubmitted) {
      AppleAgxSubmissionWorkerIdle(adapter);
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      return;
    }
    haveEntry = AppleAgxSubmissionQueuePeek(&adapter->SubmissionQueue,
                                            &entry);
    if (!haveEntry) {
      AppleAgxSubmissionWorkerIdle(adapter);
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      return;
    }
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);

    if (entry.Submission.Kind == AppleAgxSubmissionPaging) {
      status = AppleAgxExecutePagingSubmission(adapter, &entry);
    } else if (AppleAgxSubmissionMayCompleteInSoftware(&entry.Submission)) {
      status = STATUS_SUCCESS;
    } else if (entry.Submission.Kind == AppleAgxSubmissionGdi) {
      APPLE_AGX_BACKEND_SUBMISSION backendSubmission;
      APPLE_AGX_BACKEND_RUNTIME_RESULT backendResult;
      if (!AppleAgxBackendSubmissionFromEntry(
              APPLE_AGX_RENDER_CONTEXT_ID, &entry,
              (const VOID *)(ULONG_PTR)entry.PrivateDataToken,
              &backendSubmission)) {
        status = STATUS_INVALID_PARAMETER;
      } else {
        backendResult = AppleAgxBackendRuntimeSubmit(
            &adapter->BackendRuntime, &backendSubmission);
        status = backendResult == AppleAgxBackendRuntimeResultOk
                     ? STATUS_PENDING
                     : STATUS_DEVICE_NOT_READY;
      }
    } else {
      status = STATUS_NOT_SUPPORTED;
    }
    if (status == STATUS_PENDING) {
      KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
      AppleAgxSubmissionWorkerIdle(adapter);
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      return;
    }
    if (NT_SUCCESS(status) &&
        AppleAgxPrepareSubmissionCompletion(
            adapter, entry.Submission.Fence, entry.Submission.NodeOrdinal,
            entry.Submission.EngineOrdinal) &&
        AppleAgxCompletionTransactionAdvance(
            &adapter->CompletionTransaction, entry.Submission.Fence,
            entry.Submission.NodeOrdinal, entry.Submission.EngineOrdinal,
            AppleAgxCompletionLocalCommitted,
            AppleAgxCompletionBackendRetired) &&
        AppleAgxCompleteSubmission(
            adapter, entry.Submission.Fence, entry.Submission.NodeOrdinal,
            entry.Submission.EngineOrdinal)) {
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
      AppleAgxOneShotRecordCompletedFence(
          adapter, entry.Submission.Fence, entry.Submission.NodeOrdinal,
          entry.Submission.EngineOrdinal);
#endif
      continue;
    }

    /*
     * Dxgkrnl owns every submission after SubmitCommand returns success.
     * A passive failure cannot silently pop that exact FIFO head; retain it
     * and stop admission so the reset/TDR path can retire the owned fence.
     */
    InterlockedExchange(&adapter->ResetRequested, 1);
    KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
    AppleAgxSubmissionWorkerIdle(adapter);
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
    return;
  }
}

BOOLEAN AppleAgxBackendCompleteWindows(
    _In_ void *Context, _In_ APPLE_AGX_U32 SubmissionFence,
    _In_ APPLE_AGX_U32 NodeOrdinal, _In_ APPLE_AGX_U32 EngineOrdinal,
    _In_ APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  if (adapter == NULL)
    return FALSE;
  if (Status != AppleAgxBackendCompletionSuccess) {
    /*
     * A backend fault is not a completed Windows packet.  Keep the FIFO head
     * owned by dxgkrnl and force the passive reset path; silently removing it
     * would lose a scheduler-owned fence without a TDR notification.
     */
    InterlockedExchange(&adapter->ResetRequested, 1);
    return FALSE;
  }
  if (!AppleAgxPrepareSubmissionCompletion(
          adapter, SubmissionFence, NodeOrdinal, EngineOrdinal))
    return FALSE;
  if (adapter->CompletionTransaction.Phase ==
      AppleAgxCompletionLocalCommitted) {
    if (!AppleAgxBackendMemoryBridgeMarkCompleted(
            &adapter->BackendMemory, SubmissionFence) ||
        !AppleAgxCompletionTransactionAdvance(
            &adapter->CompletionTransaction, SubmissionFence, NodeOrdinal,
            EngineOrdinal, AppleAgxCompletionLocalCommitted,
            AppleAgxCompletionBackendRetired))
      return FALSE;
  }
  if (adapter->CompletionTransaction.Phase !=
          AppleAgxCompletionBackendRetired ||
      !AppleAgxCompleteSubmission(adapter, SubmissionFence, NodeOrdinal,
                                  EngineOrdinal))
    return FALSE;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  AppleAgxOneShotRecordCompletedFence(adapter, SubmissionFence, NodeOrdinal,
                                      EngineOrdinal);
#endif
  AppleAgxScheduleSubmissionWorker(adapter);
  return TRUE;
}

BOOLEAN AppleAgxBackendRetireWindows(
    _In_ void *Context, _In_ APPLE_AGX_U32 SubmissionFence,
    _In_ APPLE_AGX_U32 NodeOrdinal, _In_ APPLE_AGX_U32 EngineOrdinal) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  APPLE_AGX_SUBMISSION_ENTRY entry;
  BOOLEAN claimed = FALSE;
  BOOLEAN retired;
  KIRQL oldIrql;

  if (adapter == NULL || SubmissionFence == 0u ||
      !adapter->SubmissionWorkerStopping ||
      !adapter->BackendRuntime.QueuesQuiesced)
    return FALSE;

  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  if (AppleAgxSubmissionQueuePeek(&adapter->SubmissionQueue, &entry) &&
      entry.Submission.Fence == SubmissionFence &&
      entry.Submission.NodeOrdinal == NodeOrdinal &&
      entry.Submission.EngineOrdinal == EngineOrdinal) {
    if (adapter->SubmissionQueue.ClaimedCompletionFence == SubmissionFence)
      claimed = TRUE;
    else if (adapter->SubmissionQueue.ClaimedCompletionFence == 0u)
      claimed = AppleAgxSubmissionQueueClaimCompletion(
          &adapter->SubmissionQueue, SubmissionFence);
  }
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
  if (!claimed)
    return FALSE;

  /*
   * A queue-stop receipt proves quiesce, not completion.  Retire the DMA
   * memory ownership as aborted, then remove exactly the claimed FIFO head
   * without advancing either the scheduler or Windows completed fence.
   */
  if (adapter->BackendMemory.SubmittedFence != 0ULL) {
    if (adapter->BackendMemory.SubmittedFence != SubmissionFence ||
        !AppleAgxBackendMemoryBridgeMarkAborted(
            &adapter->BackendMemory, SubmissionFence))
      return FALSE;
  }

  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  retired = AppleAgxSubmissionQueueCommitRetirement(
                &adapter->SubmissionQueue, SubmissionFence)
                ? TRUE
                : FALSE;
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (retired)
    AppleAgxOneShotRecordQuiescedRetirement(
        adapter, SubmissionFence, NodeOrdinal, EngineOrdinal);
#endif
  return retired;
}

typedef struct _APPLE_AGX_PREEMPTION_NOTIFICATION {
  APPLE_AGX_ADAPTER *Adapter;
  APPLE_AGX_PREEMPTION Preemption;
  UINT NodeOrdinal;
  UINT EngineOrdinal;
} APPLE_AGX_PREEMPTION_NOTIFICATION;

typedef struct _APPLE_AGX_COMPLETION_NOTIFICATION {
  APPLE_AGX_ADAPTER *Adapter;
  APPLE_AGX_COMPLETION_TRANSACTION *Transaction;
  UINT SubmissionFenceId;
  UINT NodeOrdinal;
  UINT EngineOrdinal;
} APPLE_AGX_COMPLETION_NOTIFICATION;

typedef struct _APPLE_AGX_TDR_DEBUG_SNAPSHOT {
  ULONG Version;
  ULONG Size;
  ULONG Reason;
  ULONG CompletedFence;
  ULONG ContextCount;
  ULONG Responsive;
  ULONG PreemptionPending;
  ULONG Reserved;
} APPLE_AGX_TDR_DEBUG_SNAPSHOT;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AppleAgxDdiQueryDependentEngineGroup)
#pragma alloc_text(PAGE, AppleAgxDdiCollectDbgInfo)
#endif

static BOOLEAN AppleAgxNotifyPreemptionAtInterrupt(PVOID Context) {
  APPLE_AGX_PREEMPTION_NOTIFICATION *notification =
      (APPLE_AGX_PREEMPTION_NOTIFICATION *)Context;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;

  if (notification == NULL || notification->Adapter == NULL ||
      !notification->Adapter->DxgkInterfaceValid)
    return FALSE;
  RtlZeroMemory(&data, sizeof(data));
  data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
  data.DmaPreempted.PreemptionFenceId =
      notification->Preemption.PreemptionFence;
  data.DmaPreempted.LastCompletedFenceId =
      notification->Preemption.LastCompletedFence;
  data.DmaPreempted.NodeOrdinal = notification->NodeOrdinal;
  data.DmaPreempted.EngineOrdinal = notification->EngineOrdinal;
  notification->Adapter->DxgkInterface.DxgkCbNotifyInterrupt(
      notification->Adapter->DxgkInterface.DeviceHandle, &data);
  InterlockedExchange(&notification->Adapter->DxgkNotifyDpcPending, 1);
  return TRUE;
}

static BOOLEAN AppleAgxNotifyCompletionAtInterrupt(PVOID Context) {
  APPLE_AGX_COMPLETION_NOTIFICATION *notification =
      (APPLE_AGX_COMPLETION_NOTIFICATION *)Context;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;

  if (notification == NULL || notification->Adapter == NULL ||
      notification->Transaction == NULL ||
      !notification->Adapter->DxgkInterfaceValid ||
      !AppleAgxCompletionTransactionCanReport(
          notification->Transaction, notification->SubmissionFenceId,
          notification->NodeOrdinal, notification->EngineOrdinal))
    return FALSE;
  RtlZeroMemory(&data, sizeof(data));
  data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
  data.DmaCompleted.SubmissionFenceId = notification->SubmissionFenceId;
  data.DmaCompleted.NodeOrdinal = notification->NodeOrdinal;
  data.DmaCompleted.EngineOrdinal = notification->EngineOrdinal;
  notification->Adapter->DxgkInterface.DxgkCbNotifyInterrupt(
      notification->Adapter->DxgkInterface.DeviceHandle, &data);
  AppleAgxCompletionTransactionMarkReported(notification->Transaction);
  /* QueueDpc may coalesce with an already queued DPC; it is not an error. */
  InterlockedExchange(&notification->Adapter->DxgkNotifyDpcPending, 1);
  notification->Adapter->DxgkInterface.DxgkCbQueueDpc(
      notification->Adapter->DxgkInterface.DeviceHandle);
  return TRUE;
}

_Use_decl_annotations_ BOOLEAN AppleAgxPrepareSubmissionCompletion(
    APPLE_AGX_ADAPTER *Adapter, UINT SubmissionFenceId,
    UINT NodeOrdinal, UINT EngineOrdinal) {
  APPLE_AGX_COMPLETION_TRANSACTION *transaction;
  BOOLEAN claimed = FALSE;
  APPLE_AGX_SUBMISSION_ENTRY entry;
  KIRQL oldIrql;

  if (Adapter == NULL || !Adapter->DxgkInterfaceValid)
    return FALSE;
  transaction = &Adapter->CompletionTransaction;
  if (transaction->Phase != AppleAgxCompletionIdle &&
      !AppleAgxCompletionTransactionMatches(
          transaction, SubmissionFenceId, NodeOrdinal, EngineOrdinal))
    return FALSE;
  if (transaction->Phase == AppleAgxCompletionIdle) {
    KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
    if (AppleAgxSubmissionQueuePeek(&Adapter->SubmissionQueue, &entry) &&
        entry.Submission.Fence == SubmissionFenceId &&
        entry.Submission.NodeOrdinal == NodeOrdinal &&
        entry.Submission.EngineOrdinal == EngineOrdinal &&
        AppleAgxSchedulerCanCompleteFence(&Adapter->Scheduler, NodeOrdinal,
                                          EngineOrdinal, SubmissionFenceId))
      claimed = AppleAgxSubmissionQueueClaimCompletion(
          &Adapter->SubmissionQueue, SubmissionFenceId);
    if (claimed && !AppleAgxCompletionTransactionBegin(
                       transaction, SubmissionFenceId, NodeOrdinal,
                       EngineOrdinal)) {
      (void)AppleAgxSubmissionQueueReleaseCompletion(
          &Adapter->SubmissionQueue, SubmissionFenceId);
      claimed = FALSE;
    }
    KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
    if (!claimed)
      return FALSE;
  }

  if (transaction->Phase == AppleAgxCompletionClaimed) {
    KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
    if (AppleAgxSchedulerCompleteFence(&Adapter->Scheduler, NodeOrdinal,
                                       EngineOrdinal, SubmissionFenceId))
      claimed = AppleAgxCompletionTransactionAdvance(
          transaction, SubmissionFenceId, NodeOrdinal, EngineOrdinal,
          AppleAgxCompletionClaimed,
          AppleAgxCompletionSchedulerCommitted);
    KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
    if (!claimed)
      return FALSE;
  }
  if (transaction->Phase == AppleAgxCompletionSchedulerCommitted) {
    KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
    if (AppleAgxSubmissionQueueCommitCompletion(
            &Adapter->SubmissionQueue, SubmissionFenceId))
      claimed = AppleAgxCompletionTransactionAdvance(
          transaction, SubmissionFenceId, NodeOrdinal, EngineOrdinal,
          AppleAgxCompletionSchedulerCommitted,
          AppleAgxCompletionLocalCommitted);
    KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
    if (!claimed)
      return FALSE;
  }
  return transaction->Phase == AppleAgxCompletionLocalCommitted ||
                 transaction->Phase == AppleAgxCompletionBackendRetired
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ BOOLEAN AppleAgxCompleteSubmission(
    APPLE_AGX_ADAPTER *Adapter, UINT SubmissionFenceId,
    UINT NodeOrdinal, UINT EngineOrdinal) {
  APPLE_AGX_COMPLETION_NOTIFICATION notification;
  APPLE_AGX_COMPLETION_TRANSACTION *transaction;
  BOOLEAN reported = FALSE;
  NTSTATUS status;

  if (Adapter == NULL || !Adapter->DxgkInterfaceValid)
    return FALSE;
  transaction = &Adapter->CompletionTransaction;
  if (!AppleAgxCompletionTransactionMatches(
          transaction, SubmissionFenceId, NodeOrdinal, EngineOrdinal) ||
      (transaction->Phase != AppleAgxCompletionBackendRetired &&
       transaction->Phase != AppleAgxCompletionReported))
    return FALSE;
  if (transaction->Phase == AppleAgxCompletionBackendRetired) {
    RtlZeroMemory(&notification, sizeof(notification));
    notification.Adapter = Adapter;
    notification.Transaction = transaction;
    notification.SubmissionFenceId = SubmissionFenceId;
    notification.NodeOrdinal = NodeOrdinal;
    notification.EngineOrdinal = EngineOrdinal;
    status = Adapter->DxgkInterface.DxgkCbSynchronizeExecution(
        Adapter->DxgkInterface.DeviceHandle,
        AppleAgxNotifyCompletionAtInterrupt, &notification, 0, &reported);
    if (!NT_SUCCESS(status) || !reported ||
        transaction->Phase != AppleAgxCompletionReported)
      return FALSE;
  }
  return AppleAgxCompletionTransactionFinish(
             transaction, SubmissionFenceId, NodeOrdinal, EngineOrdinal)
             ? TRUE
             : FALSE;
}

static UINT AppleAgxTranslateSubmitFlags(DXGK_SUBMITCOMMANDFLAGS Flags) {
  UINT translated = 0u;

  if (Flags.Paging)
    translated |= APPLE_AGX_SUBMISSION_FLAG_PAGING;
  if (Flags.Present)
    translated |= APPLE_AGX_SUBMISSION_FLAG_PRESENT;
  if (Flags.RedirectedPresent)
    translated |= APPLE_AGX_SUBMISSION_FLAG_REDIRECTED_PRESENT;
  if (Flags.NullRendering)
    translated |= APPLE_AGX_SUBMISSION_FLAG_NULL_RENDERING;
  if (Flags.Flip)
    translated |= APPLE_AGX_SUBMISSION_FLAG_FLIP;
  if (Flags.FlipWithNoWait)
    translated |= APPLE_AGX_SUBMISSION_FLAG_FLIP_NO_WAIT;
  if (Flags.ContextSwitch)
    translated |= APPLE_AGX_SUBMISSION_FLAG_CONTEXT_SWITCH;
  if (Flags.Resubmission)
    translated |= APPLE_AGX_SUBMISSION_FLAG_RESUBMISSION;
  if (Flags.VirtualMachineData)
    translated |= APPLE_AGX_SUBMISSION_FLAG_VM_DATA;
  return translated;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiSubmitCommand(
    HANDLE Adapter, const DXGKARG_SUBMITCOMMAND *SubmitCommand) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_CONTEXT *context;
  APPLE_AGX_SUBMISSION submission;
  NTSTATUS status;

  if (adapter == NULL || SubmitCommand == NULL ||
      !adapter->DxgkInterfaceValid || SubmitCommand->Flags.Reserved != 0u)
    return STATUS_INVALID_PARAMETER;
  if (SubmitCommand->Flags.Paging)
    return AppleAgxSubmitPagingCommand(adapter, SubmitCommand);
  if (!AppleAgxSchedulerValidateEngine(&adapter->Scheduler,
                                       SubmitCommand->NodeOrdinal,
                                       SubmitCommand->EngineOrdinal))
    return STATUS_INVALID_PARAMETER;
  context = (APPLE_AGX_CONTEXT *)SubmitCommand->hContext;
  if (!SubmitCommand->Flags.ContextSwitch &&
      (context == NULL || context->Magic != APPLE_AGX_CONTEXT_MAGIC ||
       context->Device == NULL || context->Device->Adapter != adapter ||
       !context->SchedulerContext.Active ||
       context->SchedulerContext.NodeOrdinal != SubmitCommand->NodeOrdinal ||
       (context->SchedulerContext.EngineAffinity &
        (1u << SubmitCommand->EngineOrdinal)) == 0u))
    return STATUS_INVALID_PARAMETER;
  if (!AppleAgxSubmissionDescribe(
          SubmitCommand->SubmissionFenceId, SubmitCommand->NodeOrdinal,
          SubmitCommand->EngineOrdinal, SubmitCommand->DmaBufferSegmentId,
          (APPLE_AGX_U64)SubmitCommand->DmaBufferPhysicalAddress.QuadPart,
          SubmitCommand->DmaBufferSize,
          SubmitCommand->DmaBufferSubmissionStartOffset,
          SubmitCommand->DmaBufferSubmissionEndOffset,
          AppleAgxTranslateSubmitFlags(SubmitCommand->Flags), &submission))
    return STATUS_INVALID_PARAMETER;
  if (!AppleAgxSubmissionMayCompleteInSoftware(&submission) &&
      submission.Kind == AppleAgxSubmissionGdi &&
      adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeReady &&
      adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeSubmitted)
    return STATUS_DEVICE_NOT_READY;

  status = AppleAgxQueueSubmission(
      adapter, &submission, context, SubmitCommand->pDmaBufferPrivateData,
      SubmitCommand->DmaBufferPrivateDataSize,
      SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset,
      SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset,
      SubmitCommand->DmaBufferSubmissionStartOffset,
      SubmitCommand->DmaBufferSubmissionEndOffset);
  return status;
}

static NTSTATUS AppleAgxValidateSchedulerRequest(
    APPLE_AGX_ADAPTER *Adapter, UINT NodeOrdinal, UINT EngineOrdinal) {
  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  if (!AppleAgxSchedulerValidateEngine(&Adapter->Scheduler, NodeOrdinal,
                                       EngineOrdinal))
    return STATUS_INVALID_PARAMETER;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryCurrentFence(
    HANDLE Adapter, DXGKARG_QUERYCURRENTFENCE *CurrentFence) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  NTSTATUS status;

  if (CurrentFence == NULL)
    return STATUS_INVALID_PARAMETER;
  status = AppleAgxValidateSchedulerRequest(
      adapter, CurrentFence->NodeOrdinal, CurrentFence->EngineOrdinal);
  if (!NT_SUCCESS(status))
    return status;
  CurrentFence->CurrentFence = AppleAgxSchedulerCurrentFence(
      &adapter->Scheduler, CurrentFence->NodeOrdinal,
      CurrentFence->EngineOrdinal);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiPreemptCommand(
    HANDLE Adapter, const DXGKARG_PREEMPTCOMMAND *PreemptCommand) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_PREEMPTION_NOTIFICATION notification;
  BOOLEAN notified = FALSE;
  NTSTATUS status;

  if (adapter == NULL || PreemptCommand == NULL ||
      !adapter->DxgkInterfaceValid)
    return STATUS_INVALID_DEVICE_STATE;
  RtlZeroMemory(&notification, sizeof(notification));
  notification.Adapter = adapter;
  notification.NodeOrdinal = PreemptCommand->NodeOrdinal;
  notification.EngineOrdinal = PreemptCommand->EngineOrdinal;

  KeAcquireSpinLockAtDpcLevel(&adapter->SchedulerLock);
  if (!AppleAgxSchedulerBeginPreemption(
          &adapter->Scheduler, PreemptCommand->NodeOrdinal,
          PreemptCommand->EngineOrdinal, PreemptCommand->PreemptionFenceId,
          &notification.Preemption)) {
    KeReleaseSpinLockFromDpcLevel(&adapter->SchedulerLock);
    return STATUS_INVALID_PARAMETER;
  }
  KeReleaseSpinLockFromDpcLevel(&adapter->SchedulerLock);

  status = adapter->DxgkInterface.DxgkCbSynchronizeExecution(
      adapter->DxgkInterface.DeviceHandle,
      AppleAgxNotifyPreemptionAtInterrupt, &notification, 0, &notified);

  KeAcquireSpinLockAtDpcLevel(&adapter->SchedulerLock);
  if (!NT_SUCCESS(status) || !notified) {
    AppleAgxSchedulerAbortPreemption(
        &adapter->Scheduler, PreemptCommand->PreemptionFenceId);
  } else if (!AppleAgxSchedulerAcknowledgePreemption(
                 &adapter->Scheduler, PreemptCommand->PreemptionFenceId)) {
    status = STATUS_INVALID_DEVICE_STATE;
  }
  KeReleaseSpinLockFromDpcLevel(&adapter->SchedulerLock);

  if (!NT_SUCCESS(status))
    return status;
  if (!notified)
    return STATUS_UNSUCCESSFUL;
  adapter->DxgkInterface.DxgkCbQueueDpc(
      adapter->DxgkInterface.DeviceHandle);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryDependentEngineGroup(
    HANDLE Adapter, DXGKARG_QUERYDEPENDENTENGINEGROUP *DependentGroup) {
  UNREFERENCED_PARAMETER(Adapter);
  PAGED_CODE();
  if (DependentGroup == NULL)
    return STATUS_INVALID_PARAMETER;
  /*
   * Microsoft requires this callback to always succeed and to include the
   * node being reset in the dependency mask.  This adapter exposes exactly
   * one node, so its only truthful dependency group is bit zero.
   */
  DependentGroup->DependentNodeOrdinalMask = 1ULL;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryEngineStatus(
    HANDLE Adapter, DXGKARG_QUERYENGINESTATUS *EngineStatus) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  NTSTATUS status;

  if (EngineStatus == NULL)
    return STATUS_INVALID_PARAMETER;
  status = AppleAgxValidateSchedulerRequest(
      adapter, EngineStatus->NodeOrdinal, EngineStatus->EngineOrdinal);
  if (!NT_SUCCESS(status))
    return status;
  EngineStatus->EngineStatus.Value = 0;
  EngineStatus->EngineStatus.Responsive =
      AppleAgxSchedulerEngineResponsive(
          &adapter->Scheduler, EngineStatus->NodeOrdinal,
          EngineStatus->EngineOrdinal)
          ? 1u
          : 0u;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiResetEngine(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_U32 lastAbortedFence;

  if (ResetEngine == NULL ||
      !AppleAgxSchedulerResetEngine(
          adapter == NULL ? NULL : &adapter->Scheduler,
          ResetEngine->NodeOrdinal, ResetEngine->EngineOrdinal,
          &lastAbortedFence))
    return STATUS_INVALID_PARAMETER;
  ResetEngine->LastAbortedFenceId = lastAbortedFence;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCollectDbgInfo(
    HANDLE Adapter, const DXGKARG_COLLECTDBGINFO *CollectDbgInfo) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_TDR_DEBUG_SNAPSHOT snapshot;
  SIZE_T bytesToWrite;

  PAGED_CODE();
  if (adapter == NULL || CollectDbgInfo == NULL ||
      (CollectDbgInfo->BufferSize != 0 && CollectDbgInfo->pBuffer == NULL))
    return STATUS_INVALID_PARAMETER;

  RtlZeroMemory(&snapshot, sizeof(snapshot));
  snapshot.Version = 1;
  snapshot.Size = sizeof(snapshot);
  snapshot.Reason = CollectDbgInfo->Reason;
  snapshot.CompletedFence = adapter->Scheduler.CompletedFence;
  snapshot.ContextCount = (ULONG)adapter->Scheduler.ContextCount;
  snapshot.Responsive = adapter->Scheduler.Responsive ? 1u : 0u;
  snapshot.PreemptionPending =
      adapter->Scheduler.PreemptionPending ? 1u : 0u;

  bytesToWrite = CollectDbgInfo->BufferSize < sizeof(snapshot)
                     ? CollectDbgInfo->BufferSize
                     : sizeof(snapshot);
  if (bytesToWrite != 0) {
    RtlZeroMemory(CollectDbgInfo->pBuffer, bytesToWrite);
    RtlCopyMemory(CollectDbgInfo->pBuffer, &snapshot, bytesToWrite);
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiGetNodeMetadata(
    HANDLE Adapter, UINT NodeOrdinal, DXGKARG_GETNODEMETADATA *NodeMetadata) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  static const WCHAR name[] = L"Apple AGX G13G 3D";
  UINT index;

  if (NodeMetadata == NULL ||
      !AppleAgxSchedulerValidateEngine(
          adapter == NULL ? NULL : &adapter->Scheduler, NodeOrdinal, 0))
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(NodeMetadata, sizeof(*NodeMetadata));
  NodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;
  for (index = 0;
       index + 1 < RTL_NUMBER_OF(NodeMetadata->FriendlyName) && name[index];
       ++index)
    NodeMetadata->FriendlyName[index] = name[index];
  NodeMetadata->FriendlyName[index] = L'\0';
  return STATUS_SUCCESS;
}
