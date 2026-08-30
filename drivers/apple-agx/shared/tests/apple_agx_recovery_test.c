#include "apple_agx_recovery.h"

#include <assert.h>

static APPLE_AGX_RECOVERY_SNAPSHOT snapshot(unsigned int completed,
                                            unsigned int submitted,
                                            unsigned int head,
                                            unsigned int count) {
  APPLE_AGX_RECOVERY_SNAPSHOT value;
  value.CompletedFence = completed;
  value.LastSubmittedFence = submitted;
  value.HeadFence = head;
  value.QueueCount = count;
  return value;
}

static void test_engine_reset_requires_quiesce_and_ready(void) {
  APPLE_AGX_RECOVERY_TRANSACTION recovery;
  APPLE_AGX_RECOVERY_SNAPSHOT before = snapshot(7u, 10u, 8u, 3u);

  AppleAgxRecoveryInitialize(&recovery);
  assert(AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                               &before, 7u));
  /* Only the FIFO head reached the single AGX hardware queue. */
  assert(recovery.LastAbortedFence == 8u);
  assert(!AppleAgxRecoveryCanReportEngineReset(&recovery));
  assert(AppleAgxRecoveryRecordQuiesce(&recovery, APPLE_AGX_TRUE));
  assert(!AppleAgxRecoveryCanReportEngineReset(&recovery));
  assert(AppleAgxRecoveryRecordRestart(&recovery, APPLE_AGX_TRUE));
  assert(AppleAgxRecoveryCanReportEngineReset(&recovery));
  /* Later software-queued fences remain eligible for Windows resubmission. */
  assert(recovery.NewCompletedFence == 8u);
  assert(recovery.NewLastSubmittedFence == 8u);
}

static void test_failed_quiesce_or_restart_is_fail_closed(void) {
  APPLE_AGX_RECOVERY_TRANSACTION recovery;
  APPLE_AGX_RECOVERY_SNAPSHOT before = snapshot(4u, 5u, 5u, 1u);

  AppleAgxRecoveryInitialize(&recovery);
  assert(AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                               &before, 4u));
  assert(!AppleAgxRecoveryRecordQuiesce(&recovery, APPLE_AGX_FALSE));
  assert(!AppleAgxRecoveryCanReportEngineReset(&recovery));

  AppleAgxRecoveryInitialize(&recovery);
  assert(AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                               &before, 4u));
  assert(AppleAgxRecoveryRecordQuiesce(&recovery, APPLE_AGX_TRUE));
  assert(!AppleAgxRecoveryRecordRestart(&recovery, APPLE_AGX_FALSE));
  assert(!AppleAgxRecoveryCanReportEngineReset(&recovery));
}

static void test_invalid_fence_ranges_are_rejected(void) {
  APPLE_AGX_RECOVERY_TRANSACTION recovery;
  APPLE_AGX_RECOVERY_SNAPSHOT bad_head = snapshot(7u, 10u, 6u, 2u);
  APPLE_AGX_RECOVERY_SNAPSHOT bad_empty = snapshot(7u, 10u, 0u, 0u);
  APPLE_AGX_RECOVERY_SNAPSHOT good_wrap =
      snapshot(0xfffffffeu, 1u, 0xffffffffu, 3u);

  AppleAgxRecoveryInitialize(&recovery);
  assert(!AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                                &bad_head, 7u));
  assert(!AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                                &bad_empty, 7u));
  assert(AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryEngine,
                               &good_wrap, 0xfffffffeu));
  assert(recovery.LastAbortedFence == 0xffffffffu);
}

static void test_adapter_reset_advances_fence_only_after_quiesce(void) {
  APPLE_AGX_RECOVERY_TRANSACTION recovery;
  APPLE_AGX_RECOVERY_SNAPSHOT before = snapshot(12u, 15u, 13u, 3u);

  AppleAgxRecoveryInitialize(&recovery);
  assert(AppleAgxRecoveryBegin(&recovery, AppleAgxRecoveryAdapter,
                               &before, 12u));
  assert(!AppleAgxRecoveryCanReportAdapterReset(&recovery));
  assert(AppleAgxRecoveryRecordQuiesce(&recovery, APPLE_AGX_TRUE));
  assert(AppleAgxRecoveryCanReportAdapterReset(&recovery));
  assert(recovery.NewCompletedFence == 15u);
  assert(recovery.NewLastSubmittedFence == 15u);
  assert(!AppleAgxRecoveryCanReportRestart(&recovery));
  assert(AppleAgxRecoveryRecordRestart(&recovery, APPLE_AGX_TRUE));
  assert(AppleAgxRecoveryCanReportRestart(&recovery));
}

static void test_engine_status_uses_backend_progress(void) {
  assert(AppleAgxRecoveryEngineResponsive(
      APPLE_AGX_TRUE, APPLE_AGX_FALSE, APPLE_AGX_FALSE,
      AppleAgxRecoveryBackendReady));
  assert(!AppleAgxRecoveryEngineResponsive(
      APPLE_AGX_TRUE, APPLE_AGX_FALSE, APPLE_AGX_FALSE,
      AppleAgxRecoveryBackendSubmitted));
  assert(!AppleAgxRecoveryEngineResponsive(
      APPLE_AGX_TRUE, APPLE_AGX_TRUE, APPLE_AGX_FALSE,
      AppleAgxRecoveryBackendReady));
  assert(!AppleAgxRecoveryEngineResponsive(
      APPLE_AGX_TRUE, APPLE_AGX_FALSE, APPLE_AGX_TRUE,
      AppleAgxRecoveryBackendReady));
  assert(!AppleAgxRecoveryEngineResponsive(
      APPLE_AGX_FALSE, APPLE_AGX_FALSE, APPLE_AGX_FALSE,
      AppleAgxRecoveryBackendReady));
}

int main(void) {
  test_engine_reset_requires_quiesce_and_ready();
  test_failed_quiesce_or_restart_is_fail_closed();
  test_invalid_fence_ranges_are_rejected();
  test_adapter_reset_advances_fence_only_after_quiesce();
  test_engine_status_uses_backend_progress();
  return 0;
}
