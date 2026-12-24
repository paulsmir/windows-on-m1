"""SHARED-NARROW (default on, APPLE_AGX_SHARED_NARROW=0 off): threadgroup words that hold 0..65535 become 16 bits wide.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: random compute shaders (stores, loads, barriers, loops, atomics, other widths, unknown indices, values
  around 65535, negative, floats) are run by a NIR interpreter with 8 invocations before and after the pass. Caught: a
  value that is cut off, a store that moves without its load, two words on one byte, a neighbour that is overwritten;
- the pass acts although one condition of its proof fails (one hand-written case each);
- a word that nobody stored reads as something that no content of the old word could have given;
- any value but exactly "0" switches it off, or a captured kernel changes with the switch off;
- a captured kernel gets longer, needs more registers, waits or threadgroup operations, loses threads or spills; or a
  kernel changes that is not expected to.
Each planted fault removes one condition or one step of the pass and must be seen by the interpreter.
"""
from concurrent.futures import ThreadPoolExecutor
import json
import re
import subprocess
import unittest

import test_early_break
from test_d3d12_shared_load_cse import CAPS, ROOT_VIEWS, clean_env
from test_dxbc_to_nir import local_tree
from test_early_break import DEFAULTS

NAME = 'APPLE_AGX_SHARED_NARROW'
NARROWED = {'triple', 'value-65535', 'bound-by-if', 'bound-by-break', 'index-backwards', 'read-before-written'}
KEPT = {'only-two-small', 'value-65536', 'value-negative', 'value-float', 'value-from-shared', 'one-large-store', 'atomic',
        'half-load', 'vector-store', 'unknown-index', 'other-array-unknown', 'behind-the-end', 'wrong-side-of-if',
        'wraps-in-8-bits', 'two-word-access', 'half-word-steps', 'single-words', 'one-array', 'wide-neighbour',
        'used-as-float', 'never-stored', 'wrong-side-of-break', 'unequal-classes'}
KERNELS = {'97ae4b027aa43c6c', 'fc968f7a', '4b58caf5', '0f399815', '082ae247'}
# code of the narrowed kernels as the guest reported it (measure-d3d12-narrow, EXP3260 r0); two of them have no row in the
# root view table, their views are from the guest's measure-d3d12-root-views
GUEST_CODE = {'7aa43c6c': 'a6534eba', '0f399815': 'f421a9b3', '4b58caf5': 'a60fa3bf', '082ae247': 'c2b2ee9c', 'fc968f7a': '9cd5fd61'}
MORE = local_tree('experiments', 'EXP2070-shader-capture', 'evidence', 'EXP2070', 'capture')
MORE_VIEWS = {'85fb76850f399815-s5-r0.bin': '7f,3', 'db4fe755082ae247-s5-r0.bin': '7f,3'}
# fault: (text of the pass, its replacement)
FAULTS = {
    'value not checked': ('block, 8) > UINT16_MAX)', 'block, 8) > UINT32_MAX)'),
    '65536 taken for small': ('block, 8) > UINT16_MAX)', 'block, 8) > UINT16_MAX + 1u)'),
    'sum may wrap': ('a = op == nir_op_iadd ? a + b : a * b;', 'a = (uint32_t)(op == nir_op_iadd ? a + b : a * b);'),
    'one side of a phi': ('all = MAX2(all, agx_win32_sn_range(', 'all = MAX2(0, agx_win32_sn_range('),
    'select without its condition turned': ('agx_win32_sn_condition(sn, cond, false, no, 8)',
                                            'agx_win32_sn_condition(sn, cond, true, no, 8)'),
    'then taken for else': ('const bool in_then = first ==', 'const bool in_then = first !='),
    'break taken for its opposite': ('nir_get_scalar(nif->condition.ssa, 0), else_leaves, s, 8)',
                                     'nir_get_scalar(nif->condition.ssa, 0), then_leaves, s, 8)'),
    'bound off by one': ('return is_a ? (other ? other - 1 : 0) : UINT32_MAX;',
                         'return is_a ? (other > 1 ? other - 2 : 0) : UINT32_MAX;'),
    'unknown access ignored': ('''   if (span + low + bytes > sn->nir->info.shared_size)
      return false;''', '''   if (span + low + bytes > sn->nir->info.shared_size) {
      a->whole = false;
      return true;
   }'''),
    'atomic ignored': ('''            bits = intr->def.bit_size;
            break;
         default:''', '''            continue;
         default:'''),
    'other width ignored': ('         sn->bad[w] = true;\n   }\n   return true;', '         ;\n   }\n   return true;'),
    '8-bit arithmetic': ('s.def->bit_size >= 16 && depth', 's.def->bit_size >= 8 && depth'),
    'class for its first word only': ('      sn->bad[root] |= sn->bad[w];\n', ''),
    'words of an index not joined': ('''sn->parent[agx_win32_sn_find(sn, a->first / 4 + w)] = root;''', ';'),
    'chain of unequal classes': ('sn->count[root] != sn->count[next] || ', ''),
    'stores do not move': ('      if (delta) {', '      if (delta && !all[i].store) {'),
    'words on one byte': ('const unsigned delta = 2 * sn->place[root];', 'const unsigned delta = 4 * sn->place[root];'),
    'into the word before': ('const unsigned delta = 2 * sn->place[root];', 'const unsigned delta = 2 + 2 * sn->place[root];'),
    'step not a word': ('      aligned &= !(scale & 3);\n', ''),
}


