#ifndef APPLE_AGX_BACKEND_RUNTIME_H
#define APPLE_AGX_BACKEND_RUNTIME_H

#include "apple_agx_firmware.h"

typedef unsigned char APPLE_AGX_BACKEND_BOOL;
typedef unsigned int APPLE_AGX_BACKEND_U32;
typedef unsigned long long APPLE_AGX_BACKEND_U64;

#define APPLE_AGX_BACKEND_FALSE ((APPLE_AGX_BACKEND_BOOL)0u)
#define APPLE_AGX_BACKEND_TRUE ((APPLE_AGX_BACKEND_BOOL)1u)

typedef enum _APPLE_AGX_BACKEND_COMPLETION_STATUS {
  AppleAgxBackendCompletionSuccess = 0,
  AppleAgxBackendCompletionFaulted,
  AppleAgxBackendCompletionCancelled,
} APPLE_AGX_BACKEND_COMPLETION_STATUS;

typedef enum _APPLE_AGX_BACKEND_RUNTIME_PHASE {
  AppleAgxBackendRuntimeStopped = 0,
  AppleAgxBackendRuntimeStarting,
  AppleAgxBackendRuntimeReady,
  AppleAgxBackendRuntimeSubmitted,
  AppleAgxBackendRuntimeStopping,
  AppleAgxBackendRuntimeFailed,
} APPLE_AGX_BACKEND_RUNTIME_PHASE;

typedef enum _APPLE_AGX_BACKEND_RUNTIME_RESULT {
  AppleAgxBackendRuntimeResultOk = 0,
  AppleAgxBackendRuntimeResultInvalidArgument,
  AppleAgxBackendRuntimeResultInvalidState,
  AppleAgxBackendRuntimeResultBusy,
  AppleAgxBackendRuntimeResultMemoryFailed,
  AppleAgxBackendRuntimeResultImageFailed,
  AppleAgxBackendRuntimeResultFirmwareFailed,
  AppleAgxBackendRuntimeResultContextFailed,
  AppleAgxBackendRuntimeResultQueueFailed,
  AppleAgxBackendRuntimeResultFaulted,
  AppleAgxBackendRuntimeResultCleanupFailed,
} APPLE_AGX_BACKEND_RUNTIME_RESULT;

typedef enum _APPLE_AGX_BACKEND_QUEUE {
  AppleAgxBackendQueueTa = 0,
  AppleAgxBackendQueue3d,
} APPLE_AGX_BACKEND_QUEUE;

typedef enum _APPLE_AGX_BACKEND_OBSERVATION_STATUS {
  AppleAgxBackendObservationComplete = 0,
  AppleAgxBackendObservationFault,
} APPLE_AGX_BACKEND_OBSERVATION_STATUS;

/* Immutable for the duration of Submit. Fence ownership remains with caller. */
typedef struct _APPLE_AGX_BACKEND_SUBMISSION {
  APPLE_AGX_BACKEND_U64 ContextIdentity;
  const void *PrivateData;
  APPLE_AGX_BACKEND_U32 PrivateDataBytes;
  APPLE_AGX_BACKEND_U32 PrivateDataStart;
  APPLE_AGX_BACKEND_U32 PrivateDataEnd;
  APPLE_AGX_BACKEND_U32 Fence;
} APPLE_AGX_BACKEND_SUBMISSION;

typedef struct _APPLE_AGX_BACKEND_IMAGE_ROOTS {
  APPLE_AGX_BACKEND_U64 Ta[2];
  APPLE_AGX_BACKEND_U64 D3[2];
} APPLE_AGX_BACKEND_IMAGE_ROOTS;

typedef struct _APPLE_AGX_BACKEND_JOB_IMAGE {
  APPLE_AGX_BACKEND_U64 TaWorkAddress;
  APPLE_AGX_BACKEND_U64 D3WorkAddress;
  APPLE_AGX_BACKEND_U32 TaEvent;
  APPLE_AGX_BACKEND_U32 D3Event;
  APPLE_AGX_BACKEND_U32 TaExpectedStamp;
  APPLE_AGX_BACKEND_U32 D3ExpectedStamp;
  APPLE_AGX_BACKEND_U32 TaExpectedDonePointer;
  APPLE_AGX_BACKEND_U32 D3ExpectedDonePointer;
} APPLE_AGX_BACKEND_JOB_IMAGE;

typedef struct _APPLE_AGX_BACKEND_OBSERVATION {
  APPLE_AGX_BACKEND_QUEUE Queue;
  APPLE_AGX_BACKEND_U32 Event;
  APPLE_AGX_BACKEND_U32 Stamp;
  APPLE_AGX_BACKEND_U32 DonePointer;
  APPLE_AGX_BACKEND_OBSERVATION_STATUS Status;
} APPLE_AGX_BACKEND_OBSERVATION;

