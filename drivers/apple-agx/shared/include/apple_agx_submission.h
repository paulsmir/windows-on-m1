#ifndef APPLE_AGX_SUBMISSION_H
#define APPLE_AGX_SUBMISSION_H

#include "apple_agx_state.h"

#define APPLE_AGX_SUBMISSION_FLAG_PAGING (1u << 0)
#define APPLE_AGX_SUBMISSION_FLAG_PRESENT (1u << 1)
#define APPLE_AGX_SUBMISSION_FLAG_REDIRECTED_PRESENT (1u << 2)
#define APPLE_AGX_SUBMISSION_FLAG_NULL_RENDERING (1u << 3)
#define APPLE_AGX_SUBMISSION_FLAG_FLIP (1u << 4)
#define APPLE_AGX_SUBMISSION_FLAG_FLIP_NO_WAIT (1u << 5)
#define APPLE_AGX_SUBMISSION_FLAG_CONTEXT_SWITCH (1u << 6)
#define APPLE_AGX_SUBMISSION_FLAG_RESUBMISSION (1u << 7)
#define APPLE_AGX_SUBMISSION_FLAG_VM_DATA (1u << 8)
#define APPLE_AGX_SUBMISSION_FLAGS_ALLOWED 0x1ffu

typedef enum _APPLE_AGX_SUBMISSION_KIND {
  AppleAgxSubmissionInvalid = 0,
  AppleAgxSubmissionGdi,
  AppleAgxSubmissionPaging,
  AppleAgxSubmissionContextSwitch,
  AppleAgxSubmissionNull,
} APPLE_AGX_SUBMISSION_KIND;

/*
 * Pointer-free scheduler packet.  Windows-owned pointers are deliberately
 * excluded because DxgkDdiSubmitCommand runs later at DISPATCH_LEVEL.  The
 * packet describes the already patched DMA interval that an AGX backend must
 * atomically accept before the WDDM callback may return STATUS_SUCCESS.
 */
typedef struct _APPLE_AGX_SUBMISSION {
  APPLE_AGX_SUBMISSION_KIND Kind;
  APPLE_AGX_U32 Fence;
  APPLE_AGX_U32 NodeOrdinal;
  APPLE_AGX_U32 EngineOrdinal;
  APPLE_AGX_U32 SegmentId;
  APPLE_AGX_U32 Flags;
  APPLE_AGX_U64 DmaAddress;
  APPLE_AGX_U32 DmaBytes;
  APPLE_AGX_U32 Reserved;
} APPLE_AGX_SUBMISSION;

/*
 * Storage for one scheduler-owned DMA packet.  PrivateDataToken is an opaque
 * KMD token (the Windows implementation stores the nonpaged
 * pDmaBufferPrivateData pointer in it).  The queue itself never dereferences
 * the token, which keeps the ordering contract portable and testable.
 */
typedef struct _APPLE_AGX_SUBMISSION_ENTRY {
  APPLE_AGX_SUBMISSION Submission;
  APPLE_AGX_U64 PrivateDataToken;
  APPLE_AGX_U32 PrivateDataBytes;
  APPLE_AGX_U32 PrivateDataStart;
  APPLE_AGX_U32 PrivateDataEnd;
} APPLE_AGX_SUBMISSION_ENTRY;

typedef struct _APPLE_AGX_SUBMISSION_QUEUE {
  APPLE_AGX_SUBMISSION_ENTRY *Entries;
  APPLE_AGX_U32 Capacity;
  APPLE_AGX_U32 Head;
  APPLE_AGX_U32 Count;
  APPLE_AGX_U32 CompletedFence;
  APPLE_AGX_U32 LastSubmittedFence;
  APPLE_AGX_U32 ClaimedCompletionFence;
} APPLE_AGX_SUBMISSION_QUEUE;

APPLE_AGX_BOOL AppleAgxSubmissionQueueInitialize(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_SUBMISSION_ENTRY *Entries,
    APPLE_AGX_U32 Capacity);
APPLE_AGX_BOOL AppleAgxSubmissionDescribe(
    APPLE_AGX_U32 Fence, APPLE_AGX_U32 NodeOrdinal,
    APPLE_AGX_U32 EngineOrdinal, APPLE_AGX_U32 SegmentId,
    APPLE_AGX_U64 DmaBufferAddress, APPLE_AGX_U32 DmaBufferBytes,
    APPLE_AGX_U32 SubmissionStart, APPLE_AGX_U32 SubmissionEnd,
    APPLE_AGX_U32 Flags, APPLE_AGX_SUBMISSION *Submission);
APPLE_AGX_BOOL AppleAgxSubmissionMayCompleteInSoftware(
    const APPLE_AGX_SUBMISSION *Submission);
APPLE_AGX_BOOL AppleAgxSubmissionQueueAccept(
    APPLE_AGX_SUBMISSION_QUEUE *Queue,
    const APPLE_AGX_SUBMISSION *Submission, APPLE_AGX_U64 PrivateDataToken,
    APPLE_AGX_U32 PrivateDataBytes, APPLE_AGX_U32 PrivateDataStart,
    APPLE_AGX_U32 PrivateDataEnd);
APPLE_AGX_BOOL AppleAgxSubmissionQueuePeek(
    const APPLE_AGX_SUBMISSION_QUEUE *Queue,
    APPLE_AGX_SUBMISSION_ENTRY *Entry);
APPLE_AGX_BOOL AppleAgxSubmissionQueueClaimCompletion(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U32 Fence);
APPLE_AGX_BOOL AppleAgxSubmissionQueueReleaseCompletion(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U32 Fence);
APPLE_AGX_BOOL AppleAgxSubmissionQueueCommitCompletion(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U32 Fence);
APPLE_AGX_BOOL AppleAgxSubmissionQueueComplete(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U32 Fence);
APPLE_AGX_BOOL AppleAgxSubmissionQueueFault(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U32 Fence);

#endif /* APPLE_AGX_SUBMISSION_H */
