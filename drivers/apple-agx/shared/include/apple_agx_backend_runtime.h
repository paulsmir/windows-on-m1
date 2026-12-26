#ifndef APPLE_AGX_BACKEND_RUNTIME_H
#define APPLE_AGX_BACKEND_RUNTIME_H

#include "apple_agx_firmware.h"
#include "apple_agx_render_template.h"
#include "apple_agx_submission.h"

/* Wire-codec aliases keep backend-facing layouts independent of WDK types. */
typedef APPLE_AGX_BOOL APPLE_AGX_BACKEND_BOOL;
typedef APPLE_AGX_U32 APPLE_AGX_BACKEND_U32;
typedef APPLE_AGX_U64 APPLE_AGX_BACKEND_U64;

#define APPLE_AGX_BACKEND_FALSE APPLE_AGX_FALSE
#define APPLE_AGX_BACKEND_TRUE APPLE_AGX_TRUE
#define APPLE_AGX_BACKEND_QUEUE_WORK_COUNT 2u

typedef enum _APPLE_AGX_BACKEND_COMPLETION_STATUS {
  AppleAgxBackendCompletionSuccess = 0,
  AppleAgxBackendCompletionFaulted,
  AppleAgxBackendCompletionTimedOut,
  AppleAgxBackendCompletionReset,
  AppleAgxBackendCompletionCancelled,
  /* G4-r2b: the firmware dropped the job after a Timeout/Fault event and
   * was resumed; the queue stays usable, the job's work was not done. */
  AppleAgxBackendCompletionDropped,
  /* The KMD refused the job when it was to start: it never had a graph job,
   * a private scene in use or a firmware command. The backend never reports
   * this one. */
  AppleAgxBackendCompletionRefused,
  /* The same for a GDI job, which Windows does not allow to fail: its fence
   * completes, its drawing is lost (render_gdi_job.h). */
  AppleAgxBackendCompletionRefusedGdi,
} APPLE_AGX_BACKEND_COMPLETION_STATUS;

/* The device-specific fault code Windows gets for such a job. Above every
 * firmware event kind, which is the code of a dropped job. */
#define APPLE_AGX_BACKEND_REFUSED_FAULT_CODE 0x10000u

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
  /* G2: the compute queue of a standalone compute job. */
  AppleAgxBackendQueueCompute,
} APPLE_AGX_BACKEND_QUEUE;

/* G2: what the firmware runs for one Windows fence. A render job is TA then
 * 3D (Run3d stages, RunTa submits); a compute job is one RunCompute work
 * item on the compute queue (Asahi drm_asahi_cmd_compute). */
typedef enum _APPLE_AGX_BACKEND_JOB_KIND {
  AppleAgxBackendJobRender = 0,
  AppleAgxBackendJobCompute = 1,
} APPLE_AGX_BACKEND_JOB_KIND;

typedef enum _APPLE_AGX_BACKEND_OBSERVATION_STATUS {
  AppleAgxBackendObservationComplete = 0,
  AppleAgxBackendObservationFault,
  AppleAgxBackendObservationTimeout,
  AppleAgxBackendObservationReset,
  /* EXP1075: the firmware reported a Timeout/Fault for this job, dropped
   * it and was resumed; the job completes without stamp evidence. */
  AppleAgxBackendObservationRecovered,
} APPLE_AGX_BACKEND_OBSERVATION_STATUS;

/*
 * Immutable bridge from the one Windows-owned FIFO head to the AGX runtime.
 * The private-data pointer remains owned by dxgkrnl until the exact submitted
 * fence is reported.  The backend never owns or duplicates the WDDM queue.
 */
typedef struct _APPLE_AGX_BACKEND_SUBMISSION {
  APPLE_AGX_SUBMISSION Submission;
  APPLE_AGX_U64 ContextIdentity;
  const void *PrivateData;
  APPLE_AGX_U32 PrivateDataBytes;
  APPLE_AGX_U32 PrivateDataStart;
  APPLE_AGX_U32 PrivateDataEnd;
  /* Original DMA interval used to select records from the immutable shadow. */
  APPLE_AGX_U32 DmaSubmissionStart;
  APPLE_AGX_U32 DmaSubmissionEnd;
} APPLE_AGX_BACKEND_SUBMISSION;

