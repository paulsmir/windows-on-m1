"""PARTIAL-UNROLL and NEG-PRODUCT (default on, APPLE_AGX_PARTIAL_UNROLL=0 and APPLE_AGX_NEG_PRODUCT=0 off): several steps
of a counted loop per trip, so that their texture reads are in flight together; a negated product without a move.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: random counted loops (integer and float counters, values that swap places, code before and behind the exit
  test, readers behind the loop) and random float arithmetic are run by a small NIR interpreter before and after the pass
  (64 invocations, trace of all stores). Caught: a step too many or too few, a value of the wrong step, a wrong exit;
- the pass acts on a loop whose trips are not known, that has a second exit, writes memory, or reads at a place that an
  earlier read decided;
- any value but exactly "1" switches a pass on, or a captured shader changes with the switches off;
- a kept result needs more registers, spills or scratch or loses threads, or the planet shader loses the gain.
The planted faults show that the interpreter sees such errors.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import shutil
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, INDEX_KILL, PLANET_KILL, REGISTER_KILL, ROOT_VIEWS, WAIT_JUMP_KILL, clean_env
from test_dxbc_to_nir import local_tree

UNROLL, NEG = 'APPLE_AGX_PARTIAL_UNROLL', 'APPLE_AGX_NEG_PRODUCT'
SCRIPTS = 'drivers/apple-agx/mesa/scripts'
PIXEL = local_tree('experiments', 'EXP2138-nullps', 'evidence', 'EXP2139-capture', 'capture')
# the root views of the driver's receipts for these shaders
PIXEL_VIEWS = ROOT / 'tests/data/pixel_root_views.json'
PLANET = '428487dae22a5191'
# the package defaults before EXP3260 (planet passes and SHARED-NARROW off), not the pre-promotion standing of clean_env
DEFAULTS = {'APPLE_AGX_SCHED_ROW': None, 'APPLE_AGX_LAYER_LICM': None, **dict.fromkeys(WAIT_JUMP_KILL),
            **dict.fromkeys(REGISTER_KILL), **PLANET_KILL, **INDEX_KILL}
MOVED = {'float-24', 'int-8'}
KEPT = {'trips-25', 'open-bound', 'read-of-read', 'store', 'no-read', 'two-exits', 'denormal-counter'}
# fault: (text of the pass, its replacement)
UNROLL_FAULTS = {
    'trips not a multiple': ('trips % copies || trips == copies', 'trips == copies'),
    'one trip too many': ('         return trip;\n', '         return trip + 1;\n'),
    'value of the first step': ('agx_win32_copy_of(before, back)', 'agx_win32_copy_of(before, &(*phi)->def)'),
    'readers keep the first step': ('nir_src_rewrite(*use, agx_win32_copy_of(now, (*use)->ssa));', '(void)use;'),
    'new counter stops late': ('agx_win32_new_counter(&l, trips / copies)', 'agx_win32_new_counter(&l, trips / copies + 1)'),
    'store ignored': ('ok &= nir_intrinsic_can_reorder(nir_instr_as_intrinsic(instr));', ''),
}
NEG_FAULTS = {
    'product read twice': ('!list_is_singular(&product.def->uses) ||', ''),
    'both factors': ('nir_alu_src_rewrite_scalar(&mul->src[i], nir_get_scalar(factor, 0));',
                     'nir_alu_src_rewrite_scalar(&mul->src[0], nir_get_scalar(factor, 0)); '
                     'nir_alu_src_rewrite_scalar(&mul->src[1], nir_get_scalar(factor, 0));'),
}


class PlanetPasses(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='partial-unroll-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = cls.build('real')
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    @classmethod
    def build(cls, name, *faults):
        out = Path(cls.tmp.name) / name.replace(' ', '-')
        out.mkdir()
        tool = load(ROOT / 'tools/agx_shader_cost.py', 'pu_shader_cost')
        if faults:
            root = out / 'root'
            shutil.copytree(ROOT / SCRIPTS, root / SCRIPTS)
            (root / SCRIPTS).parent.joinpath('winsys').symlink_to(ROOT / 'drivers/apple-agx/mesa/winsys')
            script = root / SCRIPTS / 'native-asahi-latency-schedule.py'
            text = script.read_text()
            for old, new in faults:
                assert text.count(old) == 1, (name, text.count(old))
                text = text.replace(old, new)
            script.write_text(text)
            tool.ROOT = root
        return tool.build(out)

    def selftest(self, binary, which, value):
        switch = {'partial-unroll': UNROLL, 'neg-product': NEG}[which]
        run = subprocess.run([str(binary), f'--selftest-{which}'], env=clean_env(**{**DEFAULTS, switch: value}),
                             capture_output=True, text=True, timeout=300)
        rows = [l.split() for l in run.stdout.splitlines()]
        cases = {r[1]: (r[2], r[3]) for r in rows if r[0] == 'UNROLLCASE'}
        last = [r for r in rows if r[1] == 'seeds']
        return run.returncode, cases, dict(zip(last[0][1::2], map(int, last[0][2::2]))) if last else {}

    def test_unrolled_loops_store_the_same(self):
        code, cases, seeds = self.selftest(self.binary, 'partial-unroll', '1')
        self.assertEqual((code, seeds['wrong']), (0, 0))
        self.assertEqual(cases, {**dict.fromkeys(MOVED, ('moved', 'same')), **dict.fromkeys(KEPT, ('kept', 'same'))})
        self.assertGreater(seeds['changed'], 1000)

    def test_negated_products_store_the_same(self):
        code, _, seeds = self.selftest(self.binary, 'neg-product', '1')
        self.assertEqual((code, seeds['wrong']), (0, 0))
        self.assertGreater(seeds['changed'], 1000)

    def test_only_exactly_zero_switches_off(self):
        for which in ('partial-unroll', 'neg-product'):
            code, _, seeds = self.selftest(self.binary, which, '0')
            self.assertEqual((code, seeds['changed'], seeds['wrong']), (0, 0, 0))
            on = self.selftest(self.binary, which, '1')
            for value in (None, '', '2', '00', '0 ', 'false'):
                with self.subTest(which=which, value=value):
                    self.assertEqual(self.selftest(self.binary, which, value), on)

    def test_planted_faults_are_seen(self):
        for which, faults in (('partial-unroll', UNROLL_FAULTS), ('neg-product', NEG_FAULTS)):
            for name, fault in faults.items():
                with self.subTest(fault=name):
                    code, cases, seeds = self.selftest(self.build(name, fault), which, '1')
                    expected = {**dict.fromkeys(MOVED, ('moved', 'same')), **dict.fromkeys(KEPT, ('kept', 'same'))}
                    self.assertTrue(code or seeds['wrong'] or (cases and cases != expected))

    @unittest.skipUnless(PIXEL and ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_shaders(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        shaders = [(CAPS / n, views[n]) for n in sorted(views) if (CAPS / n).exists()]
        self.assertEqual(len(shaders), 82)
        views = json.loads(PIXEL_VIEWS.read_text())['root_views']
        pixel = sorted(PIXEL.glob('*-s4-r0.bin'))
        self.assertEqual(len(pixel), 31)
        shaders += [(p, views[p.name]) for p in pixel]
        # the compiler without the calls of the passes
        without = self.build('without', ('''   NIR_PASS(partial_unroll, nir, agx_win32_partial_unroll, agx_win32_unroll_copies);
''', ''), ('   NIR_PASS(_, nir, agx_win32_neg_product);\n', ''))

        def row(shader):
            path, view = shader
            out = []
            for binary, words in ((without, {}), (self.binary, {}), (self.binary, {UNROLL: '1'}), (self.binary, {NEG: '1'})):
                text = subprocess.run([str(binary), str(path), '--production', '--soft-fault-loads', f'--root-views={view}'],
                                      capture_output=True, env=clean_env(**{**DEFAULTS, **words}), text=True, timeout=300,
                                      check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                out.append({'fnv': get('binary-fnv'),
                            **{k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return path.name.split('-')[0], *out
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, shaders))
        self.assertEqual([n for n, none, off, *_ in rows if none != off], [])
        for name, _, off, unrolled, neg in rows:
            for which, on in ((UNROLL, unrolled), (NEG, neg)):
                if on['fnv'] == off['fnv']:
                    continue
                with self.subTest(capture=name, switch=which):
                    self.assertGreaterEqual(on['threads'], off['threads'])
                    for k in ('spills', 'fills', 'scratch') + (('gprs',) if which == UNROLL else ()):
                        self.assertLessEqual(on[k], off[k], k)
        _, _, off, unrolled, neg = next(r for r in rows if r[0] == PLANET)
        self.assertNotEqual(unrolled['fnv'], off['fnv'])
        self.assertLess(neg['instrs'], off['instrs'])


if __name__ == '__main__':
    unittest.main()
