#include "apple_agx_backend.h"

#define APPLE_AGX_BACKEND_NULL 0

static APPLE_AGX_BOOL AppleAgxBackendStatusValid(
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  return Status >= AppleAgxBackendCompletionSuccess &&
                 Status <= AppleAgxBackendCompletionCancelled
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxBackendFenceAfter(APPLE_AGX_U32 Candidate,
                                                APPLE_AGX_U32 Reference) {
  APPLE_AGX_U32 distance = Candidate - Reference;
  return distance != 0u && distance < 0x80000000u ? APPLE_AGX_TRUE
                                                   : APPLE_AGX_FALSE;
}

static void AppleAgxBackendSubmissionZero(
    APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  if (Submission == APPLE_AGX_BACKEND_NULL)
    return;
  Submission->ContextIdentity = 0ULL;
  Submission->DmaToken = 0ULL;
  Submission->DmaBytes = 0u;
  Submission->DmaStart = 0u;
  Submission->DmaEnd = 0u;
  Submission->PrivateDataToken = 0ULL;
  Submission->PrivateDataBytes = 0u;
  Submission->PrivateDataStart = 0u;
  Submission->PrivateDataEnd = 0u;
  Submission->CompletionEvent = 0u;
  Submission->ExpectedStamp = 0u;
  Submission->Fence = 0u;
  Submission->Reserved = 0u;
}

static APPLE_AGX_BOOL AppleAgxBackendSubmissionValid(
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  if (Submission == APPLE_AGX_BACKEND_NULL ||
      Submission->ContextIdentity == 0ULL || Submission->DmaToken == 0ULL ||
      Submission->DmaBytes == 0u || Submission->DmaStart >= Submission->DmaEnd ||
      Submission->DmaEnd > Submission->DmaBytes || Submission->Fence == 0u ||
      Submission->Reserved != 0u ||
      Submission->PrivateDataStart > Submission->PrivateDataEnd ||
      Submission->PrivateDataEnd > Submission->PrivateDataBytes ||
      Submission->CompletionEvent >= 128u ||
      Submission->ExpectedStamp == 0u ||
      ((Submission->PrivateDataToken == 0ULL) !=
       (Submission->PrivateDataBytes == 0u)))
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL AppleAgxBackendContractValid(
    const APPLE_AGX_BACKEND *Backend) {
  if (Backend == APPLE_AGX_BACKEND_NULL ||
      Backend->Context == APPLE_AGX_BACKEND_NULL ||
      Backend->Runtime.Start == APPLE_AGX_BACKEND_NULL ||
      Backend->Runtime.Submit == APPLE_AGX_BACKEND_NULL ||
      Backend->Runtime.Stop == APPLE_AGX_BACKEND_NULL ||
      Backend->Memory.Resolve == APPLE_AGX_BACKEND_NULL ||
      Backend->Memory.Map == APPLE_AGX_BACKEND_NULL ||
      Backend->Memory.Flush == APPLE_AGX_BACKEND_NULL)
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

static void AppleAgxCompletionBridgeRuntimeComplete(
    void *CompleteContext, APPLE_AGX_U32 Fence,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  AppleAgxCompletionBridgeComplete(
      (APPLE_AGX_COMPLETION_BRIDGE *)CompleteContext, Fence, Status);
}

APPLE_AGX_BOOL AppleAgxCompletionBridgeInitialize(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge, APPLE_AGX_BACKEND *Backend,
    APPLE_AGX_BACKEND_SUBMISSION *Records, APPLE_AGX_U32 Capacity,
    APPLE_AGX_COMPLETION_NOTIFY Notify, void *NotifyContext) {
  APPLE_AGX_U32 index;

  if (Bridge == APPLE_AGX_BACKEND_NULL)
    return APPLE_AGX_FALSE;
  Bridge->Backend = APPLE_AGX_BACKEND_NULL;
  Bridge->Records = APPLE_AGX_BACKEND_NULL;
  Bridge->Capacity = 0u;
  Bridge->Head = 0u;
  Bridge->Count = 0u;
  Bridge->LastSubmittedFence = 0u;
  Bridge->Notify = APPLE_AGX_BACKEND_NULL;
  Bridge->NotifyContext = APPLE_AGX_BACKEND_NULL;
  Bridge->Started = APPLE_AGX_FALSE;
  if (!AppleAgxBackendContractValid(Backend) ||
      Records == APPLE_AGX_BACKEND_NULL || Capacity == 0u ||
      Notify == APPLE_AGX_BACKEND_NULL ||
      NotifyContext == APPLE_AGX_BACKEND_NULL)
    return APPLE_AGX_FALSE;
  for (index = 0u; index < Capacity; ++index)
    AppleAgxBackendSubmissionZero(&Records[index]);
  Bridge->Backend = Backend;
  Bridge->Records = Records;
  Bridge->Capacity = Capacity;
  Bridge->Notify = Notify;
  Bridge->NotifyContext = NotifyContext;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxCompletionBridgeStart(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge) {
  if (Bridge == APPLE_AGX_BACKEND_NULL || Bridge->Started ||
      !AppleAgxBackendContractValid(Bridge->Backend) ||
      Bridge->Records == APPLE_AGX_BACKEND_NULL || Bridge->Capacity == 0u)
    return APPLE_AGX_FALSE;
  if (!Bridge->Backend->Runtime.Start(
          Bridge->Backend->Context, AppleAgxCompletionBridgeRuntimeComplete,
          Bridge))
    return APPLE_AGX_FALSE;
  Bridge->Started = APPLE_AGX_TRUE;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxCompletionBridgeSubmit(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission) {
  APPLE_AGX_U32 previousFence;
  APPLE_AGX_U32 tail;

  if (Bridge == APPLE_AGX_BACKEND_NULL || !Bridge->Started ||
      !AppleAgxBackendSubmissionValid(Submission) ||
      Bridge->Records == APPLE_AGX_BACKEND_NULL || Bridge->Capacity == 0u ||
      Bridge->Count >= Bridge->Capacity ||
      (Bridge->LastSubmittedFence != 0u &&
       !AppleAgxBackendFenceAfter(Submission->Fence,
                                 Bridge->LastSubmittedFence)))
    return APPLE_AGX_FALSE;
  tail = (APPLE_AGX_U32)(((APPLE_AGX_U64)Bridge->Head + Bridge->Count) %
                         Bridge->Capacity);
  previousFence = Bridge->LastSubmittedFence;
  Bridge->Records[tail] = *Submission;
  ++Bridge->Count;
  Bridge->LastSubmittedFence = Submission->Fence;
  if (!Bridge->Backend->Runtime.Submit(Bridge->Backend->Context,
                                       &Bridge->Records[tail])) {
    --Bridge->Count;
    Bridge->LastSubmittedFence = previousFence;
    AppleAgxBackendSubmissionZero(&Bridge->Records[tail]);
    return APPLE_AGX_FALSE;
  }
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxCompletionBridgeComplete(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge, APPLE_AGX_U32 Fence,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  APPLE_AGX_BACKEND_SUBMISSION submission;

  if (Bridge == APPLE_AGX_BACKEND_NULL || !Bridge->Started ||
      !AppleAgxBackendStatusValid(Status) ||
      Bridge->Records == APPLE_AGX_BACKEND_NULL || Bridge->Capacity == 0u ||
      Bridge->Count == 0u ||
      Bridge->Records[Bridge->Head].Fence != Fence)
    return APPLE_AGX_FALSE;
  submission = Bridge->Records[Bridge->Head];
  AppleAgxBackendSubmissionZero(&Bridge->Records[Bridge->Head]);
  Bridge->Head = (Bridge->Head + 1u) % Bridge->Capacity;
  --Bridge->Count;
  Bridge->Notify(Bridge->NotifyContext, &submission, Status);
  return APPLE_AGX_TRUE;
}

void AppleAgxCompletionBridgeStop(APPLE_AGX_COMPLETION_BRIDGE *Bridge) {
  APPLE_AGX_BACKEND_SUBMISSION submission;

  if (Bridge == APPLE_AGX_BACKEND_NULL || !Bridge->Started)
    return;
  Bridge->Backend->Runtime.Stop(Bridge->Backend->Context);
  while (Bridge->Count != 0u) {
    submission = Bridge->Records[Bridge->Head];
    AppleAgxBackendSubmissionZero(&Bridge->Records[Bridge->Head]);
    Bridge->Head = (Bridge->Head + 1u) % Bridge->Capacity;
    --Bridge->Count;
    Bridge->Notify(Bridge->NotifyContext, &submission,
                   AppleAgxBackendCompletionCancelled);
  }
  Bridge->Started = APPLE_AGX_FALSE;
}
