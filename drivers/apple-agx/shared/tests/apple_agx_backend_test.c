#include "apple_agx_backend.h"

#include <assert.h>
#include <string.h>

typedef struct _TEST_BACKEND {
  APPLE_AGX_U32 Starts;
  APPLE_AGX_U32 Submits;
  APPLE_AGX_U32 Stops;
  APPLE_AGX_BACKEND_SUBMISSION Last;
} TEST_BACKEND;

static APPLE_AGX_BACKEND_STATUS TestStart(
    void *Context, const APPLE_AGX_BACKEND_SERVICES *Services) {
  TEST_BACKEND *backend = (TEST_BACKEND *)Context;
  assert(Services != 0);
  assert(Services->Complete != 0);
  ++backend->Starts;
  return AppleAgxBackendStatusSuccess;
}

static APPLE_AGX_BACKEND_STATUS TestSubmit(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  TEST_BACKEND *backend = (TEST_BACKEND *)Context;
  ++backend->Submits;
  backend->Last = *Submission;
  return AppleAgxBackendStatusPending;
}

static void TestStop(void *Context) {
  TEST_BACKEND *backend = (TEST_BACKEND *)Context;
  ++backend->Stops;
}

static void TestComplete(void *Context, APPLE_AGX_U64 Fence,
                         APPLE_AGX_BACKEND_STATUS Status) {
  APPLE_AGX_U64 *completed = (APPLE_AGX_U64 *)Context;
  assert(Status == AppleAgxBackendStatusSuccess);
  *completed = Fence;
}

static APPLE_AGX_BACKEND_STATUS TestResolve(
    void *Context, APPLE_AGX_U64 AllocationIdentity, APPLE_AGX_U64 Offset,
    APPLE_AGX_U32 Bytes, APPLE_AGX_U64 *Address) {
  (void)Context;
  if (AllocationIdentity == 0u || Bytes == 0u || Address == 0)
    return AppleAgxBackendStatusInvalidArgument;
  *Address = AllocationIdentity + Offset;
  return AppleAgxBackendStatusSuccess;
}

static APPLE_AGX_BACKEND_STATUS TestMap(
    void *Context, APPLE_AGX_U64 Address, APPLE_AGX_U32 Bytes,
    APPLE_AGX_U32 Access, void **MappedAddress) {
  (void)Context;
  (void)Bytes;
  (void)Access;
  if (Address == 0u || MappedAddress == 0)
    return AppleAgxBackendStatusInvalidArgument;
  *MappedAddress = (void *)(unsigned long)Address;
  return AppleAgxBackendStatusSuccess;
}

static APPLE_AGX_BACKEND_STATUS TestFlush(
    void *Context, void *MappedAddress, APPLE_AGX_U32 Bytes,
    APPLE_AGX_U32 Access) {
  (void)Context;
  (void)Access;
  return MappedAddress != 0 && Bytes != 0u ? AppleAgxBackendStatusSuccess
                                           : AppleAgxBackendStatusInvalidArgument;
}

static APPLE_AGX_BACKEND_SUBMISSION MakeSubmission(APPLE_AGX_U64 fence) {
  static const unsigned char shadow[64] = {1u, 2u, 3u, 4u};
  APPLE_AGX_BACKEND_SUBMISSION submission;
  memset(&submission, 0, sizeof(submission));
  submission.ContextIdentity = 0x1234u;
  submission.PrivateData = shadow;
  submission.PrivateDataSize = sizeof(shadow);
  submission.PrivateDataStart = 8u;
  submission.PrivateDataEnd = 40u;
  submission.DmaBufferStart = 16u;
  submission.DmaBufferEnd = 32u;
  submission.Fence = fence;
  submission.NodeOrdinal = 0u;
  submission.EngineOrdinal = 0u;
  return submission;
}

static void TestSubmissionValidation(void) {
  APPLE_AGX_BACKEND_SUBMISSION submission = MakeSubmission(1u);
  assert(AppleAgxBackendSubmissionValid(&submission));
  submission.Fence = 0u;
  assert(!AppleAgxBackendSubmissionValid(&submission));
  submission = MakeSubmission(1u);
  submission.PrivateDataEnd = submission.PrivateDataSize + 1u;
  assert(!AppleAgxBackendSubmissionValid(&submission));
  submission = MakeSubmission(1u);
  submission.DmaBufferStart = submission.DmaBufferEnd;
  assert(!AppleAgxBackendSubmissionValid(&submission));
}

