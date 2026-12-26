"""TDR-3H-R1: host halt then the existing recovery routine (Wom1TdrHaltRecover).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- No firmware write beyond the one halt message unless the firmware
  acknowledged it: a not-acknowledged halt, a failed send, a refused
  ownership (Resetting held, worker busy) or a missing pending fence must
  never reach the recovery routine (halted = 0 / resume = 1 on a firmware
  that did not halt for us, or a resume of a job we do not own).
- Step order: halt send, ack poll, then exactly one routine call with the
  pending fence, under Resetting with the worker idle, and Resetting
  released afterwards on every path.
- The host count N stays in step with the firmware's halt_count: the
  routine's FirmwareRecoveries increment is the count of a resumed host
  halt, so TdrHaltAcked must not count it a second time (N would then run
  ahead of halt_count and the next halt's ack would never match); an
  acknowledged halt the routine refused is counted by the resume that follows.
- F1: a halt that is acknowledged after the reset stopped polling is resumed
  in the reset's wait or by the next worker, also when the hung job ended by
  itself; until then no second halt is sent. Otherwise the reset reports
  success and the firmware stays halted for good.
- Wom1TdrHaltObserve alone stays H0: no routine call, TdrHaltAcked counts
  the ack, the 1000 ms poll, and the v7 block stays all zero.
- The quiescence sample records only while armed, once at the end, and
  disarms.
Exercises the production bodies of AdmissionPlatformRuntimeTdrHaltObserve,
AdmissionTdrRecoverSample, AdmissionTdrRecoverQuiesceSample,
AdmissionTdrRecoverQuiesceLate and AdmissionTdrHaltPendingResolve; the ASC send,
the firmware and the routine itself (AdmissionTransportRecover, covered by
test_g4_fault_mapping / test_firmware_recover_layout) are modelled.
"""
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

from g3_vidmm_replay import body

ROOT = pathlib.Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"
SHARED = ROOT / "drivers" / "apple-agx" / "shared"
BACKEND = (RENDER / "src" / "backend_platform_windows.c").read_text()
ADMISSION = (RENDER / "include" / "render_admission.h").read_text()

SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "render_gpu_fault.h"
#include "apple_agx_asc_transport.h"
#include "apple_agx_g13_queue_runtime.h"
#include "render_gpu_recovery_snapshot.h"
#define _Use_decl_annotations_
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_TIMEOUT 0x102
#define PASSIVE_LEVEL 0
#define Executive 0
#define KernelMode 0
#define APPLE_AGX_RTKIT_FALSE 0
#define AppleAgxInitdataMemoryFirmwareStatus 0
#define AppleAgxInitdataMemoryRegionC 1
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory memcpy
@@DEFINES@@
typedef void VOID;
typedef int32_t LONG, NTSTATUS;
typedef int64_t LONGLONG;
typedef uint32_t ULONG;
typedef unsigned long long ULONGLONG;
typedef int BOOLEAN, KIRQL;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { int Signaled; } KEVENT;
typedef struct { void *CpuAddress; ULONGLONG Length; } APPLE_AGX_MEMORY_OBJECT;
typedef struct {
  APPLE_AGX_BACKEND_BOOL (*ReadU32)(void *, volatile APPLE_AGX_BACKEND_U32 *,
                                    APPLE_AGX_BACKEND_U32 *);
} TRANSPORT_IO;
typedef struct _ADMISSION_PLATFORM_RUNTIME {
  BOOLEAN TdrHaltObserve, TdrHaltRecover, TdrRecoverArmed, BackendStarted;
  ULONGLONG TdrRecoverResumeMs, TdrHaltPendingMs;
  volatile LONG TdrHaltPending;
  ULONG TdrHaltPendingCount, ResumedHaltCount;
  BOOLEAN HaltResumed;
  volatile LONG TdrHaltAcked, FirmwareRecoveries, ChannelRecoveries, Stopping, Resetting;
  struct { int Running; } Rtkit;
  struct { APPLE_AGX_MEMORY_OBJECT DataObjects[2]; } Initdata;
  KEVENT WorkIdle;
  struct {
    struct { ULONG PendingFence; APPLE_AGX_G13_QUEUE_RUNTIME Runtime; } QueueProvider;
    APPLE_AGX_BACKEND_BOOL BindingReady;
    APPLE_AGX_BACKEND_BOOL LastEventMessageValid;
    unsigned char LastEventMessage[APPLE_AGX_G13_EVENT_MESSAGE_SIZE];
  } Provider;
  APPLE_AGX_ASC_IO AscIo;
  TRANSPORT_IO TransportIo;
} ADMISSION_PLATFORM_RUNTIME;
typedef struct { void *PlatformRuntime; ADMISSION_GPU_RESET_RECEIPT GpuReset; } ADMISSION_CONTEXT;

