"""EXP3286: the NIR passes of agx_shader_initialize run once per shader.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A shader created from a pass
record that is not the shader the passes give (other native code, other facts
for the draw), a key that misses a state the passes read, passes left out when
a variant must still be compiled, and a table that grows without a bound.

tests/pass_store_fixture.c includes the whole agx_state.c the Windows build
projects and calls its create functions; the compiler is the projected one.
"""
from pathlib import Path
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tests')]
import agx_shader_cost  # noqa: E402
from test_d3d10_shader_fields_init import project  # noqa: E402
from test_dxbc_to_nir import local_tree, host_flags, DXBC, HOST_LIBS, CXX_RUNTIME, BREW_LINK  # noqa: E402
from test_dxil_to_nir import DXIL, MESA_LIBS  # noqa: E402

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
FARM = ('asahi', 'gallium/include', 'gallium/auxiliary', 'gallium/drivers/asahi', 'virtio/vdrm', 'poly')


def source_farm(farm, *trees):
    """One src tree of links, the later tree's files in place of the earlier's:
    quoted includes of pinned files must find the projected headers."""
    for tree in trees:
        for top in FARM:
            for f in (tree / top).rglob('*'):
                if f.is_file():
                    link = farm / f.relative_to(tree)
                    link.parent.mkdir(parents=True, exist_ok=True)
                    link.unlink(missing_ok=True)
                    link.symlink_to(f)
    # the projection's field is for _WIN32 only
    device = farm / 'asahi/lib/agx_device.h'
    text = device.read_text()
    if text.count('#ifdef _WIN32\n   void *windows_private;') != 1:
        raise RuntimeError('agx_device.h: windows_private moved')
    device.unlink()
    device.write_text(text.replace('#ifdef _WIN32\n   void *windows_private;', '#if 1\n   void *windows_private;'))


