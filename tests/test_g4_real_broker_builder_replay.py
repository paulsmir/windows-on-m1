"""Run AGX4 parsing and the TA/3D builder through the real m1n1 v5 broker C."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from m1n1_tree import m1n1_path

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers/apple-agx/shared"
M1N1 = m1n1_path()


class G4RealBrokerBuilderReplay(unittest.TestCase):
    def test_dwm_sized_native_frame_uses_published_process_ranges(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        Replay must use the real broker's published ranges. An uninitialized
        submodule supplies no broker to test; an initialized but broken tree
        must still fail compilation (never replace the broker with a stub).
        """
        if not M1N1.exists() or not any(M1N1.iterdir()):
            self.skipTest("m1n1_windows submodule is uninitialized; real broker replay not run")
        with tempfile.TemporaryDirectory(prefix="g4-broker-builder-") as tmp:
            tmp = Path(tmp)
            binary = tmp / "replay"
            sources = [
                ROOT / "tests/g4_real_broker_builder_replay.c",
                SHARED / "src/apple_agx_g4_builder.c",
                SHARED / "src/apple_agx_g4_submit.c",
                SHARED / "src/apple_agx_render_template.generated.c",
                SHARED / "src/apple_agx_render_template_rebase.c",
                SHARED / "src/apple_agx_render_template_vm_slot.c",
                SHARED / "src/apple_agx_relocation.c",
                SHARED / "src/apple_agx_exp208_adapter.c",
                SHARED / "src/apple_agx_uat.c",
                M1N1 / "src/hv_agx_gpuva_v5.c",
            ]
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-O1", "-g",
                "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                "-fsanitize=address,undefined", "-I", str(tmp),
                "-I", str(SHARED / "include"), "-I", str(M1N1 / "tests"),
                *map(str, sources), "-o", str(binary),
            ], check=True, timeout=30)
            subprocess.run([str(binary)], check=True, timeout=30)
