#ifndef APPLE_AGX_BACKEND_H
#define APPLE_AGX_BACKEND_H

#include "apple_agx_state.h"

typedef enum _APPLE_AGX_BACKEND_STATUS {
  AppleAgxBackendStatusSuccess = 0,
  AppleAgxBackendStatusPending = 1,
  AppleAgxBackendStatusInvalidArgument = 2,
  AppleAgxBackendStatusInvalidState = 3,
  AppleAgxBackendStatusNotSupported = 4,
  AppleAgxBackendStatusDeviceError = 5,
  AppleAgxBackendStatusCancelled = 6,
} APPLE_AGX_BACKEND_STATUS;

typedef enum _APPLE_AGX_BACKEND_MAP_ACCESS {
  AppleAgxBackendMapRead = 1u << 0,
  AppleAgxBackendMapWrite = 1u << 1,
} APPLE_AGX_BACKEND_MAP_ACCESS;

/*
 * Pointer fields designate storage owned by the Windows submission queue.
 * The descriptor and designated bytes are immutable from Submit until the
 * matching Complete callback.  The backend must not retain either afterward.
 */
typedef struct _APPLE_AGX_BACKEND_SUBMISSION {
  APPLE_AGX_U64 ContextIdentity;
  const void *PrivateData;
  APPLE_AGX_U32 PrivateDataSize;
  APPLE_AGX_U32 PrivateDataStart;
  APPLE_AGX_U32 PrivateDataEnd;
  APPLE_AGX_U32 DmaBufferStart;
  APPLE_AGX_U32 DmaBufferEnd;
  APPLE_AGX_U64 Fence;
  APPLE_AGX_U32 NodeOrdinal;
  APPLE_AGX_U32 EngineOrdinal;
} APPLE_AGX_BACKEND_SUBMISSION;

typedef APPLE_AGX_BACKEND_STATUS (*APPLE_AGX_BACKEND_RESOLVE_FN)(
    void *Context, APPLE_AGX_U64 AllocationIdentity, APPLE_AGX_U64 Offset,
    APPLE_AGX_U32 Bytes, APPLE_AGX_U64 *Address);
typedef APPLE_AGX_BACKEND_STATUS (*APPLE_AGX_BACKEND_MAP_FN)(
    void *Context, APPLE_AGX_U64 Address, APPLE_AGX_U32 Bytes,
    APPLE_AGX_U32 Access, void **MappedAddress);
typedef APPLE_AGX_BACKEND_STATUS (*APPLE_AGX_BACKEND_FLUSH_FN)(
    void *Context, void *MappedAddress, APPLE_AGX_U32 Bytes,
    APPLE_AGX_U32 Access);
typedef void (*APPLE_AGX_BACKEND_COMPLETE_FN)(
    void *Context, APPLE_AGX_U64 Fence, APPLE_AGX_BACKEND_STATUS Status);

typedef struct _APPLE_AGX_BACKEND_MEMORY_SERVICES {
  void *Context;
  APPLE_AGX_BACKEND_RESOLVE_FN Resolve;
  APPLE_AGX_BACKEND_MAP_FN Map;
  APPLE_AGX_BACKEND_FLUSH_FN Flush;
} APPLE_AGX_BACKEND_MEMORY_SERVICES;

typedef struct _APPLE_AGX_BACKEND_SERVICES {
  void *CompletionContext;
  APPLE_AGX_BACKEND_COMPLETE_FN Complete;
  APPLE_AGX_BACKEND_MEMORY_SERVICES Memory;
} APPLE_AGX_BACKEND_SERVICES;

/*
 * Lifecycle contract for the Windows bridge:
 *
 * - Start, Submit, and Stop run in the bridge's PASSIVE_LEVEL worker path.
 * - Submit returns Pending only after accepting the immutable descriptor.
 * - A rejected Submit produces no callback; Windows completes that exact
 *   front-of-queue fence as failed.
 * - Every accepted fence receives exactly one Complete callback.  Complete
 *   may run at or below DISPATCH_LEVEL and may be synchronous with Submit.
 * - Stop must cancel/complete accepted work and quiesce callbacks before it
 *   returns.  No Complete call is legal after Stop returns.
 *
 * These callbacks never own a WDDM fence.  The Windows bounded queue retains
 * ownership through the matching Complete call and alone advances/notifies it.
 */

