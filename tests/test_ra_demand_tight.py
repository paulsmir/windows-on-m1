"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-DEMAND (APPLE_AGX_RA_DEMAND) bounds the allocator by the demand; C-TIGHT (APPLE_AGX_SCHED_TIGHT) keeps the full-distance
schedule bounded by the pinned demand only if it saves registers without another wait. The test fails if:
- a value other than the exact "0" switches one off, or "0" does not;
- C-DEMAND differs from the compiler's own AGX_MESA_DEBUG=demand, the form all bench runs used, or gains registers,
  spills, fills or scratch, or loses threads on a GravityMark compute kernel;
- C-TIGHT keeps a variant with as many registers, more raw waits, fewer threads, or more spills, fills or scratch;
- C-TIGHT takes c5af950a (4 waits to 9, slower in EXP3236) or 7aa43c6c (same registers, slower in EXP3235), or misses
  fc968f7a (EXP3237).
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

DEMAND, TIGHT = 'APPLE_AGX_RA_DEMAND', 'APPLE_AGX_SCHED_TIGHT'
BASE = {DEMAND: 'cs', 'APPLE_AGX_NARROW_TEX': '1', 'APPLE_AGX_SHARED_STORE_VECTORIZE': '1'}
WAIT = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f]+\s+wait\b')
COST = ('spills', 'fills', 'scratch')


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class DemandTight(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='ra-demand-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = load(ROOT / 'tools/agx_shader_cost.py', 'demand_shader_cost').build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.views = json.loads(Path(ROOT_VIEWS).read_text())['root_views']
        cls.captures = sorted(c.name for c in CAPS.glob('*-s5-r0.bin') if c.name in cls.views)

    def compile(self, name, switches, debug=None):
        env = clean_env(**switches)
        if debug:
            env['AGX_MESA_DEBUG'] = debug
        run = subprocess.run([str(self.binary), str(CAPS / name), '--production', f'--root-views={self.views[name]}',
                              '--soft-fault-loads', '--print-selected'], env=env, capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        cost = next(l for l in run.stdout.splitlines() if l.startswith('COST '))
        get = lambda key: re.search(rf'\b{key} (\S+)', cost).group(1)
        main = run.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        return {'fnv': get('binary-fnv'), 'waits': sum(bool(WAIT.match(l)) for l in main.splitlines()),
                **{k: int(get(k)) for k in ('threads', 'gprs') + COST}}

    def all(self, switches, debug=None):
        self.assertGreaterEqual(len(self.captures), 80)
        with ThreadPoolExecutor(6) as pool:
            return dict(zip(self.captures, pool.map(lambda n: self.compile(n, switches, debug), self.captures)))

    def capture(self, tag):
        return next(n for n in self.captures if n[8:16] == tag)

    def test_only_exactly_zero_switches_off(self):
        name = self.capture('fc968f7a')
        off = self.compile(name, {})['fnv']
        self.assertEqual(self.compile(name, {DEMAND: '0', TIGHT: '0'})['fnv'], off)
        on = self.compile(name, {**BASE, TIGHT: '1'})['fnv']
        self.assertNotEqual(on, self.compile(name, {**BASE, TIGHT: '0'})['fnv'])
        for value in (None, '', '2', ' 0', '0 ', 'on'):
            with self.subTest(value=value):
                self.assertEqual(self.compile(name, {**BASE, DEMAND: value, TIGHT: value})['fnv'], on)

    def test_demand_is_the_debug_bound_and_costs_no_occupancy(self):
        off, on, debug = self.all({}), self.all({DEMAND: 'cs'}), self.all({}, 'demand')
        for name in self.captures:
            with self.subTest(capture=name):
                self.assertEqual(on[name], debug[name])
                self.assertGreaterEqual(on[name]['threads'], off[name]['threads'])
                for key in ('gprs',) + COST:
                    self.assertLessEqual(on[name][key], off[name][key], key)
        self.assertLess(on[self.capture('7aa43c6c')]['gprs'], off[self.capture('7aa43c6c')]['gprs'])

    def test_tight_keeps_only_fewer_registers_without_more_waits(self):
        wide, tight = self.all(BASE), self.all({**BASE, TIGHT: '1'})
        taken = {n[8:16] for n in self.captures if tight[n]['fnv'] != wide[n]['fnv']}
        for name in self.captures:
            if name[8:16] not in taken:
                continue
            with self.subTest(capture=name):
                self.assertLess(tight[name]['gprs'], wide[name]['gprs'])
                self.assertLessEqual(tight[name]['waits'], wide[name]['waits'])
                self.assertGreaterEqual(tight[name]['threads'], wide[name]['threads'])
                for key in COST:
                    self.assertLessEqual(tight[name][key], wide[name][key], key)
        self.assertIn('fc968f7a', taken)
        self.assertFalse(taken & {'c5af950a', '7aa43c6c'})


if __name__ == '__main__':
    unittest.main()
