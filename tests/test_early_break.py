"""EARLY-BREAK (default on, APPLE_AGX_EARLY_BREAK=0 off): a loop is left at the test that decides it, not behind the nest of tests.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: random loops with nests of early-out tests are run by a small NIR interpreter before and after the pass
  (64 invocations, trace of all stores). Caught: a break for the wrong invocations, a store that is lost or repeated,
  a wrong value behind the loop, a NaN that answers the opposite comparison differently;
- the pass acts although something behind the nest must still run (a store, a subgroup operation), or its result is
  read after the loop, or the side that leaves is not empty;
- any value but exactly "0" switches it off, or a captured kernel changes with the switch off;
- a captured kernel gets longer, needs more registers or waits, loses threads or spills; or the traversal loses the gain.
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

NAME = 'APPLE_AGX_EARLY_BREAK'
SCRIPTS = 'drivers/apple-agx/mesa/scripts'
# the package defaults before EXP3260 (planet passes and SHARED-NARROW off), not the pre-promotion standing of clean_env
DEFAULTS = {'APPLE_AGX_SCHED_ROW': None, 'APPLE_AGX_LAYER_LICM': None, **dict.fromkeys(WAIT_JUMP_KILL),
            **dict.fromkeys(REGISTER_KILL), **PLANET_KILL, **INDEX_KILL}
MOVED = {'plain', 'then-side'}
KEPT = {'false-stays', 'store-behind', 'side-not-empty', 'sum-used-after', 'ballot-behind'}
# fault: (text of the pass, its replacement)
FAULTS = {
    'wrong side breaks': ('nir_def *cond = side ? nif->condition.ssa : nir_inot(&b, nif->condition.ssa);',
                          'nir_def *cond = nif->condition.ssa;'),
    'NaN not kept': ('alu->fp_math_ctrl |= nir_fp_preserve_nan;', ';'),
    'break not proven': ('8, &leaves) || !leaves)', '8, &leaves))'),
    'store behind the nest ignored': ('''          instr->type != nir_instr_type_load_const && instr->type != nir_instr_type_undef)
         return false;
   }

   for (unsigned side''', '''          instr->type != nir_instr_type_load_const && instr->type != nir_instr_type_undef)
         continue;
   }

   for (unsigned side'''),
}


class EarlyBreak(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='early-break-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = cls.build('real')
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    @classmethod
    def build(cls, name, fault=None):
        out = Path(cls.tmp.name) / name
        out.mkdir()
        tool = load(ROOT / 'tools/agx_shader_cost.py', 'eb_shader_cost')
        if fault:
            old, new = fault
            root = out / 'root'
            shutil.copytree(ROOT / SCRIPTS, root / SCRIPTS)
            (root / SCRIPTS).parent.joinpath('winsys').symlink_to(ROOT / 'drivers/apple-agx/mesa/winsys')
            script = root / SCRIPTS / 'native-asahi-latency-schedule.py'
            text = script.read_text()
            assert text.count(old) == 1, (name, text.count(old))
            script.write_text(text.replace(old, new))
            tool.ROOT = root
        return tool.build(out)

    def selftest(self, binary, value):
        run = subprocess.run([str(binary), '--selftest-early-break'], env=clean_env(**{**DEFAULTS, NAME: value}),
                             capture_output=True, text=True, timeout=300)
        rows = [l.split() for l in run.stdout.splitlines()]
        cases = {r[1]: (r[2], r[3]) for r in rows if r[0] == 'EARLYCASE'}
        last = [r for r in rows if r[:2] == ['EARLYBREAK', 'seeds']]
        return run.returncode, cases, dict(zip(last[0][1::2], map(int, last[0][2::2]))) if last else {}

    def test_stores_do_not_change(self):
        code, cases, seeds = self.selftest(self.binary, '1')
        self.assertEqual(code, 0)
        self.assertEqual(cases, {**dict.fromkeys(MOVED, ('moved', 'same')), **dict.fromkeys(KEPT, ('kept', 'same'))})
        self.assertGreater(seeds['changed'], 500)
        self.assertEqual((seeds['wrong'], seeds['before-algebraic']), (0, 0))

    def test_only_exactly_zero_disables_the_pass(self):
        code, cases, seeds = self.selftest(self.binary, '0')
        self.assertEqual((code, seeds['changed'], seeds['wrong']), (0, 0, 0))
        self.assertEqual(cases, dict.fromkeys(MOVED | KEPT, ('kept', 'same')))
        on = self.selftest(self.binary, '1')
        for value in (None, '', '2', '00', '0 ', 'false'):
            with self.subTest(value=value):
                self.assertEqual(self.selftest(self.binary, value), on)

    def test_planted_faults_are_seen(self):
        for name, fault in FAULTS.items():
            with self.subTest(fault=name):
                code, cases, seeds = self.selftest(self.build(name.replace(' ', '-'), fault), '1')
                self.assertTrue(code or seeds['wrong'] or 'WRONG' in {c[1] for c in cases.values()})

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)

        # the compiler without the call of the pass
        without = self.build('without', ('   NIR_PASS(_, nir, agx_win32_early_break);\n', ''))

        def row(name):
            out = []
            for binary, value in ((without, None), (self.binary, '0'), (self.binary, None)):
                text = subprocess.run([str(binary), str(CAPS / name), '--production', '--soft-fault-loads',
                                       '--print-selected', f'--root-views={views[name]}'], capture_output=True,
                                      env=clean_env(**{**DEFAULTS, NAME: value}), text=True, timeout=300, check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                out.append({'fnv': get('binary-fnv'), 'waits': len(re.findall(r'^\s*[0-9a-f]+:\s+3800\s+wait', text, re.M)),
                            **{k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return name.split('-')[0], *out
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual([n for n, none, off, _ in rows if none != off], [])
        changed = {n: (off, on) for n, off, _, on in rows if off['fnv'] != on['fnv']}
        for name, (off, on) in changed.items():
            with self.subTest(capture=name):
                self.assertLess(on['instrs'], off['instrs'])
                self.assertGreaterEqual(on['threads'], off['threads'])
                for k in ('gprs', 'waits', 'spills', 'fills', 'scratch'):
                    self.assertLessEqual(on[k], off[k])
        off, on = changed['97ae4b027aa43c6c']
        self.assertEqual((off['instrs'], on['instrs']), (1084, 1052))


if __name__ == '__main__':
    unittest.main()
