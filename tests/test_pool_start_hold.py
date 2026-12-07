"""Start-bound hold (D1-D6, Wom1PoolStartHold): the state machine over the real slab allocator, and its wiring in the KMD."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"


class PoolStartHoldTest(unittest.TestCase):
    def test_state_machine(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A start-bound hold must never outlive its owner or its 15 s window, must cut the held empty slabs at once on the
        owner's exit, memory pressure or pool stop without releasing promised backing, and every started hold must have
        exactly one recorded end (the receipt invariant the decoder checks on hardware).
        """
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "pool_start_hold_test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined",
                "-I", str(RENDER / "include"),
                str(RENDER / "tests" / "pool_start_hold_test.c"),
                str(RENDER / "src" / "pool_start_hold.c"),
                str(RENDER / "src" / "render_pool_slab.c"),
                "-o", str(binary),
            ], check=True)
            out = subprocess.run([str(binary)], check=True, timeout=10, capture_output=True, text=True).stdout
            self.assertRegex(out, r"START_HOLD_TEST_OK \d+")

    def test_project_compiles_the_hold(self):
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn(r"src\pool_start_hold.c", project)
        self.assertIn(r"src\pool_start_hold_windows.c", project)

    def test_kmd_wiring(self):
        """The switch is opt-in on top of the prefill; the idle drop waits for the hold; the owner's exit ends it; the receipt is
        written by the periodic worker only; the owner lookup lives in the ntifs.h file."""
        pool = (RENDER / "src" / "pool_windows.c").read_text()
        self.assertIn('L"Wom1PoolStartHold"', pool)
        self.assertIn("AdmissionPoolHoldInit(&pool->Hold, pool->PrefillEnabled && AdmissionPoolStartHoldEnabled(Context)", pool)
        self.assertIn("if (AdmissionPoolHoldIdleDropAllowed(&pool->Hold) &&", pool)
        self.assertIn("AdmissionPoolHoldStop(&pool->Hold, &pool->Slabs", pool)
        self.assertEqual(len(re.findall(r"AdmissionRecordPoolStartHold\(", pool)), 1)
        self.assertIn("now, Pool->Hold.Active ? now : Pool->LastLargeReserveMs,", pool)   # the prefill window passes while a hold is active
        g3 = (RENDER / "src" / "gpuva_g3_windows.c").read_text()
        self.assertIn("if (exitPid != 0u) AdmissionMemoryPoolProcessExit(adapter, exitPid);", g3)
        win = (RENDER / "src" / "pool_start_hold_windows.c").read_text()
        self.assertTrue(win.startswith("#include <ntifs.h>"))
        self.assertIn("ObDereferenceObject(process);", win)
        self.assertIn('L"Wom1PoolStartHold"', (RENDER / "src" / "receipts.c").read_text())


if __name__ == "__main__":
    unittest.main()
