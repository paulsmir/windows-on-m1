#include "apple_agx_backend_runtime.h"

#define APPLE_AGX_BACKEND_NULL ((void *)0)

static void AppleAgxBackendClearJob(APPLE_AGX_BACKEND_RUNTIME *Runtime) {
  Runtime->PendingFence = 0;
  Runtime->TaComplete = APPLE_AGX_BACKEND_FALSE;
  Runtime->D3Complete = APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL
AppleAgxBackendIoValid(const APPLE_AGX_BACKEND_IO *Io) {
  return Io != APPLE_AGX_BACKEND_NULL &&
         Io->Memory.Map != APPLE_AGX_BACKEND_NULL &&
         Io->Memory.Unmap != APPLE_AGX_BACKEND_NULL &&
         Io->Memory.Resolve != APPLE_AGX_BACKEND_NULL &&
         Io->Memory.FlushForDevice != APPLE_AGX_BACKEND_NULL &&
         Io->Image.Materialize != APPLE_AGX_BACKEND_NULL &&
         Io->Image.Relocate != APPLE_AGX_BACKEND_NULL &&
         Io->RenderContext.Publish != APPLE_AGX_BACKEND_NULL &&
         Io->RenderContext.Unpublish != APPLE_AGX_BACKEND_NULL &&
         Io->Queues.Create != APPLE_AGX_BACKEND_NULL &&
         Io->Queues.Destroy != APPLE_AGX_BACKEND_NULL &&
         Io->Queues.Run3d != APPLE_AGX_BACKEND_NULL &&
         Io->Queues.RunTa != APPLE_AGX_BACKEND_NULL &&
         Io->Queues.Stop != APPLE_AGX_BACKEND_NULL &&
         Io->Complete != APPLE_AGX_BACKEND_NULL;
}

static APPLE_AGX_BACKEND_BOOL
AppleAgxBackendRootsValid(const APPLE_AGX_BACKEND_IMAGE_ROOTS *Roots) {
  return Roots->Ta[0] != 0 && Roots->Ta[1] != 0 && Roots->D3[0] != 0 &&
         Roots->D3[1] != 0;
}

static APPLE_AGX_BACKEND_RUNTIME_RESULT
AppleAgxBackendStartRollback(APPLE_AGX_BACKEND_RUNTIME *Runtime,
                             APPLE_AGX_BACKEND_RUNTIME_RESULT Failure) {
  APPLE_AGX_BACKEND_BOOL cleanup_failed = APPLE_AGX_BACKEND_FALSE;

  if (Runtime->QueuesCreated) {
    if (!Runtime->Io.Queues.Destroy(Runtime->Io.Context))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->QueuesCreated = APPLE_AGX_BACKEND_FALSE;
  }
  if (Runtime->ContextPublished) {
    if (!Runtime->Io.RenderContext.Unpublish(Runtime->Io.Context))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->ContextPublished = APPLE_AGX_BACKEND_FALSE;
  }
  if (Runtime->Firmware.CompletedMask != 0 &&
      AppleAgxFirmwareRollback(&Runtime->Firmware, &Runtime->Io.Firmware) !=
          AppleAgxFirmwareResultOk)
    cleanup_failed = APPLE_AGX_BACKEND_TRUE;
  if (Runtime->ArenaMapped) {
    if (!Runtime->Io.Memory.Unmap(Runtime->Io.Context,
                                  Runtime->ArenaCpuAddress,
                                  Runtime->ArenaBytes))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->ArenaMapped = APPLE_AGX_BACKEND_FALSE;
  }
  Runtime->Phase = cleanup_failed ? AppleAgxBackendRuntimeFailed
                                  : AppleAgxBackendRuntimeStopped;
  return cleanup_failed ? AppleAgxBackendRuntimeResultCleanupFailed : Failure;
}

void AppleAgxBackendRuntimeInitialize(APPLE_AGX_BACKEND_RUNTIME *Runtime,
                                      APPLE_AGX_BACKEND_U64 ContextIdentity) {
  unsigned char *bytes;
  APPLE_AGX_BACKEND_U32 index;

  if (Runtime == APPLE_AGX_BACKEND_NULL)
    return;
  bytes = (unsigned char *)Runtime;
  for (index = 0; index < (APPLE_AGX_BACKEND_U32)sizeof(*Runtime); ++index)
    bytes[index] = 0;
  Runtime->ContextIdentity = ContextIdentity;
  Runtime->Phase = AppleAgxBackendRuntimeStopped;
  AppleAgxFirmwareInitialize(&Runtime->Firmware);
}

APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStart(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, const APPLE_AGX_BACKEND_IO *Io) {
  APPLE_AGX_FIRMWARE_RESULT firmware_result;

  if (Runtime == APPLE_AGX_BACKEND_NULL || !AppleAgxBackendIoValid(Io) ||
      Runtime->ContextIdentity == 0)
    return AppleAgxBackendRuntimeResultInvalidArgument;
  if (Runtime->Phase != AppleAgxBackendRuntimeStopped)
    return AppleAgxBackendRuntimeResultInvalidState;

  Runtime->Io = *Io;
  Runtime->Phase = AppleAgxBackendRuntimeStarting;
  if (!Runtime->Io.Memory.Map(Runtime->Io.Context, &Runtime->ArenaCpuAddress,
                              &Runtime->ArenaGpuAddress,
                              &Runtime->ArenaBytes))
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultMemoryFailed);
  Runtime->ArenaMapped = APPLE_AGX_BACKEND_TRUE;
  if (Runtime->ArenaCpuAddress == APPLE_AGX_BACKEND_NULL ||
      Runtime->ArenaGpuAddress == 0 || Runtime->ArenaBytes == 0)
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultMemoryFailed);

  if (!Runtime->Io.Image.Materialize(Runtime->Io.Context,
                                     Runtime->ArenaCpuAddress,
                                     Runtime->ArenaBytes, &Runtime->Roots) ||
      !AppleAgxBackendRootsValid(&Runtime->Roots))
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultImageFailed);

  AppleAgxFirmwareInitialize(&Runtime->Firmware);
  firmware_result =
      AppleAgxFirmwareStart(&Runtime->Firmware, &Runtime->Io.Firmware);
  if (firmware_result != AppleAgxFirmwareResultOk)
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultFirmwareFailed);

  if (!Runtime->Io.RenderContext.Publish(Runtime->Io.Context))
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultContextFailed);
  Runtime->ContextPublished = APPLE_AGX_BACKEND_TRUE;

  if (!Runtime->Io.Queues.Create(Runtime->Io.Context))
    return AppleAgxBackendStartRollback(
        Runtime, AppleAgxBackendRuntimeResultQueueFailed);
  Runtime->QueuesCreated = APPLE_AGX_BACKEND_TRUE;
  Runtime->Phase = AppleAgxBackendRuntimeReady;
  return AppleAgxBackendRuntimeResultOk;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxBackendSubmissionValid(
    const APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  return Submission != APPLE_AGX_BACKEND_NULL &&
         Submission->ContextIdentity == Runtime->ContextIdentity &&
         Submission->PrivateData != APPLE_AGX_BACKEND_NULL &&
         Submission->PrivateDataBytes != 0 &&
         Submission->PrivateDataStart < Submission->PrivateDataEnd &&
         Submission->PrivateDataEnd <= Submission->PrivateDataBytes &&
         Submission->Fence != 0;
}

