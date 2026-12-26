"""LOOP-ORDER (default on, APPLE_AGX_LOOP_ORDER=0 off): C-ORDER in the blocks inside loops only.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: every reordered block is checked by the test build against rules written apart from the scheduler's own
  graph (results before their readers, accesses of one address space, barriers, coverage, discards); a planted swap
  shows that the check fails;
- a kept result costs registers, threads, spills, fills, scratch, instructions or waits;
- any value but exactly "0" switches it off, or a captured shader changes with it off;
- the planet's loop, unrolled, again waits once per texture read, or its result loses threads.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, PLANET_KILL, ROOT_VIEWS, clean_env
import test_partial_unroll as unroll
from test_partial_unroll import DEFAULTS, NEG, PIXEL, PIXEL_VIEWS, PLANET, UNROLL

ORDER = 'APPLE_AGX_LOOP_ORDER'
CALL = 'chosen_loop_waits > 1 && !order_done && agx_win32_loop_order_enabled()'


@unittest.skipUnless(PIXEL and ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class LoopOrder(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = unroll.PlanetPasses.tmp = tempfile.TemporaryDirectory(prefix='loop-order-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = unroll.PlanetPasses.build('real')
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        checked = Path(cls.tmp.name) / 'checked'
        checked.mkdir()
        cls.checked = load(ROOT / 'tools/agx_shader_cost.py', 'lo_shader_cost').build(
            checked, defines=('AGX_WIN32_COMPILE_TEST',))
        cls.shaders = []
        for folder, table in ((CAPS, ROOT_VIEWS), (PIXEL, PIXEL_VIEWS)):
            views = json.loads(table.read_text())['root_views']
            cls.shaders += [(folder / n, views[n]) for n in sorted(views) if (folder / n).exists()]

    def run_one(self, binary, shader, *more, **words):
        path, view = shader
        return subprocess.run([str(binary), str(path), '--production', '--soft-fault-loads', f'--root-views={view}', *more],
                              capture_output=True, env=clean_env(**{**DEFAULTS, **words}), text=True, timeout=300)

    def cost(self, binary, shader, **words):
        run = self.run_one(binary, shader, '--print-selected', **words)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        line = next(l for l in run.stdout.splitlines() if l.startswith('COST '))
        get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
        main = run.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        return {'fnv': get('binary-fnv'), 'waits': len(re.findall(r'^\s*[0-9a-f]+: .*\bwait ', main, re.M)),
                **{k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch')}}, main

    @property
    def planet(self):
        return next(s for s in self.shaders if s[0].name.startswith(PLANET))

    def test_shader_count(self):
        self.assertEqual(len(self.shaders), 82 + 31)

    def test_captured_shaders_keep_rule_and_off(self):
        without = unroll.PlanetPasses.build('without', (CALL, 'false'))

        def row(shader):
            return (shader[0].name, self.cost(without, shader)[0], self.cost(self.binary, shader)[0],
                    self.cost(self.binary, shader, **{ORDER: '1'})[0])
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, self.shaders))
        self.assertEqual([n for n, none, off, _ in rows if none != off], [])
        for name, _, off, on in rows:
            with self.subTest(capture=name):
                self.assertGreaterEqual(on['threads'], off['threads'])
                for k in ('spills', 'fills', 'scratch', 'waits', 'gprs'):
                    self.assertLessEqual(on[k], off[k], k)

    def test_only_exactly_zero_switches_off(self):
        off = self.cost(self.binary, self.planet)[0]['fnv']
        on = self.cost(self.binary, self.planet, **{ORDER: '1'})[0]['fnv']
        self.assertNotEqual(on, off)
        for value in (None, '', '2', '00', '0 ', 'false'):
            with self.subTest(value=value):
                self.assertEqual(self.cost(self.binary, self.planet, **{ORDER: value})[0]['fnv'], on)

    def test_package_defaults_give_the_measured_planet(self):
        """No switch set at all: the shader of EXP3260 r0 (main part 5842 instructions with the exit, 231 half registers,
        448 threads), the same as with the three switches at 1."""
        named = self.cost(self.binary, self.planet, **{ORDER: '1', UNROLL: '1', NEG: '1'})[0]
        self.assertEqual(self.cost(self.binary, self.planet, **dict.fromkeys(PLANET_KILL))[0], named)
        self.assertEqual((named['gprs'], named['threads']), (231, 448))

    def test_reordered_blocks_keep_every_dependence(self):
        words = {ORDER: '1', UNROLL: '1', NEG: '1'}
        with ThreadPoolExecutor(4) as pool:
            runs = list(pool.map(lambda s: self.run_one(self.checked, s, **words), self.shaders))
        for (path, _), run in zip(self.shaders, runs):
            with self.subTest(capture=path.name):
                self.assertEqual(run.returncode, 0, run.stderr[-500:])
        self.assertGreater(sum(r.stderr.count('AGX_WIN32_LOOP_ORDERED') for r in runs), 20)
        planted = self.run_one(self.checked, self.planet, **words, AGX_WIN32_ORDER_PLANT='1')
        self.assertNotEqual(planted.returncode, 0)
        self.assertIn('AGX_WIN32_ORDER_MISMATCH', planted.stderr)

    def test_unrolled_loop_waits_once_per_trip(self):
        plain = self.cost(self.binary, self.planet)[0]
        on, main = self.cost(self.binary, self.planet, **{ORDER: '1', UNROLL: '1', NEG: '1'})
        self.assertEqual((on['threads'], on['gprs'], on['spills']), (plain['threads'], plain['gprs'], 0))
        self.assertLess(on['waits'], plain['waits'])
        # a straight run of code that ends in a counted jump and holds the four reads of a trip
        bodies = [b for b in re.split(r'\n.*\b(?:jmp_any|if|else|pop_exec|break|while|ldimm)\b.*', main)
                  if len(re.findall(r'\bsmpf\b', b)) == 4 and len(re.findall(r'\bexp2\b', b)) >= 20]
        self.assertEqual(len(bodies), 1)
        self.assertEqual(len(re.findall(r'\bwait\b', bodies[0])), 1)


if __name__ == '__main__':
    unittest.main()
