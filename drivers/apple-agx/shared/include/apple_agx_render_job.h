#ifndef APPLE_AGX_RENDER_JOB_H
#define APPLE_AGX_RENDER_JOB_H

#include "apple_agx_work_queue.h"

typedef enum _APPLE_AGX_RENDER_JOB_PHASE {
  AppleAgxRenderJobEmpty = 0,
  AppleAgxRenderJobPrepared,
  AppleAgxRenderJobSubmitted,
  AppleAgxRenderJobComplete,
  AppleAgxRenderJobFaulted,
} APPLE_AGX_RENDER_JOB_PHASE;

typedef struct _APPLE_AGX_RENDER_JOB {
  APPLE_AGX_RENDER_JOB_PHASE Phase;
  APPLE_AGX_U32 Fence;
  APPLE_AGX_BOOL TaComplete;
  APPLE_AGX_BOOL D3Complete;
  APPLE_AGX_BOOL FenceReported;
  APPLE_AGX_WORK_QUEUE_ITEM TaItem;
  APPLE_AGX_WORK_QUEUE_ITEM D3Item;
} APPLE_AGX_RENDER_JOB;

void AppleAgxRenderJobInitialize(APPLE_AGX_RENDER_JOB *Job);
APPLE_AGX_BOOL AppleAgxRenderJobPrepare(
    APPLE_AGX_RENDER_JOB *Job,
    const APPLE_AGX_SUBMISSION *Submission,
    const APPLE_AGX_WORK_QUEUE *TaQueue,
    const APPLE_AGX_WORK_QUEUE *D3Queue,
    APPLE_AGX_U64 TaWorkCommandAddress,
    APPLE_AGX_U32 TaExpectedStamp,
    APPLE_AGX_U64 D3WorkCommandAddress,
    APPLE_AGX_U32 D3ExpectedStamp);
APPLE_AGX_BOOL AppleAgxRenderJobCommit(
    APPLE_AGX_RENDER_JOB *Job,
    APPLE_AGX_WORK_QUEUE *TaQueue, APPLE_AGX_U64 *TaRing,
    APPLE_AGX_U32 TaRingCount,
    APPLE_AGX_WORK_QUEUE *D3Queue, APPLE_AGX_U64 *D3Ring,
    APPLE_AGX_U32 D3RingCount);
APPLE_AGX_BOOL AppleAgxRenderJobObserveTa(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_WORK_QUEUE *TaQueue,
    APPLE_AGX_U32 EventNumber, APPLE_AGX_U32 ObservedStamp,
    APPLE_AGX_U32 GpuDonePointer);
APPLE_AGX_BOOL AppleAgxRenderJobObserve3d(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_WORK_QUEUE *D3Queue,
    APPLE_AGX_U32 EventNumber, APPLE_AGX_U32 ObservedStamp,
    APPLE_AGX_U32 GpuDonePointer);
APPLE_AGX_BOOL AppleAgxRenderJobTakeCompletedFence(
    APPLE_AGX_RENDER_JOB *Job, APPLE_AGX_U32 *CompletedFence);
APPLE_AGX_BOOL AppleAgxRenderJobFault(
    APPLE_AGX_RENDER_JOB *Job,
    APPLE_AGX_WORK_QUEUE *TaQueue,
    APPLE_AGX_WORK_QUEUE *D3Queue);

#endif /* APPLE_AGX_RENDER_JOB_H */
