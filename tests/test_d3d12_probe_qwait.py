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
        for step in ('{"QWAIT", qwait},', '{"QWAITX", qwaitx},'):
            self.assertIn(step, self.probe)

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


class ProbeQwaitLife(unittest.TestCase):
    """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
    QWAITLIFE (D3D12-C84 C2 lifetime regression): under C2 a deferred Execute must replay what was recorded at Execute
    even when the application Resets the list at once and re-records it, and nothing may be touched after the
    application's own fence (allocators reset, list and sources released right after it). The step must Reset the list
    before the Signal that releases the deferral, release only after its fence was reached, and gate on the bytes."""
    def setUp(self):
        self.header = (ICD / 'agx_d3d12_probe_qwait.h').read_text()
        self.probe = (ICD / 'agx_d3d12_probe.c').read_text()

    def test_registered_opt_in(self):
        self.assertIn('{"QWAITLIFE", qwait_life},', self.probe)
        main = self.probe[self.probe.index('int main(int argc'):]
        self.assertNotIn('run_isolated(adapter, "QWAITLIFE"', main)  # named steps run only when asked for

    def test_snap_resets_the_deferred_list_before_the_release(self):
        start = self.header.index('/* SNAP */')
        block = self.header[start:self.header.index('/* FREE', start)]
        order = ['ID3D12CommandQueue_Wait(queue, f, 1)', 'ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one)',
                 'ID3D12GraphicsCommandList_Reset(l, a1, NULL)', 'CopyBufferRegion(l, rb, QWAIT_CHUNK, u1',
                 'ID3D12CommandQueue_Signal(queue, g, 1)', 'qwait_signal_cpu(f, 1, "QWAITLIFE")', 'qwait_await(g, 1, 2000)']
        at = [block.index(o) for o in order]
        self.assertEqual(at, sorted(at))
        self.assertIn('snap0 == 1 && snap1 == 1', block)

    def test_free_only_after_the_fence(self):
        start = self.header.index('if (snap0 < 0) {')
        block = self.header[start:self.header.index('AGX_D3D12_QWAITLIFE: %s', start)]
        self.assertIn('skipped: G not reached', block)
        free = block[block.index('/* FREE'):]
        order = ['ID3D12CommandAllocator_Reset(a0)', 'ID3D12GraphicsCommandList_Release(l)', 'ID3D12Resource_Release(u0)',
                 'qwaitlife_upload(device, 0, QWAITLIFE_GARBAGE)', 'unchanged = !memcmp(kept, bytes, sizeof(kept))',
                 'ID3D12CommandQueue_Signal(queue, g, 2)']
        at = [free.index(o) for o in order]
        self.assertEqual(at, sorted(at))
        for v in ('SNAP', 'FREE'):
            self.assertIn('AGX_D3D12_QWAITLIFE_%s:' % v, self.header)


class ProbeQwaitDrop(unittest.TestCase):
    """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
    QWAITDROP: a queue released while its work stands behind a wait that never ends. A step that signals the wait
    before it looks, or that accepts a reached fence, could not fail on a hang or on a fence that claims dropped work."""
    def test_drop(self):
        header, probe = ((ICD / f).read_text() for f in ('agx_d3d12_probe_qwait.h', 'agx_d3d12_probe.c'))
        self.assertIn('{"QWAITDROP", qwait_drop},', probe)
        self.assertNotIn('run_isolated(adapter, "QWAITDROP"', probe[probe.index('int main(int argc'):])
        block = header[header.index('static int qwait_drop('):header.index('/* QWAITX (named step')]
        order = ['ID3D12CommandQueue_Wait(r.queue, n, 1)', 'qwait_exec(r.queue, &c, 0, 1)',
                 'ID3D12CommandQueue_Signal(r.queue, g, 1)', 'qwait_release_thread', 'returned = (int)r.done',
                 'at_release = ID3D12Fence_GetCompletedValue(g)', 'later = ID3D12Fence_GetCompletedValue(g)',
                 'qwait_signal_cpu(n, 1, "QWAITDROP")']
        at = [block.index(o) for o in order]
        self.assertEqual(at, sorted(at))
        self.assertIn('returned && at_release == 0 && later == 0 && bytes == 0 && works == 1', block)


if __name__ == '__main__':
    unittest.main()
