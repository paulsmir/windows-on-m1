"""A submission may write more allocations than the WDK's written primaries.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? EXP1851 ModelViewer: with
the per-dispatch barrier gone, one compute batch holds a frame's dispatches
and writes more than 16 BOs; the winsys refused it (AGX_G4_WRITTEN_LIMIT 16,
copied from D3DDDI_MAX_WRITTEN_PRIMARIES), the backend failed and Asahi's next
agx_bo_create returned NULL inside agx_fast_link (c0000005). The written list
marks every GPU-written slot; only direct displayable slots are
WrittenPrimaries, which the WDK bounds by 16. The next limits, 128 (EXP1994)
and 1024, were only larger; the list now has the reference list's room. A
D3D12-only process must report refusals (reject-batch).
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys/agx_win32_gpuva_batch.c'
UMD = ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_gpuva_windows.c'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'


class GpuvaWrittenLimit(unittest.TestCase):
    def test_only_the_primaries_are_bounded(self):
        """The refusal of a large written set is run in
        test_g2_winsys_compute_envelope (1500 written buffers). Here: neither
        layer has a constant of its own again, and the WDK's bound of 16 stays
        on the displayable slots alone."""
        umd = UMD.read_text()
        submit = umd[umd.index('static int submit(void *context, const uint64_t *written,'):]
        submit = submit[:submit.index('\n}\n')]
        self.assertNotRegex(submit, r'written_count >')
        self.assertIn('if (request.NumPrimaries==D3DDDI_MAX_WRITTEN_PRIMARIES) {', submit)
        self.assertNotRegex(WINSYS.read_text(), r'\*written\[[A-Z0-9_u]+\]')

    def test_the_d3d12_owner_reports_batch_refusals(self):
        owner = OWNER.read_text()
        create = owner[owner.index('owner->Context = AgxWin32AsahiContextCreate(owner->Screen, &owner->Owner);'):]
        create = create[:create.index('\n  }\n')]
        self.assertIn('AgxWin32BatchRefusalHook = owner_batch_refusal;', create)
        self.assertIn('AgxWin32BackendFailHook = owner_backend_fail;', create)
        self.assertIn('AdmissionUmdDiagnostic("reject-batch", E_FAIL, values, 4u);', owner)


if __name__ == '__main__':
    unittest.main()
