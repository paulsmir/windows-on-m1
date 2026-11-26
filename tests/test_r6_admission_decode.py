"""OV6C verdict decoder (tools/agx_r6_admission_decode.py).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The bench's next step is chosen by this decoder: 0 % admitted with reason 9 must read
UNROLL, > 50 % admitted must read WAIVER, a mix must read NEITHER, the last cumulative
block must be used, and a log without the receipt must not produce a verdict.
"""
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import agx_r6_admission_decode as d  # noqa: E402


def line(pos, ex, rend, real, nopre):
    vals = [pos, ex, rend] + real + nopre
    return f'{d.TAG} hr=0x00000000 pid=1 tid=2 session=1 qpc=12345678901 ' + ' '.join(f'{v:08x}' for v in vals) + '\n'


def block(ex, r6_real, r6_nopre):
    out = []
    for p in range(8):
        real = r6_real if p == 2 else [0] * 6
        nopre = r6_nopre if p == 2 else [0] * 6
        out.append(line(p, ex, ex * 4, real, nopre))
    return out


class Decode(unittest.TestCase):
    def verdict(self, lines):
        buf = io.StringIO()
        name = d.report(d.last_block(lines), 2, out=buf)
        return name, buf.getvalue()

    def test_unroll(self):
        name, text = self.verdict(block(64, [0, 60, 4, 0, 0, 0], [0, 0, 64, 0, 0, 0]))
        self.assertEqual(name, 'UNROLL_R6_STREAM_BEFORE_C5')
        self.assertIn('noprelude[admitted=0 r9_prelude=0 r10_vertex=64', text)

    def test_waiver(self):
        self.assertEqual(self.verdict(block(64, [40, 20, 4, 0, 0, 0], [60, 0, 4, 0, 0, 0]))[0],
                         'WAIVER_AB_BEHIND_EXP2293_GATE')

    def test_neither_and_reason10_dominant(self):
        self.assertEqual(self.verdict(block(64, [10, 20, 34, 0, 0, 0], [0] * 6))[0], 'NEITHER')
        self.assertEqual(self.verdict(block(64, [0, 4, 60, 0, 0, 0], [0] * 6))[0], 'NEITHER')

    def test_last_block_wins(self):
        lines = block(64, [64, 0, 0, 0, 0, 0], [64] + [0] * 5) + block(128, [64, 64, 0, 0, 0, 0], [0] * 6)
        name, text = self.verdict(lines)
        self.assertIn('executions=128', text)
        self.assertEqual(name, 'NEITHER')  # 50 % is not > 50 %

    def test_no_receipt(self):
        self.assertEqual(self.verdict(['measure-soft-faults hr=0 qpc=1 00000001\n'])[0], 'NO_RECEIPT')


if __name__ == '__main__':
    unittest.main()
