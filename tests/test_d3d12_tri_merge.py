"""TRI-MERGE (APPLE_AGX_D3D12_TRI_MERGE; mesa/winsys/agx_win32_tri_merge.h,
mesa/scripts/native-asahi-tri-merge.py, TRI_MERGE in native-asahi-latency-schedule.py).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With the switch off (unset or anything but exactly "1") a linked pixel
  program must be the pinned Asahi one, code and FRAGMENT_CONTROL word.
- With it on, only the triangle-merging bit may change, and only for one-sample
  programs whose single reason is automatic LOD. Clearing it for explicit derivatives, quad or wave operations,
  memory writes, sample shading, MSAA, discard or depth output would change
  results that the application can see.
- quad_vote is quad_ballot_agx by the time the compiler decides, which has no
  quad semantic in NIR: the mark must still refuse it.
- The invocation counter must stay no reason for the bit: GravityMark counts, so
  a prolog that sets it would silently make the switch a no-op there.
The real compiler, prolog, epilog and agx_linker.c run on the host.
"""
import os
from pathlib import Path
import importlib.util
import re
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, local_tree, project
from test_d3d12_owner_allocation_failure import function

MESA_DIR = ROOT / 'drivers/apple-agx/mesa'
WINSYS = MESA_DIR / 'winsys'
BIT = 1 << 26
NOT_SET, CLEARED, MAIN, PART, SAMPLES, MASK = range(6)
LIB_OBJECTS = ('agx_nir_lower_msaa', 'agx_nir_lower_tilebuffer', 'agx_nir_lower_uvs', 'agx_nir_lower_vbo',
               'agx_nir_prolog_epilog', 'agx_tilebuffer')

PLANET = local_tree('experiments', 'EXP2138-nullps', 'evidence', 'EXP2139-capture', 'capture', '428487dae22a5191-s4-r0.bin')

# (shader, samples, counter, parts) -> outcome with the switch on
CASES = {
    ('plain', 1, 0, 0): NOT_SET, ('level', 1, 0, 0): NOT_SET,
    ('gather', 1, 0, 0): NOT_SET, ('discard-plain', 1, 0, 0): NOT_SET,
    ('tex', 1, 0, 0): CLEARED, ('bias', 1, 0, 0): CLEARED,
    ('tex-bias-level', 1, 0, 0): CLEARED,
    ('query', 1, 0, 0): MAIN, ('tex-query', 1, 0, 0): MAIN,
    ('ddx', 1, 0, 0): MAIN, ('tex-ddx', 1, 0, 0): MAIN, ('tex-ddy_fine', 1, 0, 0): MAIN,
    ('tex-swap', 1, 0, 0): MAIN, ('tex-vote', 1, 0, 0): MAIN, ('tex-wave', 1, 0, 0): MAIN,
    ('tex-write', 1, 0, 0): MAIN, ('write', 1, 0, 0): MAIN,
    ('tex-fullquads', 1, 0, 0): MAIN, ('tex-quadderiv', 1, 0, 0): MAIN,
    ('tex-persample', 4, 0, 0): MAIN, ('tex-persample', 1, 0, 0): MAIN,
    ('tex', 2, 0, 0): SAMPLES, ('tex', 4, 0, 0): SAMPLES,
    ('tex-discard', 1, 0, 0): MASK, ('tex-depth', 1, 0, 0): MASK,
    ('tex', 1, 0, 1): MASK, ('tex', 1, 0, 2): MASK,
    # the invocation counter
    ('plain', 1, 1, 0): NOT_SET, ('tex', 1, 1, 0): CLEARED,
    ('tex', 4, 1, 0): SAMPLES, ('tex-ddx', 1, 1, 0): MAIN, ('tex-write', 1, 1, 0): MAIN,
    ('tex-discard', 1, 1, 0): MASK, ('plain', 1, 1, 1): NOT_SET,
}


