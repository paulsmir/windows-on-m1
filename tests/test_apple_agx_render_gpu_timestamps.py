from pathlib import Path
import os
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class GpuTimestampContractTests(unittest.TestCase):
    def test_descriptor_validation_and_retirement(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "gpu_timestamps"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined",
                "-I", str(ROOT / "drivers/apple-agx/shared/include"),
                str(ROOT / "tests/apple_agx_render_gpu_timestamps_fixture.c"),
                "-o", str(binary),
            ], check=True, cwd=ROOT)
            subprocess.run([str(binary)], check=True, cwd=ROOT)


if __name__ == "__main__":
    unittest.main()
