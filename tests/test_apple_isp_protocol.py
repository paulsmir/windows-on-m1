"""Apple ISP (built-in camera) portable protocol suite: compiles and runs
drivers/webcam/protocol/tests/apple_isp_test.c (reference values from the m1n1
ISP traces and the Asahi t8103 device tree)."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROTOCOL = ROOT / "drivers" / "webcam" / "protocol"


class AppleIspProtocolTests(unittest.TestCase):
    def test_portable_protocol_suite(self):
        sources = sorted((PROTOCOL / "src").glob("*.c"))
        self.assertTrue(sources, "Apple ISP protocol sources are missing")
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "apple_isp_test"
            command = [os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                       "-Wconversion", "-Wno-sign-conversion",
                       "-I", str(PROTOCOL / "include"),
                       str(PROTOCOL / "tests" / "apple_isp_test.c"),
                       *(str(p) for p in sources), "-o", str(binary)]
            subprocess.run(command, check=True, cwd=ROOT)
            result = subprocess.run([str(binary)], check=True, cwd=ROOT, capture_output=True, text=True)
            self.assertIn("checks OK", result.stdout)


if __name__ == "__main__":
    unittest.main()