def build(tmp):
    """The fixture's path, or None without the host trees."""
    mesa, tree = local_tree('reference', 'mesa'), local_tree('accelerated-desktop-ad03', 'mesa-build')
    spirv, archives = local_tree('reference', 'dxil-spirv'), local_tree('dxil-work', 'build-dxil-spirv')
    if not mesa or not tree or not spirv or not archives:
        return None
    out = project(tmp / 'out')
    if out is None:
        return None
    farm = tmp / 'farm'
    source_farm(farm, mesa / 'src', Path(out) / 'src')
    (farm / 'stub').mkdir()
    (farm / 'stub/xf86drm.h').write_text('')
    subs = ['gallium/drivers/asahi', 'gallium/include', 'gallium/auxiliary', 'asahi', 'asahi/lib', 'asahi/libagx',
            'asahi/layout', 'asahi/compiler', '', 'virtio/vdrm', 'poly', 'poly/cl']
    dirs = [farm / 'stub', *[farm / s for s in subs], WINSYS, ROOT / 'drivers/apple-agx/shared/include', DXBC, DXIL,
            mesa / 'src', mesa / 'include', mesa / 'include/drm-uapi', mesa / 'src/compiler/nir', spirv,
            *[tree / 'src' / s for s in ('asahi', 'asahi/lib', 'asahi/genxml', 'asahi/libagx', 'asahi/compiler',
                                         'gallium/drivers/asahi', 'poly/cl', 'poly', '')]]
    flags = ['-std=c11', '-O2', '-Wno-c23-extensions', '-Werror=implicit-function-declaration',
             *['-I' + str(d) for d in dirs], *host_flags(tree)]

    def run(*command):
        r = subprocess.run([str(c) for c in command], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(r.stderr[-6000:])
    run('clang++', '-std=c++17', '-c', '-I', spirv, DXIL / 'agx_dxil_checked.cpp', '-o', tmp / 'checked.o')
    common = ['-std=c11', *host_flags(tree), '-I', str(tree / 'src/asahi'), '-I', str(mesa / 'src/asahi'),
              '-I', str(mesa / 'src'), '-I', str(tree / 'src'), '-I', str(WINSYS)]
    compiler = agx_shader_cost.projected_compiler(tree, mesa, tmp, common)
    asahi = farm / 'gallium/drivers/asahi'
    objects = []
    for source in [ROOT / 'tests/pass_store_fixture.c', asahi / 'agx_nir_lower_bindings.c',
                   asahi / 'agx_nir_lower_sysvals.c', asahi / 'agx_disk_cache.c',
                   asahi / 'agx_nir_lower_point_size.c',
                   *[farm / 'asahi/lib' / n for n in LIB]]:
        objects.append(tmp / (source.stem + '.o'))
        run('clang', *flags, '-c', source, '-o', objects[-1])
    dlibs = sorted(archives.glob('*.a'))
    # what only a draw or a real device calls stays unresolved: a call to it stops the fixture
    run('clang', *objects, *compiler, '-std=c11', *flags, DXIL / 'agx_dxil_to_nir.c', DXIL / 'agx_dxil_program.c',
        DXBC / 'dxbc_to_nir.c', DXBC / 'dxbc_parse.c', DXBC / 'dxbc_minmax.c', tmp / 'checked.o',
        ROOT / 'tests/agx_test_qsort.c', '-o', tmp / 'fixture', *[tree / p for p in MESA_LIBS],
        tree / 'src/poly/nir/liblibpoly_nir.a', *[tree / p for p in MESA_LIBS], *dlibs, *dlibs,
        '-Wl,-undefined,dynamic_lookup', '-Wl,-no_fixup_chains', '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz',
        '-lpthread', *HOST_LIBS, CXX_RUNTIME, *BREW_LINK, '-lSPIRV-Tools-shared')
    return tmp / 'fixture'


LIB = ('agx_nir_lower_vbo.c', 'agx_nir_lower_msaa.c', 'agx_nir_lower_sample_intrinsics.c', 'agx_nir_lower_tilebuffer.c',
       'agx_nir_lower_uvs.c', 'agx_nir_prolog_epilog.c', 'agx_tilebuffer.c', 'agx_linker.c')


class PassStore(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='pass-store-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.fixture = build(Path(cls.tmp.name))
        if cls.fixture is None:
            raise unittest.SkipTest('host Mesa, dxil-spirv or projection inputs not available')
        cls.state = (Path(cls.tmp.name) / 'out/src/gallium/drivers/asahi/agx_state.c').read_text()

    def run_fixture(self, *args, **env):
        r = subprocess.run([str(self.fixture), *map(str, args)], capture_output=True, text=True,
                           env={**os.environ, **env})
        self.assertEqual(r.returncode, 0, r.stdout[-600:] + r.stderr[-600:])
        return r.stdout

    def digests(self, programs, **env):
        """{program: digest}; the fixture itself compares a creation with the
        passes, one from the record and one whose variants are compiled late"""
        found = {}
        for i in range(0, len(programs), 25):
            for line in self.run_fixture(*programs[i:i + 25], **env).splitlines():
                words = line.split()
                if len(words) == 6 and words[3] == 'TIME':
                    found[words[0]] = words[2]
        return found

    def same_with_and_without(self, programs, least):
        on = self.digests(programs)
        off = self.digests(programs, APPLE_AGX_D3D12_PASS_CACHE='0')
        self.assertGreaterEqual(len(on), least)
        self.assertEqual(on, off)

    def test_programs_of_every_stage(self):
        programs = list({p.read_bytes(): p for p in sorted((ROOT / 'tests').rglob('*.dxil'))}.values())
        self.same_with_and_without(programs, 60)

    def test_captured_programs(self):
        capture = local_tree('experiments', 'EXP2070-shader-capture', 'evidence', 'EXP2070', 'capture')
        if not capture:
            self.skipTest('captured programs not available')
        views = {}
        for name in ('l1_root_views', 'pixel_root_views'):
            views.update(json.loads((ROOT / f'tests/data/{name}.json').read_text())['root_views'])
        files = sorted(capture.glob('*.bin'))[::6]
        self.same_with_and_without([f'{p},{views[p.name]}' if p.name in views else p for p in files], 40)

    def test_key_and_bound(self):
        """Each state the passes read besides the NIR makes another record;
        the table evicts the least recently used and never grows."""
        pixel = ROOT / 'tests/fixtures/dxil/conv-probe/ps_tex.dxil'
        self.assertIn('KEYS OK', self.run_fixture('--keys', pixel))

    def test_the_passes_read_nothing_the_key_misses(self):
        """A new input of the passes must come into agx_win32_pass_key first."""
        a = self.state.index('\nagx_win32_shader_passes(')
        passes = re.sub(r'/\*.*?\*/', '', self.state[a:self.state.index('\n}\n', a)], flags=re.S)
        reads = re.findall(r'\bdev\b(->\w+)?', passes)
        self.assertEqual(sorted(reads), ['', '', '->debug', '->windows_private'])  # the parameter, agx_win32_soft_faults
        self.assertIn('agx_win32_soft_faults(dev)', passes)
        self.assertEqual(set(re.findall(r'windows_bindful->(\w+)', passes)), {'D3dCrawlBindful'})
        fields = set(re.findall(r'\bso->(\w+)', passes))
        self.assertEqual(fields, {'uses_bindless_samplers', 'info', 'type', 'serialized_nir', 'nir_blake3',
                                  'has_xfb_info', 'xfb_strides'})  # all in the record, the NIR aside
        self.assertNotRegex(passes, r'\bctx\b|\bscreen\b|getenv')
        # each fact goes into the record and comes back from it
        b = self.state.index('\nagx_shader_initialize(')
        create = self.state[b:self.state.index('\n}\n', b)]
        for field in fields - {'serialized_nir'}:
            with self.subTest(field=field):
                self.assertEqual(len(re.findall(r'\brecord\.' + field + r'\b', create.replace('sizeof(record.', ''))), 2)


if __name__ == '__main__':
    unittest.main()
