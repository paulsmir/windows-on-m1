"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

TH1 (GPU-THERM-1, architect ruling 2026-11-20): the firmware's fast-die0 release temperature exists twice - HwDataA
0x8b4 and Globals/RegionC 0x8a6c (m1n1 V13_5 InitData_RegionC.fast_die0_release_temp, the pair target/release adjacent
as macOS sends them at run time). A value written to only one copy is a state no reference produces and could read as
"no effect". Contract: Wom1FastDieReleaseCc absent = profile unchanged; 7500..9380 accepted; both copies or neither;
profile/layout guard on both copies and the adjacent target words; applied after the HwDataA materialisation and
before the firmware is started (Context0 broker map); the verdict reaches the Wom1GpuPerf sample receipt.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BACKEND = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'


def body(text, name):
    start = text.index(name)
    brace = text.index('{', start); depth = 1; end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[start:end]


class FastDieReleaseTH1(unittest.TestCase):
    def test_contract_both_copies_or_neither(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                            str(ROOT / 'tests/agx_fast_die_release_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_kmd_wiring(self):
        text = BACKEND.read_text()
        prep = body(text, 'static unsigned char AdmissionRetainedPublishGraph(')
        mat = prep.index('valid=AgxHwdataMaterialize(')
        th1 = prep.index('AgxFastDieReleaseApply(')
        broker = prep.index('AppleAgxContext0BrokerMap(')
        self.assertLess(mat, th1); self.assertLess(th1, broker)
        self.assertIn('AppleAgxInitdataMemoryRegionC', prep[mat:broker])
        self.assertIn('if(runtime->FastDieReleaseCc)', prep[mat:broker])
        self.assertIn('L"Wom1FastDieReleaseCc"', text)
        self.assertIn('AgxFastDieReleaseValid(', text)
        self.assertIn('sample.Reserved |= runtime->FastDieReleaseReceipt;', text)


if __name__ == '__main__':
    unittest.main()
