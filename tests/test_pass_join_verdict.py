"""WHAT REAL BUG WILL THIS TEST CATCH?

The verdict of the PASS-JOIN pixel probe says PASS although an arm is missing or cut short, the pixels of the two arms
differ, the probe itself failed, or the driver never joined a pass (then equal pixels prove nothing).
"""
from pathlib import Path
import re
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/passjoin'))
import verdict as V  # noqa: E402

PROBE = ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe_passjoin.h'

# one colour target: draws, size, clear, load, samples|layers|targets, six words of cause, depth (2), colour (2)
ROW = ' '.join(['00000003', '01000100', '00000000', '00000004', '01000100'] + ['00000000'] * 8 + ['0000000a', '00000069'])


class Verdict(unittest.TestCase):
    def judge(self, change=None):
        files = {}
        for name, joins in (('on', (0, 5, 0)), ('off', (0, 0, 0))):
            files[f'tool-pj-{name}-std.txt'] = ''.join(
                f'PASSJOIN_CASE {c} hr=0x00000000 wrong=0 filled=9 hash={i:016x}\r\n' for i, c in enumerate(V.CASES)) + 'AGX_D3D12_PASSJOIN: PASS\r\n'
            files[f'tool-pj-{name}-umd.log'] = ''.join(
                f'measure-d3d12-pass-end hr=0x00000000 pid=1 tid=2 session=1 qpc=77 {ROW} {j:08x}\r\n'
                f'measure-gpu-tvb hr=0x00000000 pid=1 tid=2 session=1 qpc=78 00000001 00000000 {k:08x} 00000000\r\n' for k, j in enumerate(joins))
        if change:
            change(files)
        with tempfile.TemporaryDirectory(prefix='pj-verdict-') as td:
            for name, text in files.items():
                (Path(td) / name).write_bytes(text.encode())
            return V.verdict(Path(td))

    def swap(self, name, old, new):
        def change(files):
            assert old in files[name], old
            files[name] = files[name].replace(old, new, 1)
        return self.judge(change)[0]

    def test_good_evidence_passes(self):
        code, text = self.judge()
        self.assertEqual(code, 0, text)
        self.assertIn('joined passes 1 changes of view 5 partial renders 2', text[0])

    def test_bad_evidence_does_not(self):
        on, off, log = 'tool-pj-on-std.txt', 'tool-pj-off-std.txt', 'tool-pj-on-umd.log'
        self.assertEqual(self.swap(on, 'hash=0000000000000002', 'hash=0000000000000012'), 1)
        self.assertEqual(self.swap(on, 'wrong=0', 'wrong=1'), 1)
        self.assertEqual(self.swap(on, 'filled=9', 'filled=0'), 1)
        self.assertEqual(self.swap(off, 'PASSJOIN: PASS', 'PASSJOIN: FAIL'), 1)
        self.assertEqual(self.swap(on, 'PASSJOIN: PASS', 'PASSJOIN: PASS (one expected value planted wrong)'), 1)
        self.assertEqual(self.swap(log, '00000005', '00000000'), 1)
        self.assertEqual(self.swap('tool-pj-off-umd.log', ROW + ' 00000000', ROW + ' 00000001'), 1)
        self.assertEqual(self.swap(on, 'AGX_D3D12_PASSJOIN: PASS\r\n', ''), 2)
        self.assertEqual(self.judge(lambda files: files.update({log: files[log].replace(ROW + ' 00000005', ROW)}))[0], 2)  # an older driver
        self.assertEqual(self.swap(on, 'PASSJOIN_CASE triangles', 'PASSJOIN_CASX triangles'), 2)
        for name in (on, log):
            self.assertEqual(self.judge(lambda files: files.pop(name))[0], 2)
            self.assertEqual(self.judge(lambda files: files.__setitem__(name, ''))[0], 2)

    def test_the_verdict_knows_every_case_of_the_probe(self):
        table = re.search(r'pj_cases\[\] = \{(.*?)\};\n', PROBE.read_text(), re.S)[1]
        self.assertEqual(tuple(re.findall(r'^\s*\{"([\w-]+)"', table, re.M)), V.CASES)


if __name__ == '__main__':
    unittest.main()
