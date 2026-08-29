#include "apple_agx_backend.h"

#include <assert.h>
#include <stddef.h>

typedef struct _MOCK_RUNTIME {
  APPLE_AGX_BACKEND_COMPLETE Complete;
  void *CompleteContext;
  APPLE_AGX_BACKEND_SUBMISSION Submitted[4];
  APPLE_AGX_U32 SubmitCount;
  APPLE_AGX_U32 StartCount;
  APPLE_AGX_U32 StopCount;
  APPLE_AGX_BOOL RejectSubmit;
} MOCK_RUNTIME;

typedef struct _NOTIFICATION_LOG {
  APPLE_AGX_U32 Fences[8];
  APPLE_AGX_BACKEND_COMPLETION_STATUS Statuses[8];
  APPLE_AGX_U64 Contexts[8];
  APPLE_AGX_U32 Events[8];
  APPLE_AGX_U32 Stamps[8];
  APPLE_AGX_U32 Count;
} NOTIFICATION_LOG;

static APPLE_AGX_BOOL mock_start(void *Context,
                                 APPLE_AGX_BACKEND_COMPLETE Complete,
                                 void *CompleteContext) {
  MOCK_RUNTIME *runtime = (MOCK_RUNTIME *)Context;
  if (runtime == NULL || Complete == NULL || CompleteContext == NULL)
    return APPLE_AGX_FALSE;
  runtime->Complete = Complete;
  runtime->CompleteContext = CompleteContext;
  ++runtime->StartCount;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL mock_submit(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  MOCK_RUNTIME *runtime = (MOCK_RUNTIME *)Context;
  if (runtime == NULL || Submission == NULL || runtime->RejectSubmit ||
      runtime->SubmitCount >= 4u)
    return APPLE_AGX_FALSE;
  runtime->Submitted[runtime->SubmitCount++] = *Submission;
  return APPLE_AGX_TRUE;
}

static void mock_stop(void *Context) {
  MOCK_RUNTIME *runtime = (MOCK_RUNTIME *)Context;
  if (runtime != NULL)
    ++runtime->StopCount;
}

static APPLE_AGX_BOOL mock_resolve(void *Context, APPLE_AGX_U64 Token,
                                   APPLE_AGX_U32 Offset,
                                   APPLE_AGX_U32 Bytes,
                                   APPLE_AGX_U64 *GpuAddress) {
  (void)Context;
  if (Token == 0ULL || Bytes == 0u || GpuAddress == NULL)
    return APPLE_AGX_FALSE;
  *GpuAddress = Token + Offset;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL mock_map(void *Context, APPLE_AGX_U64 GpuAddress,
                               APPLE_AGX_U32 Bytes, void **CpuAddress) {
  (void)Context;
  if (GpuAddress == 0ULL || Bytes == 0u || CpuAddress == NULL)
    return APPLE_AGX_FALSE;
  *CpuAddress = (void *)(size_t)GpuAddress;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL mock_flush(void *Context, const void *CpuAddress,
                                 APPLE_AGX_U32 Bytes) {
  (void)Context;
  return CpuAddress != NULL && Bytes != 0u ? APPLE_AGX_TRUE
                                           : APPLE_AGX_FALSE;
}

static void notify_completion(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  NOTIFICATION_LOG *log = (NOTIFICATION_LOG *)Context;
  assert(log != NULL);
  assert(Submission != NULL);
  assert(log->Count < 8u);
  log->Fences[log->Count] = Submission->Fence;
  log->Statuses[log->Count] = Status;
  log->Contexts[log->Count] = Submission->ContextIdentity;
  log->Events[log->Count] = Submission->CompletionEvent;
  log->Stamps[log->Count] = Submission->ExpectedStamp;
  ++log->Count;
}

static APPLE_AGX_BACKEND make_backend(MOCK_RUNTIME *Runtime) {
  APPLE_AGX_BACKEND backend;
  backend.Context = Runtime;
  backend.Runtime.Start = mock_start;
  backend.Runtime.Submit = mock_submit;
  backend.Runtime.Stop = mock_stop;
  backend.Memory.Resolve = mock_resolve;
  backend.Memory.Map = mock_map;
  backend.Memory.Flush = mock_flush;
  return backend;
}

static APPLE_AGX_BACKEND_SUBMISSION make_submission(APPLE_AGX_U32 Fence,
                                                     APPLE_AGX_U64 Context) {
  APPLE_AGX_BACKEND_SUBMISSION submission;
  submission.ContextIdentity = Context;
  submission.DmaToken = 0x100000ULL + Fence * 0x1000ULL;
  submission.DmaBytes = 0x1000u;
  submission.DmaStart = 0x100u;
  submission.DmaEnd = 0x300u;
  submission.PrivateDataToken = 0x200000ULL + Fence * 0x1000ULL;
  submission.PrivateDataBytes = 0x800u;
  submission.PrivateDataStart = 0x20u;
  submission.PrivateDataEnd = 0x80u;
  submission.CompletionEvent = Fence % 128u;
  submission.ExpectedStamp = Fence + 0x100u;
  submission.Fence = Fence;
  submission.Reserved = 0u;
  return submission;
}

static void initialize_started_bridge(APPLE_AGX_COMPLETION_BRIDGE *Bridge,
                                      APPLE_AGX_BACKEND *Backend,
                                      MOCK_RUNTIME *Runtime,
                                      NOTIFICATION_LOG *Log,
                                      APPLE_AGX_BACKEND_SUBMISSION *Records,
                                      APPLE_AGX_U32 Capacity) {
  *Backend = make_backend(Runtime);
  assert(AppleAgxCompletionBridgeInitialize(Bridge, Backend, Records,
                                            Capacity, notify_completion,
                                            Log));
  assert(AppleAgxCompletionBridgeStart(Bridge));
}

/* Catches notifying Windows from Submit rather than backend completion. */
static void test_submission_never_completes_before_runtime_evidence(void) {
  APPLE_AGX_COMPLETION_BRIDGE bridge;
  APPLE_AGX_BACKEND_SUBMISSION records[2];
  APPLE_AGX_BACKEND_SUBMISSION submission = make_submission(7u, 0xabcULL);
  MOCK_RUNTIME runtime = {0};
  NOTIFICATION_LOG log = {0};
  APPLE_AGX_BACKEND backend;

  initialize_started_bridge(&bridge, &backend, &runtime, &log, records, 2u);
  assert(AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  submission.ContextIdentity = 0xffffULL;
  assert(log.Count == 0u);
  assert(runtime.SubmitCount == 1u);

  runtime.Complete(runtime.CompleteContext, 7u,
                   AppleAgxBackendCompletionSuccess);
  assert(log.Count == 1u);
  assert(log.Fences[0] == 7u);
  assert(log.Contexts[0] == 0xabcULL);
  assert(log.Events[0] == 7u);
  assert(log.Stamps[0] == 0x107u);
  assert(log.Statuses[0] == AppleAgxBackendCompletionSuccess);
}

/* Catches accepting a later fence while an earlier Windows fence is owned. */
static void test_multiple_submissions_complete_in_exact_fifo_order(void) {
  APPLE_AGX_COMPLETION_BRIDGE bridge;
  APPLE_AGX_BACKEND_SUBMISSION records[3];
  APPLE_AGX_BACKEND_SUBMISSION first = make_submission(11u, 1ULL);
  APPLE_AGX_BACKEND_SUBMISSION second = make_submission(13u, 2ULL);
  MOCK_RUNTIME runtime = {0};
  NOTIFICATION_LOG log = {0};
  APPLE_AGX_BACKEND backend;

  initialize_started_bridge(&bridge, &backend, &runtime, &log, records, 3u);
  assert(AppleAgxCompletionBridgeSubmit(&bridge, &first));
  assert(AppleAgxCompletionBridgeSubmit(&bridge, &second));
  runtime.Complete(runtime.CompleteContext, 13u,
                   AppleAgxBackendCompletionSuccess);
  assert(log.Count == 0u);
  assert(bridge.Count == 2u);
  runtime.Complete(runtime.CompleteContext, 11u,
                   AppleAgxBackendCompletionSuccess);
  runtime.Complete(runtime.CompleteContext, 13u,
                   AppleAgxBackendCompletionSuccess);
  assert(log.Count == 2u);
  assert(log.Fences[0] == 11u);
  assert(log.Fences[1] == 13u);
  assert(bridge.Count == 0u);
  runtime.Complete(runtime.CompleteContext, 13u,
                   AppleAgxBackendCompletionSuccess);
  assert(log.Count == 2u);
}

/* Catches losing ownership when runtime rejects a submission. */
static void test_rejected_submission_is_not_left_pending(void) {
  APPLE_AGX_COMPLETION_BRIDGE bridge;
  APPLE_AGX_BACKEND_SUBMISSION records[1];
  APPLE_AGX_BACKEND_SUBMISSION submission = make_submission(19u, 3ULL);
  MOCK_RUNTIME runtime = {0};
  NOTIFICATION_LOG log = {0};
  APPLE_AGX_BACKEND backend;

  initialize_started_bridge(&bridge, &backend, &runtime, &log, records, 1u);
  runtime.RejectSubmit = APPLE_AGX_TRUE;
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  assert(bridge.Count == 0u);
  assert(log.Count == 0u);
}

/* Catches collapsing distinct terminal paths into false success. */
static void test_error_timeout_reset_and_cancel_remain_terminal_statuses(void) {
  const APPLE_AGX_BACKEND_COMPLETION_STATUS statuses[4] = {
      AppleAgxBackendCompletionError,
      AppleAgxBackendCompletionTimeout,
      AppleAgxBackendCompletionReset,
      AppleAgxBackendCompletionCancelled,
  };
  APPLE_AGX_U32 index;

  for (index = 0u; index < 4u; ++index) {
    APPLE_AGX_COMPLETION_BRIDGE bridge;
    APPLE_AGX_BACKEND_SUBMISSION records[1];
    APPLE_AGX_BACKEND_SUBMISSION submission =
        make_submission(30u + index, 10ULL + index);
    MOCK_RUNTIME runtime = {0};
    NOTIFICATION_LOG log = {0};
    APPLE_AGX_BACKEND backend;

    initialize_started_bridge(&bridge, &backend, &runtime, &log, records,
                              1u);
    assert(AppleAgxCompletionBridgeSubmit(&bridge, &submission));
    runtime.Complete(runtime.CompleteContext, submission.Fence,
                     statuses[index]);
    assert(log.Count == 1u);
    assert(log.Fences[0] == submission.Fence);
    assert(log.Statuses[0] == statuses[index]);
    assert(bridge.Count == 0u);
  }
}

/* Catches Stop freeing runtime state before pending Windows fences cancel. */
static void test_stop_cancels_pending_fences_in_order(void) {
  APPLE_AGX_COMPLETION_BRIDGE bridge;
  APPLE_AGX_BACKEND_SUBMISSION records[2];
  APPLE_AGX_BACKEND_SUBMISSION first = make_submission(41u, 41ULL);
  APPLE_AGX_BACKEND_SUBMISSION second = make_submission(42u, 42ULL);
  MOCK_RUNTIME runtime = {0};
  NOTIFICATION_LOG log = {0};
  APPLE_AGX_BACKEND backend;

  initialize_started_bridge(&bridge, &backend, &runtime, &log, records, 2u);
  assert(AppleAgxCompletionBridgeSubmit(&bridge, &first));
  assert(AppleAgxCompletionBridgeSubmit(&bridge, &second));
  AppleAgxCompletionBridgeStop(&bridge);
  assert(runtime.StopCount == 1u);
  assert(log.Count == 2u);
  assert(log.Fences[0] == 41u);
  assert(log.Fences[1] == 42u);
  assert(log.Statuses[0] == AppleAgxBackendCompletionCancelled);
  assert(log.Statuses[1] == AppleAgxBackendCompletionCancelled);
  assert(bridge.Count == 0u);
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &first));
}

/* Catches accepting malformed DMA/private-data ownership intervals. */
static void test_submission_intervals_and_runtime_contract_are_validated(void) {
  APPLE_AGX_COMPLETION_BRIDGE bridge;
  APPLE_AGX_BACKEND_SUBMISSION records[1];
  APPLE_AGX_BACKEND_SUBMISSION submission = make_submission(51u, 51ULL);
  MOCK_RUNTIME runtime = {0};
  NOTIFICATION_LOG log = {0};
  APPLE_AGX_BACKEND backend = make_backend(&runtime);

  assert(AppleAgxCompletionBridgeInitialize(&bridge, &backend, records, 1u,
                                            notify_completion, &log));
  assert(AppleAgxCompletionBridgeStart(&bridge));
  submission.DmaEnd = submission.DmaBytes + 1u;
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  submission = make_submission(51u, 51ULL);
  submission.PrivateDataStart = submission.PrivateDataEnd + 1u;
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  submission = make_submission(51u, 51ULL);
  submission.CompletionEvent = 128u;
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  submission = make_submission(51u, 51ULL);
  submission.ExpectedStamp = 0u;
  assert(!AppleAgxCompletionBridgeSubmit(&bridge, &submission));
  backend.Memory.Flush = NULL;
  assert(!AppleAgxCompletionBridgeInitialize(&bridge, &backend, records, 1u,
                                             notify_completion, &log));
}

int main(void) {
  test_submission_never_completes_before_runtime_evidence();
  test_multiple_submissions_complete_in_exact_fifo_order();
  test_rejected_submission_is_not_left_pending();
  test_error_timeout_reset_and_cancel_remain_terminal_statuses();
  test_stop_cancels_pending_fences_in_order();
  test_submission_intervals_and_runtime_contract_are_validated();
  return 0;
}
