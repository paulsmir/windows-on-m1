"""Host tests of the external display in the GPU driver (E4)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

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

    def build_and_run(self, name, *sources):
        binary = self.dir / name
        subprocess.run([shutil.which("clang") or "cc", *STRICT, "-I", str(KMD / "include"),
                        "-I", str(CORE / "include"), "-I", str(HW), "-I", str(DPTX / "include"),
                        *map(str, sources), "-o", str(binary)], check=True)
        run = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual((run.returncode, run.stdout), (0, "OK\n"), run.stderr[-3000:])

    def test_route_rules(self):
        # Paths, sizes, completion of a duplicated picture, the sync clock.
        self.build_and_run("route", ROOT / "tests/display_ext_route_test.c",
                           KMD / "src/display_ext_route.c", CORE / "src/dcp_frame.c")


if __name__ == "__main__":
    unittest.main()
