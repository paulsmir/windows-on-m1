"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

CAL1 (CAL1-SOURCE, architect decision 2026-11-21): our firmware power model carries the m1n1 Python builder's
hard-coded t8103 constants (max_power 19551 from another unit's voltage table, its hws1 table and rel_max_powers, leak
1000 / 45) and two layout defects (power_zones[0] filter words swapped, voltages_sram unused columns filled). macOS
13.5 computes them per device from the ADT perf-states and the GPU eFuse. Contract: the integer float32 emulation the
KMD uses equals the C float operations over the whole input range; the J313 perf-states give exactly macOS's words;
the eFuse decode refuses implausible fields and falls back to 1000 / 45; Wom1PowerModel absent = profile unchanged,
exactly 1 = all copies in HwDataA, HwDataB and RegionC or none, after the materialisation and before the firmware
starts; the verdict reaches the Wom1GpuPerf sample. No per-unit eFuse value appears in tracked files.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_agx_fast_die_release_th1 import body, ROOT, BACKEND


class PowerModelCal1(unittest.TestCase):
    def test_contract(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-ffp-contract=off', '-O1',
                            '-fsanitize=address,undefined', '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                            str(ROOT / 'tests/agx_power_model_test.c'), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
            self.assertRegex(out, r'^POWER_MODEL_OK checks=\d{6,}')

    def test_no_floating_point_in_the_kernel_header(self):
        text = (ROOT / 'drivers/apple-agx/shared/include/apple_agx_power_model.h').read_text()
        code = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
        self.assertNotRegex(code, r'\b(float|double)\b')
        self.assertNotRegex(code, r'\d\.\d')  # no float literal outside comments

    def test_kmd_wiring(self):
        text = BACKEND.read_text()
        prep = body(text, 'static unsigned char AdmissionRetainedPublishGraph(')
        mat = prep.index('valid=AgxHwdataMaterialize(')
        build = prep.index('AgxPowerModelBuild(&runtime->Snapshot,')
        apply = prep.index('AgxPowerModelApply(')
        broker = prep.index('AppleAgxContext0BrokerMap(')
        self.assertLess(mat, build); self.assertLess(build, apply); self.assertLess(apply, broker)
        self.assertIn('if(runtime->PowerModel) {', prep[mat:broker])
        self.assertIn('AppleAgxInitdataMemoryRegionC', prep[build - 400:build])
        self.assertIn('hwdata_b->CpuAddress,hwdata_b->Length', prep[apply:apply + 200])
        self.assertIn('L"Wom1PowerModel"', text)
        self.assertIn('if (on == 1u)', text)
        self.assertIn('sample.Reserved |= runtime->PowerModelReceipt;', text)
        # the snapshot is decoded before the graph is published
        self.assertLess(text.index('AdmissionPlatformReadSnapshot(Context, &runtime->Snapshot)'),
                        text.index('L"Wom1PowerModel"'))


if __name__ == '__main__':
    unittest.main()
