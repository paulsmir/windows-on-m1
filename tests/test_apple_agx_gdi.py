from pathlib import Path
import os
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxGdiContractTests(unittest.TestCase):
    def test_portable_gdi_contract(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "apple_agx_gdi_test"
            command = [
                os.environ.get("CC", "clang"),
                "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined",
                "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_gdi_test.c"),
                str(SHARED / "src" / "apple_agx_gdi.c"),
                str(SHARED / "src" / "apple_agx_memory.c"),
                "-o", str(binary),
            ]
            subprocess.run(command, check=True, cwd=ROOT)
            subprocess.run([str(binary)], check=True, cwd=ROOT)

    # The legacy drivers/apple-agx/windows KMD never carried gdi_windows.c on
    # this line (it lived on snapshot branches); the production RenderKm and
    # SupportKernelModeCommandBuffer contract is pinned by
    # test_apple_agx_render_gdi and test_apple_agx_render_type1_ready.


if __name__ == "__main__":
    unittest.main()
