"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The bench reads the B6 instruments only through tools/decode_b6_receipts.py and the lever verdicts through
tools/agx_gpu_perf_decode.py. A decoder layout that drifts from the C structs (104 / 48 bytes) or a verdict bit read
from the wrong position would report a lever as applied or a gated fraction that the KMD never wrote.
"""
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import decode_b6_receipts as dec  # noqa: E402
import agx_gpu_perf_decode as perf  # noqa: E402


class DecodeB6(unittest.TestCase):
    def test_fw_power_layout(self):
        blob = struct.pack('<2I13Q8I', 2, 144, 9, 40, 0, 1, 3, 4, 5, 2, 300, 100, 7, 8, 6,
                           100, 100, 0, 100, 6, 6, 0, 6)
        d = dec.fw_power(blob)
        self.assertEqual((d['power_on'], d['power_off'], d['overflows']), (3, 4, 1))
        self.assertEqual((d['utilization'], d['util_last'], d['util_nonzero']), (6, [100, 100, 0, 100], [6, 6, 0, 6]))
        self.assertEqual(d['gated_fraction'], 0.75)
        text = 'Wom1FwPower ' + blob.hex() + '\nWom1Other 00\n'
        self.assertEqual(dec.from_text(text)['Wom1FwPower'], blob)

    def test_compute_stats_layout(self):
        blob = struct.pack('<10IQ', 1, 48, 1, 5, 4, 0x1100, 2, 0x180, 0x1180, 0x180, 0x1503ff0000)
        d = dec.compute_stats(blob)
        self.assertEqual(d['mode'], 'global')
        self.assertTrue(d['private_reaches_stamp'])
        self.assertEqual(d['global_gpu_address'], 0x1503ff0000)

    def test_lever_bits_match_header(self):
        header = (ROOT / 'drivers/apple-agx/render-admission/include/render_gpu_perf.h').read_text()
        for name, applied, ignored in perf.LEVER_BITS:
            self.assertIn(f'#define ADMISSION_GPU_PERF_{name}_APPLIED 0x{applied:08x}u', header)
            self.assertIn(f'#define ADMISSION_GPU_PERF_{name}_IGNORED 0x{ignored:08x}u', header)
        self.assertEqual(perf.levers(0x02000000 | 0x10000000 | 0x20000000),
                         {'TACM': 'applied', 'IDLE': 'ignored', 'CSTAT': 'applied'})


if __name__ == '__main__':
    unittest.main()
