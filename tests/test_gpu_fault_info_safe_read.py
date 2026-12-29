"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP2027: FAULT_INFO read after the firmware had been resumed, with the GPU
power-gated, froze the guest.  The real capture, recovery, halt comparison and
queue runtime run against a firmware model whose GPU is powered only while the
firmware is halted: a register read at any other time aborts the program.  A
Fault message has no counter, so a late or repeated one is recognized by the
firmware's halt_count and must neither fail nor drop the running job.
"""
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

from g3_vidmm_replay import body

ROOT = pathlib.Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
SHARED = ROOT / 'drivers/apple-agx/shared'
BACKEND = (RENDER / 'src/backend_platform_windows.c').read_text()
HEADER = (RENDER / 'include/render_admission.h').read_text()

SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "render_gpu_fault.h"
#include "apple_agx_g13_queue_runtime.h"
#define TRUE 1
#define FALSE 0
#define VOID void
#define PASSIVE_LEVEL 0
#define AppleAgxInitdataMemoryFirmwareStatus 0
#define AppleAgxInitdataMemoryRegionC 1
#define RtlZeroMemory(p, n) memset((p), 0, (n))
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef unsigned long long ULONGLONG, ULONG64;
typedef unsigned char UCHAR;
typedef int BOOLEAN, KIRQL;
@@DEFINES@@
typedef struct { void *CpuAddress; ULONGLONG Length; } APPLE_AGX_MEMORY_OBJECT;
enum { AdmissionRenderPacketActive = 3 };
typedef struct { ULONG State; struct { ULONG Fence; ULONGLONG ContextToken; } Description; } PACKET;
typedef struct { int SchedulerLock; PACKET RenderPacket; } ADMISSION_CONTEXT;
typedef struct {
  ADMISSION_CONTEXT *Adapter;
  struct { struct { ULONG PendingFence; APPLE_AGX_G13_QUEUE_RUNTIME Runtime; } QueueProvider; } Provider;
  struct { APPLE_AGX_MEMORY_OBJECT DataObjects[2]; } Initdata;
  ADMISSION_GPU_FAULT_RECEIPT GpuFault;
  BOOLEAN GpuFaultUnpublished, FirmwareRecoveryUnpublished, ReadFaultInfo, HaltResumed,
      HaltEventTakenAsOld;
  ULONG ResumedHaltCount, LateHaltCount;
  ULONGLONG LateHaltSinceMs;
  UCHAR *SgxBase;
  volatile LONG FirmwareRecoveries, Resetting;
  ULONG LastFirmwareRecoveryKind, LastFirmwareRecoveryFence;
  ULONG LastFirmwareRecoveryMs, MaxFirmwareRecoveryMs;
  ULONGLONG JobSubmitMs;
} ADMISSION_PLATFORM_RUNTIME;

static ULONG fw[16], region_c[(ADMISSION_REGIONC_PENDING_STAMPS_OFFSET +
                               ADMISSION_REGIONC_PENDING_STAMPS_BYTES) / 4u];
static UCHAR sgx[0x20000];
static ULONGLONG clock_us;
static ULONGLONG halted_at, count_at;  /* us; 0 = not scheduled */
static int reads, resumes, irql;
/* The firmware: a scheduled halt arrives (halted and count may be stored
 * apart); a resume is consumed when the driver has written it. */
static void firmware(void) {
  if (halted_at && clock_us >= halted_at) { fw[8] = 1u; halted_at = 0u; }
  if (count_at && clock_us >= count_at) { ++fw[4]; count_at = 0u; }
}
static void consume_resume(void) {
  if (fw[12]) { assert(fw[8] == 0u); fw[12] = 0u; ++resumes; }
}
static KIRQL KeGetCurrentIrql(void) { return irql; }
static void KeMemoryBarrier(void) { firmware(); }
static void KeStallExecutionProcessor(unsigned us) { clock_us += us; firmware(); }
static ULONGLONG AdmissionPlatformNowMs(void) { return clock_us / 1000u; }
static void KeAcquireSpinLock(int *l, KIRQL *o) { assert(!*l); *l = 1; *o = 0; }
static void KeReleaseSpinLock(int *l, KIRQL o) { (void)o; assert(*l); *l = 0; }
static LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG cmp) {
  LONG old = *p; if (old == cmp) *p = v; return old;
}
static ULONG AdmissionRenderPacketState(const PACKET *p) { return p->State; }
static ULONG64 READ_REGISTER_ULONG64(volatile ULONG64 *a) {
  assert((UCHAR *)a == sgx + ADMISSION_PLATFORM_SGX_FAULT_INFO_OFFSET);
  /* Halted, no resume written: the only state in which the GPU is powered. */
  assert(fw[8] != 0u && fw[12] == 0u);
  ++reads; return 0x4000000001ULL;
}
@@BODIES@@
static ADMISSION_PLATFORM_RUNTIME rt;
static ADMISSION_CONTEXT adapter;
#define q rt.Provider.QueueProvider.Runtime
static APPLE_AGX_BACKEND_U32 done, written, stamp;
static APPLE_AGX_BACKEND_BOOL QRead(void *c, const volatile APPLE_AGX_BACKEND_U32 *a,
                                    APPLE_AGX_BACKEND_U32 *v) {
  assert(c == &rt); *v = *a; return APPLE_AGX_BACKEND_TRUE;
}
static APPLE_AGX_BACKEND_BOOL QQuiesce(void *c, APPLE_AGX_BACKEND_U32 f) {
  (void)c; (void)f; return APPLE_AGX_BACKEND_TRUE;
}
static void job(ULONG fence) {
  rt.Provider.QueueProvider.PendingFence = fence;
  adapter.RenderPacket.State = AdmissionRenderPacketActive;
  adapter.RenderPacket.Description.Fence = fence;
  adapter.RenderPacket.Description.ContextToken = 0x77u;
  q.Phase = AppleAgxG13QueueRuntimeComputeSubmitted; q.PendingFence = fence;
  q.ComputeTerminal = q.Config.HasCompute = APPLE_AGX_BACKEND_TRUE;
  q.RecoveryPending = APPLE_AGX_BACKEND_FALSE;
  q.Config.Compute.RingCapacity = 64u;
  q.Config.Compute.GpuDonePointer = &done; q.Config.Compute.CpuWritePointer = &written;
  q.Config.Compute.Stamp = &stamp;
  done = 1u; written = 2u;
  q.ComputePending.ExpectedDonePointer = 2u; q.ComputePending.ExpectedStamp = 0x81u;
}
static void setup(int read_on) {
  memset(&rt, 0, sizeof(rt)); memset(&adapter, 0, sizeof(adapter));
  memset(fw, 0, sizeof(fw)); memset(region_c, 0, sizeof(region_c));
  rt.Adapter = &adapter; rt.ReadFaultInfo = read_on; rt.SgxBase = sgx;
  rt.Initdata.DataObjects[0].CpuAddress = fw; rt.Initdata.DataObjects[0].Length = sizeof(fw);
  rt.Initdata.DataObjects[1].CpuAddress = region_c;
  rt.Initdata.DataObjects[1].Length = sizeof(region_c);
  q.Io.Context = &rt; q.Io.Recover = AdmissionTransportRecover;
  q.Io.HaltResumed = AdmissionTransportHaltResumed; q.Io.ReadU32 = QRead; q.Io.Quiesce = QQuiesce;
  clock_us = 1000000u; halted_at = count_at = 0u; reads = resumes = 0; irql = 0;
  AdmissionGpuFaultReceiptInitialize(&rt.GpuFault);
  job(0x51u);
}
static APPLE_AGX_G13_QUEUE_RUNTIME_RESULT send(unsigned kind, unsigned counter) {
  unsigned char m[APPLE_AGX_G13_EVENT_MESSAGE_SIZE] = {0};
  m[0] = (unsigned char)kind; m[4] = (unsigned char)counter;
  return AppleAgxG13QueueRuntimeHandleEvent(&q, m, sizeof(m));
}
/* The firmware halts itself now. */
static void halt_now(void) { fw[8] = 1u; ++fw[4]; }
/* One look of the job poll, ms after the last one. */
static void poll_after(unsigned ms) {
  clock_us += ms * 1000u; firmware(); AdmissionLateHaltPoll(&rt);
}
#define LAST rt.GpuFault.Last
#define OK AppleAgxG13QueueRuntimeResultOk
#define FAULT ((unsigned)AppleAgxG13EventFault)
#define TIMEOUT ((unsigned)AppleAgxG13EventTimeout)

int main(void) {
  unsigned kind;
  /* First Timeout and first Fault of the boot: read, then resumed. */
  for (kind = 0u; kind < 2u; ++kind) {
    setup(1); halt_now();
    assert(send(kind ? TIMEOUT : FAULT, 1u) == OK && reads == 1);
    assert(LAST.Flags == (ADMISSION_GPU_FAULT_RESUMED | ADMISSION_GPU_FAULT_INFO_READ |
                          ADMISSION_GPU_FAULT_INFO_VALID | ADMISSION_GPU_FAULT_JOB_KNOWN));
    assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_NONE && LAST.HaltCount == 1u);
    assert(q.RecoveryPending && rt.HaltResumed && rt.ResumedHaltCount == 1u);
  }
  /* The event is ahead of the halt: the read waits for it, within 100 ms;
   * halt_count stored after halted is waited for too. */
  setup(1); halted_at = clock_us + 20000u; count_at = clock_us + 30000u;
  assert(send(FAULT, 0u) == OK && reads == 1 && fw[12] == 1u);
  consume_resume();
  job(0x52u); halted_at = clock_us + 20000u; count_at = clock_us + 30000u;
  assert(send(FAULT, 0u) == OK && reads == 2 && LAST.HaltCount == 2u &&
         rt.ResumedHaltCount == 2u);
  /* Not halted in time, no earlier halt: no read, reason, job fails as before. */
  setup(1);
  assert(send(FAULT, 0u) == AppleAgxG13QueueRuntimeResultFaulted && reads == 0);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_NOT_HALTED && fw[12] == 0u &&
         rt.GpuFault.NotHalted == 1u && clock_us - 1000000u <= 101000u);
  /* Not halted, although the count shows a halt we never resumed: not stale. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume();
  job(0x52u); ++fw[4];
  assert(send(FAULT, 0u) == AppleAgxG13QueueRuntimeResultFaulted && reads == 1);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_NOT_HALTED);

  /* EXP2027: the same Fault again after the resume, job still pending. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK && reads == 1); consume_resume();
  assert(send(FAULT, 0u) == OK && reads == 1);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN &&
         LAST.Flags == ADMISSION_GPU_FAULT_JOB_KNOWN && q.RecoveredFaults == 1u);
  assert(resumes == 1 && fw[12] == 0u);
  /* ... and with the resume not consumed yet. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK);
  assert(send(FAULT, 0u) == OK && reads == 1 && fw[12] == 1u && q.RecoveredFaults == 1u);
  /* A late Fault reaches the next job: that job goes on, not marked dropped;
   * the same for a render-phase job and for a Timeout with an unseen counter. */
  for (kind = 0u; kind < 4u; ++kind) {
    setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume();
    job(0x52u);
    if (kind & 1u) q.Phase = AppleAgxG13QueueRuntimeSubmitted;
    assert(send(kind & 2u ? TIMEOUT : FAULT, 9u) == OK && reads == 1);
    assert(!q.RecoveryPending && q.PendingFence == 0x52u && q.RecoveredFaults == 1u &&
           !q.CompletionAvailable && rt.FirmwareRecoveries == 1);
  }
  /* A second real halt while the first recovery is pending: read again. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); halt_now();
  assert(send(FAULT, 0u) == OK && reads == 2 && q.RecoveredFaults == 2u &&
         rt.ResumedHaltCount == 2u);
  /* Halted again but the count never moves: resumed as before, no read. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); fw[8] = 1u;
  assert(send(FAULT, 0u) == OK && reads == 1 && fw[8] == 0u && fw[12] == 1u);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN);
  /* A new halt whose count is not stored yet is not a resumed one: its event
   * must not be dropped, the firmware still waits for a resume. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume();
  assert(AdmissionTransportHaltResumed(&rt)); fw[8] = 1u;
  assert(!AdmissionTransportHaltResumed(&rt));
  /* Halted with a resume word still set: no read. */
  setup(1); halt_now(); fw[12] = 1u; assert(send(FAULT, 0u) == OK && reads == 0);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN);
  /* Host halt: resumed, never read; its count makes a late event stale. */
  setup(1); halt_now();
  assert(AppleAgxG13QueueRuntimeRecoverHostHalt(&q, ADMISSION_TDR_HOST_HALT_EVENT_KIND) == OK);
  assert(reads == 0 && LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_HOST_HALT &&
         rt.ResumedHaltCount == 1u);
  consume_resume(); assert(send(TIMEOUT, 1u) == OK && reads == 0 && q.RecoveredFaults == 1u);
  /* Switch off (default) and no SGX mapping: no read, reason named. */
  setup(0); halt_now(); assert(send(FAULT, 0u) == OK && reads == 0);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_SWITCH_OFF &&
         LAST.FaultInfo == ADMISSION_GPU_FAULT_INFO_NOT_READ);
  setup(1); rt.SgxBase = NULL; halt_now(); assert(send(FAULT, 0u) == OK && reads == 0);
  assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_NO_SGX);
  /* A reset under way: resumed as before, never read; also named with the
   * switch off. */
  for (kind = 0u; kind < 2u; ++kind) {
    setup((int)kind); rt.Resetting = 1; halt_now();
    assert(send(TIMEOUT, 1u) == OK && reads == 0 && fw[12] == 1u && rt.Resetting == 1);
    assert(LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_RESETTING &&
           LAST.FaultInfo == ADMISSION_GPU_FAULT_INFO_NOT_READ);
  }
  /* The halt of an event shows up after the 100 ms wait: the event was taken
   * as old, no other comes. The poll resumes the halt once it has stood for
   * 100 ms, without a read, and the job ends as recovered, not as good. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); job(0x52u);
  poll_after(1u); assert(!rt.LateHaltSinceMs);
  assert(send(FAULT, 0u) == OK && reads == 1 && !q.RecoveryPending);
  poll_after(50u); assert(!q.RecoveryPending && !rt.LateHaltSinceMs);
  halt_now(); poll_after(1u); poll_after(99u);
  assert(!q.RecoveryPending && fw[8] == 1u && fw[12] == 0u && rt.FirmwareRecoveries == 1);
  poll_after(1u);
  assert(q.RecoveryPending && q.RecoveredFaults == 2u && fw[8] == 0u && fw[12] == 1u);
  assert(reads == 1 && LAST.EventKind == ADMISSION_LATE_HALT_EVENT_KIND &&
         LAST.InfoSkip == ADMISSION_GPU_FAULT_SKIP_HOST_HALT && LAST.HaltCount == 2u &&
         rt.ResumedHaltCount == 2u && rt.FirmwareRecoveries == 2 && !rt.LateHaltSinceMs);
  /* Once only, also with the resume not consumed yet. */
  poll_after(200u); poll_after(200u); consume_resume(); poll_after(200u); poll_after(200u);
  assert(rt.FirmwareRecoveries == 2 && fw[12] == 0u);
  /* The next halt has its own time; its event is handled first, with a read. */
  job(0x53u); halt_now(); poll_after(1u); poll_after(60u);
  assert(send(FAULT, 0u) == OK && reads == 2); consume_resume();
  job(0x54u); halt_now(); poll_after(60u);
  assert(!q.RecoveryPending && fw[8] == 1u && rt.FirmwareRecoveries == 3);
  /* No event was taken as old: the poll leaves every halt to its event. */
  setup(1); halt_now(); poll_after(1u); poll_after(500u); poll_after(500u);
  assert(fw[8] == 1u && fw[12] == 0u && rt.FirmwareRecoveries == 0);
  /* Halted again but the count has not moved: not judged yet. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); job(0x52u);
  assert(send(FAULT, 0u) == OK); fw[8] = 1u; poll_after(1u); poll_after(200u);
  assert(fw[8] == 1u && !q.RecoveryPending);
  /* A new count without halted, and a halt whose resume is already written:
   * nothing to resume. */
  for (kind = 0u; kind < 2u; ++kind) {
    setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); job(0x52u);
    assert(send(FAULT, 0u) == OK); halt_now();
    if (kind) fw[12] = 1u; else fw[8] = 0u;
    poll_after(1u); poll_after(200u);
    assert(!rt.LateHaltSinceMs && !q.RecoveryPending && rt.FirmwareRecoveries == 1 &&
           LAST.EventKind == FAULT);
  }
  /* A platform without the comparison keeps the old verdict. */
  setup(1); halt_now(); assert(send(FAULT, 0u) == OK); consume_resume(); job(0x52u);
  q.Io.HaltResumed = NULL;
  assert(send(FAULT, 0u) == AppleAgxG13QueueRuntimeResultFaulted);
  puts("FAULT_INFO_SAFE_READ_OK");
  return 0;
}
'''


class SafeFaultInfoRead(unittest.TestCase):
    def test_read_only_inside_an_unresumed_halt(self):
        defines = '\n'.join(re.search(r'^#define ' + name + r' .+$', text, re.M).group(0)
                            for name, text in (
                                ('ADMISSION_REGIONC_PENDING_STAMPS_OFFSET', BACKEND),
                                ('ADMISSION_PLATFORM_SGX_FAULT_INFO_OFFSET', BACKEND),
                                ('ADMISSION_REGIONC_PENDING_STAMPS_BYTES', HEADER)))
        bodies = '\n'.join(body(BACKEND, name) for name in (
            'AdmissionFirmwareHaltState', 'AdmissionGpuFaultCapture',
            'AdmissionTransportRecover', 'AdmissionTransportHaltResumed',
            'AdmissionLateHaltPoll'))
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / 'read.c').write_text(
                SHIM.replace('@@DEFINES@@', defines).replace('@@BODIES@@', bodies))
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                            '-I', str(RENDER / 'include'), '-I', str(SHARED / 'include'),
                            str(tmp / 'read.c'), str(RENDER / 'src/render_gpu_fault.c'),
                            str(SHARED / 'src/apple_agx_g13_codec.c'),
                            str(SHARED / 'src/apple_agx_g13_queue_runtime.c'),
                            '-o', str(tmp / 'read')], check=True)
            out = subprocess.run([str(tmp / 'read')], check=True, capture_output=True,
                                 text=True, timeout=60).stdout
        self.assertIn('FAULT_INFO_SAFE_READ_OK', out)

    def test_switch_stays_off_and_callback_is_wired(self):
        """AdmissionPlatformSwitchEnabled is 0 for an absent value; the
        provider forwards the comparison (its queue IO is an explicit copy)."""
        self.assertRegex(BACKEND, r'runtime->ReadFaultInfo =\s+AdmissionPlatformSwitchEnabled\('
                                  r'Context, L"Wom1GpuFaultInfoRead"\)')
        self.assertIn('runtime->QueueIo.HaltResumed = AdmissionTransportHaltResumed;', BACKEND)
        provider = (SHARED / 'src/apple_agx_platform_provider.c').read_text()
        self.assertIn('queue_io.HaltResumed = AppleAgxPlatformQueueHaltResumed;', provider)
        reset = body(BACKEND, 'AdmissionFwRestartResetKmdState')
        self.assertIn('runtime->HaltResumed = FALSE;', reset)
        self.assertIn('runtime->HaltEventTakenAsOld = FALSE;', reset)
        # Each job starts its own 100 ms, and an event still in the ring is
        # handled before the late look (else its FAULT_INFO read is lost).
        self.assertEqual(BACKEND.count('AdmissionLateHaltPoll(runtime);'), 1)
        job = BACKEND[BACKEND.index('AdmissionTdrDrillTake(adapter, &description)'):]
        order = [job.index(text) for text in (
            'runtime->LateHaltSinceMs = 0ULL;',
            'while (runtime->Backend.Phase == AppleAgxBackendRuntimeSubmitted',
            'AppleAgxPlatformProviderPoll(', 'AdmissionLateHaltPoll(runtime);')]
        self.assertEqual(order, sorted(order))
        between = job[order[2]:order[3]]
        self.assertRegex(between, r'break;\s*\}\s*/\*[^/]*\*/\s*$')


if __name__ == '__main__':
    unittest.main()
