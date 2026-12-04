"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
VECLICM v2 (gap review 2026-12-04; default on under the per-function keep rule of agx_win32_compile_function,
APPLE_AGX_VEC_LICM=0 exactly = kill switch; mesa/scripts/native-asahi-latency-schedule.py):
GravityMark's k48 (a8260e4297efffb3) and k49 (6cf11e8ab1db88bf) store nine vec4 records per loop iteration. Seven of
them are a vecN of scalars defined before the loop. Asahi's agx_emit_store rebuilds the stored vector from its scalar
channels at the store (agx_recollect_vector); the channels stay live across the back edge, so the allocator cannot give
the collect its sources' registers and lowers it to four register moves per store per iteration (Apple's compile of
the same loop: 140-142 instructions per iteration against our 172 / 177). The candidate compile builds such a vector
once at the end of the block before the loop; NIR is not changed. The test fails if:
- with the kill switch any of the 82 GravityMark compute compiles differs from the compile of the tree without the
  feature (tests/data/vec_licm_fnv.json "off": binary hash per capture, recorded from a31c66ccc);
- by default k48 / k49 keep more than 20 register moves in the loop body or do not lose at least 20 instructions;
- by default any of the 82 has more instructions, fewer threads, more GPRs or more spills than with the kill switch,
  or a compile that changed does not have strictly fewer instructions (the keep rule);
- the set of kernels the default changes, or any of their binaries, differs from the recorded one
  (tests/data/vec_licm_fnv.json "on": the kit checks guest receipts against the same values);
- any value other than exactly "0" disables it.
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
PIN = ROOT / 'tests/data/vec_licm_fnv.json'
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
        cls.rv_hashes = {n[:16] for n in cls.rv}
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
        out = dict(code=int(f('code')), instrs=int(f('instrs')), gprs=int(f('gprs')), threads=int(f('threads')), spills=int(f('spills')),
                   fnv=f('binary-fnv'), moves=loop_moves(main))
        self.cache[(h, licm)] = out
        return out

    def test_kill_switch_is_the_tree_without_the_feature(self):
        pin = json.load(open(PIN))
        for name in sorted(self.rv):
            with self.subTest(capture=name):
                self.assertEqual(self.compile(name[:16], '0')['fnv'], pin['off'][name[:16]])

    def test_default_removes_the_store_assembly_moves_of_k48_and_k49(self):
        for h in (K48, K49):
            with self.subTest(kernel=h):
                off, on = self.compile(h, '0'), self.compile(h)
                self.assertGreaterEqual(off['moves'][0], 30, 'RED: the standing compile assembles each record by moves')
                self.assertLessEqual(on['moves'][0], 20)
                self.assertLessEqual(on['moves'][1], off['moves'][1] - 20, 'loop body instructions')
                self.assertLessEqual(on['instrs'], off['instrs'] - 20)
                for value in ('1', '2', 'off', '00'):
                    self.assertEqual(self.compile(h, value)['fnv'], on['fnv'], f'APPLE_AGX_VEC_LICM={value}')

    def test_keep_rule_and_recorded_set(self):
        pin = json.load(open(PIN))
        changed = {}
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h, '0'), self.compile(h)
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])
                self.assertLessEqual(on['instrs'], off['instrs'])
                if on['fnv'] != off['fnv']:
                    self.assertLess(on['instrs'], off['instrs'])
                    changed[h] = [on['instrs'], on['code'], on['threads'], on['gprs'], on['fnv']]
        self.assertEqual(changed, pin['on'])
        self.assertIn(C4, self.rv_hashes - set(changed), 'bdb1944a must stay the standing compile')
        self.assertIn(TRAVERSAL, self.rv_hashes - set(changed))


if __name__ == '__main__':
    unittest.main()
