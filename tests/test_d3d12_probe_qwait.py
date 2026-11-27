"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
QWAIT (D3D12-C84) is the RED/GREEN step for "queue Wait orders later Executes". It must be a
registered named step, print one AGX_D3D12_QWAIT_<variant> line per variant, and in CPULATE read
the READBACK bytes and the queue's own later fence BEFORE the CPU Signal (otherwise it cannot fail
on the defect it exists to catch).
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
ICD = ROOT / 'drivers/apple-agx/windows/icd'


class ProbeQwait(unittest.TestCase):
    def setUp(self):
        self.header = (ICD / 'agx_d3d12_probe_qwait.h').read_text()
        self.probe = (ICD / 'agx_d3d12_probe.c').read_text()

    def test_registered(self):
        self.assertIn('#include "agx_d3d12_probe_qwait.h"', self.probe)
        self.assertIn('{"QWAIT", qwait},', self.probe)

    def test_variant_lines(self):
        for v in ('CPULATE', 'OTHERQ', 'ALREADY', 'CROSS', 'TEARDOWN'):
            self.assertIn('AGX_D3D12_QWAIT_%s:' % v, self.header)
        self.assertIn('AGX_D3D12_QWAIT: %s', self.header)

    def test_cpulate_observes_before_the_signal(self):
        start = self.header.index('/* CPULATE */')
        end = self.header.index('/* OTHERQ', start)
        block = self.header[start:end]
        wait = block.index('ID3D12CommandQueue_Wait(queue, f, 1)')
        execute = block.index('qwait_exec(queue, &c, 0, QWAIT_LISTS)')
        before = block.index('before = qwait_state(')
        gbefore = block.index('ID3D12Fence_GetCompletedValue(g)')
        signal = block.index('qwait_signal_cpu(f, 1, "CPULATE")')
        self.assertTrue(wait < execute < before < signal and gbefore < signal)
        self.assertIn('before == 0 && !gdone && after == 1', block)

    def test_otherq_gate_is_cpu_held(self):
        start = self.header.index('/* OTHERQ')
        block = self.header[start:self.header.index('/* ALREADY', start)]
        self.assertLess(block.index('ID3D12CommandQueue_Wait(q2, h, 1)'), block.index('ID3D12CommandQueue_Signal(q2, f2, 1)'))
        self.assertLess(block.index('before = qwait_state('), block.index('qwait_signal_cpu(h, 1, "OTHERQ")'))


if __name__ == '__main__':
    unittest.main()
