"""APPLE_AGX_D3D12_TILE_CACHED=1: whole levels tiled in cached memory.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3268: 2400-2700 CPU texture uploads in GravityMark's frames 2 and 3 store
tiled texels one by one into a write-combined mapping. The switch stores each
level with one memcpy. On the projected agx_transfer_unmap over the pinned
Mesa's ail layouts, for block sizes 1 to 16, odd extents and arrays:
- every texel is where ail_tile puts it, and no byte outside the written
  level changes (a level size that ran into the next level or layer would);
- a partial box keeps the texels around it;
- shared and depth levels, and a failed scratch allocation, keep the direct
  path with the same picture;
- "1" turns it on and "0" off, an unset or other word is the default the
  source declares, and off makes no memcpy at all;
- agx_pipe.c compiles with the header, and the owner's single read of rows
  without gaps gives the bytes of its row loop.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_dxbc_to_nir import ROOT, local_tree, host_flags, switch_default
from test_d3d10_shader_fields_init import project
from test_d3d12_level_tile_kernel import LIBS
from test_d3d12_level_upload import build_fixture

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
FIXTURE = ROOT / 'tests/d3d12_tile_cached_fixture.c'


@unittest.skipUnless(local_tree('reference', 'mesa') and local_tree('accelerated-desktop-ad03', 'mesa-build'),
                     'pinned Mesa reference and host build not present')
class TileCached(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='tile-cached-')
        cls.out = project(Path(cls.tmp.name) / 'native')
        cls.mesa, cls.build = local_tree('reference', 'mesa'), local_tree('accelerated-desktop-ad03', 'mesa-build')
        cls.asahi = cls.out / 'src/gallium/drivers/asahi'

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def binary(self, name, edit=lambda s: s):
        pipe, blit = (self.asahi / 'agx_pipe.c').read_text(), (self.asahi / 'agx_blit.c').read_text()
        i = pipe.index('#include "agx_win32_asahi_level_upload.h"\n#define AGX_WIN32_TILE_CACHED_IMPLEMENTATION')
        j = pipe.index('\n}\n', pipe.index('\nagx_transfer_unmap(', i)) + 3
        unmap = pipe[i:j].replace('#include "agx_win32_tile_cached.h"', (WINSYS / 'agx_win32_tile_cached.h').read_text())
        k = blit.index('uint64_t\nAgxWin32AsahiLevelUploadBytes(')
        size = blit[k:blit.index('\n}\n', k) + 3]
        text = FIXTURE.read_text().replace('/* PROJECTED_BYTES */', size).replace('/* PROJECTED_UNMAP */', edit(unmap))
        src, exe = Path(self.tmp.name) / (name + '.c'), Path(self.tmp.name) / name
        src.write_text(text)
        r = subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-O1', '-Wall', '-Wno-unused-function',
                            '-fsanitize=address,undefined', *host_flags(self.build), '-I' + str(WINSYS),
                            '-I' + str(self.mesa / 'src'), '-I' + str(self.mesa / 'src/gallium/include'), str(src),
                            '-o', str(exe), *(str(self.build / p) for p in LIBS), '-L/opt/homebrew/opt/zstd/lib',
                            '-lzstd', '-lz', '-lpthread', '-lc++'], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr[-4000:])
        return exe

    def run_exe(self, exe, value, on):
        env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_')}
        if value is not None:
            env['APPLE_AGX_D3D12_TILE_CACHED'] = value
        return subprocess.run([str(exe), str(on)], capture_output=True, text=True, env=env, timeout=300)

    def test_levels_equal_ail_tile(self):
        exe = self.binary('tile')
        default = int(switch_default('drivers/apple-agx/mesa/winsys/agx_win32_tile_cached.h', 'APPLE_AGX_D3D12_TILE_CACHED'))
        for value, on in (('1', 1), ('0', 0), *((v, default) for v in (None, '', '11', '00', '2'))):
            with self.subTest(value=value):
                r = self.run_exe(exe, value, on)
                self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-3000:])
                self.assertIn('TILE_CACHED PASS', r.stdout)

    def test_planted_errors_fail(self):
        for name, old, new in (('layer', 'transfer->box.z + z, map, src,', 'transfer->box.z + z, map + 16, src,'),
                               ('partial', 'box->x || box->y ||', '0 ||')):
            with self.subTest(name=name):
                def edit(s):
                    self.assertEqual(s.count(old), 1)
                    s = s.replace(old, new)
                    if name == 'partial':
                        s = s.replace('(unsigned)box->width,\n', 'u_minify(rsrc->layout.width_px, level),\n')
                        s = s.replace('(unsigned)box->height);', 'u_minify(rsrc->layout.height_px, level));')
                    return s
                self.assertNotEqual(self.run_exe(self.binary('plant-' + name, edit), '1', 1).returncode, 0)

    def test_projected_pipe_unit_compiles(self):
        p = Path(self.tmp.name) / 'stub'
        p.mkdir(exist_ok=True)
        (p / 'xf86drm.h').write_text('#pragma once\nint drmSyncobjImportSyncFile(int, unsigned, int);\n')
        out, build, mesa = self.out, self.build, self.mesa
        includes = [p, out / 'src', out / 'include', out / 'include/drm-uapi', out / 'src/asahi/lib',
                    out / 'src/asahi/libagx', out / 'src/asahi/layout', out / 'src/asahi/compiler', self.asahi,
                    build / 'src/asahi', build / 'src/asahi/genxml', build / 'src/asahi/libagx', build / 'src/poly',
                    build / 'src/compiler/nir', mesa / 'src/gallium/auxiliary', mesa / 'src/gallium/include',
                    mesa / 'src/virtio/vdrm', WINSYS, ROOT / 'drivers/apple-agx/shared/include']
        r = subprocess.run(['clang', '-std=c11', '-DAPPLE_AGX_GPUVA_WINSYS', '-Wno-c23-extensions',
                            '-Werror=implicit-function-declaration', '-include', str(p / 'xf86drm.h'),
                            *['-I' + str(i) for i in includes], *host_flags(build), '-fsyntax-only',
                            str(self.asahi / 'agx_pipe.c')], capture_output=True, text=True)
        errors = [l for l in r.stderr.splitlines() if 'error:' in l]
        ours = [l for l in errors if 'tile_cached' in l.lower() or 'level_upload' in l or 'LevelUpload' in l]
        self.assertEqual(ours, [], r.stderr[-4000:])
        self.assertNotIn('fatal error', r.stderr)

    def test_owner_copy_reads_gapless_rows_with_identical_bytes(self):
        """The actual owner copy over the rc103 fixture (its mappable texture
        takes the CPU loop with pitch == row); planted: a shifted read fails
        only when the switch is on, so the branch is really taken."""
        def shifted(text):
            old = 'if (whole) memcpy(tmap, bmap, static_cast<size_t>(row) * rows);'
            self.assertEqual(text.count(old), 1)
            return text.replace(old, 'if (whole) memcpy(tmap, bmap, static_cast<size_t>(row) * rows - 16);')
        for name, edit, passes in (('owner', None, {'1': True, '0': True}),
                                   ('owner-plant', shifted, {'1': False, '0': True})):
            exe, err = build_fixture(self.tmp.name, name, owner_edit=edit)
            self.assertIsNone(err)
            for value, ok in passes.items():
                with self.subTest(name=name, value=value):
                    env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_')}
                    env['APPLE_AGX_D3D12_TILE_CACHED'] = value
                    r = subprocess.run([str(exe), 'on'], capture_output=True, text=True, env=env, timeout=120)
                    self.assertEqual(r.returncode == 0, ok, r.stdout + r.stderr[-3000:])


if __name__ == '__main__':
    unittest.main()
