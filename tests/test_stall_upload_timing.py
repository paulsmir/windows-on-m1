"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
P4 (start stall, gap review 2026-12-04 section 50): the level upload makes three CPU passes over a texture level and
the receipts could not say which one costs the 4.3 ms per MiB. measure-d3d12-level-upload-time times each pass. This
test reads the upload function and fails if:
- a timing point moves so that a pass is charged to its neighbour (order: copy out of the mapping, re-arrangement,
  copy into the ring);
- the receipt is emitted for small levels (volume) or replaces the existing measure-d3d12-level-upload row that
  tools/agx_startup_breakdown.py counts;
- the copy-out time is reported although the staging copy did not run (it must be 0 then).
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'


class StallUploadTiming(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = OWNER.read_text()
        start = source.index('static HRESULT level_upload(')
        cls.fn = source[start:source.index('\n}\n', start)]
        cls.source = source

    def test_timing_points_bracket_the_three_passes(self):
        f = self.fn
        order = ['const LONGLONG time_read = qpc_now();',
                 'memcpy(owner->LevelLinear, bmap, static_cast<size_t>(span));',
                 'const LONGLONG time_tile = qpc_now();',
                 'const int tiled = AgxWin32AsahiTileLevel(',
                 'const LONGLONG time_tiled = qpc_now();',
                 'const LONGLONG time_ring = qpc_now();',
                 'memcpy(static_cast<unsigned char *>(owner->LevelRing.Cpu)',
                 'const LONGLONG time_done = qpc_now();',
                 'AgxWin32AsahiCopyToLevel(']
        positions = [f.index(x) for x in order]
        self.assertEqual(positions, sorted(positions))
        # the drain of a full ring (a GPU wait) lies between the tiling and the ring copy and is in neither time
        self.assertLess(f.index('const LONGLONG time_tiled = qpc_now();'), f.index('AgxD3d12OwnerSubmitAndWait(owner)'))
        self.assertLess(f.index('AgxD3d12OwnerSubmitAndWait(owner)'), f.index('const LONGLONG time_ring = qpc_now();'))

    def test_receipt_is_additional_and_only_for_large_levels(self):
        f = self.fn
        self.assertEqual(f.count('receipt("measure-d3d12-level-upload", S_OK,'), 1)
        self.assertEqual(f.count('receipt("measure-d3d12-level-upload-time", S_OK,'), 1)
        self.assertLess(f.index('receipt("measure-d3d12-level-upload", S_OK,'),
                        f.index('receipt("measure-d3d12-level-upload-time", S_OK,'))
        self.assertIn('if (bytes >= AGX_D3D12_LEVEL_TIME_MIN_BYTES)\n    receipt("measure-d3d12-level-upload-time"', f)
        self.assertIn('#define AGX_D3D12_LEVEL_TIME_MIN_BYTES 0x40000ull', self.source)
        self.assertIn('linear == bmap ? 0u : qpc_us(time_tile - time_read), qpc_us(time_tiled - time_tile),', f)
        self.assertIn('qpc_us(time_done - time_ring));', f)

    def test_helpers_are_declared_before_use(self):
        s = self.source
        self.assertLess(s.index('static LONGLONG qpc_now();'), s.index('static HRESULT level_upload('))
        self.assertLess(s.index('static UINT qpc_us(LONGLONG ticks);'), s.index('static HRESULT level_upload('))
        self.assertIn('static LONGLONG qpc_now() {', s)
        self.assertIn('static UINT qpc_us(LONGLONG ticks) {', s)


if __name__ == '__main__':
    unittest.main()
