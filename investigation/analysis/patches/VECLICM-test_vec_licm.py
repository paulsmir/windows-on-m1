"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
VECLICM (gap review 2026-12-04, APPLE_AGX_VEC_LICM=1, default off; mesa/scripts/native-asahi-latency-schedule.py):
GravityMark's k48 (a8260e4297efffb3) and k49 (6cf11e8ab1db88bf) store nine vec4 records per loop iteration. Seven of
them are a vecN of scalars defined before the loop. Asahi's agx_emit_store rebuilds the stored vector from its scalar
channels at the store (agx_recollect_vector); the channels stay live across the back edge, so the allocator cannot give
the collect its sources' registers and lowers it to four register moves per store per iteration (Apple's compile of
the same loop: 140-142 instructions and 15 moves per iteration against our 172 / 177 and 45 / 41). With the switch on,
stock nir_opt_licm hoists exactly those vecN (compute, every use a store_agx value, no channel read by itself inside
the loop) and a store inside a loop takes the hoisted vecN's own vector. The test fails if:
- the default compile (switch unset, "0" or any value other than exactly "1") of k48 / k49 / traversal is not the
  3040 compile (instructions and binary of the unset compile);
- with the switch on k48 / k49 keep more than 20 register moves in the loop body, do not lose at least 20
  instructions, or lose threads, or gain GPRs or spills;
- the reason the switch is not a default is forgotten: on bdb1944a it lowers occupancy (512 -> 448 threads) and on the
  traversal kernel it adds instructions, so integration must put it under the per-function keep rule (fewer
  instructions at no occupancy / spill cost), as RC122 packing and C-ROW are.
"""
from pathlib import Path
import json
import re
import unittest
import subprocess
import tempfile

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

LINE = re.compile(r'\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)')
K48, K49, TRAVERSAL, C4 = 'a8260e4297efffb3', '6cf11e8ab1db88bf', '97ae4b027aa43c6c', '806ee7b1bdb1944a'


def loop_moves(main):
    """(register-to-register moves, instructions) inside the last backward jump's body (the kernel's loop)."""
    rows = [(int(m.group(1), 16), m.group(2), m.group(3)) for m in map(LINE.match, main.splitlines()) if m]
    span = None
    for i, (addr, op, args) in enumerate(rows):
        if op != 'jmp_any':
            continue
        for base in (addr, rows[i + 1][0] if i + 1 < len(rows) else addr):
            target = base + int(args.split()[0])
            if any(r[0] == target for r in rows):
                span = (target, addr)
                break
    if not span:
        return None
    body = [r for r in rows if span[0] <= r[0] <= span[1]]
    return sum(1 for _, op, args in body if op == 'mov' and re.match(r'^\$?r\d+[lh]?, \$?r\d', args)), len(body)


class LoopMoveCounter(unittest.TestCase):
    def test_counts_only_register_moves_in_the_loop(self):
        main = '\n'.join([
            ' 0: 00 mov r1, r2',
            ' 6: 00 iadd r3, r1, 1',
            ' c: 00 mov r4, r5',
            '12: 00 mov r6, thread_index_in_simdgroup',
            '18: 00 store r4_r5_r6_r7, du6, r3, lsl 2, i32, xyzw, a',
            '20: 00 while r9, r32, 1, ult',
            '26: 00 jmp_any -32',
            '2c: 00 mov r8, r9'])
        self.assertEqual(loop_moves(main), (1, 6))


class VecLicm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='vec-licm-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'vec_licm_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('GravityMark captures or root views missing')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']
        cls.cache = {}

    def compile(self, h, licm=None):
        if (h, licm) in self.cache:
            return self.cache[(h, licm)]
        name = f'{h}-s5-r0.bin'
        r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                            f'--root-views={self.rv[name]}', '--print-selected', f'--tag={h[8:]}'],
                           env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_VEC_LICM=licm),
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-400:])
        cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        main = r.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        out = dict(instrs=int(f('instrs')), gprs=int(f('gprs')), threads=int(f('threads')), spills=int(f('spills')),
                   fnv=f('binary-fnv'), moves=loop_moves(main))
        self.cache[(h, licm)] = out
        return out

    def test_default_is_the_standing_compile(self):
        for h, instrs in ((K48, 801), (K49, 804), (TRAVERSAL, 1118)):
            with self.subTest(kernel=h):
                off = self.compile(h)
                self.assertEqual(off['instrs'], instrs)
                for value in ('0', '2', 'on', '11'):
                    self.assertEqual(self.compile(h, value)['fnv'], off['fnv'], f'APPLE_AGX_VEC_LICM={value}')

    def test_switch_removes_the_store_assembly_moves_of_k48_and_k49(self):
        for h in (K48, K49):
            with self.subTest(kernel=h):
                off, on = self.compile(h), self.compile(h, '1')
                self.assertGreaterEqual(off['moves'][0], 30, 'RED: the standing compile assembles each record by moves')
                self.assertLessEqual(on['moves'][0], 20)
                self.assertLessEqual(on['moves'][1], off['moves'][1] - 20, 'loop body instructions')
                self.assertLessEqual(on['instrs'], off['instrs'] - 20)
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])

    def test_switch_alone_is_not_a_default(self):
        """Pins why integration needs the per-function keep rule; delete only together with that rule."""
        off, on = self.compile(C4), self.compile(C4, '1')
        self.assertLess(on['threads'], off['threads'], 'bdb1944a: the hoisted vectors cost an occupancy step')
        off, on = self.compile(TRAVERSAL), self.compile(TRAVERSAL, '1')
        self.assertGreater(on['instrs'], off['instrs'], 'traversal: more instructions with the switch on')


if __name__ == '__main__':
    unittest.main()
