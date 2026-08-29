#ifndef APPLE_AGX_SCHEDULER_H
#define APPLE_AGX_SCHEDULER_H

#include "apple_agx_state.h"

#define APPLE_AGX_SCHEDULER_NODE_COUNT 1u
#define APPLE_AGX_SCHEDULER_ENGINE_COUNT 1u
#define APPLE_AGX_SCHEDULER_ENGINE_AFFINITY 1u

typedef struct _APPLE_AGX_SCHEDULER_CONTEXT {
  APPLE_AGX_U32 NodeOrdinal;
  APPLE_AGX_U32 EngineAffinity;
  APPLE_AGX_BOOL Active;
} APPLE_AGX_SCHEDULER_CONTEXT;

typedef struct _APPLE_AGX_PREEMPTION {
  APPLE_AGX_U32 PreemptionFence;
  APPLE_AGX_U32 LastCompletedFence;
} APPLE_AGX_PREEMPTION;

typedef struct _APPLE_AGX_SCHEDULER {
  APPLE_AGX_U32 CompletedFence;
  APPLE_AGX_U32 PendingPreemptionFence;
  APPLE_AGX_COUNT ContextCount;
  APPLE_AGX_BOOL PreemptionPending;
  APPLE_AGX_BOOL Responsive;
} APPLE_AGX_SCHEDULER;

void AppleAgxSchedulerInitialize(APPLE_AGX_SCHEDULER *Scheduler);
void AppleAgxSchedulerContextInitialize(
    APPLE_AGX_SCHEDULER_CONTEXT *Context);
APPLE_AGX_BOOL AppleAgxSchedulerValidateEngine(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal);
APPLE_AGX_BOOL AppleAgxSchedulerEngineResponsive(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal);
APPLE_AGX_BOOL AppleAgxSchedulerCreateContext(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_SCHEDULER_CONTEXT *Context,
    APPLE_AGX_U32 NodeOrdinal, APPLE_AGX_U32 EngineAffinity);
APPLE_AGX_BOOL AppleAgxSchedulerDestroyContext(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_SCHEDULER_CONTEXT *Context);
APPLE_AGX_BOOL AppleAgxSchedulerCanCompleteFence(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 Fence);
APPLE_AGX_BOOL AppleAgxSchedulerCompleteFence(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 Fence);
APPLE_AGX_U32 AppleAgxSchedulerCurrentFence(
    const APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal);
APPLE_AGX_BOOL AppleAgxSchedulerBeginPreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 PreemptionFence,
    APPLE_AGX_PREEMPTION *Preemption);
APPLE_AGX_BOOL AppleAgxSchedulerAcknowledgePreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 PreemptionFence);
APPLE_AGX_BOOL AppleAgxSchedulerAbortPreemption(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 PreemptionFence);
APPLE_AGX_BOOL AppleAgxSchedulerResetEngine(
    APPLE_AGX_SCHEDULER *Scheduler, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 *LastAbortedFence);

#endif /* APPLE_AGX_SCHEDULER_H */
