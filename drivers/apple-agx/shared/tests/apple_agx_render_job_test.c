#include "apple_agx_render_job.h"

#include <assert.h>

static APPLE_AGX_SUBMISSION submission(unsigned int fence) {
  APPLE_AGX_SUBMISSION value;
  assert(AppleAgxSubmissionDescribe(fence, 0u, 0u, 1u, 0x100000ULL,
                                    0x1000u, 0u, 0x40u, 0u, &value));
  return value;
}

static void queues(APPLE_AGX_WORK_QUEUE *ta, APPLE_AGX_WORK_QUEUE *d3) {
  assert(AppleAgxWorkQueueInitialize(ta, AppleAgxWorkQueueTa, 7u,
                                     0x100000ULL, 4u));
  assert(AppleAgxWorkQueueInitialize(d3, AppleAgxWorkQueue3d, 8u,
                                     0x200000ULL, 4u));
}

static void test_one_fence_requires_both_agx_queues(void) {
  APPLE_AGX_RENDER_JOB job;
  APPLE_AGX_WORK_QUEUE ta, d3;
  APPLE_AGX_SUBMISSION work = submission(41u);
  APPLE_AGX_U64 taRing[4] = {0}, d3Ring[4] = {0};
  APPLE_AGX_U32 fence = 0u;

  AppleAgxRenderJobInitialize(&job);
  queues(&ta, &d3);
  assert(AppleAgxRenderJobPrepare(&job, &work, &ta, &d3,
                                  0x300020ULL, 0x7a000100u,
                                  0x400020ULL, 0x3d000100u));
  assert(AppleAgxRenderJobCommit(&job, &ta, taRing, 4u,
                                 &d3, d3Ring, 4u));
  assert(d3Ring[0] == 0x400020ULL && taRing[0] == 0x300020ULL);
  assert(AppleAgxRenderJobObserve3d(&job, &d3, 8u, 0x3d000100u, 1u));
  assert(!AppleAgxRenderJobTakeCompletedFence(&job, &fence));
  assert(AppleAgxRenderJobObserveTa(&job, &ta, 7u, 0x7a000100u, 1u));
  assert(AppleAgxRenderJobTakeCompletedFence(&job, &fence));
  assert(fence == 41u);
  assert(!AppleAgxRenderJobTakeCompletedFence(&job, &fence));
}

static void test_prepare_is_atomic_when_either_queue_is_busy(void) {
  APPLE_AGX_RENDER_JOB job;
  APPLE_AGX_WORK_QUEUE ta, d3;
  APPLE_AGX_SUBMISSION work = submission(4u);
  APPLE_AGX_WORK_QUEUE_ITEM existing;

  AppleAgxRenderJobInitialize(&job);
  queues(&ta, &d3);
  assert(AppleAgxWorkQueuePrepare(&d3, &work, 0x500020ULL,
                                  0x3d000100u, &existing));
  d3.HasPending = APPLE_AGX_TRUE;
  assert(!AppleAgxRenderJobPrepare(&job, &work, &ta, &d3,
                                   0x300020ULL, 0x7a000100u,
                                   0x400020ULL, 0x3d000100u));
  assert(job.Phase == AppleAgxRenderJobEmpty);
  assert(!ta.HasPending);
}

static void test_fault_poison_both_queues_until_reset(void) {
  APPLE_AGX_RENDER_JOB job;
  APPLE_AGX_WORK_QUEUE ta, d3;
  APPLE_AGX_SUBMISSION work = submission(9u);
  APPLE_AGX_U64 taRing[4] = {0}, d3Ring[4] = {0};

  AppleAgxRenderJobInitialize(&job);
  queues(&ta, &d3);
  assert(AppleAgxRenderJobPrepare(&job, &work, &ta, &d3,
                                  0x300020ULL, 0x7a000100u,
                                  0x400020ULL, 0x3d000100u));
  assert(AppleAgxRenderJobCommit(&job, &ta, taRing, 4u,
                                 &d3, d3Ring, 4u));
  assert(AppleAgxRenderJobFault(&job, &ta, &d3));
  assert(job.Phase == AppleAgxRenderJobFaulted);
  assert(ta.Faulted && d3.Faulted);
}

static void test_null_observation_fails_closed(void) {
  APPLE_AGX_WORK_QUEUE queue;
  assert(AppleAgxWorkQueueInitialize(&queue, AppleAgxWorkQueueTa, 7u,
                                     0x100000ULL, 4u));
  assert(!AppleAgxRenderJobObserveTa((APPLE_AGX_RENDER_JOB *)0, &queue,
                                     7u, 1u, 1u));
  assert(!AppleAgxRenderJobObserve3d((APPLE_AGX_RENDER_JOB *)0, &queue,
                                     7u, 1u, 1u));
}

int main(void) {
  test_one_fence_requires_both_agx_queues();
  test_prepare_is_atomic_when_either_queue_is_busy();
  test_fault_poison_both_queues_until_reset();
  test_null_observation_fails_closed();
  return 0;
}
