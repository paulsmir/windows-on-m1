#ifndef APPLE_AGX_RENDER_ETW_H
#define APPLE_AGX_RENDER_ETW_H

#include "render_job_timing.h"

/* T1 (gpu-line-etw-provider-plan.md): the KMD's TraceLogging provider.
 *
 * Name "AppleAgx.Kmd"; its GUID is the ETW name hash of the name (the
 * EventSource/TraceLogging convention, the same algorithm that gives the
 * "MyProvider" example GUID in TraceLoggingProvider.h), so a session can
 * enable it by GUID or as *AppleAgx.Kmd. tools/agx_etw_schema.py holds the
 * same text; tests/test_etw_provider_contract.py recomputes the hash.
 *
 * Contract (winsdk26100 TraceLoggingProvider.h, Learn "TraceLogging for
 * kernel-mode drivers", nf-wdm-etwwritetransfer):
 * - register/unregister are _IRQL_requires_max_(PASSIVE_LEVEL): DriverEntry
 *   registers, DxgkDdiUnload and a failed DxgkInitialize unregister;
 * - a failed registration is ignored: writes and the unregister of an
 *   unregistered handle are no-ops;
 * - events are written at PASSIVE only, from nonpaged payloads; nothing in
 *   the ISR/DPC call closure calls into this file (the contract test walks
 *   that closure).
 * TraceLoggingProvider.h is included only by etw_windows.c, so host tests of
 * the other sources need no ETW stubs. */
#define ADMISSION_ETW_PROVIDER_NAME "AppleAgx.Kmd"
#define ADMISSION_ETW_PROVIDER_GUID_TEXT "16ed8006-3c68-5e2f-b2d9-d87295371a1b"
/* Every event: level VERBOSE, keyword JobTiming (Learn: always a non-zero
 * level and keyword). */
#define ADMISSION_ETW_LEVEL 5u
#define ADMISSION_ETW_KEYWORD_JOB_TIMING 0x1ull

void AdmissionEtwRegister(void);
void AdmissionEtwUnregister(void);
/* 1 while a session enables level ADMISSION_ETW_LEVEL, keyword JobTiming. */
int AdmissionEtwJobTimingEnabled(void);

/* T3 E1 JobDone: a copy of the job's timing slot (taken under
 * JobTimingLock, written after it is released), its T2 interrupt stamps,
 * the completion status (AppleAgxBackendCompletion*), the job info (T5) and
 * the QPC frequency.
 * Field order: tools/agx_etw_schema.py JOB_DONE. PASSIVE only, no lock held:
 * the payload lives on the job worker's stack (nonpaged kernel stack). */
typedef struct _ADMISSION_ETW_JOB {
  ADMISSION_JOB_TIMING_SLOT Slot;
  unsigned long long IsrQpc, DpcQpc, QpcFrequency;
  unsigned int Completion, JobInfo; /* JobInfo: ADMISSION_JOB_INFO_* */
} ADMISSION_ETW_JOB;
void AdmissionEtwJobDone(const ADMISSION_ETW_JOB *Job);

/* T3: completed fences waiting for their JobDone (worker-side ring under
 * JobTimingLock). Full: the oldest entry is dropped and counted, never
 * written late on the kick path. */
#define ADMISSION_ETW_PENDING 16u
typedef struct _ADMISSION_ETW_PENDING_JOB {
  unsigned int Fence, Completion;
} ADMISSION_ETW_PENDING_JOB;
typedef struct _ADMISSION_ETW_QUEUE {
  ADMISSION_ETW_PENDING_JOB Job[ADMISSION_ETW_PENDING];
  unsigned int Head, Count, Dropped, Written;
} ADMISSION_ETW_QUEUE;
/* Push: 0 when the queue was full (the oldest went to Dropped). */
int AdmissionEtwQueuePush(ADMISSION_ETW_QUEUE *Queue, unsigned int Fence,
    unsigned int Completion);
/* Pop the oldest: 0 when empty. */
int AdmissionEtwQueuePop(ADMISSION_ETW_QUEUE *Queue,
    ADMISSION_ETW_PENDING_JOB *Out);

#endif
