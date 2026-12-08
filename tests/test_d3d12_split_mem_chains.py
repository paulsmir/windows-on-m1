"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
MC1 (APPLE_AGX_SPLIT_MEM_CHAINS=1) gives the pressure scheduler's dependency graph one memory chain per address space
(device / threadgroup-local / stack) instead of one chain for every load and store. The test fails if:
- a device load is not allowed to move above an unrelated threadgroup store (the reason for the change), including the
  traversal entry shape;
- a device load crosses a device store, a device atomic or a workgroup barrier;
- the switch acts on any value other than exactly "1";
- the real GravityMark traversal capture loses the gain (instructions 1118 -> 1114, waits 54 -> 50, same registers and
  occupancy);
- k48 or k49 change (they have no threadgroup store between their loads).
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_dxbc_to_nir import local_tree

_EXPS = local_tree('experiments')
CAPS = (_EXPS / 'EXP1969-no-wait/evidence/shader-capture') if _EXPS else Path('/nonexistent')
MEM = re.compile(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(load|lstore|store|wait|barrier|atomic\S*)\b', re.M)


class SplitMemChains(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='split-mem-chains-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'mc1_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def run_fixture(self, setting, args, deadblock=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_') and k != 'AGX_MESA_DEBUG'}
        # DEADBLOCK (EXP3151, default on): None = the shipped default, '0' = its kill switch (the pre-DEADBLOCK pins)
        if deadblock is not None:
            env['APPLE_AGX_DEADBLOCK_SKIP'] = deadblock
        if setting is not None:
            env['APPLE_AGX_SPLIT_MEM_CHAINS'] = setting
        run = subprocess.run([str(self.binary), *args, '--print-selected'], env=env, capture_output=True, text=True,
                             timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        return run.stdout

    def mem_ops(self, setting, mode):
        out = self.run_fixture(setting, [f'--synthetic-mem-chains={mode}', '--no-d3d-robust'])
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        return [('atomic' if o.startswith('atomic') else o) for o in MEM.findall(main)]

    @staticmethod
    def nth(ops, op, n):
        return [k for k, o in enumerate(ops) if o == op][n]

    def test_load_may_move_above_an_unrelated_threadgroup_store(self):
        off, on = self.mem_ops('0', 0), self.mem_ops('1', 0)
        self.assertGreater(self.nth(off, 'load', 1), self.nth(off, 'lstore', 0), off)
        self.assertLess(self.nth(on, 'load', 1), self.nth(on, 'lstore', 0), on)

    def test_traversal_entry_shape_issues_the_loads_together(self):
        off, on = self.mem_ops('0', 4), self.mem_ops('1', 4)
        self.assertGreater(self.nth(off, 'load', 3), self.nth(off, 'lstore', 0), off)
        self.assertLess(self.nth(on, 'load', 3), self.nth(on, 'lstore', 0), on)
        runs = lambda ops: sum(1 for k, o in enumerate(ops) if o == 'wait' and (k == 0 or ops[k - 1] != 'wait'))
        self.assertLess(runs([o for o in on if o in ('load', 'wait')]), runs([o for o in off if o in ('load', 'wait')]))

    def test_device_load_never_crosses_a_device_store_atomic_or_barrier(self):
        for mode, op in ((1, 'store'), (2, 'barrier'), (3, 'atomic')):
            for setting in ('0', '1'):
                with self.subTest(mode=mode, setting=setting):
                    ops = self.mem_ops(setting, mode)
                    self.assertLess(self.nth(ops, op, 0), self.nth(ops, 'load', 1), ops)

    def test_no_load_crosses_a_barrier_even_where_crossing_would_pay(self):
        for setting in ('0', '1'):
            with self.subTest(setting=setting):
                ops = self.mem_ops(setting, 5)
                bar = self.nth(ops, 'barrier', 0)
                self.assertEqual(sum(1 for o in ops[:bar] if o == 'load'), 3, ops)
                self.assertEqual(sum(1 for o in ops[bar:] if o == 'load'), 3, ops)

    def test_only_exactly_one_enables_the_split(self):
        off = self.mem_ops('0', 0)
        for value in (None, '', '2', '10', 'true', '1 '):
            with self.subTest(value=value):
                self.assertEqual(self.mem_ops(value, 0), off)

    def real(self, setting, h, rv, deadblock='0'):
        out = self.run_fixture(setting, [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={rv}',
                                         '--soft-fault-loads'], deadblock)
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        ops = re.findall(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', main, re.M)
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        g = lambda k: int(re.search(rf'\b{k} (\d+)', cost).group(1))
        return len(ops) - ops.count('jmp_none'), ops.count('wait'), g('gprs'), g('threads')

    @unittest.skipUnless((CAPS / '97ae4b027aa43c6c-s5-r0.bin').exists(), 'GravityMark captures not on this host')
    def test_real_traversal_gains_and_k48_k49_do_not_change(self):
        # pre-DEADBLOCK (DEADBLOCK_SKIP=0): 1118 / 1114 instructions with their 29 skip jumps; counted here without
        # the jumps (1089 / 1085), so the same pins hold in the shipped form, where DEADBLOCK only adds jumps
        for deadblock in ('0', None):
            with self.subTest(deadblock=deadblock):
                self.assertEqual(self.real('0', '97ae4b027aa43c6c', '7f,3', deadblock), (1089, 54, 79, 1024))
                self.assertEqual(self.real('1', '97ae4b027aa43c6c', '7f,3', deadblock), (1085, 50, 79, 1024))
                for h in ('a8260e4297efffb3', '6cf11e8ab1db88bf'):
                    with self.subTest(kernel=h):
                        self.assertEqual(self.real('1', h, '1f,3', deadblock), self.real('0', h, '1f,3', deadblock))


if __name__ == '__main__':
    unittest.main()
