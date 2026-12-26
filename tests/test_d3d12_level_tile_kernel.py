"""LVL-GPU: the whole-level tiling kernel against the pinned Mesa's ail_tile.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
rc103 / rc113 level_upload tiles every whole level on the CPU (stage read,
memset, ail_tile, ring copy: four passes, ~0.5 s of GravityMark's scored
frame 3 on EXP3130). LVL-GPU moves the tiling into one compute dispatch
(agx_win32_level_tile.cl). Its output must be the CPU path's output byte
for byte, including the level's padding, for every texture GravityMark
uploads (BC7 / BC6H 16-byte blocks, BC1 / BC4 8-byte blocks with Asahi's
rectangular 64x32 tiles, RGBA16F, the POT miptail down to 1-block levels)
and for odd extents, every block size, row pitches above the minimum and
512-aligned footprint offsets. A wrong tile index, Morton mask, tail tile
size or a byte left unwritten fails it; a planted wrong tiles-per-row must
fail it too. The generated G13 shaders must come from this kernel source.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_dxbc_to_nir import ROOT, local_tree, host_flags

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
KERNEL = WINSYS / 'agx_win32_level_tile.cl'
FIXTURE = ROOT / 'tests/d3d12_level_tile_fixture.c'
GENERATED = WINSYS / 'level-tile-generated'
LIBS = ('src/asahi/layout/libasahi_layout.a', 'src/util/libmesa_util.a', 'src/util/libmesa_util_simd.a',
        'src/c11/impl/libmesa_util_c11.a', 'src/util/blake3/libblake3.a')


class LevelTileKernel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mesa = local_tree('reference', 'mesa')
        cls.build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        if not cls.mesa or not cls.build:
            raise unittest.SkipTest('pinned Mesa / host AIL unavailable')
        cls.tmp = tempfile.TemporaryDirectory(prefix='level-tile-')

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def fixture(self, name, *defines):
        binary = Path(self.tmp.name) / name
        subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-O1', '-fsanitize=address,undefined',
                        *host_flags(self.build), '-I' + str(WINSYS), '-I' + str(self.mesa / 'src'),
                        *defines, str(FIXTURE), '-o', str(binary), *(str(self.build / p) for p in LIBS),
                        '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread', '-lc++'],
                       check=True, timeout=120)
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=600)

    def test_kernel_equals_ail_tile(self):
        r = self.fixture('level_tile')
        self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-2000:])
        self.assertRegex(r.stdout, r'LEVEL_TILE_PASS cases 40 levels \d+ bytes \d+ mismatches 0')
        print(r.stdout.strip().splitlines()[-1])

    def test_planted_tiles_per_row_fails(self):
        r = self.fixture('level_tile_plant', '-DAGX_WIN32_LEVEL_PLANT=1')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('level_tile_mismatch fmt dxt1', r.stdout.lower())
        self.assertRegex(r.stdout, r'LEVEL_TILE_FAIL cases 40 levels \d+ bytes \d+ mismatches [1-9]')

    def test_generated_shaders_come_from_this_kernel(self):
        manifest = json.loads((GENERATED / 'manifest.json').read_text())
        self.assertEqual(manifest['inputs']['agx_win32_level_tile.cl'], hashlib.sha256(KERNEL.read_bytes()).hexdigest(),
                         'kernel changed: rerun scripts/generate-level-tile.py')
        for name, digest in manifest['outputs'].items():
            self.assertEqual(hashlib.sha256((GENERATED / name).read_bytes()).hexdigest(), digest, name)
        self.assertEqual(manifest['targets'], ['g13g', 'g13x'])


if __name__ == '__main__':
    unittest.main()
