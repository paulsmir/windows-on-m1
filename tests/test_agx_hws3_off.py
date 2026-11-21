"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

HWS3 (INITDATA-DIFF-13.5, architect order 2026-11-21): our profile enables HwDataShared3 with an all-zero table in both
firmware copies (HwDataA 0x407c, Globals/RegionC 0x90f0) - a defect of the m1n1 Python initdata builder (enabled when
shared3_tab is not None; t8103's is [0]*16). macOS 13.5 on this J313 and Asahi's Rust driver leave it off. Contract:
Wom1Hws3Off absent = profile unchanged; exactly 1 = macOS's form (unk_0 / unk_4 / unk_4c = 0) in BOTH copies or
NEITHER, guarded on the builder form in the profile and both live objects; any other value is reported, never applied;
applied after the HwDataA materialisation and before the firmware starts; the verdict reaches the Wom1GpuPerf sample.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_agx_fast_die_release_th1 import body, ROOT, BACKEND


class Hws3Off(unittest.TestCase):
    def test_contract_both_copies_or_neither(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                            str(ROOT / 'tests/agx_hws3_off_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_regionc_encoder_writes_the_builder_form(self):
        # the live RegionC copy is the encoder's override table: enabled words present, nothing inside unk_8..table
        text = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_regionc.c').read_text()
        pairs = {int(o, 16): int(v, 16) for o, v in re.findall(r'\{0x([0-9a-f]+)u, 0x([0-9a-f]+)u\}', text)}
        self.assertEqual((pairs.get(0x90f0), pairs.get(0x90f4), pairs.get(0x913c)), (1, 500, 1))
        self.assertFalse([o for o in pairs if 0x90f8 <= o < 0x913c])

    def test_kmd_wiring(self):
        text = BACKEND.read_text()
        prep = body(text, 'static unsigned char AdmissionRetainedPublishGraph(')
        mat = prep.index('valid=AgxHwdataMaterialize(')
        hws3 = prep.index('AgxHws3OffApply(')
        broker = prep.index('AppleAgxContext0BrokerMap(')
        self.assertLess(mat, hws3); self.assertLess(hws3, broker)
        self.assertIn('if(runtime->Hws3Off) {', prep[mat:broker])
        self.assertIn('AppleAgxInitdataMemoryRegionC', prep[hws3 - 300:hws3])
        self.assertIn('L"Wom1Hws3Off"', text)
        self.assertIn('if (off == 1u)', text)
        self.assertIn('sample.Reserved |= runtime->Hws3Receipt;', text)


if __name__ == '__main__':
    unittest.main()
