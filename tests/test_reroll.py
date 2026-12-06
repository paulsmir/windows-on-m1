"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
REROLL (drivers/apple-agx/mesa/winsys/agx_win32_reroll.h; APPLE_AGX_REROLL=1 every stage, =2 compute only, default
off; shader/AB note 2026-12-06): DXC unrolls GravityMark's eight-cascade shadow loop (texture2DArray[8]) in the lighting
kernel 806ee7b1bdb1944a (job C4) and the planet pixel shader 428487dae22a5191 (job R5); the pass folds runs of k >= 3
identical copies back into a loop. The test fails if:
- the pass folds a run that its contract refuses, or refuses one it accepts, on synthetic shaders built for each clause
  (affine row constants c0 + 4k: one run of four; non-affine 29 + k*k: nothing; a middle unit's value used after the
  copies: only the units after it; a break of an enclosing loop inside a copy: nothing), or the folded NIR fails
  validation (the fixture validates after every fold and aborts);
- with the switch unset, "0", "3" or "on", any of the 82 GravityMark compute compiles differs from the candidate
  default (tests/data/row_block_rb_fnv.json rb_fnv) or the capture fragment shaders differ from their recorded default
  (tests/data/layer_licm_fnv.json fs_off);
- the equivalence proof fails: with the fixture's pair mode (AGX_REROLL_PAIRS: runs folded two units at a time, which
  nir_opt_loop_unroll expands again) the lighting kernel's final binary must be byte-identical to the unfolded one, so
  matching, affine constants, carried values and the after-run rewrite are checked end to end on real units;
- with "2" anything but the lighting kernel changes, or with "1" anything but the lighting kernel and the two planet
  shader captures changes, or a changed compile differs from the recorded one (tests/data/reroll_fnv.json:
  instructions, code bytes, threads, half-registers, spills, binary hash, folded runs/units), or the lighting kernel
  loses threads, gains half-registers or spills under either value.
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

PIN = ROOT / 'tests/data/reroll_fnv.json'
C4 = '806ee7b1bdb1944a'
PLANET = '428487dae22a5191'
PLANET_CAPS = CAPS.parents[2] / 'EXP2138-nullps/evidence/EXP2139-capture/capture'


