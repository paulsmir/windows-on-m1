"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
I1 (APPLE_AGX_SHARED_FORWARD=1) replaces a compute load_shared with the value of an earlier store_shared. That is only
correct when no other write can reach the load. The test fails if the pass forwards:
- across a barrier of any kind;
- while another invocation may write the bytes in the same barrier segment (unguarded stores, lane-dependent addresses,
  a two-dimensional workgroup under lid.x == 0);
- from a store that does not dominate the load;
- across a bit-size change or an atomic;
- into a loop that lacks the store;
- when an execution barrier sits in nested control flow.
It also fails if the pass stops forwarding the legal cases (the latest value, a vector component, the post-barrier
writer, local_invocation_index), if the switch acts on any value other than exactly "1", or if the real traversal
capture loses forwarding or changes registers or occupancy.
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
CAPTURE = (_EXPS / 'EXP1969-no-wait/evidence/shader-capture/97ae4b027aa43c6c-s5-r0.bin') if _EXPS else Path('/nonexistent')
# Hand-written contract per --synthetic-shared-forward mode (tests/dxil_agx_cost_fixture.c), not derived from NIR:
# the value invocation 0 must observe when the load is forwarded, or None when the load must stay.
FORWARDED = {0: '0x41', 3: '0x41', 7: '0x42', 9: '0x42', 13: '0x41'}
KEPT = {1: 'memory barrier between', 2: 'other lanes write the slot in the segment', 4: 'no single-invocation guard',
        5: 'lane-dependent address in the segment', 6: 'execution barrier in nested control flow',
        8: 'no dominating store', 10: 'bit size differs', 11: "load's loop lacks the store",
        12: 'lid.x == 0 in a 64x2 workgroup', 14: 'shared atomic between'}


class SharedForward(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='shared-forward-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'i1_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def run_fixture(self, setting, args, deadblock=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_') and k != 'AGX_MESA_DEBUG'}
        # DEADBLOCK (EXP3151, default on): None = the shipped default, '0' = its kill switch (the pre-DEADBLOCK pins)
        if deadblock is not None:
            env['APPLE_AGX_DEADBLOCK_SKIP'] = deadblock
        if setting is not None:
            env['APPLE_AGX_SHARED_FORWARD'] = setting
        run = subprocess.run([str(self.binary), *args], env=env, capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        return run.stdout

    def mode(self, setting, mode):
        out = self.run_fixture(setting, [f'--synthetic-shared-forward={mode}', '--no-d3d-robust'])
        loads = out.count('\nFWD_LOAD') + out.startswith('FWD_LOAD')
        observed = [l.split()[2] for l in out.splitlines() if l.startswith('FWD_STORE 256 ')]
        self.assertEqual(len(observed), 1, out[-2000:])
        return loads, observed[0]

    def test_contract_covers_every_mode(self):
        self.assertEqual(sorted([*FORWARDED, *KEPT]), list(range(15)))

    def test_legal_loads_are_forwarded_with_the_latest_value(self):
        for mode, value in FORWARDED.items():
            with self.subTest(mode=mode):
                self.assertEqual(self.mode('0', mode), (1, '?'))
                self.assertEqual(self.mode('1', mode), (0, value))

    def test_illegal_loads_are_kept(self):
        for mode, why in KEPT.items():
            with self.subTest(mode=mode, why=why):
                self.assertEqual(self.mode('0', mode), (1, '?'))
                self.assertEqual(self.mode('1', mode), (1, '?'), why)

    def test_only_exactly_one_enables_the_pass(self):
        for value in (None, '', '0', '2', '10', 'true', '1 '):
            with self.subTest(value=value):
                self.assertEqual(self.mode(value, 0), (1, '?'))

    @unittest.skipUnless(CAPTURE.exists(), 'GravityMark traversal capture not on this host')
    def test_real_traversal_forwards_lane0_rereads_without_occupancy_change(self):
        def stats(setting, deadblock):
            out = self.run_fixture(setting, [str(CAPTURE), '--production', '--root-views=7f,3', '--soft-fault-loads',
                                             '--print-selected'], deadblock)
            main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
            ops = re.findall(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', main, re.M)
            cost = next(l for l in out.splitlines() if l.startswith('COST '))
            field = lambda k: int(re.search(rf'\b{k} (\d+)', cost).group(1))
            return (ops.count('lload'), ops.count('lstore'), field('instrs') - ops.count('jmp_none'), field('gprs'),
                    field('threads')), ops.count('jmp_none')
        (off, off_j), (on, on_j) = stats('0', '0'), stats('1', '0')
        # pre-DEADBLOCK (DEADBLOCK_SKIP=0) = the 3017 guest receipt (EXP3048: 1118 instructions with its 29 skip jumps,
        # 79 halfregs, 1024 threads); instructions are counted here without the jumps: 1118 - 29 = 1089
        self.assertEqual((off_j, on_j), (29, 29))
        self.assertEqual(off, (70, 79, 1089, 79, 1024))
        self.assertEqual(on, (59, 79, 1078, 79, 1024), 'lane-0 re-reads of 0xc/0x14/0x18/0x1c must be forwarded')
        # the shipped form (DEADBLOCK on): the same forwarding, registers and occupancy; DEADBLOCK only adds skip
        # jumps (the instructions without them are unchanged)
        (doff, _), (don, _) = stats('0', None), stats('1', None)
        self.assertEqual(doff, off)
        self.assertEqual(don, on, 'DEADBLOCK must not change I1 forwarding, registers or occupancy')


if __name__ == '__main__':
    unittest.main()
