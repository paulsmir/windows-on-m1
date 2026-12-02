"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
SPEC1 (APPLE_AGX_SPEC_GUARDED) hoists guarded buffer loads above their if when soft faults made them speculatable.
The test fails if:
- a load without ACCESS_CAN_SPECULATE (no soft-fault pass) moves;
- a load moves across a store in its arm;
- a hoisted load leaves its loop;
- a chain of speculatable loads (the address of one from the other) is not hoisted;
- the switch acts on anything but exactly "1" or "2";
- the keep rule ("1") admits a result with a lower thread count or more batch-waits (k49 and k48 must compile unchanged)
  or rejects the traversal's gain;
- the measurement level ("2") stops reproducing k49's batched form at 832 threads.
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
OPS = re.compile(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', re.M)


def batch_waits(ops):
    n = bw = 0
    prev = None
    for o in ops:
        if o == 'wait':
            if prev != 'wait':
                bw += n > 0
                n = 0
        elif o == 'load':
            n += 1
        prev = o
    return bw


class SpecGuarded(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='spec-guarded-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'spec1_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def run_fixture(self, level, args):
        env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_') and k != 'AGX_MESA_DEBUG'}
        if level is not None:
            env['APPLE_AGX_SPEC_GUARDED'] = level
        run = subprocess.run([str(self.binary), *args, '--print-selected', '--print-part'], env=env, capture_output=True,
                             text=True, timeout=600)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        main = run.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        hoisted = int(re.search(r'^SPEC hoisted (\d+)$', run.stdout, re.M).group(1))
        cost = next(l for l in run.stdout.splitlines() if l.startswith('COST '))
        g = lambda k: int(re.search(rf'\b{k} (\d+)', cost).group(1))
        return OPS.findall(main), hoisted, g('gprs'), g('threads')

    def synth(self, level, mode, soft=True):
        args = [f'--synthetic-spec={mode}', '--no-d3d-robust'] + (['--soft-fault-loads'] if soft else [])
        ops, hoisted, _, _ = self.run_fixture(level, args)
        return [o for o in ops if o in ('load', 'if', 'store', 'jmp_any')], hoisted

    def loads_before_first_if(self, ops):
        return ops[:ops.index('if')].count('load')

    def test_guarded_speculatable_load_moves_above_its_if(self):
        ops, hoisted = self.synth('2', 0)
        self.assertEqual((hoisted, self.loads_before_first_if(ops)), (1, 2), ops)
        ops, hoisted = self.synth('0', 0)
        self.assertEqual((hoisted, self.loads_before_first_if(ops)), (0, 1), ops)

    def test_no_move_without_soft_fault_speculation(self):
        ops, hoisted = self.synth('2', 0, soft=False)
        self.assertEqual((hoisted, self.loads_before_first_if(ops)), (0, 1), ops)

    def test_no_move_across_a_store_in_the_arm(self):
        ops, hoisted = self.synth('2', 2)
        self.assertEqual((hoisted, self.loads_before_first_if(ops)), (0, 1), ops)

    def test_dependent_speculatable_loads_both_move(self):
        ops, hoisted = self.synth('2', 3)
        self.assertEqual((hoisted, self.loads_before_first_if(ops)), (2, 3), ops)

    def test_hoisted_load_stays_inside_its_loop(self):
        ops, hoisted = self.synth('2', 5)
        self.assertEqual(hoisted, 1)
        self.assertLess(ops.index('load', ops.index('load') + 1), ops.index('if'), ops)
        self.assertLess(max(k for k, o in enumerate(ops) if o == 'load'), ops.index('jmp_any'), ops)

    def test_only_exactly_one_or_two_enable(self):
        for value in (None, '', '0', '3', '12', 'true', '1 '):
            with self.subTest(value=value):
                self.assertEqual(self.synth(value, 0)[1], 0)

    def real(self, level, h, rv):
        ops, hoisted, gprs, threads = self.run_fixture(level, [str(CAPS / f'{h}-s5-r0.bin'), '--production',
                                                                f'--root-views={rv}', '--soft-fault-loads'])
        return batch_waits(ops), hoisted, gprs, threads

    @unittest.skipUnless((CAPS / '6cf11e8ab1db88bf-s5-r0.bin').exists(), 'GravityMark captures not on this host')
    def test_keep_rule_holds_the_tier_and_measurement_level_does_not(self):
        k49 = '6cf11e8ab1db88bf'
        self.assertEqual(self.real('0', k49, '1f,3'), (50, 0, 111, 896))
        self.assertEqual(self.real('1', k49, '1f,3'), (50, 0, 111, 896), 'keep rule must reject the tier drop')
        self.assertEqual(self.real('2', k49, '1f,3'), (40, 110, 127, 832), 'measurement level: Apple-tier batching')
        k48 = 'a8260e4297efffb3'
        self.assertEqual(self.real('1', k48, '1f,3'), self.real('0', k48, '1f,3'), 'k48: more batch-waits and a lower tier')
        worse = 'de951f8f520e6881'   # same tier with SPEC1, more batch-waits (50 -> 55)
        self.assertEqual(self.real('2', worse, '1f,3')[3], self.real('0', worse, '1f,3')[3])
        self.assertGreater(self.real('2', worse, '1f,3')[0], self.real('0', worse, '1f,3')[0])
        self.assertEqual(self.real('1', worse, '1f,3'), self.real('0', worse, '1f,3'), 'keep rule must reject more batch-waits')
        trav = '97ae4b027aa43c6c'
        self.assertEqual(self.real('0', trav, '7f,3'), (32, 0, 79, 1024))
        self.assertEqual(self.real('1', trav, '7f,3'), (28, 35, 95, 1024), 'keep rule must keep a tier-neutral gain')


if __name__ == '__main__':
    unittest.main()
