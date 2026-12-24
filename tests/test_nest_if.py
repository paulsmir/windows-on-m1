"""NEST-IF (APPLE_AGX_NEST_IF=1 on, 0 off): an if behind an early-out test goes inside the test that settles it.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: random programs with nests of tests and ifs behind them are run by a small NIR interpreter before and after
  the pass (64 invocations, trace of all stores). Caught: an if that runs for the wrong invocations, a value from the wrong
  side behind it, a store that is lost, repeated or reordered, a NaN that answers the opposite comparison differently;
- the pass acts although there is something to do between the two ifs or on the side that is not taken;
- a wrong final program: whole workgroups of 97efffb3 and b1db88bf are run from the final bytes (tools/agx_group_run.py);
- "1" or "0" is not obeyed, or an unset or other word is not the default the source declares; or a captured kernel
  changes with the switch off;
- a captured kernel gets longer, needs more registers, waits or spills, or loses threads, also beside SHARED-INDEX.
Each planted fault removes one condition or one step and must be seen.
"""
from concurrent.futures import ThreadPoolExecutor
import json
import re
import subprocess
import sys
import unittest

import test_early_break
import test_shared_index
from test_d3d12_shared_load_cse import CAPS, ROOT_VIEWS, clean_env
from test_dxbc_to_nir import switch_default
from test_shared_index import ALL_ON, SCRIPT
from test_tg_narrow_variants import PATHS

NAME = 'APPLE_AGX_NEST_IF'
CASES = {'plain': 1, 'then-side': 1, 'runs-on-empty': 0, 'store-between': 0, 'side-not-empty': 0, 'else-not-empty': 0,
         'read-behind': 1, 'sum-read-behind': 0, 'ballot-between': 0,
         'work-in-else': 0}
# fault: (text of the pass, its replacement)
FAULTS = {
    'idle side not looked at': ('''(taken ? nir_if_last_then_block(second) : nir_if_last_else_block(second)) ||
          !agx_win32_only_constants(idle))''', '''(taken ? nir_if_last_then_block(second) : nir_if_last_else_block(second)))'''),
    'taken side mixed up': ('      nir_block *idle = taken ?', '      taken = !taken;\n      nir_block *idle = taken ?'),
    'value of the empty side': ('out[count].none = agx_win32_value_from(src->src.ssa, merge, empty);',
                                'out[count].none = agx_win32_value_from(src->src.ssa, merge, body_last);'),
    'NaN not kept': ('''      agx_win32_keep_nan(nir_get_scalar(second->condition.ssa, 0), 8);
''', ''),
    'work between the ifs': ('''             instr->type != nir_instr_type_undef)
            return false;
         nir_foreach_use''', '''             instr->type != nir_instr_type_undef)
            continue;
         nir_foreach_use'''),
}
CHANGED = {'1f20788f', '9f0d0b9d', '52716231', 'f582ac2c', 'b1db88bf', '97efffb3', '686eb3e1', '520e6881', 'b74fd86e',
           'c4d44596', '9726b186'}

half = lambda words: {2 * r + k: v >> 16 * k & 0xffff for r, v in words.items() for k in (0, 1)}
# Invented objects that pass some of the 14 plane tests, and a list of nodes at u18 that leads to the writes
MEMORY = [f'4 4000000000 {w} {w} z' for w in range(4001922, 4002562, 20)] + ['4 4000000000 4001900 4002600 s', '0 228 192 195 o'] + \
         [f'0 228 {w} {w} d' for a, b in ((64, 87), (112, 135), (160, 175)) for w in range(a + 3, b + 1, 4)] + \
         ['0 228 220 222 f', '0 228 64 191 f', '4 48 22 22 l', '4 48 20 20 z', '4 48 15 15 s', '4 4 3 3 z', '4 48 0 16 s',
          '4 48 24 47 f', '4 1 0 0 s', '10 1 0 0 m', '6 4 0 3 f', '8 1 0 0 s', '12 1 0 0 z']
WORDS = {**dict.fromkeys(range(4, 33), 0), 16: 100, 18: 1000000}
# kernel, threadgroup bytes, seeds of 150 that write
RUNS = [('97efffb3', 12, 72), ('b1db88bf', 36, 13)]


