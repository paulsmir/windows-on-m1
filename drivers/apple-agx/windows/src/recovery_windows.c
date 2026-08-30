#include "apple_agx_driver.h"

#define APPLE_AGX_TDR_DEBUG_MAGIC 0x52445841u /* "AXDR" */
#define APPLE_AGX_TDR_DEBUG_VERSION 1u

typedef struct _APPLE_AGX_TDR_DEBUG_SNAPSHOT {
  ULONG Magic;
  ULONG Version;
  ULONG Size;
  ULONG Reason;
  ULONG CompletedFence;
  ULONG LastSubmittedFence;
  ULONG HeadFence;
  ULONG QueueCount;
  ULONG ContextCount;
  ULONG CompletionPhase;
  ULONG RecoveryKind;
  ULONG RecoveryPhase;
  ULONG RecoveryLastAbortedFence;
  ULONG BackendPhase;
  ULONG Flags;
} APPLE_AGX_TDR_DEBUG_SNAPSHOT;

#define APPLE_AGX_TDR_FLAG_ADMISSION_STOPPED (1u << 0)
#define APPLE_AGX_TDR_FLAG_RESET_REQUESTED (1u << 1)
#define APPLE_AGX_TDR_FLAG_RUNTIME_STARTED (1u << 2)
#define APPLE_AGX_TDR_FLAG_IRQ_ENABLED (1u << 3)

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AppleAgxDdiResetEngine)
#pragma alloc_text(PAGE, AppleAgxDdiQueryEngineStatus)
#pragma alloc_text(PAGE, AppleAgxDdiResetFromTimeout)
#pragma alloc_text(PAGE, AppleAgxDdiRestartFromTimeout)
#pragma alloc_text(PAGE, AppleAgxDdiCollectDbgInfo)
#endif

static APPLE_AGX_RECOVERY_BACKEND_PHASE AppleAgxRecoveryBackendPhase(
    const APPLE_AGX_ADAPTER *Adapter) {
  switch (Adapter->BackendRuntime.Phase) {
  case AppleAgxBackendRuntimeStarting:
    return AppleAgxRecoveryBackendStarting;
  case AppleAgxBackendRuntimeReady:
    return AppleAgxRecoveryBackendReady;
  case AppleAgxBackendRuntimeSubmitted:
    return AppleAgxRecoveryBackendSubmitted;
  case AppleAgxBackendRuntimeFailed:
    return AppleAgxRecoveryBackendFailed;
  case AppleAgxBackendRuntimeStopping:
  case AppleAgxBackendRuntimeStopped:
  default:
    return AppleAgxRecoveryBackendStopped;
  }
}

static BOOLEAN AppleAgxRecoverySnapshotLocked(
    APPLE_AGX_ADAPTER *Adapter,
    APPLE_AGX_RECOVERY_SNAPSHOT *Snapshot) {
  APPLE_AGX_SUBMISSION_ENTRY entry;

  RtlZeroMemory(Snapshot, sizeof(*Snapshot));
  Snapshot->CompletedFence = Adapter->Scheduler.CompletedFence;
  Snapshot->LastSubmittedFence =
      Adapter->SubmissionQueue.LastSubmittedFence;
  Snapshot->QueueCount = Adapter->SubmissionQueue.Count;
  if (Snapshot->QueueCount != 0u) {
    if (!AppleAgxSubmissionQueuePeek(&Adapter->SubmissionQueue, &entry))
      return FALSE;
    Snapshot->HeadFence = entry.Submission.Fence;
  }
  return TRUE;
}

static ULONG AppleAgxRecoveryCurrentCompletedFence(
    APPLE_AGX_ADAPTER *Adapter) {
  ULONG completedFence;
  KIRQL oldIrql;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  completedFence = Adapter->Scheduler.CompletedFence;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  return completedFence;
}

static VOID AppleAgxRecoveryResumeAdmission(APPLE_AGX_ADAPTER *Adapter) {
  KIRQL oldIrql;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  Adapter->SubmissionWorkerStopping = FALSE;
  Adapter->Scheduler.Responsive = APPLE_AGX_TRUE;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  InterlockedExchange(&Adapter->ResetRequested, 0);
}

