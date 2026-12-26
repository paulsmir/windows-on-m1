"""Host tests of the external display in the GPU driver (E4)."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from tests import wdk_host
from tests.test_dcp_core import model_inputs

ROOT = Path(__file__).resolve().parents[1]
KMD = ROOT / "drivers/apple-agx/render-admission"
CORE = ROOT / "drivers/apple-dcp/core"
HW = ROOT / "drivers/apple-dcp/hw"
DPTX = ROOT / "drivers/apple-extdisplay/common"
STRICT = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wpedantic", "-Wconversion",
          "-Wsign-conversion", "-Wshadow", "-fsanitize=address,undefined",
          "-fno-sanitize-recover=all"]


class DisplayExtTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.dir = Path(cls.temp.name)

    def build_and_run(self, name, *sources, args=()):
        binary = self.dir / name
        subprocess.run([shutil.which("clang") or "cc", *STRICT, "-I", str(KMD / "include"),
                        "-I", str(CORE / "include"), "-I", str(HW), "-I", str(DPTX / "include"),
                        *map(str, sources), "-o", str(binary)], check=True)
        run = subprocess.run([str(binary), *map(str, args)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-3000:])
        self.assertTrue(run.stdout.endswith("OK\n"), run.stdout)
        return run.stdout

    def test_route_rules(self):
        # Paths, sizes, completion of a duplicated picture, the sync clock.
        self.build_and_run("route", ROOT / "tests/display_ext_route_test.c",
                           KMD / "src/display_ext_route.c", CORE / "src/dcp_frame.c")

    def test_life_of_a_pipe(self):
        # The coprocessor model of E2 behind page tables, a panel, and a
        # Windows that writes to a picture as soon as it may.
        out = self.build_and_run(
            "pipe", ROOT / "tests/display_ext_pipe_test.c", KMD / "src/display_ext_pipe.c",
            KMD / "src/display_ext_route.c", *sorted((CORE / "src").glob("*.c")),
            *sorted(HW.glob("*.c")), DPTX / "src/axd_dptx.c", args=model_inputs(self.dir))
        sys.stderr.write("\n" + out)

    @unittest.skipUnless(wdk_host.AVAILABLE, "the Windows headers are not on this machine")
    def test_off_is_the_same(self):
        # Real DriverEntry, registration and panel parser; Windows is a model.
        d = self.dir
        objects = [
            wdk_host.windows_object(KMD / "src/driver.c", d / "driver.o"),
            wdk_host.windows_object(KMD / "src/display_ext_windows.c", d / "ext.o",
                                    "AdmissionDisplayExtRegister=DexRegisterReal"),
            wdk_host.windows_object(ROOT / "tests/display_ext_off_test.c", d / "test.o",
                                    includes=[KMD / "src"]),
            *(wdk_host.plain_object(c, d / (c.stem + ".o"))
              for c in [*(CORE / "src").glob("*.c"), *HW.glob("*.c"), DPTX / "src/axd_dptx.c"]),
        ]
        run = subprocess.run([str(wdk_host.link(objects, d / "off"))], capture_output=True,
                             text=True)
        self.assertEqual((run.returncode, run.stdout), (0, "OK\n"), run.stderr[-3000:])


if __name__ == "__main__":
    unittest.main()
