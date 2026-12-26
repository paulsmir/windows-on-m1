"""STORE-DIRECT (APPLE_AGX_STORE_DIRECT=1 on, 0 off): a device store names the registers its value was copied from.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a store of other words: programs in hardware registers, by hand and at random (tests/agx_store_direct_selftest.c), go
  through the pass and everything the compiler does behind it; the final bytes of both versions are run
  (tools/agx_group_run.py). Caught: an original that changed between the copy and the store, also by a swap; a copy that is
  still read behind the store, on the other side of an if or in the next round of a loop; components in another order;
- a register marked as read for the last time that is read again, and a store that does not wait for its value: the runner
  takes a marked register away and gives a loaded one only behind a wait;
- a wrong final program: whole workgroups of 97efffb3 and b1db88bf;
- "1" or "0" is not obeyed, or an unset or other word is not the default the source declares; or a captured kernel
  changes with the switch off;
- a captured kernel gets longer, needs more registers, waits or spills, or loses threads.
Each planted fault removes one condition or puts the pass in the wrong place and must be seen.
"""
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import unittest

import test_early_break
import test_nest_if
import test_shared_index
from test_d3d12_shared_load_cse import CAPS, ROOT_VIEWS, clean_env
from test_dxbc_to_nir import switch_default
from test_shared_index import ALL_ON, SCRIPT
from test_tg_narrow_variants import PATHS

NAME = 'APPLE_AGX_STORE_DIRECT'
# hand-written case: the moves that go
CASES = {'plain': 4, 'three': 3, 'two': 2, 'two-odd-pair': 2, 'halves': 8, 'loaded': 4, 'original-read-between': 4,
         'original-overwritten-behind': 4, 'copy-overwritten-behind': 4, 'misaligned': 0, 'crossed': 0, 'one-foreign': 0,
         'one-constant': 0, 'original-written': 0, 'original-swapped': 0, 'original-loaded': 0, 'copy-read-between': 0,
         'copy-read-behind': 0, 'copy-read-in-else': 0, 'copy-read-next-round': 0, 'copy-in-address': 0, 'store-in-if': 0,
         'old-value-in-else': 0, 'twice': 8}
# fault: (text of the pass, its replacement)
FAULTS = {
    'copy read behind the store': ('''   if (BITSET_TEST_COUNT(live, first, n))
      return 0;

   store->''', '   store->'),
    'successors not looked at': ('''         agx_foreach_successor(block, succ)
            BITSET_OR(live, live, succ->reg_live_in);
         if (next)''', '         if (next)'),
    'original written in between': (' || BITSET_TEST_COUNT(written, source.value, width))\n', ')\n'),
    'swap is not a write': ('''            if (agx_win32_sd_gpr(I->src[s]))
               BITSET_SET_COUNT(written, I->src[s].value, agx_index_size_16(I->src[s]));
''', ''),
    'another reader in between': ('if (from[k] < 0 && agx_win32_sd_overlap', 'if (false && agx_win32_sd_overlap'),
    'order of the components': ('from[k] != from[0] + (int)k', 'false'),
}
CHANGED = {'1f20788f': 24, '53aff18d': 4, '9f0d0b9d': 28, '52716231': 32, 'f582ac2c': 32, 'e4d8b786': 4, 'b1db88bf': 20,
           '65b3a258': 32, 'f71c9106': 84, '97efffb3': 28, '4b58caf5': 12, '686eb3e1': 24, '520e6881': 24, 'b74fd86e': 28,
           '369f607b': 32, 'd736a834': 4, '9726b186': 24}
SEEDS = 400
MEMORY = ['8 1 0 0 i']


