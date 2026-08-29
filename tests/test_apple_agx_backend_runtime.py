import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxBackendRuntimeTests(unittest.TestCase):
    def test_backend_runtime_suite(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "apple_agx_backend_runtime_test"
            command = [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_backend_runtime_test.c"),
                str(SHARED / "src" / "apple_agx_backend_runtime.c"),
                str(SHARED / "src" / "apple_agx_firmware.c"),
                str(SHARED / "src" / "apple_agx_rtkit.c"),
                "-o",
                str(binary),
            ]
            subprocess.run(command, check=True, cwd=ROOT)
            completed = subprocess.run(
                [str(binary)], check=True, cwd=ROOT, capture_output=True, text=True
            )
            self.assertEqual(completed.stdout.strip(), "apple_agx_backend_runtime_test: ok")


if __name__ == "__main__":
    unittest.main()
