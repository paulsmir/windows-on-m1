"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
KIT-STALL2's armcheck reads Wom1PoolRelaxedReceipt (fallback share, waste peak share) to call an on-boot valid. A decoder whose
layout drifted from ADMISSION_POOL_RELAXED_RECEIPT (render_pool_relaxed.h, 80 bytes, checked in C by test_render_pool_relaxed.py)
would read the wrong field as fallbacks; an absent receipt must read 'absent' (off-boots), never zeros that pass a check.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/agx_pool_relaxed_decode.py"
HDR = ROOT / "drivers/apple-agx/render-admission/include/render_pool_relaxed.h"


def run(text):
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write(text)
    r = subprocess.run([sys.executable, "-I", str(TOOL), f.name], capture_output=True, text=True)
    Path(f.name).unlink()
    return r.returncode, r.stdout.strip()


def receipt(*q, ver=1, size=80, enabled=1):
    return struct.pack("<IIII8Q", ver, size, enabled, 0, *q).hex()


class PoolRelaxedDecode(unittest.TestCase):
    def test_fields_in_header_order(self):
        h = HDR.read_text()
        self.assertIn("unsigned int Version, Bytes, Enabled, Reserved;", h)
        self.assertIn("unsigned long long Slabs, Fallbacks, WasteNow, WastePeak, AllocUs, Freed;", h)
        self.assertIn("unsigned long long HeldSlabs, ChunkedSlabs;", h)

    def test_decode(self):
        rc, o = run("Wom1CleanStatus = 0\nWom1PoolRelaxedReceipt " + receipt(900, 100, 4000, 6000, 27000, 300, 640, 12) + "\n")
        self.assertEqual(rc, 0, o)
        self.assertIn("slabs=900 fallbacks=100 fallback_share=0.1000", o)
        self.assertIn("waste_now=4000 waste_peak=6000 waste_peak_share=0.0183", o)   # 6000 / (640 * 512)
        self.assertIn("alloc_us=27000 alloc_ms_per_slab=0.030 freed=300 held_slabs=640 chunked_slabs=12", o)

    def test_absent_is_absent(self):
        rc, o = run("Wom1PoolRelaxed = 0\nWom1M2PoolDemand 0f00\n")
        self.assertEqual((rc, o), (0, "POOL_RELAXED absent"))

    def test_invalid(self):
        self.assertEqual(run("Wom1PoolRelaxedReceipt " + receipt(1, 2, 3, 4, 5, 6, 7, 8, ver=2) + "\n")[0], 1)
        self.assertEqual(run("Wom1PoolRelaxedReceipt " + receipt(1, 2, 3, 4, 5, 6, 7, 8)[:-2] + "\n")[0], 1)
        self.assertEqual(run("Wom1PoolRelaxedReceipt zz\n")[0], 1)


if __name__ == "__main__":
    unittest.main()
