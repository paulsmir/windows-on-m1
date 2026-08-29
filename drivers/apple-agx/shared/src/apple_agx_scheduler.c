#include "apple_agx_scheduler.h"

#define APPLE_AGX_NULL ((void *)0)

void AppleAgxSchedulerInitialize(APPLE_AGX_SCHEDULER *Scheduler) {
  if (Scheduler == APPLE_AGX_NULL)
    return;
  Scheduler->CompletedFence = 0;
  Scheduler->PendingPreemptionFence = 0;
  Scheduler->ContextCount = 0;
  Scheduler->PreemptionPending = APPLE_AGX_FALSE;
  Scheduler->Responsive = APPLE_AGX_TRUE;
}

void AppleAgxSchedulerContextInitialize(
    APPLE_AGX_SCHEDULER_CONTEXT *Context) {
  if (Context == APPLE_AGX_NULL)
    return;
  Context->NodeOrdinal = 0;
  Context->EngineAffinity = 0;
  Context->Active = APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxSchedulerValidateEngine(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal) {
  if (Scheduler == APPLE_AGX_NULL ||
      NodeOrdinal >= APPLE_AGX_SCHEDULER_NODE_COUNT ||
      EngineOrdinal >= APPLE_AGX_SCHEDULER_ENGINE_COUNT)
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerEngineResponsive(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal) {
  if (!AppleAgxSchedulerValidateEngine(Scheduler, NodeOrdinal, EngineOrdinal))
    return APPLE_AGX_FALSE;
  return Scheduler->Responsive;
}

APPLE_AGX_BOOL AppleAgxSchedulerCreateContext(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_SCHEDULER_CONTEXT *Context,
    APPLE_AGX_U32 NodeOrdinal, APPLE_AGX_U32 EngineAffinity) {
  if (Scheduler == APPLE_AGX_NULL || Context == APPLE_AGX_NULL ||
      Context->Active || NodeOrdinal != 0 ||
      EngineAffinity != APPLE_AGX_SCHEDULER_ENGINE_AFFINITY)
    return APPLE_AGX_FALSE;
  Context->NodeOrdinal = NodeOrdinal;
  Context->EngineAffinity = EngineAffinity;
  Context->Active = APPLE_AGX_TRUE;
  ++Scheduler->ContextCount;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerDestroyContext(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_SCHEDULER_CONTEXT *Context) {
  if (Scheduler == APPLE_AGX_NULL || Context == APPLE_AGX_NULL ||
      !Context->Active || Scheduler->ContextCount == 0)
    return APPLE_AGX_FALSE;
  Context->NodeOrdinal = 0;
  Context->EngineAffinity = 0;
  Context->Active = APPLE_AGX_FALSE;
  --Scheduler->ContextCount;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerCompleteFence(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 Fence) {
  if (!AppleAgxSchedulerCanCompleteFence(Scheduler, NodeOrdinal,
                                         EngineOrdinal, Fence))
    return APPLE_AGX_FALSE;
  Scheduler->CompletedFence = Fence;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerCanCompleteFence(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 Fence) {
  APPLE_AGX_U32 distance;

  if (!AppleAgxSchedulerValidateEngine(Scheduler, NodeOrdinal, EngineOrdinal) ||
      Fence == 0u)
    return APPLE_AGX_FALSE;
  distance = Fence - Scheduler->CompletedFence;
  return distance != 0u && distance < 0x80000000u ? APPLE_AGX_TRUE
                                                   : APPLE_AGX_FALSE;
}

APPLE_AGX_U32 AppleAgxSchedulerCurrentFence(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal) {
  if (!AppleAgxSchedulerValidateEngine(Scheduler, NodeOrdinal, EngineOrdinal))
    return 0;
  return Scheduler->CompletedFence;
}

APPLE_AGX_BOOL AppleAgxSchedulerBeginPreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 PreemptionFence,
    APPLE_AGX_PREEMPTION *Preemption) {
  if (!AppleAgxSchedulerValidateEngine(Scheduler, NodeOrdinal, EngineOrdinal) ||
      Preemption == APPLE_AGX_NULL || PreemptionFence == 0 ||
      Scheduler->PreemptionPending)
    return APPLE_AGX_FALSE;
  Scheduler->PendingPreemptionFence = PreemptionFence;
  Scheduler->PreemptionPending = APPLE_AGX_TRUE;
  Preemption->PreemptionFence = PreemptionFence;
  Preemption->LastCompletedFence = Scheduler->CompletedFence;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerAcknowledgePreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 PreemptionFence) {
  if (Scheduler == APPLE_AGX_NULL || !Scheduler->PreemptionPending ||
      Scheduler->PendingPreemptionFence != PreemptionFence)
    return APPLE_AGX_FALSE;
  Scheduler->PendingPreemptionFence = 0;
  Scheduler->PreemptionPending = APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerAbortPreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 PreemptionFence) {
  if (Scheduler == APPLE_AGX_NULL || !Scheduler->PreemptionPending ||
      Scheduler->PendingPreemptionFence != PreemptionFence)
    return APPLE_AGX_FALSE;
  Scheduler->PendingPreemptionFence = 0;
  Scheduler->PreemptionPending = APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSchedulerResetEngine(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 *LastAbortedFence) {
  if (!AppleAgxSchedulerValidateEngine(Scheduler, NodeOrdinal, EngineOrdinal) ||
      LastAbortedFence == APPLE_AGX_NULL)
    return APPLE_AGX_FALSE;
  *LastAbortedFence = Scheduler->CompletedFence;
  Scheduler->PendingPreemptionFence = 0;
  Scheduler->PreemptionPending = APPLE_AGX_FALSE;
  Scheduler->Responsive = APPLE_AGX_TRUE;
  return APPLE_AGX_TRUE;
}