def build(directory, pinned=False, edit=None):
    """The fixture against the projected compiler (pinned: the host build's own); edit(name, text) plants faults."""
    from test_dxbc_to_nir import host_flags, CXX_RUNTIME, BREW_LINK, HOST_LIBS
    from test_dxil_to_nir import MESA_LIBS
    build_tree, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
    objects = build_tree and [build_tree / f'src/asahi/lib/libasahi_lib.a.p/{n}.c.o' for n in LIB_OBJECTS]
    if not mesa or not build_tree or not all(o.exists() for o in objects):
        return None
    edit = edit or (lambda name, text: text)
    (directory / 'stub').mkdir(parents=True, exist_ok=True)
    (directory / 'stub/xf86drm.h').write_text('')
    (directory / 'agx_win32_tri_merge.h').write_text(
        edit('agx_win32_tri_merge.h', (WINSYS / 'agx_win32_tri_merge.h').read_text()))
    dirs = [directory, directory / 'stub'] + [mesa / d for d in (
        'src/asahi', 'src/asahi/lib', 'src/asahi/libagx', 'src/asahi/layout', 'src/asahi/compiler', 'src/compiler/nir',
        'src', 'include', 'include/drm-uapi', 'src/gallium/include', 'src/virtio/vdrm')] + [build_tree / d for d in (
            'src/asahi', 'src/asahi/lib', 'src/asahi/genxml', 'src/asahi/libagx', 'src/asahi/compiler', 'src/compiler/nir',
            'src')]
    flags = ['-std=gnu11', '-Wno-c23-extensions', *host_flags(build_tree), *['-I' + str(d) for d in dirs]]
    units = [ROOT / 'tests/d3d12_tri_merge_fixture.c', mesa / 'src/asahi/lib/agx_linker.c']
    if not pinned:
        spec = importlib.util.spec_from_file_location('tri_merge_compiler', MESA_DIR / 'scripts/native-asahi-latency-schedule.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        for path, transform in module.FILES.items():
            source = directory / Path(path).name
            source.write_text(edit(source.name, transform((mesa / path).read_text())))
            if source.suffix == '.c':
                units.append(source)
    compiled = []
    for unit in units:
        obj = directory / (unit.stem + '.o')
        r = subprocess.run(['clang', *flags, '-c', str(unit), '-o', str(obj)], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f'{unit.name}: ' + r.stderr[-3000:])
        compiled.append(str(obj))
    libs = [str(build_tree / p) for p in MESA_LIBS if 'libvtn' not in p] + [str(build_tree / 'src/poly/nir/liblibpoly_nir.a')]
    exe = directory / 'fixture'
    r = subprocess.run(['clang', *compiled, *map(str, objects), *libs, *libs, '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz',
                        '-lpthread', *HOST_LIBS, CXX_RUNTIME, *BREW_LINK, '-o', str(exe)], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError('link: ' + r.stderr[-4000:])
    return exe


def cases(exe, keys):
    env = {k: v for k, v in os.environ.items() if not k.startswith(('APPLE_AGX_', 'AGX_MESA_DEBUG'))}
    r = subprocess.run([str(exe), *[str(v) for key in keys for v in key]], capture_output=True, text=True, env=env)
    if r.returncode:
        raise RuntimeError(r.stdout[-500:] + r.stderr[-3000:])
    out = {}
    lines = [l.split() for l in r.stdout.splitlines() if l.startswith('CASE ')]
    assert len(lines) == len(keys)
    for key, w in zip(keys, lines):
        assert w[1] == key[0]
        out[key] = dict(main=int(w[7]), mark=int(w[9]), prolog=int(w[11]), epilog=int(w[13]), mask=int(w[15]), code=w[17],
                        off=int(w[19], 16), on=int(w[21], 16), outcome=int(w[22]))
    return out


def wrong(results):
    """The cases whose outcome or word is not the intended one"""
    bad = set()
    for key, r in results.items():
        want = CASES[key]
        word = r['off'] & ~BIT if want == CLEARED else r['off']
        if r['outcome'] != want or r['on'] != word or bool(r['off'] & BIT) != (want != NOT_SET):
            bad.add(key)
    return bad


class Linked(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='tri-merge-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(Path(cls.tmp.name) / 'projected')
        if not cls.exe:
            raise unittest.SkipTest('host Mesa trees not available')
        cls.results = cases(cls.exe, list(CASES))

    def test_only_exactly_one_switches_on(self):
        for value, mode in ((None, 0), ('', 0), ('0', 0), ('1', 1), ('2', 0), ('3', 0), ('11', 0), ('1 ', 0), (' 1', 0),
                            ('on', 0), ('true', 0)):
            env = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_D3D12_TRI_MERGE'}
            if value is not None:
                env['APPLE_AGX_D3D12_TRI_MERGE'] = value
            with self.subTest(value=value):
                r = subprocess.run([str(self.exe), 'mode'], env=env, capture_output=True, text=True, check=True)
                self.assertEqual(int(r.stdout), mode)

    def test_off_is_the_pinned_compiler_and_linker(self):
        pinned = cases(build(Path(self.tmp.name) / 'pinned', pinned=True), list(CASES))
        for key in CASES:
            with self.subTest(case=key):
                for field in ('main', 'prolog', 'epilog', 'mask', 'off'):
                    self.assertEqual(self.results[key][field], pinned[key][field], field)

    def test_the_mark_changes_no_code(self):
        def unmarked(name, text):
            return text.replace('agx_win32_tri_merge_auto_lod_only(nir) ?', 'false ?') if name == 'agx_compile.c' else text
        plain = cases(build(Path(self.tmp.name) / 'unmarked', edit=unmarked), list(CASES))
        self.assertFalse(any(r['mark'] for r in plain.values()))
        self.assertTrue(any(r['mark'] for r in self.results.values()))
        self.assertEqual({k: r['code'] for k, r in plain.items()}, {k: r['code'] for k, r in self.results.items()})

    def test_exactly_the_intended_programs_are_cleared(self):
        for key, r in self.results.items():
            with self.subTest(case=key):
                self.assertNotIn(key, wrong({key: r}), r)

    def test_the_invocation_counter_never_asks_for_the_bit(self):
        for key, r in self.results.items():
            with self.subTest(case=key):
                self.assertEqual((r['prolog'], r['epilog']), (0, 0))
        for name in ('plain', 'tex'):
            on, off = self.results[(name, 1, 1, 0)], self.results[(name, 1, 0, 0)]
            self.assertNotEqual(on['code'], off['code'], 'the counter is in the program')
            self.assertEqual((on['off'], on['on']), (off['off'], off['on']))

    def test_planted_faults_are_caught(self):
        def swap(name, old, new):
            def edit(n, text):
                if n != name:
                    return text
                self.assertEqual(text.count(old), 1, old)
                return text.replace(old, new)
            return edit
        compiler, header = 'agx_compile.c', 'agx_win32_tri_merge.h'
        faults = {
            'quad ballot': (swap(compiler, 'intr->intrinsic == nir_intrinsic_quad_ballot_agx)', 'false)'),
                            {('tex-vote', 1, 0, 0)}),
            'lod query': (swap(compiler, 'if (tex->op != nir_texop_tex && tex->op != nir_texop_txb)', 'if (false)'),
                          {('query', 1, 0, 0), ('tex-query', 1, 0, 0)}),
            'samples': (swap(header, 'if (nr_samples > 1)', 'if (false)'),
                        {('tex', 2, 0, 0), ('tex', 4, 0, 0), ('tex', 4, 1, 0)}),
            'sample mask': (swap(header, 'if (main->writes_sample_mask ||', 'if (false && main->writes_sample_mask ||'),
                            {('tex-discard', 1, 0, 0), ('tex-discard', 1, 1, 0)}),
            'memory write': (swap(compiler, """       nir->info.uses_wide_subgroup_intrinsics || nir->info.writes_memory ||
       nir->info.fs.uses_sample_shading""", '       nir->info.fs.uses_sample_shading'),
                     {('tex-write', 1, 0, 0), ('tex-write', 1, 1, 0)}),
        }
        for name, (edit, expected) in faults.items():
            with self.subTest(fault=name):
                exe = build(Path(self.tmp.name) / 'fault', edit=edit)
                self.assertEqual(wrong(cases(exe, list(CASES))), expected)


@unittest.skipUnless(PLANET, 'EXP2139 capture not available')
class Planet(unittest.TestCase):
    def test_the_gravitymark_planet_is_an_auto_lod_only_shader(self):
        """The switch is for this shader: a new derivative or query in its lowering would make it a no-op there."""
        spec = importlib.util.spec_from_file_location('tri_merge_shader_cost', ROOT / 'tools/agx_shader_cost.py')
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        with tempfile.TemporaryDirectory(prefix='tri-merge-planet-') as tmp:
            exe = tool.build(Path(tmp))
            if not exe:
                self.skipTest('host Mesa / dxil-spirv trees not available')
            run = subprocess.run([str(exe), str(PLANET), '--fs-backend', '--print-tri-merge'], capture_output=True, text=True,
                                 timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        self.assertIn('TRIMERGE bit 1 auto-lod-only 1 sample-mask 0\n', run.stdout)


class Projection(unittest.TestCase):
    def test_compiler_and_winsys_share_the_mark(self):
        value = re.compile(r'#define AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY (\w+)')
        script = (MESA_DIR / 'scripts/native-asahi-latency-schedule.py').read_text()
        self.assertEqual(value.findall(script), value.findall((WINSYS / 'agx_win32_tri_merge.h').read_text()))

    def test_state_changes_only_behind_the_switch(self):
        with tempfile.TemporaryDirectory(prefix='tri-merge-state-') as tmp:
            out = project(Path(tmp) / 'native')
            if out is None:
                self.skipTest('reference Mesa tree not available')
            state = (out / 'src/gallium/drivers/asahi/agx_state.c').read_text()
            linker = (out / 'src/asahi/lib/agx_linker.c').read_text()
        self.assertNotIn('tri_merge', linker)
        link = function(state, 'static struct agx_linked_shader *\nasahi_fast_link(')
        self.assertLess(link.index('if (!linked->bo)'), link.index('agx_win32_tri_merge_link('))
        self.assertLess(link.index('agx_win32_tri_merge_link('), link.index('_mesa_hash_table_insert('))
        self.assertIn('if (so->type == MESA_SHADER_FRAGMENT && agx_win32_tri_merge_mode())', link)
        self.assertIn('cfg.disable_tri_merging = is_lines || is_points;', state)
        self.assertIn('cfg.disable_tri_merging =\n            agx_win32_tri_merge_mode() && (is_lines || is_points);', state)
        self.assertIn('IS_DIRTY(RS) ||\n                            (agx_win32_tri_merge_mode() && IS_DIRTY(PRIM)),', state)
        self.assertEqual(state.count('agx_win32_tri_merge_mode()'), 3)

    def test_receipt_row_fits_and_matches_the_outcomes(self):
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        body = function(owner, 'static void owner_tri_merge(')
        header = (WINSYS / 'agx_win32_tri_merge.h').read_text()
        outcomes = re.search(r'enum agx_win32_tri_merge_outcome \{(.*?)\};', header, re.S).group(1)
        self.assertEqual(len(re.findall(r'AGX_WIN32_TRI_MERGE_(?!OUTCOMES)\w+,', outcomes)), 6)
        self.assertIn('OUTCOMES = 6', body)
        self.assertIn('UINT words[14]', body)
        self.assertIn('"measure-d3d12-tri-merge", S_OK, words, ARRAYSIZE(words)', body)
        self.assertIn('AgxWin32TriMergeHook = AdmissionUmdMeasureEnabled() ? owner_tri_merge : NULL;', owner)


if __name__ == '__main__':
    unittest.main()
