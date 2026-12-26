"""Wom1GpuHangStream: the hung job's command stream at a timeout.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- Memory is read only behind three agreeing proofs: the job still owns its page
  tables, the GPU's acknowledged leaf, and a valid resident Windows page naming
  the same memory. A stale, missing or different page must never be read and
  must be reported with its address (EXP2005/EXP2007: a stream at an unmapped
  address is exactly what the receipt has to name).
- A busy lock is not waited for, is recorded, and is tried again at the reset.
- The noted job belongs to the captured fence, also with a second job kicked
  behind it, and a render keeps its own compute stream.
- The C layout is the one the decoder reads, and the decoder does not print a
  program's words unless asked.
Runs the production bodies against the real graph lookup.
"""
import base64
from pathlib import Path
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

from g3_vidmm_replay import body

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
SHARED = ROOT / 'drivers/apple-agx/shared'
DECODER = ROOT / 'tools/decode_wom1_gpu_fault.py'

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "render_gpu_fault.h"
#include "apple_agx_gpuva_g3_graph.h"
#include "apple_agx_gpuva_g3_translation.h"
typedef void VOID;
typedef unsigned ULONG, UINT;
typedef unsigned char UCHAR, *PUCHAR;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef size_t SIZE_T;
typedef int NTSTATUS;
#define RtlCopyMemory(d,s,n) do { assert(locked); memcpy(d,s,n); ++local_reads; } while (0)
#define PASSIVE_LEVEL 0
#define NT_SUCCESS(s) ((s) >= 0)
#define MM_COPY_MEMORY_PHYSICAL 1
typedef union { struct { LONGLONG QuadPart; } PhysicalAddress; } MM_COPY_ADDRESS;
typedef struct { void *CpuAddress; ULONGLONG GuestIpaAddress, Bytes; } ADMISSION_SCANOUT_MEMORY_VIEW;
static int irql, locked, busy, local_reads, copies, refuse_copy;
static UCHAR local_memory[0x8000], system_memory[0x4000];
#define LOCAL_IPA 0x900000000ULL
#define SYSTEM_IPA 0x500000000ULL
static int KeGetCurrentIrql(void) { return irql; }
static int ExTryToAcquireFastMutex(int *m) {
  (void)m; assert(!locked); if (busy) return 0; locked = 1; return 1;
}
static void ExReleaseFastMutex(int *m) { (void)m; assert(locked); locked = 0; }
static NTSTATUS MmCopyMemory(void *out, MM_COPY_ADDRESS from, SIZE_T n, int flags, SIZE_T *copied) {
  ULONGLONG at = (ULONGLONG)from.PhysicalAddress.QuadPart - SYSTEM_IPA;
  assert(locked && flags == MM_COPY_MEMORY_PHYSICAL);
  ++copies; *copied = 0;
  if (refuse_copy) return -1;
  assert(at < sizeof(system_memory) && n <= sizeof(system_memory) - at);
  memcpy(out, system_memory + at, n); *copied = n; return 0;
}
typedef struct _ADMISSION_G3_TABLE_SHADOW {
  struct _ADMISSION_G3_TABLE_SHADOW *NextBroker;
  ULONGLONG BrokerIpa;
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ResidentPtes;
} ADMISSION_G3_TABLE_SHADOW;
typedef struct {
  APPLE_AGX_GPUVA_G3_GRAPH Graph;
  ADMISSION_G3_TABLE_SHADOW *TableShadowBrokerBuckets[256];
  ULONG OsProcessId, CpuOnlyMappings;
} ADMISSION_G3_PROCESS;
typedef struct { int Lock; ADMISSION_G3_PROCESS *ActiveProcess, *SuccessorProcess;
  ULONG ActiveFence, SuccessorFence; } ADMISSION_G3_STATE;