static ULONGLONG clock_ms;
static int irql, worker_idle = 1, ack_after_polls = -1, ack_at_send, routine_result = 1;
static int sends, routine_calls, delays, step, worker_owns;
static unsigned long long sent_payload;
static unsigned sent_endpoint, routine_fence, routine_kind, send_result;
static ULONG status_words[16];
static ADMISSION_PLATFORM_RUNTIME *model;
static int KeGetCurrentIrql(void) { return irql; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG cmp) {
  LONG before = *p; if (before == cmp) *p = v; return before;
}
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG b = *p; *p = v; return b; }
static LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
static void KeMemoryBarrier(void) { }
static ULONGLONG AdmissionPlatformNowMs(void) { return clock_ms; }
static NTSTATUS KeWaitForSingleObject(KEVENT *e, int a, int b, BOOLEAN c,
                                      LARGE_INTEGER *t) {
  (void)e; (void)a; (void)b; (void)c;
  assert(model->Resetting == 1);
  if (worker_idle) return STATUS_SUCCESS;
  clock_ms += (ULONGLONG)(-t->QuadPart / 10000);
  return STATUS_TIMEOUT;
}
/* Firmware model: halt_count reaches N + 1 and halted = 1 after the given
 * number of 1 ms delays (never when negative). */
static NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN a, LARGE_INTEGER *t) {
  (void)mode; (void)a; assert(t->QuadPart == -10000LL);
  ++clock_ms; ++delays;
  if (ack_after_polls >= 0 && delays == ack_after_polls) {
    status_words[4] = (ULONG)(sent_payload & 0xffffffffull) + 1u; status_words[8] = 1u;
  }
  return STATUS_SUCCESS;
}
APPLE_AGX_ASC_RESULT AppleAgxAscSend(const APPLE_AGX_ASC_IO *io, APPLE_AGX_ASC_U64 payload,
                                     APPLE_AGX_ASC_U32 endpoint, APPLE_AGX_ASC_U64 deadline) {
  (void)io; (void)deadline;
  assert(model->Resetting == 1 && routine_calls == 0);
  ++sends; step = step * 10 + 1; sent_payload = payload; sent_endpoint = endpoint;
  if (send_result == 0u && ack_at_send) {
    status_words[4] = (ULONG)(payload & 0xffffffffull) + 1u; status_words[8] = 1u;
  }
  return (APPLE_AGX_ASC_RESULT)send_result;
}
/* The unchanged routine behind Io.Recover (AppleAgxPlatformQueueRecover ->
 * AdmissionTransportRecover) is modelled: its preconditions and writes. The
 * real queue runtime (apple_agx_g13_queue_runtime.c) calls it. */
static APPLE_AGX_BACKEND_BOOL ModelTransportRecover(void *context,
    APPLE_AGX_BACKEND_U32 fence, APPLE_AGX_BACKEND_U32 kind) {
  ADMISSION_PLATFORM_RUNTIME *r = context;
  assert(r == model && irql == PASSIVE_LEVEL);
  assert(worker_owns ? r->Resetting == 0 : r->Resetting == 1 && worker_idle);
  assert(fence == r->Provider.QueueProvider.PendingFence);
  assert(fence != 0u || kind == ADMISSION_TDR_HOST_HALT_EVENT_KIND);
  ++routine_calls; step = step * 10 + 2; routine_fence = fence; routine_kind = kind;
  clock_ms += 3u;
  if (!routine_result) return APPLE_AGX_BACKEND_FALSE;
  r->ResumedHaltCount = status_words[4]; r->HaltResumed = TRUE;
  status_words[8] = 0u; status_words[12] = 1u;
  InterlockedIncrement(&r->FirmwareRecoveries);
  return APPLE_AGX_BACKEND_TRUE;
}
#define AdmissionTransportRecover ModelTransportRecover
static APPLE_AGX_BACKEND_U32 queue_words[3][3]; /* done, write, stamp */
static APPLE_AGX_BACKEND_BOOL ReadU32(void *c, volatile APPLE_AGX_BACKEND_U32 *a,
                                      APPLE_AGX_BACKEND_U32 *v) {
  assert(c == model); *v = *a; return APPLE_AGX_BACKEND_TRUE;
}
static APPLE_AGX_BACKEND_BOOL QueueReadU32(void *c, const volatile APPLE_AGX_BACKEND_U32 *a,
                                           APPLE_AGX_BACKEND_U32 *v) {
  assert(c == model); *v = *a; return APPLE_AGX_BACKEND_TRUE;
}
@@BODIES@@
static unsigned char region_c[ADMISSION_REGIONC_PENDING_STAMPS_OFFSET +
                              ADMISSION_REGIONC_PENDING_STAMPS_BYTES];
static ADMISSION_PLATFORM_RUNTIME runtime;
static ADMISSION_CONTEXT adapter;

