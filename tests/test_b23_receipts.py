"""B23 production receipts for the acceptance kit.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The B23 counters (U1 job-slot refusals, U4 tiler-list restores) staying
  in kernel memory, where the registry receipt reader cannot see them: the
  KMD must write every counter as REG_BINARY Wom1B23Counters from the
  production firmware-recovery publisher (PASSIVE_LEVEL) and again at a
  job-slot refusal.
- A GPU fault receipt that cannot tell which VM slot the faulting job's
  firmware commands named: Wom1GpuFault events carry JobVmSlot (flag
  job_slot_known) next to the raw FAULT_INFO (whose bits 22:17 are the
  hardware's VM slot when Wom1GpuFaultInfoRead = 1).
"""
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile
import unittest

from test_b23_user_context_hardening import function, g3_only

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
CC = os.environ.get('CC', 'clang')


def run_c(test, source, extra=()):
    with tempfile.TemporaryDirectory(prefix='b23-rcpt-') as tmp:
        d = Path(tmp)
        (d / 'case.c').write_text(source)
        built = subprocess.run([CC, '-std=c11', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-I', str(RENDER / 'include'),
            str(d / 'case.c'), *map(str, extra), '-o', str(d / 'case')],
            capture_output=True, text=True, timeout=120)
        test.assertEqual(built.returncode, 0, built.stderr)
        ran = subprocess.run([str(d / 'case')], capture_output=True, text=True, timeout=60)
        test.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
        return ran.stdout


class B23CountersReceipt(unittest.TestCase):
    def test_layout_and_fill_carry_every_counter(self):
        out = run_c(self, r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "render_b23_receipt.h"
int main(void) {
  ADMISSION_B23_COUNTERS c;
  AdmissionB23CountersFill(&c, 3u, 0x1234u, 77ULL, 0x100000005ULL, 0x4321u);
  assert(c.Version == ADMISSION_B23_COUNTERS_VERSION && c.Version == 1u);
  assert(c.Bytes == sizeof(c) && sizeof(c) == 40u);
  assert(c.JobSlotRefusals == 3u && c.JobSlotRefusalFence == 0x1234u);
  assert(c.ListRestoreChecks == 77ULL && c.ListRestoredWords == 0x100000005ULL);
  assert(c.ListRestoreLastFence == 0x4321u && c.Reserved == 0u);
  printf("%zu %zu %zu %zu %zu %zu\n", offsetof(ADMISSION_B23_COUNTERS, JobSlotRefusals),
         offsetof(ADMISSION_B23_COUNTERS, JobSlotRefusalFence),
         offsetof(ADMISSION_B23_COUNTERS, ListRestoreChecks),
         offsetof(ADMISSION_B23_COUNTERS, ListRestoredWords),
         offsetof(ADMISSION_B23_COUNTERS, ListRestoreLastFence),
         offsetof(ADMISSION_B23_COUNTERS, Reserved));
  return 0;
}
''')
        self.assertEqual(out.split(), ['8', '12', '16', '24', '32', '36'])

    def test_kmd_writes_the_receipt_from_production_points(self):
        text = g3_only((RENDER / 'src/backend_platform_windows.c').read_text())
        writer = function(text, 'AdmissionPublishB23CountersWindows')
        for word in ('KeGetCurrentIrql() != PASSIVE_LEVEL', 'AdmissionB23CountersFill(',
                     'G3JobSlotRefusals', 'G3JobSlotRefusalFence', 'ListRestoreChecks',
                     'ListRestoredWords', 'ListRestoreLastFence', 'L"Wom1B23Counters"',
                     'REG_BINARY', 'IoOpenDeviceRegistryKey('):
            self.assertIn(word, writer)
        self.assertIn('AdmissionPublishB23CountersWindows(runtime',
                      function(text, 'AdmissionPublishFirmwareRecovery'))
        self.assertIn('AdmissionPublishB23CountersWindows(runtime',
                      function(text, 'AdmissionJobSlotWindows'))


class GpuFaultJobSlot(unittest.TestCase):
    def test_fault_event_records_the_job_slot(self):
        run_c(self, r'''
#include <assert.h>
#include <string.h>
#include "render_gpu_fault.h"
int main(void) {
  ADMISSION_GPU_FAULT_RECEIPT r; ADMISSION_GPU_FAULT_EVENT e;
  AdmissionGpuFaultReceiptInitialize(&r);
  memset(&e, 0, sizeof(e));
  e.Fence = 9u; e.JobVmSlot = 63u; e.Flags = ADMISSION_GPU_FAULT_JOB_SLOT_KNOWN;
  AdmissionGpuFaultReceiptRecord(&r, &e);
  assert(r.Version == 1u && r.Bytes == 168u && sizeof(e) == 48u);
  assert(r.First.JobVmSlot == 63u && r.Last.JobVmSlot == 63u &&
         (r.Last.Flags & ADMISSION_GPU_FAULT_JOB_SLOT_KNOWN));
  return 0;
}
''', [RENDER / 'src/render_gpu_fault.c'])

    def test_capture_names_the_bound_job_slot(self):
        text = g3_only((RENDER / 'src/backend_platform_windows.c').read_text())
        capture = function(text, 'AdmissionGpuFaultCapture')
        self.assertIn('Event->JobVmSlot = adapter->BackendImage.JobVmSlot;', capture)
        self.assertIn('ADMISSION_GPU_FAULT_JOB_SLOT_KNOWN', capture)

    def test_decoder_reports_the_job_slot(self):
        sys.path.insert(0, str(ROOT / 'tools'))
        import decode_wom1_gpu_fault as d
        event = struct.pack('<8I2Q', 1, 0, 9, 0, 3, 1, 1 | 0x10, 63, 0x1000,
                            0xacce5515abad1dea)
        empty = bytes(48)
        blob = struct.pack('<6I', 1, 168, 1, 1, 0, 0) + event + empty + event
        decoded = d.decode_fault(blob)
        self.assertEqual(decoded['first']['job_vm_slot'], 63)
        self.assertIn('job_slot_known', decoded['last']['flags'])


if __name__ == '__main__':
    unittest.main()
