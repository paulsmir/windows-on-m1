"""Run the production GPUVA G3 address and leaf planner under sanitizers."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class G3ContractTests(unittest.TestCase):
    def test_real_c_process_graph_teardown_order(self):
        with tempfile.TemporaryDirectory(prefix="gpuva-g3-graph-") as tmp:
            binary = Path(tmp) / "graph-test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined",
                "-DAPPLE_AGX_G3_LOOKUP_STATS", "-I",
                str(ROOT / "drivers/apple-agx/shared/include"),
                str(ROOT / "tests/apple_agx_gpuva_g3_graph_test.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gpuva_g3_graph.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gpuva_broker_v5_client.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_real_c_leaf_batch_against_model_broker(self):
        """LB: batched publication books exactly what the per-leaf path books
        (fake broker with the draft per-entry validation table), refusals are
        atomic, old brokers and guards keep the per-leaf path."""
        with tempfile.TemporaryDirectory(prefix="gpuva-g3-leaf-batch-") as tmp:
            binary = Path(tmp) / "leaf-batch-test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined", "-I",
                str(ROOT / "drivers/apple-agx/shared/include"),
                str(ROOT / "tests/apple_agx_gpuva_g3_leaf_batch_test.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gpuva_g3_graph.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gpuva_broker_v5_client.c"),
                "-o", str(binary),
            ], check=True)
            out = subprocess.run([str(binary)], check=True, timeout=30,
                                 capture_output=True, text=True).stdout
            self.assertIn("LEAF_BATCH_OK", out)

    def test_real_c_vidmm_address_and_leaf_planner(self):
        with tempfile.TemporaryDirectory(prefix="gpuva-g3-") as tmp:
            binary = Path(tmp) / "g3-test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined", "-I",
                str(ROOT / "drivers/apple-agx/shared/include"),
                str(ROOT / "tests/apple_agx_gpuva_g3_translation_test.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gpuva_g3_translation.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)