typedef struct { ADMISSION_G3_STATE *GpuvaG3State; } ADMISSION_CONTEXT;
static NTSTATUS AdmissionMemoryRuntimeLocalView(ADMISSION_CONTEXT *a, ADMISSION_SCANOUT_MEMORY_VIEW *v) {
  (void)a; v->CpuAddress = local_memory; v->GuestIpaAddress = LOCAL_IPA;
  v->Bytes = sizeof(local_memory); return 0;
}
@@BODIES@@
static APPLE_AGX_GPUVA_G3_NODE root, middle, table, re, me, leaf[2];
static APPLE_AGX_GPUVA_G3_NODE *rs[8], *ms[2048], *ls[2048];
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE ptes[8192];
static ADMISSION_G3_PROCESS p, other;
static ADMISSION_G3_STATE state;
static ADMISSION_CONTEXT adapter = {&state};
static ADMISSION_GPU_HANG_JOB jobs[ADMISSION_GPU_HANG_JOB_SLOTS];
static ADMISSION_GPU_HANG_CAPTURE c;
static const ULONGLONG va = 0x1112680000ULL, tableIpa = 0x900004000ULL;

static void capture(unsigned fence) {
  memset(&c, 0xee, sizeof(c)); local_reads = copies = 0;
  AdmissionGpuHangCapturePrepare(&c, AdmissionGpuHangJobFind(jobs, fence),
      ADMISSION_GPU_HANG_SOURCE_EVENT, 4u, fence);
  AdmissionGpuvaG3CaptureHangStreams(&adapter, &c);
  assert(!locked);
}
static int untouched(void) {
  return !local_reads && !copies && !c.Cdm.HeadStatus && !c.Vdm.HeadStatus;
}
int main(int argc, char **argv) {
  unsigned i, next = 0u, index = (unsigned)((va >> 12) & 8191u);
  static ADMISSION_G3_TABLE_SHADOW shadow;
  ADMISSION_GPU_HANG_JOB *job;
  ADMISSION_GPU_HANG_RECEIPT r = {0};
  assert(argc == 2);
  assert(!AdmissionGpuHangJobFind(jobs, 0u)); /* an empty slot is no job */
  { /* No halt only for a job whose every queue was read and has ended. */
    ADMISSION_GPU_RECOVERY_SNAPSHOT q = {0};
    q.Captured = 1u; q.QueueMask = 5u;
    q.Queues[0].ReadMask = q.Queues[2].ReadMask = 7u;
    q.Queues[0].Done = q.Queues[0].Write = q.Queues[0].ExpectedDone = 4u;
    q.Queues[2].Done = q.Queues[2].Write = q.Queues[2].ExpectedDone = 9u;
    assert(AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].Done = 8u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].Write = 8u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].Done = 9u; q.Queues[2].Write = 10u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].Write = 9u; q.Queues[2].ReadMask = 5u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].ReadMask = 3u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.Queues[2].ReadMask = 7u; q.QueueMask = 0u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    q.QueueMask = 5u; q.Captured = 0u; assert(!AdmissionTdrHaltRecoverJobEnded(&q));
    assert(!AdmissionTdrHaltRecoverJobEnded(NULL));
  }
  for (i = 0; i < sizeof(local_memory); ++i) local_memory[i] = (UCHAR)(i * 7u + (i >> 8));
  for (i = 0; i < sizeof(system_memory); ++i) system_memory[i] = (UCHAR)(i * 5u + (i >> 9) + 3u);
  root.Slots = rs; middle.Slots = ms; table.Slots = ls;
  re.ChildTable = &middle; me.ChildTable = &table; me.AuxIpa = tableIpa;
  rs[(va >> 36) & 7u] = &re; ms[(va >> 25) & 2047u] = &me;
  ls[(va >> 14) & 2047u] = &leaf[0]; ls[((va >> 14) & 2047u) + 1u] = &leaf[1];
  leaf[0].AuxIpa = LOCAL_IPA + 0x4000u; leaf[1].AuxIpa = SYSTEM_IPA;
  p.Graph.Created = 1; p.Graph.RootTable = &root; p.Graph.JobInFlight = 1;
  p.Graph.LeaseToken = 7; p.Graph.Slot = 3; p.OsProcessId = 8036;
  shadow.BrokerIpa = tableIpa; shadow.ResidentPtes = ptes;
  p.TableShadowBrokerBuckets[((tableIpa >> 14) ^ (tableIpa >> 22) ^ (tableIpa >> 30)) & 255u] = &shadow;
  for (i = 0; i < 8u; ++i) {
    ptes[index + i].Flags = APPLE_AGX_GPUVA_G3_VALID;
    ptes[index + i].GuestIpa = (i < 4u ? LOCAL_IPA + 0x4000u : SYSTEM_IPA) + (i & 3u) * 0x1000u;
  }
  state.ActiveProcess = &p; state.ActiveFence = 71u;

  /* A stream that starts in reserved memory and ends in system memory; its
   * head crosses a page. */
  job = AdmissionGpuHangJobSlot(jobs, &next, 71u, 1u);
  job->CdmVa = va + 0xf80u; job->CdmBytes = 0x3180u;
  capture(71u);
  assert(c.Status == AdmissionGpuHangCopied && c.ProcessId == 8036u && c.VmSlot == 3u);
  assert(c.Cdm.HeadStatus == AdmissionGpuHangCopied && c.Cdm.HeadBytes == 256u &&
         !memcmp(c.Cdm.Head, local_memory + 0x4f80u, 256u) && c.Cdm.HeadIpa == LOCAL_IPA + 0x4f80u);
  assert(c.Cdm.TailStatus == AdmissionGpuHangCopied && c.Cdm.TailVa == va + 0x4000u &&
         !memcmp(c.Cdm.Tail, system_memory, 256u) && c.Cdm.FailVa == 0ULL);
  assert(c.Vdm.Va == 0ULL && c.Vdm.HeadStatus == AdmissionGpuHangNone);

  /* A short stream is copied to its length and not beyond it. */
  job->CdmVa = va; job->CdmBytes = 0x20u; capture(71u);
  assert(c.Cdm.HeadBytes == 0x20u && c.Cdm.TailBytes == 0x20u && c.Cdm.TailVa == va);
  assert(!memcmp(c.Cdm.Head, local_memory + 0x4000u, 0x20u) && c.Cdm.Head[0x20] == 0u);

  /* Not provable: no byte read behind the missing proof, its address kept. */
  job->CdmVa = 0x10000u; job->CdmBytes = 0x100u; capture(71u); /* EXP2005 */
  assert(c.Status == AdmissionGpuHangCopied && c.Cdm.HeadStatus == AdmissionGpuHangNoNative &&
         c.Cdm.FailVa == 0x10000u && !c.Cdm.HeadBytes && !local_reads && !copies);
  job->CdmVa = va + 0xf80u; job->CdmBytes = 0x100u;
  ptes[index + 1u].Flags = 0u; capture(71u);
  assert(c.Cdm.HeadStatus == AdmissionGpuHangNoLogical && c.Cdm.HeadBytes == 0x80u &&
         c.Cdm.FailVa == va + 0x1000u);
  ptes[index + 1u].Flags = APPLE_AGX_GPUVA_G3_VALID;
  ptes[index + 1u].GuestIpa = SYSTEM_IPA + 0x1000u; capture(71u);
  assert(c.Cdm.HeadStatus == AdmissionGpuHangMismatch && c.Cdm.HeadBytes == 0x80u && !copies);
  ptes[index + 1u].GuestIpa = LOCAL_IPA + 0x5000u;
  job->CdmVa = va + 0x4000u; refuse_copy = 1; capture(71u);
  assert(c.Cdm.HeadStatus == AdmissionGpuHangCopyFailed && !c.Cdm.HeadBytes); refuse_copy = 0;

  /* No ownership proof, no read at all. */
  p.Graph.JobInFlight = 0; capture(71u);
  assert(c.Status == AdmissionGpuHangUncertain && untouched()); p.Graph.JobInFlight = 1;
  p.Graph.LeaseToken = 0; capture(71u);
  assert(c.Status == AdmissionGpuHangUncertain && untouched()); p.Graph.LeaseToken = 7;
  p.Graph.Uncertain = 1; capture(71u);
  assert(c.Status == AdmissionGpuHangUncertain && untouched()); p.Graph.Uncertain = 0;
  state.ActiveFence = 70u; capture(71u);
  assert(c.Status == AdmissionGpuHangIdentity && untouched()); state.ActiveFence = 71u;
  irql = 1; capture(71u); assert(c.Status == AdmissionGpuHangIdentity && untouched()); irql = 0;
  capture(99u); assert(c.Status == AdmissionGpuHangUnknownJob && untouched());

  /* A busy lock is recorded and tried again; a captured fence is not. */
  busy = 1; capture(71u); assert(c.Status == AdmissionGpuHangBusy && untouched()); busy = 0;
  assert(AdmissionGpuHangNeeded(&r, 71u) && !AdmissionGpuHangNeeded(&r, 0u));
  r.Last = c; AdmissionGpuHangRecord(&r);
  assert(AdmissionGpuHangNeeded(&r, 71u));
  capture(71u); r.Last = c; AdmissionGpuHangRecord(&r);
  assert(!AdmissionGpuHangNeeded(&r, 71u) && AdmissionGpuHangNeeded(&r, 72u));
  assert(r.Captures == 2u && r.First.Status == AdmissionGpuHangCopied && r.First.Sequence == 2u);

  /* The job kicked behind it belongs to another process. */
  state.SuccessorProcess = &other; state.SuccessorFence = 72u;
  other.Graph.Uncertain = 1; other.OsProcessId = 5u;
  AdmissionGpuHangJobSlot(jobs, &next, 72u, 1u)->VdmVa = va;
  capture(72u); assert(c.ProcessId == 5u && c.Status == AdmissionGpuHangUncertain);
  capture(71u); assert(c.ProcessId == 8036u && c.Status == AdmissionGpuHangCopied);

  /* A render keeps both streams; a rebuild of the fence starts over; the
   * oldest slot is the one replaced. */
  state.SuccessorProcess = NULL; state.SuccessorFence = 0u; state.ActiveFence = 73u;
  AdmissionGpuHangJobSlot(jobs, &next, 73u, 1u)->VdmVa = va;
  job = AdmissionGpuHangJobSlot(jobs, &next, 73u, 0u);
  job->CdmVa = va + 0x4000u; job->CdmBytes = 0x40u;
  capture(73u);
  assert(c.Vdm.HeadStatus == AdmissionGpuHangCopied && c.Vdm.HeadBytes == 256u &&
         !c.Vdm.TailBytes && c.Cdm.HeadBytes == 0x40u && c.Cdm.Tail[0] == system_memory[0]);
  r.Last = c; AdmissionGpuHangRecord(&r);
  assert(r.First.Fence == 71u && r.Last.Fence == 73u && r.Captures == 3u);
  assert(!AdmissionGpuHangJobSlot(jobs, &next, 73u, 1u)->CdmVa);
  for (i = 0; i < ADMISSION_GPU_HANG_JOB_SLOTS - 1u; ++i)
    (void)AdmissionGpuHangJobSlot(jobs, &next, 100u + i, 1u);
  assert(AdmissionGpuHangJobFind(jobs, 73u) && !AdmissionGpuHangJobFind(jobs, 71u) &&
         !AdmissionGpuHangJobFind(jobs, 0u));
  { FILE *f = fopen(argv[1], "wb"); assert(f && fwrite(&r, sizeof(r), 1, f) == 1); fclose(f); }
  return 0;
}
'''


class HangStream(unittest.TestCase):
    def test_only_proven_memory_is_read_and_decoded(self):
        source = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        bodies = '\n'.join(body(source, name) for name in (
            'AdmissionG3CopyPte', 'AdmissionG3HangRead', 'AdmissionG3HangStream',
            'AdmissionGpuvaG3CaptureHangStreams'))
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / 'hang.c').write_text(PROGRAM.replace('@@BODIES@@', bodies))
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-fsanitize=address,undefined',
                            '-I', str(RENDER / 'include'), '-I', str(SHARED / 'include'),
                            str(tmp / 'hang.c'), str(RENDER / 'src/render_gpu_fault.c'),
                            str(SHARED / 'src/apple_agx_gpuva_g3_graph.c'),
                            str(SHARED / 'src/apple_agx_gpuva_g3_translation.c'),
                            str(SHARED / 'src/apple_agx_gpuva_broker_v5_client.c'),
                            '-o', str(tmp / 'hang')], check=True)
            raw = tmp / 'Wom1GpuHangStreamData.bin'
            subprocess.run([str(tmp / 'hang'), str(raw)], check=True, timeout=60)

            def decode(*extra):
                return json.loads(subprocess.run(
                    [sys.executable, str(DECODER), str(raw), *extra], check=True,
                    capture_output=True, text=True).stdout)['Wom1GpuHangStreamData']
            plain = decode()
            self.assertNotIn('words', json.dumps(plain))
            self.assertEqual((plain['captures'], plain['first']['fence'], plain['last']['fence']),
                             (3, '0x47', '0x49'))
            self.assertEqual(plain['first']['process_id'], 8036)
            self.assertEqual(plain['last']['event'], 'timeout')
            self.assertEqual(plain['last']['cdm']['length'], 0x40)
            self.assertIsNone(plain['last']['vdm']['length'])
            self.assertIsNone(plain['last']['vdm']['tail'])
            self.assertEqual(len(decode('--stream-words')['last']['vdm']['head']['words']), 64)
            # A collector map: the switch (REG_DWORD) beside the receipt, and
            # the receipt of the first package under the switch's name.
            saved = tmp / 'state.json'
            receipt = base64.b64encode(raw.read_bytes()).decode()
            for old, names in ((base64.b64encode(b'\1\0\0\0').decode(), ['Wom1GpuHangStreamData']),
                               (receipt, ['Wom1GpuHangStreamData', 'Wom1GpuHangStream'])):
                saved.write_text(json.dumps({'Wom1GpuHangStream': old,
                                             'Wom1GpuHangStreamData': receipt}))
                result = json.loads(subprocess.run(
                    [sys.executable, str(DECODER), str(saved)], check=True,
                    capture_output=True, text=True).stdout)
                self.assertEqual(sorted(result), sorted(names))

    def test_receipt_and_switch_have_different_names(self):
        """F4: under one name the first capture replaced the REG_DWORD switch
        by the receipt, and deleting the switch deleted the evidence. No value
        the driver writes may carry the name of a switch it reads."""
        source = (RENDER / 'src/backend_platform_windows.c').read_text()
        switches = set(re.findall(
            r'AdmissionPlatformSwitchEnabled\(\s*\w+,\s*L"(\w+)"\)', source))
        publish = body(source, 'AdmissionPublishFirmwareRecovery')
        written = set(re.findall(r'RtlInitUnicodeString\(&name, L"(\w+)"\)', publish))
        self.assertIn('Wom1GpuHangStream', switches)
        self.assertIn('Wom1GpuHangStreamData', written)
        self.assertFalse(switches & written)

    def test_every_use_is_behind_the_switch(self):
        source = (RENDER / 'src/backend_platform_windows.c').read_text()
        self.assertIn('if (!Runtime->HangStream ||', body(source, 'AdmissionHangStreamCapture'))
        uses = [m.start() for m in re.finditer(r'AdmissionGpuHangJobSlot\(', source)]
        self.assertEqual(len(uses), 3)
        for at in uses:
            self.assertIn('if (runtime->HangStream', source[at - 220:at])
        # EXP2027: with the GPU power-gated the FAULT_INFO load wedged the
        # guest: test_gpu_fault_info_safe_read.py runs the rule.
        self.assertRegex(body(source, 'AdmissionGpuFaultCapture'),
                         r'if \(Event->InfoSkip == ADMISSION_GPU_FAULT_SKIP_NONE\) \{\s*'
                         r'Event->FaultInfo = READ_REGISTER_ULONG64')
        # Before the resume, and at the reset only by the owner of the runtime.
        recover = body(source, 'AdmissionTransportRecover')
        self.assertLess(recover.index('AdmissionHangStreamCapture('),
                        recover.index('status[0x30u / 4u] = 1u'))
        quiesce = body(source, 'AdmissionPlatformRuntimeQuiesceActive')
        self.assertLess(quiesce.index('STATUS_DEVICE_BUSY'),
                        quiesce.index('AdmissionHangStreamCapture('))


if __name__ == '__main__':
    unittest.main()
