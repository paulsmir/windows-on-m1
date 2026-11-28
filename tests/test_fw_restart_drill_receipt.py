import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / "drivers" / "apple-agx" / "render-admission" / "include"
sys.path.insert(0, str(ROOT / "tools"))
import decode_wom1_gpu_fault as dec  # noqa: E402


class FwRestartDrillReceipt(unittest.TestCase):
    """H1 follow-up (EXP3038): Wom1FwRestartDrill layout = the decoder's, and the
    precondition rule refuses on every documented reason and on none other."""

    def run_c(self, body):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / "t.c"
            src.write_text('#include <assert.h>\n#include <stddef.h>\n#include <stdio.h>\n'
                           '#include "render_fw_restart_drill.h"\n' + body)
            exe = Path(d) / "t"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(INC),
                            str(src), "-o", str(exe)], check=True)
            return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout

    def test_layout_matches_the_decoder(self):
        out = self.run_c('int main(void){ printf("%zu %zu\\n", sizeof(ADMISSION_FW_RESTART_DRILL_RECEIPT),'
                         ' offsetof(ADMISSION_FW_RESTART_DRILL_RECEIPT, StopFirstSkippedPayload)); return 0; }')
        size, off = map(int, out.split())
        self.assertEqual(size, struct.calcsize('<7I14I5IQ'))
        self.assertEqual(off, 104)
        raw = struct.pack('<7I14I5IQ', 1, size, 2, 0, 0, 0, 0, 4, 0, 1, 1, 0, 0, 1, 0, 0x10, 1, 0, 1, 0, 1,
                          0xffffffff, 0, 0, 0, 0, 0)
        r = dec.decode_fw_restart_drill(raw)
        self.assertEqual(r['operation'], 'read-entry')
        self.assertEqual(r['preconditions'], [])
        self.assertTrue(r['entry']['cpu_run'])
        self.assertIsNone(r['session_result'])

    def test_precondition_rule(self):
        self.run_c(r'''
#define READY 4u
#define IDLE 0u
#define RUN 0x10u
static unsigned pre(ADMISSION_FW_RESTART_ENTRY e) { return AdmissionFwRestartPreconditions(&e, READY, IDLE, RUN); }
static ADMISSION_FW_RESTART_ENTRY good(void) {
  ADMISSION_FW_RESTART_ENTRY e = {0};
  e.BootPhase = READY; e.StopPhase = IDLE; e.Running = 1; e.CpuReady = 1;
  e.CpuControl = RUN; e.CpuControlValid = 1; e.LineListed = 1; e.IsrOwnsRuntime = 1;
  return e;
}
int main(void) {
  ADMISSION_FW_RESTART_ENTRY e = good();
  assert(pre(e) == 0u);
  e.RingPending = 9u; assert(pre(e) == 0u);            /* pending messages are the stop wait's to skip/echo */
  e = good(); e.Running = 0; assert(pre(e) == ADMISSION_FW_PRE_RTKIT_NOT_RUNNING);
  e = good(); e.BootPhase = 3u; assert(pre(e) == ADMISSION_FW_PRE_BOOT_NOT_READY);
  e = good(); e.StopPhase = 2u; assert(pre(e) == ADMISSION_FW_PRE_STOP_IN_PROGRESS);
  e = good(); e.Crashed = 1; assert(pre(e) == ADMISSION_FW_PRE_CRASHED);
  e = good(); e.CpuControlValid = 0; assert(pre(e) == ADMISSION_FW_PRE_CPU_CONTROL_UNREAD);
  e = good(); e.CpuControl = 0u; assert(pre(e) == ADMISSION_FW_PRE_RUN_CLEAR);
  e = good(); e.IsrOwnsRuntime = 0; assert(pre(e) == ADMISSION_FW_PRE_NO_ISR);
  e = good(); e.LineListed = 0; e.IsrOwnsRuntime = 0; assert(pre(e) == 0u);  /* polled profile */
  e = good(); e.Running = 0; e.BootPhase = 0; assert(pre(e) == (ADMISSION_FW_PRE_RTKIT_NOT_RUNNING | ADMISSION_FW_PRE_BOOT_NOT_READY));
  assert(AdmissionFwRestartPreconditions(0, READY, IDLE, RUN) == 0xffffffffu);
  return 0;
}
''')


if __name__ == "__main__":
    unittest.main()