class SharedNarrow(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_early_break.EarlyBreak.setUpClass.__func__(cls)

    build = classmethod(test_early_break.EarlyBreak.build.__func__)

    def selftest(self, binary, value, *first):
        run = subprocess.run([str(binary), '--selftest-shared-narrow', *first], env=clean_env(**{**DEFAULTS, NAME: value}),
                             capture_output=True, text=True, timeout=300)
        rows = [l.split() for l in run.stdout.splitlines()]
        cases = {r[1]: (r[2], r[3]) for r in rows if r[0] == 'NARROWCASE'}
        last = [r for r in rows if r[:2] == ['SHAREDNARROW', 'seeds']]
        seeds = dict(zip(last[0][1::2], map(int, last[0][2::2]))) if last else {}
        return run.returncode, cases, ['UNDEFINED', 'one-value'] in rows, seeds

    def test_results_do_not_change(self):
        code, cases, undefined, seeds = self.selftest(self.binary, '1')
        self.assertEqual((code, undefined), (0, True))
        self.assertEqual(cases, {**dict.fromkeys(NARROWED, ('narrowed', 'same')), **dict.fromkeys(KEPT, ('kept', 'same'))})
        self.assertGreater(seeds['narrowed'], 1000)
        self.assertGreater(seeds['compared-random'], 1000)
        self.assertGreater(seeds['faulty-kept'], 1000)
        self.assertEqual((seeds['wrong'], seeds['broken']), (0, 0))

    def test_only_exactly_zero_disables_the_pass(self):
        code, cases, _, seeds = self.selftest(self.binary, '0')
        self.assertEqual((code, seeds['narrowed'], seeds['wrong']), (0, 0, 0))
        self.assertEqual(cases, dict.fromkeys(NARROWED | KEPT, ('kept', 'same')))
        on = self.selftest(self.binary, '1')
        for value in (None, '', '2', '00', '0 ', 'false'):
            with self.subTest(value=value):
                self.assertEqual(self.selftest(self.binary, value), on)

    def test_planted_faults_are_seen(self):
        for name, fault in FAULTS.items():
            with self.subTest(fault=name):
                code, cases, _, seeds = self.selftest(self.build(re.sub(r'\W', '-', name), fault), '1', 'first')
                self.assertTrue(code or seeds['wrong'] or 'WRONG' in {c[1] for c in cases.values()})

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)
        self.assertFalse(set(MORE_VIEWS) & set(names))
        views.update(MORE_VIEWS)
        names += sorted(MORE_VIEWS)

        # the compiler without the call of the pass
        without = self.build('without', ('   NIR_PASS(_, nir, agx_win32_shared_narrow);\n', ''))

        def row(name):
            out = []
            for binary, value in ((without, '0'), (self.binary, '0'), (self.binary, None)):
                text = subprocess.run([str(binary), str((MORE if name in MORE_VIEWS else CAPS) / name), '--production', '--soft-fault-loads',
                                       '--print-selected', f'--root-views={views[name]}'], capture_output=True,
                                      env=clean_env(**{**DEFAULTS, NAME: value}), text=True, timeout=300, check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                main = text.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
                op = lambda pattern: len(re.findall(rf'^\s*[0-9a-f]+:\s+{pattern}', main, re.M))
                receipt = re.search(r'^NARROWED (\d+) code (\S+)$', text, re.M)  # what measure-d3d12-narrow reports
                if receipt:
                    self.assertEqual(receipt.group(2), get('binary-fnv'))
                out.append({'fnv': get('binary-fnv'), 'narrowed': int(receipt.group(1)) if receipt else 0, 'waits': op(r'3800\s+wait'),
                            'local': op(r'[0-9a-f]+\s+l(?:load|store)\b'),
                            **{k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return name.split('-')[0], *out
        with ThreadPoolExecutor(2) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual([n for n, none, off, _ in rows if none != off], [])
        self.assertEqual([n for n, _, off, on in rows if off['narrowed'] or (on['narrowed'] > 0) != (off['fnv'] != on['fnv'])], [])
        changed = {n: (off, on) for n, _, off, on in rows if off['fnv'] != on['fnv']}
        self.assertEqual({next((k for k in KERNELS if k in n), n) for n in changed}, KERNELS)
        self.assertEqual({n[8:]: on['fnv'] for n, (_, on) in changed.items()}, GUEST_CODE)
        for name, (off, on) in changed.items():
            with self.subTest(capture=name):
                self.assertGreater(off['local'], 0)
                self.assertGreaterEqual(on['threads'], off['threads'])
                for k in ('instrs', 'gprs', 'waits', 'local', 'spills', 'fills', 'scratch'):
                    self.assertLessEqual(on[k], off[k])
        off, on = changed['97ae4b027aa43c6c']
        self.assertEqual({k: v for k, v in off.items() if k not in ('fnv', 'narrowed')},
                         {k: v for k, v in on.items() if k not in ('fnv', 'narrowed')})
        self.assertEqual((on['instrs'], on['waits']), (1052, 36))
        self.assertEqual(on['local'], 107)


if __name__ == '__main__':
    unittest.main()
