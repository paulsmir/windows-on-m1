#include "apple_agx_render_job.h"

#define APPLE_AGX_RENDER_JOB_NULL ((void *)0)

void AppleAgxRenderJobInitialize(APPLE_AGX_RENDER_JOB *Job) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL)
    return;
  Job->Phase = AppleAgxRenderJobEmpty;
  Job->Fence = 0u;
  Job->TaComplete = APPLE_AGX_FALSE;
  Job->D3Complete = APPLE_AGX_FALSE;
  Job->FenceReported = APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxRenderJobPrepare(
    APPLE_AGX_RENDER_JOB *Job,
    const APPLE_AGX_SUBMISSION *Submission,
    const APPLE_AGX_WORK_QUEUE *TaQueue,
    const APPLE_AGX_WORK_QUEUE *D3Queue,
    APPLE_AGX_U64 TaWorkCommandAddress,
    APPLE_AGX_U32 TaExpectedStamp,
    APPLE_AGX_U64 D3WorkCommandAddress,
    APPLE_AGX_U32 D3ExpectedStamp) {
  APPLE_AGX_WORK_QUEUE_ITEM taItem;
  APPLE_AGX_WORK_QUEUE_ITEM d3Item;

  if (Job == APPLE_AGX_RENDER_JOB_NULL ||
      Submission == APPLE_AGX_RENDER_JOB_NULL ||
      TaQueue == APPLE_AGX_RENDER_JOB_NULL ||
      D3Queue == APPLE_AGX_RENDER_JOB_NULL ||
      Job->Phase != AppleAgxRenderJobEmpty ||
      Submission->Kind != AppleAgxSubmissionGdi ||
      TaQueue->QueueType != (APPLE_AGX_U32)AppleAgxWorkQueueTa ||
      D3Queue->QueueType != (APPLE_AGX_U32)AppleAgxWorkQueue3d ||
      !AppleAgxWorkQueuePrepare(TaQueue, Submission, TaWorkCommandAddress,
                                TaExpectedStamp, &taItem) ||
      !AppleAgxWorkQueuePrepare(D3Queue, Submission, D3WorkCommandAddress,
                                D3ExpectedStamp, &d3Item))
    return APPLE_AGX_FALSE;

  Job->Fence = Submission->Fence;
  Job->TaItem = taItem;
  Job->D3Item = d3Item;
  Job->TaComplete = APPLE_AGX_FALSE;
  Job->D3Complete = APPLE_AGX_FALSE;
  Job->FenceReported = APPLE_AGX_FALSE;
  Job->Phase = AppleAgxRenderJobPrepared;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRenderJobCommit(
    APPLE_AGX_RENDER_JOB *Job,
    APPLE_AGX_WORK_QUEUE *TaQueue, APPLE_AGX_U64 *TaRing,
    APPLE_AGX_U32 TaRingCount,
    APPLE_AGX_WORK_QUEUE *D3Queue, APPLE_AGX_U64 *D3Ring,
    APPLE_AGX_U32 D3RingCount) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL ||
      TaQueue == APPLE_AGX_RENDER_JOB_NULL ||
      D3Queue == APPLE_AGX_RENDER_JOB_NULL ||
      TaRing == APPLE_AGX_RENDER_JOB_NULL ||
      D3Ring == APPLE_AGX_RENDER_JOB_NULL ||
      Job->Phase != AppleAgxRenderJobPrepared ||
      !AppleAgxWorkQueueCanCommit(TaQueue, &Job->TaItem, TaRingCount) ||
      !AppleAgxWorkQueueCanCommit(D3Queue, &Job->D3Item, D3RingCount))
    return APPLE_AGX_FALSE;

  if (!AppleAgxWorkQueueCommit(D3Queue, &Job->D3Item, D3Ring, D3RingCount) ||
      !AppleAgxWorkQueueCommit(TaQueue, &Job->TaItem, TaRing, TaRingCount))
    return APPLE_AGX_FALSE;
  Job->Phase = AppleAgxRenderJobSubmitted;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL AppleAgxRenderJobObserve(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_WORK_QUEUE *Queue,
    APPLE_AGX_U32 EventNumber, APPLE_AGX_U32 ObservedStamp,
    APPLE_AGX_U32 GpuDonePointer, APPLE_AGX_BOOL *Complete) {
  APPLE_AGX_U32 fence;

  if (Job == APPLE_AGX_RENDER_JOB_NULL ||
      Queue == APPLE_AGX_RENDER_JOB_NULL ||
      Complete == APPLE_AGX_RENDER_JOB_NULL ||
      Job->Phase != AppleAgxRenderJobSubmitted || *Complete ||
      !AppleAgxWorkQueueObserveCompletion(Queue, EventNumber, ObservedStamp,
                                          GpuDonePointer, &fence) ||
      fence != Job->Fence)
    return APPLE_AGX_FALSE;
  *Complete = APPLE_AGX_TRUE;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRenderJobObserveTa(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_WORK_QUEUE *TaQueue,
    APPLE_AGX_U32 EventNumber, APPLE_AGX_U32 ObservedStamp,
    APPLE_AGX_U32 GpuDonePointer) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL)
    return APPLE_AGX_FALSE;
  return AppleAgxRenderJobObserve(Job, TaQueue, EventNumber, ObservedStamp,
                                  GpuDonePointer, &Job->TaComplete);
}

APPLE_AGX_BOOL AppleAgxRenderJobObserve3d(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_WORK_QUEUE *D3Queue,
    APPLE_AGX_U32 EventNumber, APPLE_AGX_U32 ObservedStamp,
    APPLE_AGX_U32 GpuDonePointer) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL)
    return APPLE_AGX_FALSE;
  return AppleAgxRenderJobObserve(Job, D3Queue, EventNumber, ObservedStamp,
                                  GpuDonePointer, &Job->D3Complete);
}

APPLE_AGX_BOOL AppleAgxRenderJobTakeCompletedFence(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_U32 *CompletedFence) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL ||
      CompletedFence == APPLE_AGX_RENDER_JOB_NULL ||
      Job->Phase != AppleAgxRenderJobSubmitted || !Job->TaComplete ||
      !Job->D3Complete || Job->FenceReported)
    return APPLE_AGX_FALSE;
  *CompletedFence = Job->Fence;
  Job->FenceReported = APPLE_AGX_TRUE;
  Job->Phase = AppleAgxRenderJobComplete;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRenderJobFault(
    APPLE_AGX_RENDER_JOB *Job,
    APPLE_AGX_WORK_QUEUE *TaQueue,
    APPLE_AGX_WORK_QUEUE *D3Queue) {
  if (Job == APPLE_AGX_RENDER_JOB_NULL ||
      TaQueue == APPLE_AGX_RENDER_JOB_NULL ||
      D3Queue == APPLE_AGX_RENDER_JOB_NULL ||
      Job->Phase != AppleAgxRenderJobSubmitted)
    return APPLE_AGX_FALSE;
  if (TaQueue->HasPending)
    (void)AppleAgxWorkQueueAbort(TaQueue, Job->Fence);
  if (D3Queue->HasPending)
    (void)AppleAgxWorkQueueAbort(D3Queue, Job->Fence);
  Job->Phase = AppleAgxRenderJobFaulted;
  return APPLE_AGX_TRUE;
}