typedef struct _APPLE_AGX_BACKEND_JOB_IMAGE {
  APPLE_AGX_U64 TaWorkAddresses[APPLE_AGX_BACKEND_QUEUE_WORK_COUNT];
  APPLE_AGX_U64 D3WorkAddresses[APPLE_AGX_BACKEND_QUEUE_WORK_COUNT];
  APPLE_AGX_U64 ComputeWorkAddresses[APPLE_AGX_BACKEND_QUEUE_WORK_COUNT];
  APPLE_AGX_U32 TaWorkAddressCount;
  APPLE_AGX_U32 D3WorkAddressCount;
  APPLE_AGX_U32 ComputeWorkAddressCount;
  APPLE_AGX_U32 TaEvent;
  APPLE_AGX_U32 D3Event;
  APPLE_AGX_U32 ComputeEvent;
  APPLE_AGX_U32 TaExpectedStamp;
  APPLE_AGX_U32 D3ExpectedStamp;
  APPLE_AGX_U32 ComputeExpectedStamp;
  APPLE_AGX_U32 TaExpectedDonePointer;
  APPLE_AGX_U32 D3ExpectedDonePointer;
  APPLE_AGX_U32 ComputeExpectedDonePointer;
  APPLE_AGX_BACKEND_JOB_KIND Kind;
  /* D3D-G1b: a render with compute work leads its TA queue with this
   * firmware Barrier on the compute stamp; zero for every other job. */
  APPLE_AGX_U64 TaBarrierAddress;
  /* GPU timestamps (T1): the compute job's KMD timestamp block (job start,
   * job end, requested start, requested end; firmware-written), or NULL.
   * rc79: a render job's compute prelude block, read only as the completion
   * record's PreludeStart/PreludeEnd (every other reader requires Kind
   * Compute). */
  const void *ComputeTimestampBlock;
  /* This render's parity copy of template objects 28..35: 3D, TA,
   * user 3D and user TA start/end pairs. Bound by the shared builder,
   * retained with PendingJob/SuccessorJob until completion is reported.
   * The mutable relocation table may already name a successor's copy. */
  const void *RenderTimestampPointers[8];
  /* GPU timestamps: the G4 envelope's command (DMA buffer) GPU VA, which
   * the UMD names its batch by; 0 for jobs without a G4 envelope. */
  APPLE_AGX_U64 CommandVa;
  /* RC40: validated process destination for completion's end nanoseconds;
   * never passed to the firmware. Zero preserves the escape-only path. */
  APPLE_AGX_U64 TimestampPublishVa;
  /* Retained across completion retries after the image has been restored. */
  APPLE_AGX_U64 TimestampEndNs;
  /* rc102 (depth 2): a successor job's leading firmware Barrier on the
   * running job's last firmware stamp, the first entry of the queue the
   * job starts on (TA for a render without compute work, compute
   * otherwise); zero for every job kicked at depth 1. */
  APPLE_AGX_U64 LeadBarrierAddress;
  /* OV5 drill (Wom1Ov5FragWaitDrill, default off): a successor render
   * without compute work whose TA leads with its Barrier on the running
   * compute job also leads its 3D queue with a Barrier on the same compute
   * stamp (satisfied on arrival: the TA already waited); zero otherwise. */
  APPLE_AGX_U64 D3LeadBarrierAddress;
  /* OV5 step 2 (Wom1Ov5TaWaiver, default off): nonzero for a successor
   * render without compute work whose TA lead Barrier was waived (its
   * LeadBarrierAddress is zero, its TA publication is the root alone); its
   * D3LeadBarrierAddress then carries the only wait on the running compute
   * job. Zero for every other job. */
  APPLE_AGX_U32 TaLeadWaived;
} APPLE_AGX_BACKEND_JOB_IMAGE;

typedef struct _APPLE_AGX_BACKEND_OBSERVATION {
  APPLE_AGX_BACKEND_QUEUE Queue;
  APPLE_AGX_U32 Event;
  APPLE_AGX_U32 Stamp;
  APPLE_AGX_U32 DonePointer;
  APPLE_AGX_BACKEND_OBSERVATION_STATUS Status;
} APPLE_AGX_BACKEND_OBSERVATION;