static void setup(int observe, int recover) {
  memset(&runtime, 0, sizeof(runtime)); memset(&adapter, 0, sizeof(adapter));
  memset(status_words, 0, sizeof(status_words)); memset(queue_words, 0, sizeof(queue_words));
  model = &runtime; adapter.PlatformRuntime = &runtime;
  runtime.TdrHaltObserve = observe; runtime.TdrHaltRecover = recover;
  runtime.BackendStarted = 1; runtime.Rtkit.Running = 1;
  runtime.Initdata.DataObjects[0].CpuAddress = status_words;
  runtime.Initdata.DataObjects[0].Length = sizeof(status_words);
  runtime.Initdata.DataObjects[1].CpuAddress = region_c;
  runtime.Initdata.DataObjects[1].Length = sizeof(region_c);
  runtime.Provider.QueueProvider.PendingFence = 0x51u;
  runtime.Provider.BindingReady = 1;
  {
    /* A hung standalone compute job: published to write 2, done at 1. */
    APPLE_AGX_G13_QUEUE_RUNTIME *q = &runtime.Provider.QueueProvider.Runtime;
    q->Phase = AppleAgxG13QueueRuntimeComputeSubmitted;
    q->PendingFence = 0x51u; q->ComputeTerminal = APPLE_AGX_BACKEND_TRUE;
    q->Config.HasCompute = APPLE_AGX_BACKEND_TRUE;
    q->Config.Compute.RingCapacity = 64u;
    q->Config.Compute.GpuDonePointer = &queue_words[2][0];
    q->Config.Compute.CpuWritePointer = &queue_words[2][1];
    q->Config.Compute.Stamp = &queue_words[2][2];
    q->ComputePending.ExpectedDonePointer = 2u;
    q->ComputePending.ExpectedStamp = 0x81u;
    q->Io.Context = &runtime; q->Io.Recover = ModelTransportRecover;
    q->Io.ReadU32 = QueueReadU32;
    queue_words[2][0] = 1u; queue_words[2][1] = 2u;
  }
  runtime.TransportIo.ReadU32 = ReadU32;
  clock_ms = 1000u; irql = PASSIVE_LEVEL; worker_idle = 1; ack_after_polls = -1;
  ack_at_send = 1; routine_result = 1; send_result = 0u;
  sends = routine_calls = delays = step = worker_owns = 0;
}
/* The hung job ended by itself and its completion was taken. */
static void job_gone(void) {
  runtime.Provider.QueueProvider.PendingFence = 0u;
  runtime.Provider.QueueProvider.Runtime.PendingFence = 0u;
  runtime.Provider.QueueProvider.Runtime.Phase = AppleAgxG13QueueRuntimeReady;
}
/* The firmware acts on the halt message now. */
static void late_ack(void) { ++status_words[4]; status_words[8] = 1u; }
static void quiesce_pass(void) {
  runtime.Resetting = 1;
  AdmissionTdrRecoverQuiesceLate(&runtime, &adapter.GpuReset);
  runtime.Resetting = 0;
}
static ULONG worker_pass(void) {
  APPLE_AGX_G13_QUEUE_RUNTIME_RESULT queued;
  ULONG result;
  worker_owns = 1; result = AdmissionTdrHaltPendingResolve(&runtime, &queued);
  worker_owns = 0; return result;
}

static int all_zero(const void *p, size_t n) {
  const unsigned char *b = p; size_t i;
  for (i = 0; i < n; ++i) if (b[i]) return 0;
  return 1;
}

static void run(void) {
  AdmissionPlatformRuntimeTdrHaltObserve((ADMISSION_CONTEXT *)&adapter,
                                         &adapter.GpuReset.HaltObserve);
  assert(runtime.Resetting == 0);
}

