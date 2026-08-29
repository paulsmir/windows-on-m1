#include "apple_agx_scheduler.h"

#include <assert.h>

static void test_one_engine_topology_rejects_invalid_coordinates(void) {
  APPLE_AGX_SCHEDULER scheduler;

  AppleAgxSchedulerInitialize(&scheduler);
  assert(AppleAgxSchedulerValidateEngine(&scheduler, 0, 0));
  assert(!AppleAgxSchedulerValidateEngine(&scheduler, 1, 0));
  assert(!AppleAgxSchedulerValidateEngine(&scheduler, 0, 1));
  assert(AppleAgxSchedulerEngineResponsive(&scheduler, 0, 0));
}

static void test_context_lifetime_is_owned_by_one_engine(void) {
  APPLE_AGX_SCHEDULER scheduler;
  APPLE_AGX_SCHEDULER_CONTEXT context;

  AppleAgxSchedulerInitialize(&scheduler);
  AppleAgxSchedulerContextInitialize(&context);
  assert(!AppleAgxSchedulerCreateContext(&scheduler, &context, 1, 1));
  assert(!AppleAgxSchedulerCreateContext(&scheduler, &context, 0, 2));
  assert(AppleAgxSchedulerCreateContext(&scheduler, &context, 0, 1));
  assert(!AppleAgxSchedulerCreateContext(&scheduler, &context, 0, 1));
  assert(scheduler.ContextCount == 1);
  assert(AppleAgxSchedulerDestroyContext(&scheduler, &context));
  assert(!AppleAgxSchedulerDestroyContext(&scheduler, &context));
  assert(scheduler.ContextCount == 0);
}

static void test_completed_fence_is_monotonic_and_queryable(void) {
  APPLE_AGX_SCHEDULER scheduler;

  AppleAgxSchedulerInitialize(&scheduler);
  assert(AppleAgxSchedulerCurrentFence(&scheduler, 0, 0) == 0);
  assert(!AppleAgxSchedulerCanCompleteFence(&scheduler, 0, 0, 0));
  assert(AppleAgxSchedulerCanCompleteFence(&scheduler, 0, 0, 1));
  assert(!AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 0));
  assert(AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 1));
  assert(!AppleAgxSchedulerCanCompleteFence(&scheduler, 0, 0, 1));
  assert(!AppleAgxSchedulerCanCompleteFence(&scheduler, 1, 0, 2));
  assert(AppleAgxSchedulerCanCompleteFence(&scheduler, 0, 0, 3));
  assert(!AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 1));
  assert(AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 3));
  assert(!AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 2));
  assert(AppleAgxSchedulerCurrentFence(&scheduler, 0, 0) == 3);
}

static void test_idle_preemption_requires_acknowledgement(void) {
  APPLE_AGX_SCHEDULER scheduler;
  APPLE_AGX_PREEMPTION preemption;

  AppleAgxSchedulerInitialize(&scheduler);
  assert(!AppleAgxSchedulerBeginPreemption(&scheduler, 1, 0, 7,
                                           &preemption));
  assert(AppleAgxSchedulerBeginPreemption(&scheduler, 0, 0, 7,
                                          &preemption));
  assert(preemption.PreemptionFence == 7);
  assert(preemption.LastCompletedFence == 0);
  assert(!AppleAgxSchedulerBeginPreemption(&scheduler, 0, 0, 8,
                                           &preemption));
  assert(!AppleAgxSchedulerAcknowledgePreemption(&scheduler, 8));
  assert(AppleAgxSchedulerAcknowledgePreemption(&scheduler, 7));
  assert(AppleAgxSchedulerBeginPreemption(&scheduler, 0, 0, 8,
                                          &preemption));
}

static void test_failed_preemption_delivery_can_be_retried(void) {
  APPLE_AGX_SCHEDULER scheduler;
  APPLE_AGX_PREEMPTION preemption;

  AppleAgxSchedulerInitialize(&scheduler);
  assert(AppleAgxSchedulerBeginPreemption(&scheduler, 0, 0, 9,
                                          &preemption));
  assert(!AppleAgxSchedulerAbortPreemption(&scheduler, 8));
  assert(AppleAgxSchedulerAbortPreemption(&scheduler, 9));
  assert(AppleAgxSchedulerBeginPreemption(&scheduler, 0, 0, 9,
                                          &preemption));
}

static void test_reset_reports_last_aborted_fence_and_restores_progress(void) {
  APPLE_AGX_SCHEDULER scheduler;
  APPLE_AGX_U32 last_aborted = 99;

  AppleAgxSchedulerInitialize(&scheduler);
  assert(AppleAgxSchedulerCompleteFence(&scheduler, 0, 0, 1));
  assert(!AppleAgxSchedulerResetEngine(&scheduler, 0, 1, &last_aborted));
  assert(AppleAgxSchedulerResetEngine(&scheduler, 0, 0, &last_aborted));
  assert(last_aborted == 1);
  assert(AppleAgxSchedulerEngineResponsive(&scheduler, 0, 0));
  assert(AppleAgxSchedulerCurrentFence(&scheduler, 0, 0) == 1);
}

int main(void) {
  test_one_engine_topology_rejects_invalid_coordinates();
  test_context_lifetime_is_owned_by_one_engine();
  test_completed_fence_is_monotonic_and_queryable();
  test_idle_preemption_requires_acknowledgement();
  test_failed_preemption_delivery_can_be_retried();
  test_reset_reports_last_aborted_fence_and_restores_progress();
  return 0;
}
