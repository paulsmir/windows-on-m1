#include "apple_agx_backend.h"

#define APPLE_AGX_BACKEND_NULL ((void *)0)

static void AppleAgxBackendCopy(void *Destination, const void *Source,
                                APPLE_AGX_U32 Bytes) {
  unsigned char *destination = (unsigned char *)Destination;
  const unsigned char *source = (const unsigned char *)Source;
  APPLE_AGX_U32 index;
  for (index = 0u; index < Bytes; ++index)
    destination[index] = source[index];
}

APPLE_AGX_BOOL AppleAgxBackendSubmissionValid(
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  if (Submission == APPLE_AGX_BACKEND_NULL ||
      Submission->ContextIdentity == 0u ||
      Submission->PrivateData == APPLE_AGX_BACKEND_NULL ||
      Submission->PrivateDataSize == 0u || Submission->Fence == 0u ||
      Submission->PrivateDataStart >= Submission->PrivateDataEnd ||
      Submission->PrivateDataEnd > Submission->PrivateDataSize ||
      Submission->DmaBufferStart >= Submission->DmaBufferEnd)
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

void AppleAgxBackendRuntimeInitialize(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, void *Context,
    const APPLE_AGX_BACKEND_OPERATIONS *Operations,
    const APPLE_AGX_BACKEND_SERVICES *Services) {
  if (Runtime == APPLE_AGX_BACKEND_NULL)
    return;
  Runtime->Context = Context;
  Runtime->Started = APPLE_AGX_FALSE;
  Runtime->Operations.Start = APPLE_AGX_BACKEND_NULL;
  Runtime->Operations.Submit = APPLE_AGX_BACKEND_NULL;
  Runtime->Operations.Stop = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.CompletionContext = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.Complete = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.Memory.Context = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.Memory.Resolve = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.Memory.Map = APPLE_AGX_BACKEND_NULL;
  Runtime->Services.Memory.Flush = APPLE_AGX_BACKEND_NULL;
  if (Operations != APPLE_AGX_BACKEND_NULL)
    AppleAgxBackendCopy(&Runtime->Operations, Operations,
                        (APPLE_AGX_U32)sizeof(*Operations));
  if (Services != APPLE_AGX_BACKEND_NULL)
    AppleAgxBackendCopy(&Runtime->Services, Services,
                        (APPLE_AGX_U32)sizeof(*Services));
}

APPLE_AGX_BACKEND_STATUS AppleAgxBackendRuntimeStart(
    APPLE_AGX_BACKEND_RUNTIME *Runtime) {
  APPLE_AGX_BACKEND_STATUS status;
  if (Runtime == APPLE_AGX_BACKEND_NULL || Runtime->Started ||
      Runtime->Operations.Start == APPLE_AGX_BACKEND_NULL ||
      Runtime->Operations.Submit == APPLE_AGX_BACKEND_NULL ||
      Runtime->Operations.Stop == APPLE_AGX_BACKEND_NULL ||
      Runtime->Services.Complete == APPLE_AGX_BACKEND_NULL ||
      Runtime->Services.Memory.Resolve == APPLE_AGX_BACKEND_NULL ||
      Runtime->Services.Memory.Map == APPLE_AGX_BACKEND_NULL ||
      Runtime->Services.Memory.Flush == APPLE_AGX_BACKEND_NULL)
    return AppleAgxBackendStatusInvalidState;
  status = Runtime->Operations.Start(Runtime->Context, &Runtime->Services);
  if (status == AppleAgxBackendStatusSuccess)
    Runtime->Started = APPLE_AGX_TRUE;
  return status;
}

APPLE_AGX_BACKEND_STATUS AppleAgxBackendRuntimeSubmit(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  if (Runtime == APPLE_AGX_BACKEND_NULL || !Runtime->Started)
    return AppleAgxBackendStatusInvalidState;
  if (!AppleAgxBackendSubmissionValid(Submission))
    return AppleAgxBackendStatusInvalidArgument;
  return Runtime->Operations.Submit(Runtime->Context, Submission);
}

void AppleAgxBackendRuntimeStop(APPLE_AGX_BACKEND_RUNTIME *Runtime) {
  if (Runtime == APPLE_AGX_BACKEND_NULL || !Runtime->Started)
    return;
  Runtime->Started = APPLE_AGX_FALSE;
  Runtime->Operations.Stop(Runtime->Context);
}

void AppleAgxSubmissionQueueInitialize(APPLE_AGX_SUBMISSION_QUEUE *Queue,
                                       APPLE_AGX_SUBMISSION_ENTRY *Entries,
                                       APPLE_AGX_U32 Capacity) {
  if (Queue == APPLE_AGX_BACKEND_NULL)
    return;
  Queue->Entries = Entries;
  Queue->Capacity = Entries != APPLE_AGX_BACKEND_NULL ? Capacity : 0u;
  Queue->Head = 0u;
  Queue->Count = 0u;
  Queue->LastAcceptedFence = 0u;
  Queue->Stopping = APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxSubmissionQueueEnqueue(
    APPLE_AGX_SUBMISSION_QUEUE *Queue,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  APPLE_AGX_U32 tail;
  if (Queue == APPLE_AGX_BACKEND_NULL || Queue->Entries == APPLE_AGX_BACKEND_NULL ||
      Queue->Stopping || Queue->Count >= Queue->Capacity ||
      !AppleAgxBackendSubmissionValid(Submission) ||
      Submission->Fence <= Queue->LastAcceptedFence)
    return APPLE_AGX_FALSE;
  tail = (Queue->Head + Queue->Count) % Queue->Capacity;
  AppleAgxBackendCopy(&Queue->Entries[tail].Submission, Submission,
                      (APPLE_AGX_U32)sizeof(*Submission));
  ++Queue->Count;
  Queue->LastAcceptedFence = Submission->Fence;
  return APPLE_AGX_TRUE;
}

const APPLE_AGX_BACKEND_SUBMISSION *AppleAgxSubmissionQueueFront(
    const APPLE_AGX_SUBMISSION_QUEUE *Queue) {
  if (Queue == APPLE_AGX_BACKEND_NULL || Queue->Entries == APPLE_AGX_BACKEND_NULL ||
      Queue->Count == 0u)
    return APPLE_AGX_BACKEND_NULL;
  return &Queue->Entries[Queue->Head].Submission;
}

APPLE_AGX_BOOL AppleAgxSubmissionQueueComplete(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U64 Fence) {
  if (Queue == APPLE_AGX_BACKEND_NULL || Queue->Entries == APPLE_AGX_BACKEND_NULL ||
      Queue->Count == 0u || Queue->Entries[Queue->Head].Submission.Fence != Fence)
    return APPLE_AGX_FALSE;
  Queue->Head = (Queue->Head + 1u) % Queue->Capacity;
  --Queue->Count;
  return APPLE_AGX_TRUE;
}

void AppleAgxSubmissionQueueStop(APPLE_AGX_SUBMISSION_QUEUE *Queue) {
  if (Queue != APPLE_AGX_BACKEND_NULL)
    Queue->Stopping = APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxSubmissionQueueIdle(
    const APPLE_AGX_SUBMISSION_QUEUE *Queue) {
  return Queue != APPLE_AGX_BACKEND_NULL && Queue->Count == 0u
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BACKEND_STATUS AppleAgxBackendFailClosedStart(
    void *Context, const APPLE_AGX_BACKEND_SERVICES *Services) {
  (void)Context;
  return Services != APPLE_AGX_BACKEND_NULL &&
                 Services->Complete != APPLE_AGX_BACKEND_NULL
             ? AppleAgxBackendStatusSuccess
             : AppleAgxBackendStatusInvalidArgument;
}

static APPLE_AGX_BACKEND_STATUS AppleAgxBackendFailClosedSubmit(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  (void)Context;
  (void)Submission;
  return AppleAgxBackendStatusNotSupported;
}

static void AppleAgxBackendFailClosedStop(void *Context) { (void)Context; }

void AppleAgxBackendGetFailClosedOperations(
    APPLE_AGX_BACKEND_OPERATIONS *Operations) {
  if (Operations == APPLE_AGX_BACKEND_NULL)
    return;
  Operations->Start = AppleAgxBackendFailClosedStart;
  Operations->Submit = AppleAgxBackendFailClosedSubmit;
  Operations->Stop = AppleAgxBackendFailClosedStop;
}
