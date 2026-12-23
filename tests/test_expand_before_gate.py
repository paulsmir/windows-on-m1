"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B-E (option B, drivers/apple-agx/mesa/winsys/agx_win32_expand_before_gate.h): the expansion batch E of a counted draw may run
before the open compute batch Wb only when no difference is observable. The test fails if the gate hoists E when Wb writes an
input of E (count; a constant-buffer sub-range the params copy reads; an argument BO with an unknown range), when Wb reads an
output of E (feedback words), when both write the same BO, or when Wb's access sets are incomplete; or if it refuses a proven
independent case (different BOs, or disjoint proven sub-ranges of one BO). A planted wrong expectation (-DPLANT_FALSE) must make
the fixture fail, with and without -DNDEBUG, so the checks are live.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / 'tests/expand_before_gate_fixture.c'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'


def build_and_run(tmp, *defines):
    exe = Path(tmp) / ('eb' + ''.join(d.replace('-', '_') for d in defines))
    subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(WINSYS), *defines, str(FIXTURE), '-o', str(exe)],
                   check=True, capture_output=True, text=True)
    return subprocess.run([str(exe)], capture_output=True, text=True)


class ExpandBeforeGate(unittest.TestCase):
    def test_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            for extra in ((), ('-DNDEBUG',)):
                r = build_and_run(tmp, *extra)
                self.assertEqual(r.returncode, 0, r.stdout)
                self.assertIn('EB_GATE_FIXTURE PASS', r.stdout)
                self.assertEqual(r.stdout.count('CASE '), 9)

    def test_planted_false_check_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            for extra in ((), ('-DNDEBUG',)):
                r = build_and_run(tmp, '-DPLANT_FALSE', *extra)
                self.assertNotEqual(r.returncode, 0, r.stdout)
                self.assertIn('CASE planted_false_expectation got 1 want 0 FAIL', r.stdout)
                self.assertIn('EB_GATE_FIXTURE FAIL', r.stdout)


if __name__ == '__main__':
    unittest.main()