static VOID AppleAgxRecoveryCaptureDebugScheduler(
    APPLE_AGX_ADAPTER *Adapter,
    APPLE_AGX_TDR_DEBUG_SNAPSHOT *Snapshot) {
  APPLE_AGX_SUBMISSION_ENTRY entry;
  KIRQL oldIrql;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  Snapshot->CompletedFence = Adapter->Scheduler.CompletedFence;
  Snapshot->LastSubmittedFence =
      Adapter->SubmissionQueue.LastSubmittedFence;
  Snapshot->QueueCount = Adapter->SubmissionQueue.Count;
  if (AppleAgxSubmissionQueuePeek(&Adapter->SubmissionQueue, &entry))
    Snapshot->HeadFence = entry.Submission.Fence;
  Snapshot->ContextCount = Adapter->Scheduler.ContextCount;
  Snapshot->CompletionPhase = Adapter->CompletionTransaction.Phase;
  if (Adapter->SubmissionWorkerStopping)
    Snapshot->Flags |= APPLE_AGX_TDR_FLAG_ADMISSION_STOPPED;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
}

/*
 * This is reset retirement, not ordinary DMA completion.  It is called only
 * after firmware/queues have proved quiescent, so dropping the software FIFO
 * cannot release memory still visible to AGX.  It deliberately does not emit
 * the ordinary Windows DMA-completion interrupt notification.
 */
static VOID AppleAgxRecoveryCommitAbortedQueue(
    APPLE_AGX_ADAPTER *Adapter,
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery) {
  KIRQL oldIrql;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  Adapter->Scheduler.CompletedFence = Recovery->NewCompletedFence;
  Adapter->Scheduler.PendingPreemptionFence = 0u;
  Adapter->Scheduler.PreemptionPending = APPLE_AGX_FALSE;
  Adapter->Scheduler.Responsive = APPLE_AGX_FALSE;
  Adapter->SubmissionQueue.Head = 0u;
  Adapter->SubmissionQueue.Count = 0u;
  Adapter->SubmissionQueue.CompletedFence = Recovery->NewCompletedFence;
  Adapter->SubmissionQueue.LastSubmittedFence =
      Recovery->NewLastSubmittedFence;
  Adapter->SubmissionQueue.ClaimedCompletionFence = 0u;
  AppleAgxCompletionTransactionInitialize(&Adapter->CompletionTransaction);
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
}

static NTSTATUS AppleAgxRecoveryStop(
    APPLE_AGX_ADAPTER *Adapter, APPLE_AGX_RECOVERY_KIND Kind,
    ULONG OsLastCompletedFence) {
  APPLE_AGX_RECOVERY_SNAPSHOT snapshot;
  KIRQL oldIrql;
  NTSTATUS status;

  InterlockedExchange(&Adapter->ResetRequested, 1);
  AppleAgxSubmissionAdmissionStop(Adapter);

  /* Block new firmware receipts and drain all already queued DPCs first. */
  status = AppleAgxCloseAscIrqIngress(Adapter);
  if (!NT_SUCCESS(status))
    return status;

  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  if (Adapter->CompletionTransaction.Phase != AppleAgxCompletionIdle ||
      !AppleAgxRecoverySnapshotLocked(Adapter, &snapshot)) {
    KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
    return STATUS_DEVICE_BUSY;
  }
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);

  /* A natural success receipt must finish before reset begins. */
  if (Adapter->BackendRuntime.TerminalPending &&
      Adapter->BackendRuntime.TerminalStatus ==
          AppleAgxBackendCompletionSuccess)
    return STATUS_DEVICE_BUSY;

  AppleAgxRecoveryInitialize(&Adapter->Recovery);
  if (!AppleAgxRecoveryBegin(&Adapter->Recovery, Kind, &snapshot,
                             OsLastCompletedFence))
    return STATUS_INVALID_DEVICE_STATE;

  status = AppleAgxWindowsBackendStop(Adapter);
  if (!NT_SUCCESS(status)) {
    (void)AppleAgxRecoveryRecordQuiesce(&Adapter->Recovery,
                                        APPLE_AGX_FALSE);
    return status;
  }
  if (!AppleAgxRecoveryRecordQuiesce(&Adapter->Recovery,
                                     APPLE_AGX_TRUE))
    return STATUS_DEVICE_HARDWARE_ERROR;

  AppleAgxRecoveryCommitAbortedQueue(Adapter, &Adapter->Recovery);
  return STATUS_SUCCESS;
}

static BOOLEAN AppleAgxRecoveryRuntimeReady(
    const APPLE_AGX_ADAPTER *Adapter) {
  return Adapter->BackendRuntimeStarted &&
                 Adapter->BackendRuntime.Phase == AppleAgxBackendRuntimeReady &&
                 Adapter->BackendPlatformProvider.Initialized &&
                 Adapter->BackendPlatformProviderConfigReady &&
                 Adapter->PlatformOwner.RtkitSession.Running ==
                     APPLE_AGX_RTKIT_TRUE
             ? TRUE
             : FALSE;
}

