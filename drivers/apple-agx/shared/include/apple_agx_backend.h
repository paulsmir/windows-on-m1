#ifndef APPLE_AGX_BACKEND_H
#define APPLE_AGX_BACKEND_H

#include "apple_agx_state.h"

typedef enum _APPLE_AGX_BACKEND_COMPLETION_STATUS {
  AppleAgxBackendCompletionInvalid = 0,
  AppleAgxBackendCompletionSuccess,
  AppleAgxBackendCompletionError,
  AppleAgxBackendCompletionTimeout,
  AppleAgxBackendCompletionReset,
  AppleAgxBackendCompletionCancelled,
} APPLE_AGX_BACKEND_COMPLETION_STATUS;

/*
 * Immutable, pointer-free ownership receipt passed to the AGX runtime.  The
 * Windows queue remains the fence owner until Complete is called for the
 * exact head fence.  Tokens are opaque to this layer and are interpreted only
 * by the runtime's Resolve/Map/Flush implementation.
 */
typedef struct _APPLE_AGX_BACKEND_SUBMISSION {
  APPLE_AGX_U64 ContextIdentity;
  APPLE_AGX_U64 DmaToken;
  APPLE_AGX_U32 DmaBytes;
  APPLE_AGX_U32 DmaStart;
  APPLE_AGX_U32 DmaEnd;
  APPLE_AGX_U64 PrivateDataToken;
  APPLE_AGX_U32 PrivateDataBytes;
  APPLE_AGX_U32 PrivateDataStart;
  APPLE_AGX_U32 PrivateDataEnd;
  APPLE_AGX_U32 CompletionEvent;
  APPLE_AGX_U32 ExpectedStamp;
  APPLE_AGX_U32 Fence;
  APPLE_AGX_U32 Reserved;
} APPLE_AGX_BACKEND_SUBMISSION;

typedef void (*APPLE_AGX_BACKEND_COMPLETE)(
    void *CompleteContext, APPLE_AGX_U32 Fence,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status);

typedef APPLE_AGX_BOOL (*APPLE_AGX_BACKEND_START)(
    void *Context, APPLE_AGX_BACKEND_COMPLETE Complete,
    void *CompleteContext);
typedef APPLE_AGX_BOOL (*APPLE_AGX_BACKEND_SUBMIT)(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission);
typedef void (*APPLE_AGX_BACKEND_STOP)(void *Context);

typedef APPLE_AGX_BOOL (*APPLE_AGX_BACKEND_RESOLVE)(
    void *Context, APPLE_AGX_U64 Token, APPLE_AGX_U32 Offset,
    APPLE_AGX_U32 Bytes, APPLE_AGX_U64 *GpuAddress);
typedef APPLE_AGX_BOOL (*APPLE_AGX_BACKEND_MAP)(
    void *Context, APPLE_AGX_U64 GpuAddress, APPLE_AGX_U32 Bytes,
    void **CpuAddress);
typedef APPLE_AGX_BOOL (*APPLE_AGX_BACKEND_FLUSH)(
    void *Context, const void *CpuAddress, APPLE_AGX_U32 Bytes);

typedef struct _APPLE_AGX_BACKEND_RUNTIME_OPS {
  APPLE_AGX_BACKEND_START Start;
  APPLE_AGX_BACKEND_SUBMIT Submit;
  APPLE_AGX_BACKEND_STOP Stop;
} APPLE_AGX_BACKEND_RUNTIME_OPS;

typedef struct _APPLE_AGX_BACKEND_MEMORY_OPS {
  APPLE_AGX_BACKEND_RESOLVE Resolve;
  APPLE_AGX_BACKEND_MAP Map;
  APPLE_AGX_BACKEND_FLUSH Flush;
} APPLE_AGX_BACKEND_MEMORY_OPS;

typedef struct _APPLE_AGX_BACKEND {
  void *Context;
  APPLE_AGX_BACKEND_RUNTIME_OPS Runtime;
  APPLE_AGX_BACKEND_MEMORY_OPS Memory;
} APPLE_AGX_BACKEND;

/*
 * Runtime ordering contract:
 * - Submit returning true transfers the immutable receipt to the runtime.
 * - Complete is asynchronous and is called only after the matching AGX event
 *   and stamp are observed, or with an exact terminal error status.
 * - Stop quiesces all future Complete calls before returning.
 * The caller serializes Submit, Complete, and Stop (the Windows integration
 * uses its scheduler spin lock) and performs DXGK IRQ/DPC notification only
 * from Notify.
 */

typedef void (*APPLE_AGX_COMPLETION_NOTIFY)(
    void *NotifyContext, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status);

typedef struct _APPLE_AGX_COMPLETION_BRIDGE {
  APPLE_AGX_BACKEND *Backend;
  APPLE_AGX_BACKEND_SUBMISSION *Records;
  APPLE_AGX_U32 Capacity;
  APPLE_AGX_U32 Head;
  APPLE_AGX_U32 Count;
  APPLE_AGX_U32 LastSubmittedFence;
  APPLE_AGX_COMPLETION_NOTIFY Notify;
  void *NotifyContext;
  APPLE_AGX_BOOL Started;
} APPLE_AGX_COMPLETION_BRIDGE;

APPLE_AGX_BOOL AppleAgxCompletionBridgeInitialize(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge, APPLE_AGX_BACKEND *Backend,
    APPLE_AGX_BACKEND_SUBMISSION *Records, APPLE_AGX_U32 Capacity,
    APPLE_AGX_COMPLETION_NOTIFY Notify, void *NotifyContext);
APPLE_AGX_BOOL AppleAgxCompletionBridgeStart(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge);
APPLE_AGX_BOOL AppleAgxCompletionBridgeSubmit(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
APPLE_AGX_BOOL AppleAgxCompletionBridgeComplete(
    APPLE_AGX_COMPLETION_BRIDGE *Bridge, APPLE_AGX_U32 Fence,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status);
void AppleAgxCompletionBridgeStop(APPLE_AGX_COMPLETION_BRIDGE *Bridge);

#endif /* APPLE_AGX_BACKEND_H */
