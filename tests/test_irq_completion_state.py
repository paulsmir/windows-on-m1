"""L1b: Wom1IrqCompletionState receipt (armed / inert / disabled).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
GMCPU 2026-11-26: every standing Mu lacked AGX mailbox line 887, so the default-on
Wom1IrqCompletion stayed inert and the KMD worker spun half a P core with nothing
reporting it. The state must say "inert" without the line and "disabled" only for an
explicit switch-off, and it must be computed after the switch is read (a write before
the read would report every start as disabled).
"""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / 'drivers/apple-agx/render-admission/include'
SRC = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'
SCENARIO = r'''
#include <assert.h>
#include "render_mailbox_isr.h"
int main(void) {
  assert(AdmissionIrqCompletionState(1, 1) == (ADMISSION_IRQ_COMPLETION_ARMED | 0x300u));
  assert(AdmissionIrqCompletionState(0, 1) == (ADMISSION_IRQ_COMPLETION_INERT | 0x200u));
  assert(AdmissionIrqCompletionState(1, 0) == (ADMISSION_IRQ_COMPLETION_DISABLED | 0x100u));
  assert(AdmissionIrqCompletionState(0, 0) == ADMISSION_IRQ_COMPLETION_DISABLED_INERT);
  return 0;
}
'''


class IrqCompletionState(unittest.TestCase):
    def test_states(self):
        with tempfile.TemporaryDirectory(prefix='irqstate-') as tmp:
            src = Path(tmp) / 't.c'
            src.write_text(SCENARIO)
            exe = Path(tmp) / 't'
            built = subprocess.run(['clang', '-std=c99', '-Wall', '-Wextra', '-Werror', '-D__inline=inline',
                                    '-I', str(INC), str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            self.assertEqual(subprocess.run([str(exe)]).returncode, 0)

    def test_written_after_switch_read_unconditionally(self):
        text = SRC.read_text()
        read = text.index('runtime->IrqCompletion =\n      !AdmissionPlatformSwitchDisabled(Context, L"Wom1IrqCompletion");')
        # outside the switch block that the depth-2 host models extract (ManagerSlots .. RcCurrent)
        config_end = text.index('  RtlZeroMemory(&runtime->RcCurrent', text.index('  runtime->ManagerSlots ='))
        start = text.index('  /* L1b: report whether interrupt-driven completion is armed')
        write = text.index('L"Wom1IrqCompletionState"')
        self.assertLess(read, config_end)
        self.assertLess(config_end, start)
        block = text[start:text.index('\n  }\n', write)]
        self.assertNotIn('#if', block)
        self.assertNotIn('JobDiagnostics)', block)
        self.assertIn('Context->MailboxInterruptVector != 0u ? 1 : 0', block)
        self.assertIn('runtime->IrqCompletion ? 1 : 0', block)
        # not inside an open conditional: #if/#endif balance at the block start (from the function start)
        fn = text.rindex('AdmissionPlatformRuntimeStart(', 0, start)
        opened = sum(1 for l in text[fn:start].splitlines() if l.startswith('#if'))
        closed = sum(1 for l in text[fn:start].splitlines() if l.startswith('#endif'))
        self.assertEqual(opened, closed)

if __name__ == '__main__':
    unittest.main()
