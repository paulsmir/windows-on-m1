"""The receipt that says which fence a scene wait needed and what was in use
(measure-d3d12-scene-wait), over the real lease functions and scene sizes."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests.test_lease_reclaim import function

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
HEADS = ("static struct agx_batch *submitted_at(", "static int prepare_process_buffers(",
         "int AgxWin32AsahiLeaseReclaimWords(", "static unsigned lease_older_count(",
         "static uint64_t lease_older_fence(", "static int lease_complete(", "static int release_lease(",
         "static void lease_held(", "static int lease_release(", "static int lease_acquire(",
         "static int lease_reclaim_prepare(")


class SceneUseReceipt(unittest.TestCase):
    def test_each_wait_and_each_peak(self):
        source = (WINSYS / "agx_win32_gpuva_batch.c").read_text()
        with tempfile.TemporaryDirectory(prefix="agx-scene-use-") as directory:
            tmp = Path(directory)
            (tmp / "scene_use_functions.inc").write_text(
                "void (*AgxWin32SceneUseHook)(const unsigned *, unsigned) = receipt;\n" +
                "\n".join(function(source, head) for head in HEADS))
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", "-I", str(tmp), "-I", str(WINSYS),
                            "-I", str(ROOT / "drivers/apple-agx/shared/include"),
                            str(ROOT / "tests/scene_use_receipt_fixture.c"), "-o", str(tmp / "scene-use")], check=True)
            run = subprocess.run([str(tmp / "scene-use")], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("SCENE_USE_OK", run.stdout)

    def test_the_owner_prints_it_only_while_measuring(self):
        owner = (WINSYS / "agx_d3d12_windows.cpp").read_text()
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-scene-wait", S_OK, values, count);', owner)
        self.assertIn("AgxWin32SceneUseHook = AdmissionUmdMeasureEnabled() ? owner_scene_use : NULL;", owner)


if __name__ == "__main__":
    unittest.main()
