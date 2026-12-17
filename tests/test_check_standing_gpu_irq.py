"""Standing-verify receipt gate on real records (EXP2306 with line 887; EXP2961 standing without)."""
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from tools.check_standing_gpu_irq import check

FIX = pathlib.Path(__file__).resolve().parents[1] / "tests/fixtures/agx_irq_aml"


class StandingGpuIrqTests(unittest.TestCase):
    def test_exp2306_start_dump_passes(self):
        ok, why = check(FIX / "exp2306-pre-a1.txt")
        self.assertTrue(ok, why)

    def test_exp2306_load_window_passes_with_reference_share(self):
        ok, why = check(FIX / "exp2306-mid-a1.txt", FIX / "exp2306-pre-a1.txt")
        self.assertTrue(ok, why)
        self.assertIn("0.569", why)

    def test_threshold_above_reference_fails(self):
        ok, _ = check(FIX / "exp2306-mid-a1.txt", FIX / "exp2306-pre-a1.txt", min_share=0.60)
        self.assertFalse(ok)

    def test_exp2961_standing_profile_is_not_standing_gpu(self):
        ok, why = check(FIX / "exp2961-gm2961f1.txt")
        self.assertFalse(ok)
        self.assertIn("Wom1IrqRx ABSENT", why)

    def _with_state(self, value):
        tmp = tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False)
        tmp.write((FIX / "exp2306-pre-a1.txt").read_text())
        tmp.write(f"Wom1IrqCompletionState = {value}\n")
        tmp.close()
        self.addCleanup(pathlib.Path(tmp.name).unlink)
        return tmp.name

    def test_l1b_state_armed_passes_and_absent_is_noted(self):
        ok, why = check(self._with_state(0x301))
        self.assertTrue(ok, why)
        self.assertNotIn("absent", why)
        ok, why = check(FIX / "exp2306-pre-a1.txt")
        self.assertIn("Wom1IrqCompletionState absent", why)

    def test_l1b_state_inert_or_disabled_fails_by_name(self):
        ok, why = check(self._with_state(0x202))
        self.assertFalse(ok)
        self.assertIn("inert", why)
        ok, why = check(self._with_state(0x103))
        self.assertFalse(ok)
        self.assertIn("disabled (Wom1IrqCompletion=0)", why)


if __name__ == "__main__":
    unittest.main()