@unittest.skipUnless(all(p.exists() for p in PATHS), 'applegpu missing')
class StoreDirect(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_early_break.EarlyBreak.setUpClass.__func__(cls)
        sys.path[:0] = map(str, PATHS)
        import agx_group_run
        cls.run_tool = agx_group_run
        cls.runner = agx_group_run.build(cls.tmp.name, 2)

    build = classmethod(test_early_break.EarlyBreak.build.__func__)

    def programs(self, binary, value, count, *order):
        """[(name or seed, moves removed, the program as a version 2 file)]"""
        out = Path(self.tmp.name) / 'programs'
        run = subprocess.run([str(binary), '--selftest-store-direct', str(out), '1', str(count), *order],
                             env=clean_env(**{NAME: value}), capture_output=True, text=True, timeout=300, check=True)
        data, at, codes = out.read_bytes(), 0, []
        while at < len(data):
            size, = struct.unpack_from('<I', data, at)
            codes.append(data[at + 4:at + 4 + size])
            at += 4 + size
        rows = [l.split() for l in run.stdout.splitlines()]
        self.assertEqual(len(rows), len(codes))
        return [(r[1], int(r[2]), struct.pack('<4s15I', b'AGXR', 2, 0, 0, 64, 0, 0, len(c), len(c), *[0] * 7) + c)
                for r, c in zip(rows, codes)]

    def wrong(self, old, new):
        """the programs that do something else"""
        def one(pair):
            (name, _, a), (_, _, b) = pair
            result, why, _ = self.run_tool.compare(self.runner, a, b, 0, {}, MEMORY, seeds=2)
            return (name, why) if result['stops'] or result['wrong'] or result['writing'] != 2 else None
        with ThreadPoolExecutor(2) as pool:
            return [r for r in pool.map(one, zip(old, new)) if r]

    def test_programs_do_the_same(self):
        off, on = self.programs(self.binary, '0', SEEDS), self.programs(self.binary, '1', SEEDS)
        self.assertEqual({n: k for n, k, _ in on[:len(CASES)]}, CASES)
        self.assertEqual({k for _, k, _ in off}, {0})
        self.assertEqual([n for (n, _, a), (_, k, b) in zip(off, on) if (a != b) != (k > 0) or len(b) > len(a)], [])
        self.assertGreater(sum(k > 0 for _, k, _ in on[len(CASES):]), SEEDS // 2)
        self.assertEqual(self.wrong(off, on), [])

    def test_other_words_are_the_declared_default(self):
        off, on = self.programs(self.binary, '0', 20), self.programs(self.binary, '1', 20)
        self.assertEqual({k for _, k, _ in off}, {0})
        self.assertNotEqual(off, on)
        default = on if switch_default(SCRIPT, NAME) else off
        for value in (None, '', '2', '11', '1 ', '00', 'true'):
            with self.subTest(value=value):
                self.assertEqual(self.programs(self.binary, value, 20), default)

    def test_planted_faults_are_seen(self):
        off = self.programs(self.binary, '0', SEEDS // 4)
        for name, fault in FAULTS.items():
            with self.subTest(fault=name):
                self.assertTrue(self.wrong(off, self.programs(self.build(re.sub(r'\W', '-', name), fault), '1', SEEDS // 4)))
        for order in ('marks-first', 'no-waits'):
            with self.subTest(order=order):
                wrong = self.wrong(self.programs(self.binary, '0', SEEDS // 4, order)
                                   if order == 'marks-first' else off, self.programs(self.binary, '1', SEEDS // 4, order))
                self.assertTrue(any('A [] B [' in why for _, why in wrong), wrong)

    def part(self, name, value):
        before, test_shared_index.NAME = test_shared_index.NAME, NAME
        try:
            return test_shared_index.part(self.binary, CAPS / name, self.views()[name], value)
        finally:
            test_shared_index.NAME = before

    @staticmethod
    def views():
        return json.loads(ROOT_VIEWS.read_text())['root_views']

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_compiled_kernels_do_the_same(self):
        from agx_tg_narrow import Blob
        runner = self.run_tool.build(self.tmp.name, 8)
        for tag, shared, writing in test_nest_if.RUNS:
            name = next(n for n in self.views() if tag in n)
            (off, push), (on, push_on) = self.part(name, '0'), self.part(name, '1')
            self.assertEqual(push, push_on)
            uniforms = {h: v for h, v in test_nest_if.half(test_nest_if.WORDS).items() if h < Blob(off).const_base}
            with self.subTest(kernel=tag):
                run = lambda new: self.run_tool.compare(runner, off, new, shared, uniforms, test_nest_if.MEMORY, seeds=150, hits=True)
                result, why, hits = run(on)
                self.assertEqual((result['stops'], result['wrong'], result['writing']), (0, 0, writing), why)
                self.assertLess(sum(hits.values()), sum(run(off)[2].values()))
                stores = [i for i in self.run_tool.decode(on)[1] if i.text.startswith('device_store')]
                self.assertEqual((len(stores), sum(hits[i.off] > 0 for i in stores)), (10, 10))

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = self.views()
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)
        # the compiler without the call of the pass
        without = self.build('without', ('= agx_win32_store_direct(ctx);', '= 0;'))
        others = {test_shared_index.NAME: '1', test_nest_if.NAME: '1'}

        def row(name):
            out = []
            for binary, value, more in ((without, '0', {}), (self.binary, '0', {}), (self.binary, '1', {}),
                                        (self.binary, '0', others), (self.binary, '1', others)):
                text = subprocess.run([str(binary), str(CAPS / name), '--production', '--soft-fault-loads', '--print-selected',
                                       f'--root-views={views[name]}'], capture_output=True,
                                      env=clean_env(**{**ALL_ON, NAME: value, **more}), text=True, timeout=300, check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                receipt = re.search(r'^DIRECT (\d+)$', text, re.M)
                out.append({'fnv': get('binary-fnv'), 'moves': int(receipt.group(1)) if receipt else 0,
                            'waits': len(re.findall(r'^\s*[0-9a-f]+:\s+3800\s+wait', text, re.M)),
                            **{k: int(get(k)) for k in ('instrs', 'code', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return name.split('-')[0][8:], *out
        with ThreadPoolExecutor(2) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual([r[0] for r in rows if r[1] != r[2] or r[2]['moves']], [])
        for old, new in ((2, 3), (4, 5)): # alone, and with SHARED-INDEX and NEST-IF on both sides
            self.assertEqual([r[0] for r in rows if (r[new]['moves'] > 0) != (r[old]['fnv'] != r[new]['fnv'])], [])
            changed = {r[0]: (r[old], r[new]) for r in rows if r[new]['moves']}
            if old == 2:
                self.assertEqual({n: on['moves'] for n, (_, on) in changed.items()}, CHANGED)
            self.assertGreaterEqual(set(changed), {'97efffb3', 'b1db88bf'})
            for name, (off, on) in changed.items():
                with self.subTest(capture=name, others=old == 4):
                    self.assertEqual(off['instrs'] - on['instrs'], on['moves'])
                    self.assertGreaterEqual(on['threads'], off['threads'])
                    for k in ('code', 'gprs', 'waits', 'spills', 'fills', 'scratch'):
                        self.assertLessEqual(on[k], off[k])


if __name__ == '__main__':
    unittest.main()