typedef struct _APPLE_AGX_BACKEND_IO {
  void *Context;
  APPLE_AGX_FIRMWARE_IO Firmware;
  struct {
    APPLE_AGX_BOOL (*Map)(void *Context, void **CpuAddress,
                          APPLE_AGX_U64 *GpuAddress,
                          APPLE_AGX_U32 *Bytes);
    APPLE_AGX_BOOL (*Unmap)(void *Context, void *CpuAddress,
                            APPLE_AGX_U32 Bytes);
    APPLE_AGX_BOOL (*Resolve)(
        void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
        const unsigned char **Bytes, APPLE_AGX_U32 *ByteCount);
    APPLE_AGX_BOOL (*FlushForDevice)(void *Context, const void *Address,
                                     APPLE_AGX_U32 Bytes);
    APPLE_AGX_BOOL (*FlushForCpu)(void *Context, const void *Address,
                                  APPLE_AGX_U32 Bytes);
  } Memory;
  struct {
    /*
     * The platform memory owner materializes and maps the immutable EXP208
     * arena before the backend starts.  Runtime only borrows that mapping and
     * validates/copies its published roots; it must never rewrite or remap it.
     */
    APPLE_AGX_BOOL (*AcquirePrepared)(
        void *Context, void *Arena, APPLE_AGX_U32 ArenaBytes,
        APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots);
    APPLE_AGX_BOOL (*Relocate)(
        void *Context, void *Arena, APPLE_AGX_U32 ArenaBytes,
        const APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots,
        const unsigned char *SubmissionBytes,
        APPLE_AGX_U32 SubmissionByteCount,
        const APPLE_AGX_BACKEND_SUBMISSION *Submission,
        APPLE_AGX_BACKEND_JOB_IMAGE *Job);
  } Image;
  struct {
    APPLE_AGX_BOOL (*Publish)(void *Context);
    APPLE_AGX_BOOL (*Unpublish)(void *Context);
  } RenderContext;
  struct {
    APPLE_AGX_BOOL (*Create)(void *Context);
    APPLE_AGX_BOOL (*Destroy)(void *Context);
    APPLE_AGX_BOOL (*Run3d)(void *Context,
                            const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
                            APPLE_AGX_U32 Fence);
    APPLE_AGX_BOOL (*RunTa)(void *Context,
                            const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
                            APPLE_AGX_U32 Fence);
    /* G2: submit a compute job (Kind Compute). FALSE means the fence was
     * never accepted (as Run3d); TRUE hands it to the firmware. */
    APPLE_AGX_BOOL (*RunCompute)(void *Context,
                                 const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
                                 APPLE_AGX_U32 Fence);
    APPLE_AGX_BOOL (*Stop)(void *Context, APPLE_AGX_U32 Fence);
    APPLE_AGX_BOOL (*Reset)(void *Context, APPLE_AGX_U32 Fence);
    /* rc102 (optional): kick Job as the successor of the running job (one
     * atomic admission of any kind, its leading Barrier first). FALSE
     * means the fence never reached the firmware unless the queue owner
     * faulted (the running job's next observation then fails). */
    APPLE_AGX_BOOL (*RunSuccessor)(void *Context,
                                   const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
                                   APPLE_AGX_U32 Fence);
  } Queues;
  /*
   * TRUE is the ownership receipt: the exact fence has been accepted by the
   * Windows-facing completion path. FALSE is retryable and must not cause the
   * runtime to discard or reorder the pending submission.
   */
  APPLE_AGX_BOOL (*Complete)(
      void *Context, APPLE_AGX_U32 SubmissionFence,
      APPLE_AGX_U32 NodeOrdinal, APPLE_AGX_U32 EngineOrdinal,
      APPLE_AGX_BACKEND_COMPLETION_STATUS Status);
  /*
   * Teardown-only Windows ownership receipt.  It never represents GPU DMA
   * completion and therefore must not emit DXGK_INTERRUPT_DMA_COMPLETED.
   */
  APPLE_AGX_BOOL (*Retire)(void *Context,
                           APPLE_AGX_U32 SubmissionFence,
                           APPLE_AGX_U32 NodeOrdinal,
                           APPLE_AGX_U32 EngineOrdinal);
} APPLE_AGX_BACKEND_IO;