static APPLE_AGX_BACKEND_BOOL
AppleAgxBackendJobValid(const APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  return Job->TaWorkAddress != 0 && Job->D3WorkAddress != 0 &&
         Job->TaExpectedStamp != 0 && Job->D3ExpectedStamp != 0;
}

static void AppleAgxBackendComplete(APPLE_AGX_BACKEND_RUNTIME *Runtime,
                                    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  APPLE_AGX_BACKEND_U32 fence = Runtime->PendingFence;
  AppleAgxBackendClearJob(Runtime);
  Runtime->Io.Complete(Runtime->Io.Context, fence, Status);
}

APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeSubmit(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  const unsigned char *submission_bytes = APPLE_AGX_BACKEND_NULL;
  APPLE_AGX_BACKEND_U32 submission_byte_count = 0;

  if (Runtime == APPLE_AGX_BACKEND_NULL)
    return AppleAgxBackendRuntimeResultInvalidArgument;
  if (Runtime->Phase == AppleAgxBackendRuntimeSubmitted)
    return AppleAgxBackendRuntimeResultBusy;
  if (Runtime->Phase != AppleAgxBackendRuntimeReady)
    return AppleAgxBackendRuntimeResultInvalidState;
  if (!AppleAgxBackendSubmissionValid(Runtime, Submission))
    return AppleAgxBackendRuntimeResultInvalidArgument;

  if (!Runtime->Io.Memory.Resolve(Runtime->Io.Context, Submission,
                                  &submission_bytes,
                                  &submission_byte_count) ||
      submission_bytes == APPLE_AGX_BACKEND_NULL ||
      submission_byte_count !=
          Submission->PrivateDataEnd - Submission->PrivateDataStart)
    return AppleAgxBackendRuntimeResultMemoryFailed;
  if (!Runtime->Io.Image.Relocate(
          Runtime->Io.Context, Runtime->ArenaCpuAddress, Runtime->ArenaBytes,
          &Runtime->Roots, submission_bytes, submission_byte_count, Submission,
          &Runtime->PendingJob) ||
      !AppleAgxBackendJobValid(&Runtime->PendingJob))
    return AppleAgxBackendRuntimeResultImageFailed;
  if (!Runtime->Io.Memory.FlushForDevice(
          Runtime->Io.Context, Runtime->ArenaCpuAddress, Runtime->ArenaBytes))
    return AppleAgxBackendRuntimeResultMemoryFailed;

  Runtime->PendingFence = Submission->Fence;
  Runtime->TaComplete = APPLE_AGX_BACKEND_FALSE;
  Runtime->D3Complete = APPLE_AGX_BACKEND_FALSE;
  if (!Runtime->Io.Queues.Run3d(Runtime->Io.Context, &Runtime->PendingJob,
                                Runtime->PendingFence)) {
    AppleAgxBackendClearJob(Runtime);
    return AppleAgxBackendRuntimeResultQueueFailed;
  }
  if (!Runtime->Io.Queues.RunTa(Runtime->Io.Context, &Runtime->PendingJob,
                                Runtime->PendingFence)) {
    (void)Runtime->Io.Queues.Stop(Runtime->Io.Context, Runtime->PendingFence);
    AppleAgxBackendComplete(Runtime, AppleAgxBackendCompletionFaulted);
    Runtime->Phase = AppleAgxBackendRuntimeFailed;
    return AppleAgxBackendRuntimeResultQueueFailed;
  }
  Runtime->Phase = AppleAgxBackendRuntimeSubmitted;
  return AppleAgxBackendRuntimeResultOk;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxBackendStampReached(
    APPLE_AGX_BACKEND_U32 Actual, APPLE_AGX_BACKEND_U32 Expected) {
  return (APPLE_AGX_BACKEND_U32)(Actual - Expected) < 0x80000000u;
}

APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeObserve(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_OBSERVATION *Observation) {
  APPLE_AGX_BACKEND_BOOL *complete;
  APPLE_AGX_BACKEND_U32 expected_event;
  APPLE_AGX_BACKEND_U32 expected_stamp;
  APPLE_AGX_BACKEND_U32 expected_done;

  if (Runtime == APPLE_AGX_BACKEND_NULL ||
      Observation == APPLE_AGX_BACKEND_NULL)
    return AppleAgxBackendRuntimeResultInvalidArgument;
  if (Runtime->Phase != AppleAgxBackendRuntimeSubmitted)
    return AppleAgxBackendRuntimeResultInvalidState;
  if (Observation->Status == AppleAgxBackendObservationFault) {
    APPLE_AGX_BACKEND_BOOL stopped = Runtime->Io.Queues.Stop(
        Runtime->Io.Context, Runtime->PendingFence);
    AppleAgxBackendComplete(Runtime, AppleAgxBackendCompletionFaulted);
    (void)stopped;
    Runtime->Phase = AppleAgxBackendRuntimeFailed;
    return AppleAgxBackendRuntimeResultFaulted;
  }
  if (Observation->Status != AppleAgxBackendObservationComplete)
    return AppleAgxBackendRuntimeResultInvalidArgument;

  if (Observation->Queue == AppleAgxBackendQueueTa) {
    complete = &Runtime->TaComplete;
    expected_event = Runtime->PendingJob.TaEvent;
    expected_stamp = Runtime->PendingJob.TaExpectedStamp;
    expected_done = Runtime->PendingJob.TaExpectedDonePointer;
  } else if (Observation->Queue == AppleAgxBackendQueue3d) {
    complete = &Runtime->D3Complete;
    expected_event = Runtime->PendingJob.D3Event;
    expected_stamp = Runtime->PendingJob.D3ExpectedStamp;
    expected_done = Runtime->PendingJob.D3ExpectedDonePointer;
  } else {
    return AppleAgxBackendRuntimeResultInvalidArgument;
  }
  if (*complete || Observation->Event != expected_event ||
      Observation->DonePointer != expected_done ||
      !AppleAgxBackendStampReached(Observation->Stamp, expected_stamp))
    return AppleAgxBackendRuntimeResultInvalidArgument;
  *complete = APPLE_AGX_BACKEND_TRUE;
  if (Runtime->TaComplete && Runtime->D3Complete) {
    AppleAgxBackendComplete(Runtime, AppleAgxBackendCompletionSuccess);
    Runtime->Phase = AppleAgxBackendRuntimeReady;
  }
  return AppleAgxBackendRuntimeResultOk;
}

APPLE_AGX_BACKEND_RUNTIME_RESULT
AppleAgxBackendRuntimeStop(APPLE_AGX_BACKEND_RUNTIME *Runtime) {
  APPLE_AGX_BACKEND_BOOL cleanup_failed = APPLE_AGX_BACKEND_FALSE;
  APPLE_AGX_BACKEND_U32 pending_fence;

  if (Runtime == APPLE_AGX_BACKEND_NULL)
    return AppleAgxBackendRuntimeResultInvalidArgument;
  if (Runtime->Phase == AppleAgxBackendRuntimeStopped)
    return AppleAgxBackendRuntimeResultOk;
  if (Runtime->Phase != AppleAgxBackendRuntimeReady &&
      Runtime->Phase != AppleAgxBackendRuntimeSubmitted &&
      Runtime->Phase != AppleAgxBackendRuntimeFailed)
    return AppleAgxBackendRuntimeResultInvalidState;

  pending_fence = Runtime->PendingFence;
  Runtime->Phase = AppleAgxBackendRuntimeStopping;
  if (Runtime->QueuesCreated) {
    APPLE_AGX_BACKEND_BOOL stopped =
        Runtime->Io.Queues.Stop(Runtime->Io.Context, pending_fence);
    if (!stopped)
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    if (pending_fence != 0)
      AppleAgxBackendComplete(Runtime, stopped
                                          ? AppleAgxBackendCompletionCancelled
                                          : AppleAgxBackendCompletionFaulted);
    if (!Runtime->Io.Queues.Destroy(Runtime->Io.Context))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->QueuesCreated = APPLE_AGX_BACKEND_FALSE;
  }
  if (Runtime->ContextPublished) {
    if (!Runtime->Io.RenderContext.Unpublish(Runtime->Io.Context))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->ContextPublished = APPLE_AGX_BACKEND_FALSE;
  }
  if (AppleAgxFirmwareRollback(&Runtime->Firmware, &Runtime->Io.Firmware) !=
      AppleAgxFirmwareResultOk)
    cleanup_failed = APPLE_AGX_BACKEND_TRUE;
  if (Runtime->ArenaMapped) {
    if (!Runtime->Io.Memory.Unmap(Runtime->Io.Context,
                                  Runtime->ArenaCpuAddress,
                                  Runtime->ArenaBytes))
      cleanup_failed = APPLE_AGX_BACKEND_TRUE;
    else
      Runtime->ArenaMapped = APPLE_AGX_BACKEND_FALSE;
  }
  Runtime->Phase = cleanup_failed ? AppleAgxBackendRuntimeFailed
                                  : AppleAgxBackendRuntimeStopped;
  return cleanup_failed ? AppleAgxBackendRuntimeResultCleanupFailed
                        : AppleAgxBackendRuntimeResultOk;
}