typedef APPLE_AGX_BACKEND_STATUS (*APPLE_AGX_BACKEND_START_FN)(
    void *Context, const APPLE_AGX_BACKEND_SERVICES *Services);
typedef APPLE_AGX_BACKEND_STATUS (*APPLE_AGX_BACKEND_SUBMIT_FN)(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission);
typedef void (*APPLE_AGX_BACKEND_STOP_FN)(void *Context);

typedef struct _APPLE_AGX_BACKEND_OPERATIONS {
  APPLE_AGX_BACKEND_START_FN Start;
  APPLE_AGX_BACKEND_SUBMIT_FN Submit;
  APPLE_AGX_BACKEND_STOP_FN Stop;
} APPLE_AGX_BACKEND_OPERATIONS;

typedef struct _APPLE_AGX_BACKEND_RUNTIME {
  void *Context;
  APPLE_AGX_BACKEND_OPERATIONS Operations;
  APPLE_AGX_BACKEND_SERVICES Services;
  APPLE_AGX_BOOL Started;
} APPLE_AGX_BACKEND_RUNTIME;

typedef struct _APPLE_AGX_SUBMISSION_ENTRY {
  APPLE_AGX_BACKEND_SUBMISSION Submission;
} APPLE_AGX_SUBMISSION_ENTRY;

typedef struct _APPLE_AGX_SUBMISSION_QUEUE {
  APPLE_AGX_SUBMISSION_ENTRY *Entries;
  APPLE_AGX_U32 Capacity;
  APPLE_AGX_U32 Head;
  APPLE_AGX_U32 Count;
  APPLE_AGX_U64 LastAcceptedFence;
  APPLE_AGX_BOOL Stopping;
} APPLE_AGX_SUBMISSION_QUEUE;

/*
 * Queue functions are allocation-free and nonblocking.  The Windows caller
 * must serialize them with its submission spin lock.  Entries must be sized
 * from DXGK_START_INFO.RequiredDmaQueueEntry and remain valid until idle.
 */

APPLE_AGX_BOOL AppleAgxBackendSubmissionValid(
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
void AppleAgxBackendRuntimeInitialize(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, void *Context,
    const APPLE_AGX_BACKEND_OPERATIONS *Operations,
    const APPLE_AGX_BACKEND_SERVICES *Services);
APPLE_AGX_BACKEND_STATUS AppleAgxBackendRuntimeStart(
    APPLE_AGX_BACKEND_RUNTIME *Runtime);
APPLE_AGX_BACKEND_STATUS AppleAgxBackendRuntimeSubmit(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
void AppleAgxBackendRuntimeStop(APPLE_AGX_BACKEND_RUNTIME *Runtime);

void AppleAgxSubmissionQueueInitialize(APPLE_AGX_SUBMISSION_QUEUE *Queue,
                                       APPLE_AGX_SUBMISSION_ENTRY *Entries,
                                       APPLE_AGX_U32 Capacity);
APPLE_AGX_BOOL AppleAgxSubmissionQueueEnqueue(
    APPLE_AGX_SUBMISSION_QUEUE *Queue,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
const APPLE_AGX_BACKEND_SUBMISSION *AppleAgxSubmissionQueueFront(
    const APPLE_AGX_SUBMISSION_QUEUE *Queue);
APPLE_AGX_BOOL AppleAgxSubmissionQueueComplete(
    APPLE_AGX_SUBMISSION_QUEUE *Queue, APPLE_AGX_U64 Fence);
void AppleAgxSubmissionQueueStop(APPLE_AGX_SUBMISSION_QUEUE *Queue);
APPLE_AGX_BOOL AppleAgxSubmissionQueueIdle(
    const APPLE_AGX_SUBMISSION_QUEUE *Queue);

/* A linkable backend placeholder: Start succeeds, Submit rejects, Stop drains. */
void AppleAgxBackendGetFailClosedOperations(
    APPLE_AGX_BACKEND_OPERATIONS *Operations);

#endif /* APPLE_AGX_BACKEND_H */
