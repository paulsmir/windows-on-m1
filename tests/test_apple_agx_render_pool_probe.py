"""M2-f1: the contiguous-pool probe's frame analysis is exact."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"


class RenderPoolProbeTest(unittest.TestCase):
    def test_frame_analysis(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "render_pool_probe_test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined",
                "-I", str(RENDER / "include"),
                str(RENDER / "tests" / "render_pool_probe_test.c"),
                str(RENDER / "src" / "render_pool_probe.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_alloc_probe_v2_judges_every_mdl_as_a_set(self):
        """P1 (start stall, relaxed contiguity): the allocation probe has two arms that ask Windows for no chunks and
        counts, for every arm, the complete aligned 16 KiB and 64 KiB groups of an MDL in any order. This fails if
        the receipt layout, the arms or the counting call are changed without the decoder."""
        header = (RENDER / "include" / "render_pool_demand.h").read_text()
        pool = (RENDER / "src" / "pool_windows.c").read_text()
        tool = (ROOT / "tools" / "agx_pool_alloc_probe.py").read_text()
        for line in ("#define ADMISSION_POOL_ALLOC_PROBE_VERSION 2u", "#define ADMISSION_POOL_ALLOC_PROBE_ARMS 14u",
                     "#define ADMISSION_POOL_ALLOC_PROBE_FIELDS 11u", "#define ADMISSION_POOL_ALLOC_PROBE_QUADS16 9u",
                     "#define ADMISSION_POOL_ALLOC_PROBE_GROUPS64 10u"):
            self.assertIn(line, header)
        self.assertIn("{MmWriteCombined, 0u, MM_ALLOCATE_FULLY_REQUIRED},         /* 12 E1 */", pool)
        self.assertEqual(pool.count("AdmissionPoolCountGroups("), 2)
        self.assertIn("work->Sorted, slabPages, ADMISSION_POOL_UAT_PAGE / PAGE_SIZE);", pool)
        self.assertIn('"E1 wc no flag", "D2 wc prefer")', tool)
        self.assertIn('"Contig2M", "Reused", "FreeUs", "Quads16", "Groups64")', tool)
        # the decoder reads a version 2 blob and prints the yield of the unchunked arms
        import struct
        words = [2, 14, 8, 11, 100, 50, 1, 123456] + [0] * (14 * 11)
        words[8 + 12 * 11 + 0] = 8; words[8 + 12 * 11 + 1] = 8; words[8 + 12 * 11 + 2] = 4096
        words[8 + 12 * 11 + 9] = 512; words[8 + 12 * 11 + 10] = 64
        with tempfile.TemporaryDirectory() as tmp:
            blob = Path(tmp) / "probe.bin"
            blob.write_bytes(struct.pack("<%dQ" % len(words), *words))
            out = subprocess.run(["python3", str(ROOT / "tools" / "agx_pool_alloc_probe.py"), str(blob)],
                                 check=True, capture_output=True, text=True).stdout
        self.assertIn("POOL_PROBE_YIELD arm=12 E1_wc_no_flag ok=8 yield16=0.500 yield64=0.250 ms_per_mib=0.256", out)

    def test_render_project_compiles_the_probe(self):
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn(r"src\render_pool_probe.c", project)


if __name__ == "__main__":
    unittest.main()
