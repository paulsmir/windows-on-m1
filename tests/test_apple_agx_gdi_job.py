"""GDI hardware acceleration: DXGK_RENDERKM_COMMAND to AGX compute jobs.

What it catches: any pixel that differs from the WDK text (raster operations,
stretch mapping, mirroring, monochrome reduction, alpha and text blending,
colour keys, pitches, sub-rects), a job that would write outside a surface, a
command lost or run twice when a list is split over DMA buffers, commands
that take effect out of order, and a stale kernel header. With the pinned
Mesa build the generator's own NIR is executed; a C statement of the kernels
runs everywhere.
"""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers/apple-agx/shared"
HEADER = SHARED / "include/apple_agx_gdi_kernels.generated.h"
GENERATOR = ROOT / "drivers/apple-agx/mesa/compiler-host/agx_gdi_kernels.c"
TEST = ROOT / "tests/apple_agx_gdi_job_test.c"
LOCAL = Path(os.environ.get("AGX_LOCAL_TREE", os.environ.get(
    "APPLE_AGX_LOCAL", ROOT.parents[1] / ".local")))
MESA_BUILD = LOCAL / "accelerated-desktop-ad03/mesa-build"
NINJA_BIN = LOCAL / "tooling/mesa-build-venv/bin"
HAVE_MESA = (MESA_BUILD / "build.ninja").exists() and (NINJA_BIN / "ninja").exists()


def mesa_environment():
    env = dict(os.environ, PATH=f"{NINJA_BIN}:{os.environ.get('PATH', '')}")
    if sys.platform == "darwin" and "SDKROOT" not in env:
        env["SDKROOT"] = subprocess.run(
            ["xcrun", "--show-sdk-path"], check=True, capture_output=True,
            text=True).stdout.strip()
    return env


class GdiJob(unittest.TestCase):
    def run_exe(self, exe):
        ran = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])
        self.assertIn("gdi job: PASS", ran.stdout)

    def test_commands_match_the_wdk_text(self):
        for combine in ("0x80000u", "1024u"):
            with self.subTest(combine=combine), tempfile.TemporaryDirectory() as tmp:
                exe = Path(tmp) / "gdi_job"
                built = subprocess.run([
                    os.environ.get("CC", "clang"), "-std=c11", "-O1", "-Wall",
                    "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    f"-DAPPLE_AGX_GDI_COMBINE_PIXELS={combine}",
                    "-I", str(SHARED / "include"), str(TEST),
                    str(SHARED / "src/apple_agx_gdi_job.c"),
                    str(SHARED / "src/apple_agx_cdm.c"), "-o", str(exe)],
                    capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
                self.run_exe(exe)

    @unittest.skipUnless(HAVE_MESA, "pinned Mesa AGX compiler build not present")
    def test_generated_nir_matches_the_wdk_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            # The fixture tool compiles one file without include paths.
            for path in (SHARED / "include/apple_agx_cdm.h",
                         SHARED / "include/apple_agx_gdi_job.h", HEADER,
                         SHARED / "src/apple_agx_cdm.c",
                         SHARED / "src/apple_agx_gdi_job.c", GENERATOR, TEST):
                shutil.copy(path, tmp)
            source = Path(tmp) / "gdi_nir.c"
            source.write_text("#define APPLE_AGX_GDI_NIR 1\n"
                              "#define APPLE_AGX_GDI_COMBINE_PIXELS 1024u\n"
                              f'#include "{TEST.name}"\n')
            exe = Path(tmp) / "gdi_nir"
            built = subprocess.run(
                [sys.executable, str(ROOT / "tools/build_apple_agx_shader_fixture.py"),
                 "--mesa-build", str(MESA_BUILD), "--source", str(source),
                 "--output", str(exe)], env=mesa_environment(),
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[:4000])
            self.run_exe(exe)


class GdiKernels(unittest.TestCase):
    def test_header_matches_generator_and_pin(self):
        text = HEADER.read_text()
        lock = json.loads((ROOT / "drivers/apple-agx/mesa/mesa-source.lock.json").read_text())
        self.assertIn('APPLE_AGX_GDI_GENERATOR_SHA256 "%s"'
                      % hashlib.sha256(GENERATOR.read_bytes()).hexdigest(), text)
        self.assertIn('APPLE_AGX_GDI_MESA_COMMIT "%s"' % lock["commit"], text)

    def test_compiler_constants_stay_clear_of_the_arguments(self):
        text = HEADER.read_text()
        halfs = int(re.search(r"APPLE_AGX_GDI_ARG_HALFS (\d+)u", text).group(1))
        records = re.findall(
            r"static const APPLE_AGX_GDI_KERNEL AppleAgxGdiKernel(\w+) = \{(.*?)\};", text, re.S)
        self.assertEqual(len(records), 11)
        for name, record in records:
            fields = [int(x) for x in re.findall(r"\b(\d+)u", record)]
            push, rodata_base, rodata_halfs = fields[5], fields[7], fields[8]
            self.assertGreaterEqual(push, halfs, name)
            if rodata_halfs:
                self.assertGreaterEqual(rodata_base, halfs, name)

    @unittest.skipUnless(HAVE_MESA, "pinned Mesa AGX compiler build not present")
    def test_regenerates_byte_for_byte(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/generate_apple_agx_gdi_kernels.py"),
             "--mesa-build", str(MESA_BUILD), "--check"],
            env=mesa_environment(), capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