class Reroll(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='reroll-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'reroll_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.pin = json.loads(PIN.read_text())
        cls.cache = {}

    def run_fixture(self, args, value, pairs=False):
        key = (tuple(args), value, pairs)
        if key not in self.cache:
            r = subprocess.run([str(self.binary), *args],
                               env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_SCHED_ROW_BLOCK=None,
                                             APPLE_AGX_REROLL=value, AGX_REROLL_PAIRS='1' if pairs else None),
                               capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stderr[-600:])
            cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
            f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
            m = re.search(r'^REROLL runs (\d+) units (\d+)$', r.stdout, re.M)
            self.cache[key] = dict(instrs=int(f('instrs')), code=int(f('code')), threads=int(f('threads')),
                                   gprs=int(f('gprs')), spills=int(f('spills')), loops=int(f('loops')),
                                   fnv=f('binary-fnv'), runs=[int(m.group(1)), int(m.group(2))] if m else [0, 0])
        return self.cache[key]

    def synthetic(self, spec, value):
        return self.run_fixture([f'--synthetic-unrolled={spec}'], value)

    def test_synthetic_contract(self):
        cases = {'4,0': [1, 4], '6,1': [0, 0], '6,2': [1, 4], '4,3': [0, 0]}
        for spec, runs in cases.items():
            with self.subTest(spec=spec):
                off, on = self.synthetic(spec, None), self.synthetic(spec, '1')
                self.assertEqual(off['runs'], [0, 0])
                self.assertEqual(on['runs'], runs)
                if runs == [0, 0]:
                    self.assertEqual(on['fnv'], off['fnv'])
                else:
                    # one loop per run instead of `units` inner loops
                    self.assertEqual(on['loops'], off['loops'] - runs[1] + 2 * runs[0])
                    self.assertLess(on['instrs'], off['instrs'])
        # compute-only value: the synthetic shaders are compute shaders
        self.assertEqual(self.synthetic('4,0', '2')['runs'], [1, 4])

    def compute(self, name, value, pairs=False):
        rv = json.loads(ROOT_VIEWS.read_text())['root_views']
        return self.run_fixture([str(CAPS / name), '--production', '--soft-fault-loads', f'--root-views={rv[name]}',
                                 f'--tag={name[8:16]}'], value, pairs)

    def test_pair_fold_is_byte_identical(self):
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            self.skipTest('GravityMark captures or root views missing')
        off = self.compute(f'{C4}-s5-r0.bin', None)
        pairs = self.compute(f'{C4}-s5-r0.bin', '2', pairs=True)
        self.assertGreaterEqual(pairs['runs'][0], 2, 'pair mode must fold real units')
        self.assertEqual(pairs['fnv'], off['fnv'])
        self.assertEqual(pairs['instrs'], off['instrs'])

    def planet(self, value):
        return self.run_fixture([str(PLANET_CAPS / f'{PLANET}-s4-r0.bin'), '--fs-backend', '--fs-production-lift',
                                 '--production', '--soft-fault-loads', '--root-views=7,1'], value)

    def fs_std(self, h, value):
        return self.run_fixture([str(CAPS / f'{h}-s4-r0.bin'), '--fs-backend'], value)

    def test_compute_set(self):
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            self.skipTest('GravityMark captures or root views missing')
        rb = json.loads((ROOT / 'tests/data/row_block_rb_fnv.json').read_text())['rb_fnv']
        rv = json.loads(ROOT_VIEWS.read_text())['root_views']
        changed = {'1': {}, '2': {}}
        for name in sorted(rv):
            h = name[:16]
            with self.subTest(capture=name):
                off = self.compute(name, None)
                self.assertEqual(off['fnv'], rb[h], 'switch unset must be the candidate default')
                for value in ('1', '2'):
                    on = self.compute(name, value)
                    if on['fnv'] != off['fnv']:
                        changed[value][h] = [on[k] for k in ('instrs', 'code', 'threads', 'gprs', 'spills', 'fnv')] \
                            + on['runs']
                        self.assertGreaterEqual(on['threads'], off['threads'])
                        self.assertLessEqual(on['gprs'], off['gprs'])
                        self.assertLessEqual(on['spills'], off['spills'])
        for value in ('0', '3', 'on'):
            self.assertEqual(self.compute(f'{C4}-s5-r0.bin', value)['fnv'], rb[C4], f'APPLE_AGX_REROLL={value}')
        self.assertEqual(changed['2'], self.pin['compute'])
        self.assertEqual(changed['1'], self.pin['compute'])

    def test_fragment_set(self):
        if not CAPS.exists():
            self.skipTest('GravityMark captures missing')
        fs_off = json.loads((ROOT / 'tests/data/layer_licm_fnv.json').read_text())['fs_off']
        changed = {}
        for h, fnv in sorted(fs_off.items()):
            with self.subTest(fragment=h):
                self.assertEqual(self.fs_std(h, None)['fnv'], fnv)
                self.assertEqual(self.fs_std(h, '2')['fnv'], fnv, 'compute-only value changed a fragment shader')
                on = self.fs_std(h, '1')
                if on['fnv'] != fnv:
                    changed[h] = [on[k] for k in ('instrs', 'code', 'threads', 'gprs', 'spills', 'fnv')] + on['runs']
        self.assertEqual(changed, self.pin['fs_std'])

    def test_planet_production_lift(self):
        if not PLANET_CAPS.exists():
            self.skipTest('planet capture missing')
        off = self.planet(None)
        self.assertEqual([off['instrs'], off['gprs'], off['threads'], off['fnv']], self.pin['planet_off'])
        self.assertEqual(self.planet('2')['fnv'], off['fnv'])
        on = self.planet('1')
        self.assertEqual([on[k] for k in ('instrs', 'code', 'threads', 'gprs', 'spills', 'fnv')] + on['runs'],
                         self.pin['planet_on'])


class RerollStack(unittest.TestCase):
    """Build 30.0.3056.0 (RRL) failed its Arm64 STACK_FRAMES gate (largest 42672 > 16384 bytes): per-unit scratch arrays of the
    pass lived on the stack. No local array of structs sized AGX_WIN32_REROLL_MAX_UNITS and no local array of 256 or more elements
    may come back in agx_win32_reroll.h."""
    def test_no_large_stack_arrays(self):
        src = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_win32_reroll.h').read_text()
        bad = [l for l in src.splitlines()
               if (re.match(r'^\s+struct\s+\w+\s+\**\s*\w+\[AGX_WIN32_REROLL_MAX_UNITS\]\s*[;=]', l)
                   and 'struct agx_win32_reroll_seq seq[' not in l)  # 16-byte entries (pointer + two counts): 1 KiB
               or re.match(r'^\s+[\w\s\*]+\b\w+\[(\d{3,})\]\s*[;=,]', l) and int(re.search(r'\[(\d{3,})\]', l).group(1)) >= 256]
        self.assertEqual(bad, [])


if __name__ == '__main__':
    unittest.main()