class NestIf(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_early_break.EarlyBreak.setUpClass.__func__(cls)

    build = classmethod(test_early_break.EarlyBreak.build.__func__)

    def selftest(self, binary, value):
        run = subprocess.run([str(binary), '--selftest-nest-if'], env=clean_env(**{NAME: value}), capture_output=True, text=True,
                             timeout=300)
        rows = [l.split() for l in run.stdout.splitlines()]
        cases = {r[1]: (int(r[2]), r[3]) for r in rows if r[0] == 'NESTCASE'}
        last = [r for r in rows if r[:2] == ['NESTIF', 'seeds']]
        return run.returncode, cases, dict(zip(last[0][1::2], map(int, last[0][2::2]))) if last else {}

    def test_stores_do_not_change(self):
        code, cases, seeds = self.selftest(self.binary, '1')
        self.assertEqual((code, cases), (0, {n: (k, 'same') for n, k in CASES.items()}))
        self.assertGreater(seeds['changed'], 2000)
        self.assertGreater(seeds['moved'], 2 * seeds['changed'])
        self.assertEqual((seeds['wrong'], seeds['before-algebraic']), (0, 0))

    def test_other_words_are_the_declared_default(self):
        off, on = self.selftest(self.binary, '0'), self.selftest(self.binary, '1')
        self.assertEqual((off[0], off[2]['changed'], off[2]['wrong']), (0, 0, 0))
        self.assertEqual(off[1], {n: (0, 'same') for n in CASES})
        self.assertGreater(on[2]['changed'], 0)
        default = on if switch_default(SCRIPT, NAME) else off
        for value in (None, '', '2', '11', '1 ', '00', 'true'):
            with self.subTest(value=value):
                self.assertEqual(self.selftest(self.binary, value), default)

    def test_planted_faults_are_seen(self):
        for name, fault in FAULTS.items():
            with self.subTest(fault=name):
                code, cases, seeds = self.selftest(self.build(re.sub(r'\W', '-', name), fault), '1')
                self.assertTrue(code or seeds['wrong'] or 'WRONG' in {c[1] for c in cases.values()})

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists() and all(p.exists() for p in PATHS),
                         'GravityMark captures or applegpu missing')
    def test_compiled_kernels_do_the_same(self):
        sys.path[:0] = map(str, PATHS)
        import agx_group_run
        from agx_tg_narrow import Blob
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        runner = agx_group_run.build(self.tmp.name, 8)

        def part(binary, name, value):
            before, test_shared_index.NAME = test_shared_index.NAME, NAME
            try:
                return test_shared_index.part(binary, CAPS / name, views[name], value)
            finally:
                test_shared_index.NAME = before
        wrong_side = self.build('machine-fault', ('nir_if_phi(&b, out[i].sides[0], out[i].sides[1])',
                                                  'nir_if_phi(&b, out[i].sides[0], out[i].none)'))
        for tag, shared, writing in RUNS:
            name = next(n for n in views if tag in n)
            (off, push), (on, push_on) = part(self.binary, name, '0'), part(self.binary, name, '1')
            self.assertEqual(push, push_on)
            uniforms = {h: v for h, v in half(WORDS).items() if h < Blob(off).const_base}
            with self.subTest(kernel=tag):
                self.assertNotEqual(off, on)
                result, why, hits = agx_group_run.compare(runner, off, on, shared, uniforms, MEMORY, seeds=150, hits=True)
                self.assertEqual((result['stops'], result['wrong'], result['writing']), (0, 0, writing), why)
                before = agx_group_run.compare(runner, off, off, shared, uniforms, MEMORY, seeds=150, hits=True)[2]
                self.assertLess(sum(hits.values()), sum(before.values()))
                self.assertGreater(sum(n > 0 for n in hits.values()), 600)
        # these two read nothing behind the moved ifs: the wrong value cannot show, and the bytes say so
        self.assertEqual(part(wrong_side, name, '1')[0], on)

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)

        # the compiler without the call of the pass
        without = self.build('without', ('   NIR_PASS(_, nir, agx_win32_nest_if);\n', ''))
        index = {test_shared_index.NAME: '1'}

        def row(name):
            out = []
            for binary, value, more in ((without, '0', {}), (self.binary, '0', {}), (self.binary, '1', {}),
                                        (self.binary, '0', index), (self.binary, '1', index)):
                text = subprocess.run([str(binary), str(CAPS / name), '--production', '--soft-fault-loads', '--print-selected',
                                       f'--root-views={views[name]}'], capture_output=True,
                                      env=clean_env(**{**ALL_ON, NAME: value, **more}), text=True, timeout=300, check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                receipt = re.search(r'^NESTED (\d+)$', text, re.M)
                out.append({'fnv': get('binary-fnv'), 'nested': int(receipt.group(1)) if receipt else 0,
                            'waits': len(re.findall(r'^\s*[0-9a-f]+:\s+3800\s+wait', text, re.M)),
                            **{k: int(get(k)) for k in ('instrs', 'code', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return name.split('-')[0][8:], *out
        with ThreadPoolExecutor(2) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual([r[0] for r in rows if r[1] != r[2] or r[2]['nested']], [])
        for old, new in ((2, 3), (4, 5)): # alone, and with SHARED-INDEX on both sides
            self.assertEqual([r[0] for r in rows if (r[new]['nested'] > 0) != (r[old]['fnv'] != r[new]['fnv'])], [])
            changed = {r[0]: (r[old], r[new]) for r in rows if r[old]['fnv'] != r[new]['fnv']}
            self.assertEqual(set(changed), CHANGED)
            for name, (off, on) in changed.items():
                with self.subTest(capture=name, index=old == 4):
                    self.assertLess(on['instrs'], off['instrs'])
                    self.assertGreaterEqual(on['threads'], off['threads'])
                    for k in ('code', 'gprs', 'waits', 'spills', 'fills', 'scratch'):
                        self.assertLessEqual(on[k], off[k])
            for name in ('97efffb3', 'b1db88bf'):
                off, on = changed[name]
                self.assertEqual((on['nested'], off['instrs'] - on['instrs']), (10, 22))


if __name__ == '__main__':
    unittest.main()