static NTSTATUS AppleAgxRecoveryRestart(APPLE_AGX_ADAPTER *Adapter) {
  NTSTATUS status;

  status = AppleAgxWindowsPlatformOwnerPrepareRestart(Adapter);
  if (!NT_SUCCESS(status)) {
    (void)AppleAgxRecoveryRecordRestart(&Adapter->Recovery,
                                        APPLE_AGX_FALSE);
    return status;
  }
  status = AppleAgxWindowsBackendStart(Adapter);
  if (!NT_SUCCESS(status) || !AppleAgxRecoveryRuntimeReady(Adapter)) {
    (void)AppleAgxRecoveryRecordRestart(&Adapter->Recovery,
                                        APPLE_AGX_FALSE);
    return NT_SUCCESS(status) ? STATUS_DEVICE_HARDWARE_ERROR : status;
  }
  if (!AppleAgxRecoveryRecordRestart(&Adapter->Recovery,
                                     APPLE_AGX_TRUE))
    return STATUS_DEVICE_HARDWARE_ERROR;

  AppleAgxOpenAscIrqIngress(Adapter);
  if (InterlockedCompareExchange(&Adapter->AscIrqEnabled, 0, 0) == 0) {
    Adapter->Recovery.Phase = AppleAgxRecoveryFailed;
    return STATUS_DEVICE_HARDWARE_ERROR;
  }

  AppleAgxRecoveryResumeAdmission(Adapter);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiResetEngine(
    HANDLE Adapter, DXGKARG_RESETENGINE *ResetEngine) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  ULONG completedFence;
  NTSTATUS status;

  PAGED_CODE();
  if (adapter == NULL || ResetEngine == NULL ||
      ResetEngine->NodeOrdinal != 0u || ResetEngine->EngineOrdinal != 0u ||
      !adapter->RecoveryMutexInitialized)
    return STATUS_INVALID_PARAMETER;

  ExAcquireFastMutex(&adapter->RecoveryMutex);
  completedFence = AppleAgxRecoveryCurrentCompletedFence(adapter);
  status = AppleAgxRecoveryStop(adapter, AppleAgxRecoveryEngine,
                                completedFence);
  if (NT_SUCCESS(status))
    status = AppleAgxRecoveryRestart(adapter);
  if (NT_SUCCESS(status) &&
      AppleAgxRecoveryCanReportEngineReset(&adapter->Recovery)) {
    ResetEngine->LastAbortedFenceId = adapter->Recovery.LastAbortedFence;
    AppleAgxRecoveryInitialize(&adapter->Recovery);
  } else if (NT_SUCCESS(status)) {
    status = STATUS_DEVICE_HARDWARE_ERROR;
  }
  ExReleaseFastMutex(&adapter->RecoveryMutex);
  return status;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryEngineStatus(
    HANDLE Adapter, DXGKARG_QUERYENGINESTATUS *EngineStatus) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_BOOL responsive = APPLE_AGX_FALSE;

  PAGED_CODE();
  if (EngineStatus == NULL)
    return STATUS_INVALID_PARAMETER;
  EngineStatus->EngineStatus.Value = 0u;
  if (adapter != NULL && EngineStatus->NodeOrdinal == 0u &&
      EngineStatus->EngineOrdinal == 0u) {
    responsive = AppleAgxRecoveryEngineResponsive(
        adapter->BackendRuntimeStarted ? APPLE_AGX_TRUE : APPLE_AGX_FALSE,
        adapter->SubmissionWorkerStopping ? APPLE_AGX_TRUE : APPLE_AGX_FALSE,
        InterlockedCompareExchange(&adapter->ResetRequested, 0, 0) != 0
            ? APPLE_AGX_TRUE
            : APPLE_AGX_FALSE,
        AppleAgxRecoveryBackendPhase(adapter));
  }
  EngineStatus->EngineStatus.Responsive = responsive ? 1u : 0u;
  /* The WDDM contract requires QueryEngineStatus itself always to succeed. */
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiResetFromTimeout(HANDLE Adapter) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  ULONG completedFence;
  NTSTATUS status;

  PAGED_CODE();
  if (adapter == NULL || !adapter->RecoveryMutexInitialized)
    return STATUS_INVALID_PARAMETER;
  ExAcquireFastMutex(&adapter->RecoveryMutex);
  if (adapter->AdapterResetPending) {
    ExReleaseFastMutex(&adapter->RecoveryMutex);
    return STATUS_DEVICE_BUSY;
  }
  completedFence = AppleAgxRecoveryCurrentCompletedFence(adapter);
  status = AppleAgxRecoveryStop(adapter, AppleAgxRecoveryAdapter,
                                completedFence);
  if (NT_SUCCESS(status) &&
      AppleAgxRecoveryCanReportAdapterReset(&adapter->Recovery))
    adapter->AdapterResetPending = TRUE;
  else if (NT_SUCCESS(status))
    status = STATUS_DEVICE_HARDWARE_ERROR;
  ExReleaseFastMutex(&adapter->RecoveryMutex);
  return status;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiRestartFromTimeout(HANDLE Adapter) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  NTSTATUS status;

  PAGED_CODE();
  if (adapter == NULL || !adapter->RecoveryMutexInitialized)
    return STATUS_INVALID_PARAMETER;
  ExAcquireFastMutex(&adapter->RecoveryMutex);
  if (!adapter->AdapterResetPending ||
      !AppleAgxRecoveryCanReportAdapterReset(&adapter->Recovery)) {
    ExReleaseFastMutex(&adapter->RecoveryMutex);
    return STATUS_INVALID_DEVICE_STATE;
  }
  status = AppleAgxRecoveryRestart(adapter);
  if (NT_SUCCESS(status) &&
      AppleAgxRecoveryCanReportRestart(&adapter->Recovery)) {
    adapter->AdapterResetPending = FALSE;
    AppleAgxRecoveryInitialize(&adapter->Recovery);
  } else if (NT_SUCCESS(status)) {
    status = STATUS_DEVICE_HARDWARE_ERROR;
  }
  ExReleaseFastMutex(&adapter->RecoveryMutex);
  return status;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCollectDbgInfo(
    HANDLE Adapter, const DXGKARG_COLLECTDBGINFO *CollectDbgInfo) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_TDR_DEBUG_SNAPSHOT snapshot;
  SIZE_T bytes;
  BOOLEAN recoveryLocked = FALSE;

  PAGED_CODE();
  if (CollectDbgInfo == NULL ||
      (CollectDbgInfo->BufferSize != 0u && CollectDbgInfo->pBuffer == NULL))
    return STATUS_INVALID_PARAMETER;
  if (CollectDbgInfo->BufferSize == 0u)
    return STATUS_SUCCESS;

  RtlZeroMemory(&snapshot, sizeof(snapshot));
  snapshot.Magic = APPLE_AGX_TDR_DEBUG_MAGIC;
  snapshot.Version = APPLE_AGX_TDR_DEBUG_VERSION;
  snapshot.Size = (ULONG)sizeof(snapshot);
  snapshot.Reason = CollectDbgInfo->Reason;
  if (adapter != NULL) {
    if (adapter->RecoveryMutexInitialized) {
      ExAcquireFastMutex(&adapter->RecoveryMutex);
      recoveryLocked = TRUE;
    }
    AppleAgxRecoveryCaptureDebugScheduler(adapter, &snapshot);
    snapshot.RecoveryKind = adapter->Recovery.Kind;
    snapshot.RecoveryPhase = adapter->Recovery.Phase;
    snapshot.RecoveryLastAbortedFence =
        adapter->Recovery.LastAbortedFence;
    snapshot.BackendPhase = adapter->BackendRuntime.Phase;
    if (InterlockedCompareExchange(&adapter->ResetRequested, 0, 0) != 0)
      snapshot.Flags |= APPLE_AGX_TDR_FLAG_RESET_REQUESTED;
    if (adapter->BackendRuntimeStarted)
      snapshot.Flags |= APPLE_AGX_TDR_FLAG_RUNTIME_STARTED;
    if (InterlockedCompareExchange(&adapter->AscIrqEnabled, 0, 0) != 0)
      snapshot.Flags |= APPLE_AGX_TDR_FLAG_IRQ_ENABLED;
    if (recoveryLocked)
      ExReleaseFastMutex(&adapter->RecoveryMutex);
  }

  RtlZeroMemory(CollectDbgInfo->pBuffer, CollectDbgInfo->BufferSize);
  bytes = CollectDbgInfo->BufferSize < sizeof(snapshot)
              ? (SIZE_T)CollectDbgInfo->BufferSize
              : sizeof(snapshot);
  RtlCopyMemory(CollectDbgInfo->pBuffer, &snapshot, bytes);
  return STATUS_SUCCESS;
}