typedef struct _APPLE_AGX_BACKEND_RUNTIME {
  APPLE_AGX_BACKEND_RUNTIME_PHASE Phase;
  APPLE_AGX_U64 ContextIdentity;
  APPLE_AGX_BACKEND_IO Io;
  APPLE_AGX_FIRMWARE Firmware;
  void *ArenaCpuAddress;
  APPLE_AGX_U64 ArenaGpuAddress;
  APPLE_AGX_U32 ArenaBytes;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS Roots;
  APPLE_AGX_BACKEND_SUBMISSION PendingSubmission;
  APPLE_AGX_BACKEND_JOB_IMAGE PendingJob;
  APPLE_AGX_BOOL ArenaMapped;
  APPLE_AGX_BOOL ContextPublished;
  APPLE_AGX_BOOL QueuesCreated;
  /* Successful Stop/Reset receipt for the current queue instance. */
  APPLE_AGX_BOOL QueuesQuiesced;
  APPLE_AGX_BOOL TaComplete;
  APPLE_AGX_BOOL D3Complete;
  APPLE_AGX_BOOL ComputeComplete;
  APPLE_AGX_BOOL TerminalPending;
  APPLE_AGX_BOOL TerminalCpuFlushed;
  APPLE_AGX_BACKEND_COMPLETION_STATUS TerminalStatus;
  APPLE_AGX_BACKEND_RUNTIME_PHASE TerminalNextPhase;
  APPLE_AGX_BACKEND_RUNTIME_RESULT TerminalResult;
  /* rc102 (depth-2 job window): the job kicked behind PendingSubmission,
   * which becomes the pending job once the running job's completion was
   * accepted (Io.Complete); its observations then apply as usual. */
  APPLE_AGX_BACKEND_SUBMISSION SuccessorSubmission;
  APPLE_AGX_BACKEND_JOB_IMAGE SuccessorJob;
  APPLE_AGX_BOOL SuccessorPending;
  APPLE_AGX_U32 SuccessorKicks;
  APPLE_AGX_U32 SuccessorPromotions;
} APPLE_AGX_BACKEND_RUNTIME;

void AppleAgxBackendRuntimeInitialize(APPLE_AGX_BACKEND_RUNTIME *Runtime,
                                      APPLE_AGX_U64 ContextIdentity);
APPLE_AGX_BOOL AppleAgxBackendSubmissionFromEntry(
    APPLE_AGX_U64 ContextIdentity,
    const APPLE_AGX_SUBMISSION_ENTRY *Entry,
    const void *PrivateData,
    APPLE_AGX_BACKEND_SUBMISSION *Submission);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStart(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, const APPLE_AGX_BACKEND_IO *Io);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeSubmit(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
/* rc102: kick Submission as the successor of the submitted job (depth 2):
 * it is relocated into SuccessorJob (which must carry its leading
 * Barrier) and handed to Io.Queues.RunSuccessor. Busy while a successor
 * or a terminal state is pending; the submitted job is never touched. */
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeSubmitSuccessor(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeObserve(
    APPLE_AGX_BACKEND_RUNTIME *Runtime,
    const APPLE_AGX_BACKEND_OBSERVATION *Observation);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeAcknowledgeCompletion(
    APPLE_AGX_BACKEND_RUNTIME *Runtime);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStop(
    APPLE_AGX_BACKEND_RUNTIME *Runtime);
/*
 * Warm firmware restart (TDR-FIRMWARE-RESTART-RECOVERY.md, stage 2; nothing
 * calls these yet).  StopWarm is AppleAgxBackendRuntimeStop with
 * AppleAgxFirmwareStopWarm in place of the full rollback: queues, render
 * context and arena go as usual, the UAT and the power domain stay.
 * StartWarm is AppleAgxBackendRuntimeStart with AppleAgxFirmwareStartWarm
 * and is accepted only on a warm-stopped firmware.
 *
 * Between the two the caller must NOT call AppleAgxBackendRuntimeInitialize
 * (it would forget the retained UAT and power).  A cold
 * AppleAgxBackendRuntimeStart is refused while the firmware is retained; a
 * cold AppleAgxBackendRuntimeStop after a warm stop completes the teardown.
 * For a firmware that does not answer, call AppleAgxFirmwareForceStopWarm
 * on Runtime->Firmware / Runtime->Io.Firmware first; StopWarm then finds the
 * CPU stopped and only tears the host state down.
 */
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStopWarm(
    APPLE_AGX_BACKEND_RUNTIME *Runtime);
APPLE_AGX_BACKEND_RUNTIME_RESULT AppleAgxBackendRuntimeStartWarm(
    APPLE_AGX_BACKEND_RUNTIME *Runtime, const APPLE_AGX_BACKEND_IO *Io);

#endif /* APPLE_AGX_BACKEND_RUNTIME_H */
