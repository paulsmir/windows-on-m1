"""DxgkDdiSystemDisplayEnable/Write: the stop error picture."""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / "drivers/apple-agx"
SOURCE = AGX / "render-admission/src"
M1N1 = Path(os.environ.get("AGX_M1N1_SOURCE", str(ROOT / "m1n1_windows"))) / "src"


class BugcheckDisplayTests(unittest.TestCase):
    def test_takeover_and_write_against_the_m1n1_broker(self):
        if not (M1N1 / "hv_agx_scanout_broker.c").exists():
            self.skipTest("set AGX_M1N1_SOURCE")
        with tempfile.TemporaryDirectory(prefix="bugcheck-display-") as tmp:
            exe = Path(tmp) / "t"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-I", str(AGX / "shared/include"), "-I", str(M1N1),
                str(ROOT / "tests/bugcheck_display_fixture.c"),
                str(AGX / "shared/src/apple_agx_bugcheck_display.c"),
                str(AGX / "shared/src/apple_agx_scanout.c"),
                str(M1N1 / "hv_agx_scanout_broker.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_ddis_are_absent_without_the_switch_and_use_no_waiting_call(self):
        text = (SOURCE / "bugcheck_display_windows.c").read_text()
        register = text.split("AdmissionBugcheckDisplayRegister(", 1)[1]
        self.assertLess(register.index("if (!AdmissionBugcheckOn)\n    return;"),
                        register.index("Initialization->DxgkDdiSystemDisplayEnable"))
        for path in SOURCE.glob("*.c"):
            if path.name != "bugcheck_display_windows.c":
                self.assertNotIn("DxgkDdiSystemDisplay", path.read_text(), path.name)
        at_bugcheck = text.split("AdmissionBugcheckPause(void", 1)[1]
        for call in ("KeDelay", "KeWait", "Acquire", "ExAllocate", "MmMap", "Zw", "KeQueryInterruptTime"):
            self.assertNotIn(call, at_bugcheck)
        self.assertNotIn("alloc_text", text)


if __name__ == "__main__":
    unittest.main()