int main(void) {
  ADMISSION_GPU_TDR_HALT_RECOVER *r = &adapter.GpuReset.HaltRecover;
  ADMISSION_GPU_TDR_HALT_OBSERVE *o = &adapter.GpuReset.HaltObserve;

  /* Both switches off: nothing at all. */
  setup(0, 0); run();
  assert(sends == 0 && routine_calls == 0 &&
         all_zero(&adapter.GpuReset, sizeof(adapter.GpuReset)));
  assert(!runtime.Provider.QueueProvider.Runtime.RecoveryPending &&
         runtime.Provider.QueueProvider.Runtime.RecoveredFaults == 0u);

  /* Observe alone (H0): ack counted in TdrHaltAcked, no routine, v7 zero. */
  setup(1, 0); runtime.FirmwareRecoveries = 2; status_words[4] = 2u; run();
  assert(sends == 1 && routine_calls == 0 && o->Acked && runtime.TdrHaltAcked == 1);
  assert(sent_payload == ((0x85ull << 48) | 2u) && sent_endpoint == 0x21u);
  assert(all_zero(r, sizeof(*r)) && !runtime.TdrRecoverArmed);
  assert(!runtime.Provider.QueueProvider.Runtime.RecoveryPending &&
         runtime.Provider.QueueProvider.Runtime.RecoveredFaults == 0u);
  /* H0 keeps its full 1000 ms poll when not acknowledged. */
  setup(1, 0); ack_at_send = 0; run();
  assert(!o->Acked && o->AckMs == ADMISSION_TDR_HALT_OBSERVE_POLL_MS && runtime.TdrHaltAcked == 0);

  /* R1 acknowledged: halt, then exactly one routine call, then armed. */
  setup(0, 1); runtime.FirmwareRecoveries = 1; runtime.TdrHaltAcked = 1;
  status_words[4] = 2u; ack_at_send = 0; ack_after_polls = 2; run();
  assert(step == 12 && sends == 1 && routine_calls == 1);
  assert(sent_payload == ((0x85ull << 48) | 2u) && o->Acked && o->Observe == ADMISSION_TDR_HALT_OBSERVE_RAN);
  assert(routine_fence == 0x51u && routine_kind == ADMISSION_TDR_HOST_HALT_EVENT_KIND);
  assert(r->Recover == ADMISSION_TDR_HALT_RECOVER_RAN && r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_NONE);
  assert(r->HostCount == 2u && r->Fence == 0x51u && r->ResumeWritten == 1u && r->RecoverMs == 3u);
  assert(r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING && runtime.TdrRecoverArmed);
  assert(r->QueueResult == ADMISSION_TDR_RECOVER_QUEUE_OK);
  assert(runtime.Provider.QueueProvider.Runtime.RecoveryPending &&
         runtime.Provider.QueueProvider.Runtime.RecoveredFaults == 1u &&
         runtime.Provider.QueueProvider.Runtime.LastRecoveredEventKind ==
             ADMISSION_TDR_HOST_HALT_EVENT_KIND);
  assert(r->AfterResume[0] == 3u && r->AfterResume[2] == 0u && r->AfterResume[3] == 1u);
  assert(r->HaltedZeroMs == 0u && r->ResumeClearMs == ADMISSION_TDR_RECOVER_NEVER);
  assert(r->Samples == 1u && r->QuiesceEnd == 0u);
  /* N = FirmwareRecoveries - ChannelRecoveries + TdrHaltAcked: one increment for one halt. */
  assert(runtime.FirmwareRecoveries == 2 && runtime.TdrHaltAcked == 1);
  /* The reset's wait: a Timeout event, the firmware consumes resume, then the end. */
  runtime.Resetting = 1;
  clock_ms += 5u; status_words[12] = 0u;
  runtime.Provider.LastEventMessageValid = 1; runtime.Provider.LastEventMessage[0] = 4u;
  AdmissionTdrRecoverQuiesceSample(&runtime, &adapter.GpuReset, 2u, FALSE);
  assert(r->EventsAfter == 2u && r->LastEventKind == 4u && r->ResumeClearMs == 5u);
  clock_ms += 10u; status_words[8] = 1u;
  runtime.Provider.LastEventMessage[0] = 0x77u;
  AdmissionTdrRecoverQuiesceSample(&runtime, &adapter.GpuReset, 1u, FALSE);
  assert(r->EventsAfter == 3u && r->LastEventKind == ADMISSION_TDR_RECOVER_EVENT_UNDECODED);
  assert(r->ReHaltMs == 15u);
  adapter.GpuReset.RetirementBefore.Captured = 1u;
  adapter.GpuReset.RetirementBefore.QueueMask = 4u;
  adapter.GpuReset.RetirementBefore.Queues[2].ExpectedStamp = 0x81u;
  queue_words[2][0] = 1u; queue_words[2][1] = 2u; queue_words[2][2] = 0x80u;
  AdmissionTdrRecoverQuiesceSample(&runtime, &adapter.GpuReset, 0u, TRUE);
  assert(r->QuiesceEnd == 1u && r->QuiesceEndMs == 15u && r->AtQuiesceEnd[2] == 1u);
  assert(r->HungQueue == 2u && r->HungDone == 1u && r->HungWrite == 2u);
  assert(r->HungStamp == 0x80u && r->HungExpectedStamp == 0x81u && r->HungReadMask == 7u);
  assert(!runtime.TdrRecoverArmed && r->Samples == 4u);
  /* Disarmed: a later wait records nothing. */
  AdmissionTdrRecoverQuiesceSample(&runtime, &adapter.GpuReset, 5u, TRUE);
  assert(r->Samples == 4u && r->EventsAfter == 3u);
  assert(AdmissionTdrHaltRecoverOutcome(r, ADMISSION_GPU_RESET_ADAPTER, 0u) ==
         ADMISSION_TDR_RECOVER_OUTCOME_STILL_HALTED);
  runtime.Resetting = 0;

  /* The firmware retires the dropped entry after the resume: the reset's
   * provider poll (CheckTimeout) retires the job as Recovered, the wait ends
   * and the adapter reset that returns success classifies outcome 2. */
  setup(0, 1); run();
  assert(r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING);
  runtime.Resetting = 1;
  {
    APPLE_AGX_G13_QUEUE_RUNTIME_COMPLETION done;
    APPLE_AGX_G13_QUEUE_RUNTIME *q = &runtime.Provider.QueueProvider.Runtime;
    assert(AppleAgxG13QueueRuntimeCheckTimeout(q, 5000ull) == AppleAgxG13QueueRuntimeResultOk);
    assert(!AppleAgxG13QueueRuntimeTakeCompletion(q, &done));
    queue_words[2][0] = 2u;  /* done == write; the stamp was never written */
    assert(AppleAgxG13QueueRuntimeCheckTimeout(q, 5001ull) == AppleAgxG13QueueRuntimeResultOk);
    assert(AppleAgxG13QueueRuntimeTakeCompletion(q, &done));
    assert(done.Fence == 0x51u && done.Status == AppleAgxG13QueueCompletionRecovered);
  }
  adapter.GpuReset.RetirementBefore.Captured = 1u;
  adapter.GpuReset.RetirementBefore.QueueMask = 4u;
  AdmissionTdrRecoverQuiesceSample(&runtime, &adapter.GpuReset, 0u, TRUE);
  assert(r->QuiesceEnd == 1u && r->HungQueue == 2u && r->HungDone == 2u && r->HungWrite == 2u);
  r->Outcome = AdmissionTdrHaltRecoverOutcome(r, ADMISSION_GPU_RESET_ADAPTER, 1u);
  assert(r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_RESET_SUCCEEDED);
  runtime.Resetting = 0;

  /* The poll is shortened by the routine's 100 ms so the bound stays H0's. */
  setup(0, 1); ack_at_send = 0; run();
  assert(sends == 1 && routine_calls == 0 && !o->Acked);
  assert(o->AckMs == ADMISSION_TDR_HALT_OBSERVE_POLL_MS - ADMISSION_TDR_HALT_RECOVER_ROUTINE_MS);
  assert(r->Recover == ADMISSION_TDR_HALT_RECOVER_SKIPPED &&
         r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_NOT_ACKED &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_NOT_ACKED);
  assert(status_words[8] == 0u && status_words[12] == 0u && !runtime.TdrRecoverArmed);
  assert(runtime.TdrHaltAcked == 0 && runtime.FirmwareRecoveries == 0);
  assert(r->QueueResult == ADMISSION_TDR_RECOVER_QUEUE_NOT_CALLED &&
         !runtime.Provider.QueueProvider.Runtime.RecoveryPending);

  /* F1: the acknowledgement comes in the reset's wait, the job still hangs:
   * one resume through the queue runtime, recorded in the same receipt. */
  setup(0, 1); ack_at_send = 0; run();
  assert(runtime.TdrHaltPending == 1 && runtime.TdrHaltPendingCount == 1u);
  quiesce_pass();
  assert(routine_calls == 0 && runtime.TdrHaltPending == 1 &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_NOT_ACKED);
  clock_ms += 7u; late_ack(); quiesce_pass();
  assert(routine_calls == 1 && routine_fence == 0x51u &&
         routine_kind == ADMISSION_TDR_HOST_HALT_EVENT_KIND);
  assert(status_words[8] == 0u && status_words[12] == 1u && runtime.TdrHaltPending == 0);
  assert(r->Recover == ADMISSION_TDR_HALT_RECOVER_RAN &&
         r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_NOT_ACKED && r->ResumeWritten == 1u &&
         r->QueueResult == ADMISSION_TDR_RECOVER_QUEUE_OK &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING && runtime.TdrRecoverArmed);
  assert(r->RecoverMs == 900u + 7u + 3u && r->AfterResume[3] == 1u && r->Samples == 1u);
  assert(runtime.Provider.QueueProvider.Runtime.RecoveryPending);
  quiesce_pass(); assert(routine_calls == 1 && r->Samples == 1u);
  /* N stays the firmware's count: the next halt is sent with it. */
  assert(runtime.FirmwareRecoveries == 1 && runtime.TdrHaltAcked == 0);
  status_words[12] = 0u; routine_calls = 0; ack_at_send = 1; run();
  assert(sends == 2 && (sent_payload & 0xffffffffull) == 1u && routine_calls == 1 &&
         runtime.TdrHaltPending == 0 && runtime.FirmwareRecoveries == 2);

  /* F1: the job ended by itself, then the firmware halts: resumed without a
   * job, in the reset's wait ... */
  setup(0, 1); ack_at_send = 0; run(); job_gone(); late_ack(); quiesce_pass();
  assert(routine_calls == 1 && routine_fence == 0u && status_words[8] == 0u &&
         status_words[12] == 1u && runtime.TdrHaltPending == 0);
  assert(r->QueueResult == ADMISSION_TDR_RECOVER_QUEUE_INVALID_STATE &&
         r->ResumeWritten == 1u && r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING &&
         !runtime.Provider.QueueProvider.Runtime.RecoveryPending);
  /* ... or after the reset has returned, by the next job's worker. */
  setup(0, 1); ack_at_send = 0; run(); job_gone(); quiesce_pass();
  assert(routine_calls == 0 && worker_pass() == ADMISSION_TDR_HALT_PENDING_WAIT);
  late_ack();
  assert(worker_pass() == ADMISSION_TDR_HALT_PENDING_RESUMED && routine_calls == 1 &&
         status_words[8] == 0u && status_words[12] == 1u);
  assert(worker_pass() == ADMISSION_TDR_HALT_PENDING_NONE && routine_calls == 1);
  /* It hits the next job while that one runs: recovered as that job's halt. */
  setup(0, 1); ack_at_send = 0; run();
  runtime.Provider.QueueProvider.PendingFence =
      runtime.Provider.QueueProvider.Runtime.PendingFence = 0x52u;
  late_ack();
  assert(worker_pass() == ADMISSION_TDR_HALT_PENDING_RESUMED && routine_fence == 0x52u &&
         runtime.Provider.QueueProvider.Runtime.RecoveryPending);

  /* While a halt is owed no second one is sent, by either switch. */
  setup(1, 1); ack_at_send = 0; run(); run();
  assert(sends == 1 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_PENDING &&
         r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_HALT && runtime.TdrHaltPending == 1);
  late_ack(); quiesce_pass();
  assert(routine_calls == 1 && r->Recover == ADMISSION_TDR_HALT_RECOVER_RAN &&
         r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_HALT && r->RecoverMs >= 900u &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING);
  /* The firmware's own Timeout took the number and its event was recovered:
   * nothing is owed and the running firmware is not touched. */
  setup(0, 1); ack_at_send = 0; run(); late_ack();
  runtime.HaltResumed = TRUE; runtime.ResumedHaltCount = 1u; status_words[8] = 0u;
  quiesce_pass();
  assert(routine_calls == 0 && runtime.TdrHaltPending == 0 && status_words[12] == 0u);
  /* A failed channel recovery is not resumed behind the queue runtime. */
  setup(0, 1); ack_at_send = 0; run(); late_ack();
  runtime.Provider.QueueProvider.Runtime.ChannelRecoveryFailed = 1;
  assert(worker_pass() == ADMISSION_TDR_HALT_PENDING_FAILED && routine_calls == 0 &&
         runtime.TdrHaltPending == 1);
  /* A message that was not sent, and H0 alone, leave nothing owed. */
  setup(1, 0); ack_at_send = 0; run(); assert(runtime.TdrHaltPending == 0);

  /* Send failed: no routine. */
  setup(0, 1); send_result = AppleAgxAscResultTimeout; run();
  assert(runtime.TdrHaltPending == 0);
  assert(sends == 1 && routine_calls == 0 && o->Polls == 0u);
  assert(r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_SEND &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_SKIPPED);

  /* Ownership refused, worker busy, wrong IRQL, no pending fence: no send. */
  setup(0, 1); runtime.Resetting = 1;
  AdmissionPlatformRuntimeTdrHaltObserve((ADMISSION_CONTEXT *)&adapter, o);
  assert(sends == 0 && routine_calls == 0 && runtime.Resetting == 1);
  assert(o->SkipReason == ADMISSION_TDR_HALT_SKIP_BUSY &&
         r->SkipReason == ADMISSION_TDR_RECOVER_SKIP_HALT &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_SKIPPED);
  setup(0, 1); worker_idle = 0; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_WORKER);
  setup(0, 1); irql = 2; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_STATE);
  setup(0, 1); runtime.Provider.QueueProvider.PendingFence = 0u; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  assert(o->Observe == ADMISSION_TDR_HALT_OBSERVE_SKIPPED);
  setup(0, 1); runtime.Initdata.DataObjects[1].Length = ADMISSION_REGIONC_PENDING_STAMPS_OFFSET; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  /* The queue runtime entry's InvalidState conditions, the forwarder's
   * BindingReady and the routine's fence match: no halt either. */
  setup(0, 1); runtime.Provider.QueueProvider.Runtime.Phase = AppleAgxG13QueueRuntimeReady; run();
  assert(sends == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  setup(0, 1); runtime.Provider.QueueProvider.Runtime.PendingFence = 0x50u; run();
  assert(sends == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  setup(0, 1); runtime.Provider.QueueProvider.Runtime.Io.Recover = NULL; run();
  assert(sends == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  setup(0, 1); runtime.Provider.QueueProvider.Runtime.ChannelRecoveryFailed = 1; run();
  assert(sends == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  setup(0, 1); runtime.Provider.BindingReady = 0; run();
  assert(sends == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_RECOVER);
  assert(routine_calls == 0 && !runtime.Provider.QueueProvider.Runtime.RecoveryPending);

  /* N excludes RecoverChannel commands (counted in FirmwareRecoveries, no
   * firmware halt): one resumed Timeout and one RecoverChannel give N = 1. */
  setup(0, 1); runtime.FirmwareRecoveries = 2; runtime.ChannelRecoveries = 1;
  status_words[4] = 1u; run();
  assert(sends == 1 && sent_payload == ((0x85ull << 48) | 1u) && o->Acked &&
         routine_calls == 1 && r->HostCount == 1u);
  /* The firmware's count is not N, it is already halted, or a resume is not
   * yet consumed: no halt message and nothing written. */
  setup(0, 1); runtime.FirmwareRecoveries = 1; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_COUNT &&
         o->Observe == ADMISSION_TDR_HALT_OBSERVE_SKIPPED);
  setup(0, 1); status_words[8] = 1u; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_HALTED &&
         status_words[8] == 1u && status_words[12] == 0u);
  setup(0, 1); status_words[12] = 1u; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_HALTED);

  /* The job ended meanwhile (done == write == its end): no halt. */
  setup(0, 1); queue_words[2][0] = 2u; run();
  assert(sends == 0 && routine_calls == 0 && o->SkipReason == ADMISSION_TDR_HALT_SKIP_ENDED);
  /* An unreadable pointer proves nothing: the halt is sent. */
  setup(0, 1); queue_words[2][0] = 2u;
  runtime.Provider.QueueProvider.Runtime.Config.Compute.CpuWritePointer = NULL; run();
  assert(sends == 1);

  /* Acknowledged but the routine refused: still halted and still owed. */
  setup(0, 1); routine_result = 0; run();
  assert(sends == 1 && routine_calls == 1 && runtime.TdrHaltAcked == 0 &&
         runtime.FirmwareRecoveries == 0 && runtime.TdrHaltPending == 1);
  assert(r->ResumeWritten == 0u && r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_STILL_HALTED);
  assert(r->QueueResult == ADMISSION_TDR_RECOVER_QUEUE_RESET_FAILED &&
         !runtime.Provider.QueueProvider.Runtime.RecoveryPending &&
         runtime.Provider.QueueProvider.Runtime.RecoveredFaults == 0u);
  assert(r->AfterResume[2] == 1u && !runtime.TdrRecoverArmed);
  /* The reset's wait tries again; the halt is counted once, by the resume. */
  assert(worker_pass() == ADMISSION_TDR_HALT_PENDING_FAILED);
  routine_result = 1; quiesce_pass();
  assert(routine_calls == 3 && runtime.TdrHaltPending == 0 && runtime.TdrHaltAcked == 0 &&
         runtime.FirmwareRecoveries == 1 && r->ResumeWritten == 1u &&
         r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING);

  /* Both switches: one halt, one routine call. */
  setup(1, 1); run();
  assert(sends == 1 && routine_calls == 1 && r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_PENDING);
  puts("TDR_3H_R1_REPLAY_OK");
  return 0;
}
'''


def define(source, name):
    match = re.search(r'^#define ' + name + r' .+$', source, re.M)
    if match is None:
        raise AssertionError(f'missing {name}')
    return match.group(0)


class TdrHaltRecover(unittest.TestCase):
    def test_step_order_and_no_write_without_ack(self):
        defines = '\n'.join([
            define(BACKEND, 'ADMISSION_REGIONC_PENDING_STAMPS_OFFSET'),
            define(ADMISSION, 'ADMISSION_REGIONC_PENDING_STAMPS_BYTES'),
            define(ADMISSION, 'ADMISSION_TDR_HALT_OBSERVE_WAIT_MS'),
            define(ADMISSION, 'ADMISSION_TDR_HALT_OBSERVE_POLL_MS'),
            define(ADMISSION, 'ADMISSION_TDR_HALT_OBSERVE_SEND_MS')] + [
            define(BACKEND, 'ADMISSION_TDR_HALT_PENDING_' + name)
            for name in ('NONE', 'WAIT', 'RESUMED', 'FAILED')])
        bodies = '\n'.join(body(BACKEND, name) for name in (
            'AdmissionFirmwareHaltState', 'AdmissionTdrHaltPendingResolve',
            'AdmissionTdrRecoverSample', 'AdmissionTdrRecoverQuiesceSample',
            'AdmissionTdrRecoverQuiesceLate',
            'AdmissionPlatformRuntimeTdrHaltObserve'))
        source = SHIM.replace('@@DEFINES@@', defines).replace('@@BODIES@@', bodies)
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / 'r1.c').write_text(source)
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                            '-I', str(RENDER / 'include'), '-I', str(SHARED / 'include'),
                            str(tmp / 'r1.c'), str(RENDER / 'src' / 'render_gpu_fault.c'),
                            str(SHARED / 'src' / 'apple_agx_g13_codec.c'),
                            str(SHARED / 'src' / 'apple_agx_g13_queue_runtime.c'),
                            '-o', str(tmp / 'r1')], check=True)
            out = subprocess.run([str(tmp / 'r1')], check=True, capture_output=True,
                                 text=True, timeout=60).stdout
        self.assertIn('TDR_3H_R1_REPLAY_OK', out)

    def test_reset_paths_call_the_hooks_in_order(self):
        """The quiescence wait samples after each poll and once at its owned
        end after RetirementAfter; the adapter reset classifies the outcome
        before the receipt is written; the event path's routine is the one
        called (no variant)."""
        quiesce = body(BACKEND, 'AdmissionPlatformRuntimeQuiesceActive')
        end = quiesce.index('AdmissionTdrRecoverQuiesceSample(runtime, Receipt, 0u, TRUE)')
        self.assertLess(quiesce.index('&Receipt->RetirementAfter'), end)
        self.assertLess(quiesce.index('if (outcome != AdmissionGpuResetQuiesceWorker)'), end)
        self.assertEqual(quiesce.count('AdmissionTdrRecoverQuiesceSample(runtime, Receipt, '
                                       '(ULONG)drained, FALSE)'), 2)
        scheduler = (RENDER / 'src' / 'scheduler_windows.c').read_text()
        recorded = re.search(r'NTSTATUS AdmissionResetEngineRecorded\(.*?^}', scheduler,
                             re.S | re.M).group(0)
        self.assertLess(recorded.index('receipt->Status = (ULONG)status;'),
                        recorded.index('AdmissionTdrHaltRecoverOutcome('))
        self.assertLess(recorded.index('AdmissionTdrHaltRecoverOutcome('),
                        recorded.index('AdmissionRecordGpuReset(context);'))
        observe = body(BACKEND, 'AdmissionPlatformRuntimeTdrHaltObserve')
        # R1B: through the queue runtime entry only; never the routine directly.
        self.assertNotIn('AdmissionTransportRecover(', observe)
        self.assertEqual(observe.count('AppleAgxG13QueueRuntimeRecoverHostHalt('), 1)
        self.assertIn('runtime->QueueIo.Recover = AdmissionTransportRecover;', BACKEND)
        # Switch off (and Wom1TdrHaltObserve alone): the entry sits in the
        # recover-only branch, after the recover == NULL return paths.
        self.assertLess(observe.index('if (recover != NULL) {\n    skip ='),
                        observe.index('AppleAgxG13QueueRuntimeRecoverHostHalt('))
        resolve = body(BACKEND, 'AdmissionTdrHaltPendingResolve')
        self.assertEqual(resolve.count('AppleAgxG13QueueRuntimeRecoverHostHalt('), 1)
        # The third caller resumes a halt of the firmware itself in the job poll.
        late = body(BACKEND, 'AdmissionLateHaltPoll')
        self.assertEqual(late.count('AppleAgxG13QueueRuntimeRecoverHostHalt('), 1)
        self.assertEqual(BACKEND.count('AppleAgxG13QueueRuntimeRecoverHostHalt('), 3)

    def test_late_halt_is_looked_for_before_every_use_of_the_firmware(self):
        """F1: each pass of the reset's wait looks for the owed halt before it
        accepts the job's end; the worker looks before it prepares and submits
        a job and refuses the job when a halted firmware was not resumed, and
        again in each poll before a successor is kicked."""
        quiesce = body(BACKEND, 'AdmissionPlatformRuntimeQuiesceActive')
        loop = quiesce[quiesce.index('for (;;) {'):]
        self.assertLess(loop.index('AdmissionTdrRecoverQuiesceLate(runtime, Receipt);'),
                        loop.index('if (!active) {'))
        worker = BACKEND[BACKEND.index('ChainNext:\n'):]
        first = worker.index('AdmissionTdrHaltPendingResolve(runtime, &queued) ==\n'
                             '        ADMISSION_TDR_HALT_PENDING_FAILED')
        self.assertRegex(worker[first:], r'^[^}]*SchedulerFaulted[^}]*'
                                         r'AdmissionPlatformWorkerFinished\(runtime\);\s*return;')
        self.assertLess(first, worker.index('AdmissionGpuvaG3BeginJob('))
        self.assertLess(first, worker.index('AppleAgxBackendRuntimeSubmit(&runtime->Backend'))
        poll = worker[worker.index('while (runtime->Backend.Phase == '
                                   'AppleAgxBackendRuntimeSubmitted &&\n         !drilled'):]
        self.assertLess(poll.index('(void)AdmissionTdrHaltPendingResolve(runtime, &queued);'),
                        poll.index('AdmissionJobWindowKickWindows('))
        # Driver stop: once, with the worker gone and the firmware still running.
        destroy = body(BACKEND, 'AdmissionPlatformDestroy')
        self.assertEqual(destroy.count('AdmissionTdrHaltPendingResolve('), 1)
        self.assertRegex(destroy, r'if \(Runtime->Rtkit\.Running != APPLE_AGX_RTKIT_FALSE\) \{\s*'
                                  r'APPLE_AGX_G13_QUEUE_RUNTIME_RESULT queued;\s*'
                                  r'\(void\)AdmissionTdrHaltPendingResolve\(Runtime, &queued\);')
        late = destroy.index('AdmissionTdrHaltPendingResolve(')
        self.assertLess(destroy.index('KeWaitForSingleObject(&Runtime->WorkIdle'), late)
        self.assertLess(destroy.index('Runtime->JobThreadObject = NULL;'), late)
        self.assertLess(late, destroy.index('AppleAgxFirmwareRollback('))
        self.assertLess(late, destroy.index('AppleAgxBackendRuntimeStop('))


if __name__ == '__main__':
    unittest.main()