static void TestBoundedOwnershipQueue(void) {
  APPLE_AGX_SUBMISSION_ENTRY entries[2];
  APPLE_AGX_SUBMISSION_QUEUE queue;
  APPLE_AGX_BACKEND_SUBMISSION first = MakeSubmission(1u);
  APPLE_AGX_BACKEND_SUBMISSION second = MakeSubmission(2u);
  APPLE_AGX_BACKEND_SUBMISSION changed;
  const APPLE_AGX_BACKEND_SUBMISSION *front;

  AppleAgxSubmissionQueueInitialize(&queue, entries, 2u);
  assert(AppleAgxSubmissionQueueEnqueue(&queue, &first));
  changed = first;
  changed.ContextIdentity = 0x9999u;
  first = changed;
  front = AppleAgxSubmissionQueueFront(&queue);
  assert(front != 0);
  assert(front->ContextIdentity == 0x1234u);
  assert(front->Fence == 1u);
  assert(AppleAgxSubmissionQueueEnqueue(&queue, &second));
  assert(!AppleAgxSubmissionQueueEnqueue(&queue, &second));
  assert(!AppleAgxSubmissionQueueComplete(&queue, 2u));
  assert(AppleAgxSubmissionQueueComplete(&queue, 1u));
  front = AppleAgxSubmissionQueueFront(&queue);
  assert(front != 0 && front->Fence == 2u);
  assert(AppleAgxSubmissionQueueComplete(&queue, 2u));
  assert(AppleAgxSubmissionQueueFront(&queue) == 0);
}

static void TestRuntimeDispatch(void) {
  TEST_BACKEND backend;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_OPERATIONS operations;
  APPLE_AGX_BACKEND_SERVICES services;
  APPLE_AGX_BACKEND_SUBMISSION submission = MakeSubmission(7u);
  APPLE_AGX_U64 completed = 0u;

  memset(&backend, 0, sizeof(backend));
  memset(&operations, 0, sizeof(operations));
  memset(&services, 0, sizeof(services));
  operations.Start = TestStart;
  operations.Submit = TestSubmit;
  operations.Stop = TestStop;
  services.Complete = TestComplete;
  services.CompletionContext = &completed;
  AppleAgxBackendRuntimeInitialize(&runtime, &backend, &operations,
                                   &services);
  assert(AppleAgxBackendRuntimeStart(&runtime) ==
         AppleAgxBackendStatusInvalidState);
  services.Memory.Resolve = TestResolve;
  services.Memory.Map = TestMap;
  services.Memory.Flush = TestFlush;
  AppleAgxBackendRuntimeInitialize(&runtime, &backend, &operations,
                                   &services);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendStatusInvalidState);
  assert(AppleAgxBackendRuntimeStart(&runtime) ==
         AppleAgxBackendStatusSuccess);
  assert(AppleAgxBackendRuntimeStart(&runtime) ==
         AppleAgxBackendStatusInvalidState);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendStatusPending);
  assert(backend.Submits == 1u && backend.Last.Fence == 7u);
  services.Complete(services.CompletionContext, 7u,
                    AppleAgxBackendStatusSuccess);
  assert(completed == 7u);
  AppleAgxBackendRuntimeStop(&runtime);
  assert(backend.Stops == 1u);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendStatusInvalidState);
}

static void TestFailClosedBackend(void) {
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_OPERATIONS operations;
  APPLE_AGX_BACKEND_SERVICES services;
  APPLE_AGX_BACKEND_SUBMISSION submission = MakeSubmission(9u);
  APPLE_AGX_U64 completed = 0u;

  memset(&services, 0, sizeof(services));
  services.Complete = TestComplete;
  services.CompletionContext = &completed;
  services.Memory.Resolve = TestResolve;
  services.Memory.Map = TestMap;
  services.Memory.Flush = TestFlush;
  AppleAgxBackendGetFailClosedOperations(&operations);
  AppleAgxBackendRuntimeInitialize(&runtime, 0, &operations, &services);
  assert(AppleAgxBackendRuntimeStart(&runtime) ==
         AppleAgxBackendStatusSuccess);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendStatusNotSupported);
  assert(completed == 0u);
  AppleAgxBackendRuntimeStop(&runtime);
}

int main(void) {
  TestSubmissionValidation();
  TestBoundedOwnershipQueue();
  TestRuntimeDispatch();
  TestFailClosedBackend();
  return 0;
}