typedef struct _APPLE_AGX_BACKEND_IO {
  void *Context;
  APPLE_AGX_FIRMWARE_IO Firmware;
  struct {
    APPLE_AGX_BACKEND_BOOL (*Map)(void *Context, void **CpuAddress,
                                  APPLE_AGX_BACKEND_U64 *GpuAddress,
                                  APPLE_AGX_BACKEND_U32 *Bytes);
    APPLE_AGX_BACKEND_BOOL (*Unmap)(void *Context, void *CpuAddress,
                                    APPLE_AGX_BACKEND_U32 Bytes);
    APPLE_AGX_BACKEND_BOOL (*Resolve)(
        void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
        const unsigned char **Bytes, APPLE_AGX_BACKEND_U32 *ByteCount);
    APPLE_AGX_BACKEND_BOOL (*FlushForDevice)(void *Context,
                                             const void *Address,
                                             APPLE_AGX_BACKEND_U32 Bytes);
  } Memory;
  struct {
    APPLE_AGX_BACKEND_BOOL (*Materialize)(
        void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
        APPLE_AGX_BACKEND_IMAGE_ROOTS *Roots);
    APPLE_AGX_BACKEND_BOOL (*Relocate)(
        void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
        const APPLE_AGX_BACKEND_IMAGE_ROOTS *Roots,
        const unsigned char *SubmissionBytes,
        APPLE_AGX_BACKEND_U32 SubmissionByteCount,
        const APPLE_AGX_BACKEND_SUBMISSION *Submission,
        APPLE_AGX_BACKEND_JOB_IMAGE *Job);
  } Image;
  struct {
    APPLE_AGX_BACKEND_BOOL (*Publish)(void *Context);
    APPLE_AGX_BACKEND_BOOL (*Unpublish)(void *Context);
  } RenderContext;
  struct {
    APPLE_AGX_BACKEND_BOOL (*Create)(void *Context);
    APPLE_AGX_BACKEND_BOOL (*Destroy)(void *Context);
    APPLE_AGX_BACKEND_BOOL (*Run3d)(
        void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
        APPLE_AGX_BACKEND_U32 Fence);
    APPLE_AGX_BACKEND_BOOL (*RunTa)(
        void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
        APPLE_AGX_BACKEND_U32 Fence);
    APPLE_AGX_BACKEND_BOOL (*Stop)(void *Context,
                                   APPLE_AGX_BACKEND_U32 Fence);
  } Queues;
  void (*Complete)(void *Context, APPLE_AGX_BACKEND_U32 Fence,
                   APPLE_AGX_BACKEND_COMPLETION_STATUS Status);
} APPLE_AGX_BACKEND_IO;

/*
 * Start/Stop own passive-level platform lifecycle calls. Submit/Observe are
 * bounded and allocation-free; their injected callbacks must not wait. A
 * callback returning false must retain no newly acquired ownership.
 */

typedef struct _APPLE_AGX_BACKEND_RUNTIME {
  APPLE_AGX_BACKEND_RUNTIME_PHASE Phase;
  APPLE_AGX_BACKEND_U64 ContextIdentity;
  APPLE_AGX_BACKEND_IO Io;
  APPLE_AGX_FIRMWARE Firmware;
  void *ArenaCpuAddress;
  APPLE_AGX_BACKEND_U64 ArenaGpuAddress;
  APPLE_AGX_BACKEND_U32 ArenaBytes;
  APPLE_AGX_BACKEND_IMAGE_ROOTS Roots;
  APPLE_AGX_BACKEND_JOB_IMAGE PendingJob;
  APPLE_AGX_BACKEND_U32 PendingFence;
  APPLE_AGX_BACKEND_BOOL ArenaMapped;
  APPLE_AGX_BACKEND_BOOL ContextPublished;
  APPLE_AGX_BACKEND_BOOL QueuesCreated;
  APPLE_AGX_BACKEND_BOOL TaComplete;
  APPLE_AGX_BACKEND_BOOL D3Complete;
} APPLE_AGX_BACKEND_RUNTIME;

void AppleAgxBackendRuntimeInitialize(APPLE_AGX_BACKEND_RUNTIME *Runtime,
                                      APPLE_AGX_BACKEND_U64 ContextIdentity);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStart(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, const APPLE_AGX_BACKEND_IO *Io);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeSubmit(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeObserve(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_OBSERVATION *Observation);
APPLE_AGX_BACKEND_RUNTIME_RESULT
AppleAgxBackendRuntimeStop(APPLE_AGX_BACKEND_RUNTIME *Runtime);

#endif /* APPLE_AGX_BACKEND_RUNTIME_H */
