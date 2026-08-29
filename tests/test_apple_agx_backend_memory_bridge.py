import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxBackendMemoryBridgeTests(unittest.TestCase):
    def test_bridge_under_sanitizers(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "bridge"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined", "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_backend_memory_bridge_test.c"),
                str(SHARED / "src" / "apple_agx_backend_memory_bridge.c"),
                str(SHARED / "src" / "apple_agx_memory.c"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
