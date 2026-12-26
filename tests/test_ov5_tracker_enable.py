"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
OV5 / B-E (option B): owner_render_ta and the B-E per-draw gate (AgxD3d12JobExpandBeforeRefusal) read the D3D12 owner's job
tracker, which runs only while AgxD3d12OwnerJobBarriersEnabled() is TRUE. A device that publishes RENDER_TA_INDEPENDENT alone
(Wom1Ov5TaWaiver = 1, no OV2 switch, no receipt env) must run the tracker, or every render is refused and the waiver arm
measures nothing. The test fails if the enable expression loses the OV5 term or owner_render_ta stops requiring both.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'


class Ov5TrackerEnable(unittest.TestCase):
    def body(self, src, head):
        start = src.index(head)
        return src[start:src.index('\n}\n', start)]

    def test_enable_includes_ov5(self):
        src = OWNER.read_text()
        enable = self.body(src, 'extern "C" BOOL AgxD3d12OwnerJobBarriersEnabled(void) {')
        terms = re.sub(r'\s+', ' ', enable)
        for term in ('owner_job_receipt_enabled()', 'AgxWin32Ov2Feature', 'AgxWin32Ov2CrossFeature', 'AgxWin32Ov5Feature'):
            self.assertIn(term, terms)
        self.assertIn('extern "C" volatile unsigned AgxWin32Ov5Feature;', src[:src.index(enable)])

    def test_render_ta_needs_feature_and_tracker(self):
        src = OWNER.read_text()
        ta = self.body(src, 'static unsigned owner_render_ta(unsigned prelude) {')
        self.assertIn('if (!AgxWin32Ov5Feature || !AgxD3d12OwnerJobBarriersEnabled()) return 0u;', ta)


if __name__ == '__main__':
    unittest.main()
