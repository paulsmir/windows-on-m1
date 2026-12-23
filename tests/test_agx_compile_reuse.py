"""Compile reuse in agx_win32_compile_function (native-asahi-latency-schedule.py).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The C-ROW pack comparison compiles the plain and the C-ROW variant with
AGX_WIN32_RA_PACK; RC122 then compiled the chosen one of them packed again,
the same target word for the same function (37 of 82 GravityMark corpus
kernels on ed5bf33f5, ~8 % of the corpus compile time). Invariants, on a
test build of the projected compiler (AGX_WIN32_COMPILE_TEST, never defined
by the driver build):
- no function compiles the same target word twice (dups 0), and the corpus
  really takes the reuse path (reuses > 0, so the check is not vacuous);
- every reuse equals the fresh compile of its target (the test build
  compiles it again and aborts with AGX_WIN32_REUSE_MISMATCH otherwise);
- the check fails when it should: AGX_WIN32_REUSE_PLANT=1 flips one cached
  byte, and every run that reuses must abort with the mismatch.
- LAYER-LICM (default on since 3065) re-compiled the chosen variant, its
  packed form and, through RC122, the kept layer's packed form (C4
  806ee7b1bdb1944a: 13 compiles, 5 repeating a target on 2df72d9f3 + the
  C-ROW reuse). Its plain side now comes from the chosen compile and its
  packed compiles from the cache; the test build checks each against a fresh
  compile, and AGX_WIN32_REUSE_PLANT=loop (a kept loop count off by one) must
  abort.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))

from test_d3d12_shared_load_cse import REGISTER_KILL  # noqa: E402


def local(*parts):
    tree = os.environ.get('AGX_LOCAL_TREE')
    bases = ([Path(tree)] if tree else []) + [ROOT / '.local', ROOT.parents[1] / '.local']
    for base in bases:
        path = base.joinpath(*parts)
        if path.exists():
            return path
    return None


COUNTS = re.compile(r'^AGX_WIN32_COMPILES (\d+) dups (\d+) reuses (\d+)$', re.M)


class CompileReuse(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        caps = local('experiments', 'EXP1969-no-wait', 'evidence', 'shader-capture')
        if not caps:
            raise unittest.SkipTest('EXP1969 corpus captures not available')
        import agx_shader_cost
        cls.tmp = tempfile.TemporaryDirectory(prefix='compile-reuse-')
        try:
            cls.fixture = agx_shader_cost.build(cls.tmp.name, defines=('AGX_WIN32_COMPILE_TEST',))
        except Exception:
            cls.tmp.cleanup()
            raise
        if not cls.fixture:
            cls.tmp.cleanup()
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        views = json.loads((ROOT / 'tests/data/l1_root_views.json').read_text())['root_views']
        cls.jobs = [[str(caps / name), '--production', '--soft-fault-loads', f'--root-views={view}']
                    for name, view in sorted(views.items()) if (caps / name).exists()]
        cls.env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_')}

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, args, **extra):
        return subprocess.run([str(self.fixture), *args], env={**self.env, **extra}, capture_output=True,
                              text=True, timeout=300)

    def test_no_function_compiles_a_target_twice(self):
        self.assertGreaterEqual(len(self.jobs), 80)
        reuses = 0
        for args in self.jobs:
            with self.subTest(kernel=Path(args[0]).name):
                r = self.run_fixture(args)
                self.assertEqual(r.returncode, 0, r.stderr[-2000:])
                self.assertNotIn('AGX_WIN32_REUSE_MISMATCH', r.stderr)
                counts = [tuple(map(int, m)) for m in COUNTS.findall(r.stderr)]
                self.assertTrue(counts, 'no AGX_WIN32_COMPILES line: not the test build')
                for compiles, dups, used in counts:
                    self.assertEqual(dups, 0, f'{compiles} compiles, {dups} repeat a target')
                    reuses += used
        self.assertGreater(reuses, 0, 'no kernel took the reuse path')

    C4 = '806ee7b1bdb1944a-s5-r0.bin'

    def test_cache_is_not_on_the_stack(self):
        """The 3067 build (2026-12-08) failed STACK_FRAMES on ARM64 (32896 B > 16384): six cache slots of whole
        agx_shader_info lived in agx_win32_compile_function's frame. The cache must come from the heap, and no function
        may hold it (or any array of it) as a local."""
        text = (ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py').read_text()
        self.assertNotRegex(text, r'struct agx_win32_pack_cache\s+\w+\s*\[')
        self.assertIn('calloc(AGX_WIN32_PACK_CACHE_SLOTS, sizeof(*cache))', text)
        for helper in ('agx_win32_pack_cache_find(', 'agx_win32_pack_cache_slot('):
            body = text[text.index(helper + 'struct agx_win32_pack_cache *cache'):]
            self.assertIn('if (!cache)', body[:body.index('\n}\n')])


    def c4(self):
        jobs = [args for args in self.jobs if Path(args[0]).name == self.C4]
        self.assertEqual(len(jobs), 1, 'C4 capture missing from the corpus views')
        return jobs[0]

    def counts(self, r):
        return [tuple(map(int, m)) for m in COUNTS.findall(r.stderr)]

    def test_licm_kernel_reuses_instead_of_recompiling(self):
        # the count is from before the EXP3244 defaults: C-ORDER takes another path through this kernel (still no
        # repeated target, see the corpus test)
        on = self.run_fixture(self.c4(), **REGISTER_KILL)
        self.assertEqual(on.returncode, 0, on.stderr[-2000:])
        off = self.run_fixture(self.c4(), APPLE_AGX_LAYER_LICM='0', **REGISTER_KILL)
        self.assertEqual(off.returncode, 0, off.stderr[-2000:])
        on_counts, off_counts = self.counts(on), self.counts(off)
        self.assertTrue(on_counts and off_counts)
        self.assertEqual(sum(c[1] for c in on_counts), 0, on_counts)
        # the LICM path reuses (plain side, its packed form, RC122) beyond what C-ROW alone reuses
        self.assertGreaterEqual(sum(c[2] for c in on_counts), sum(c[2] for c in off_counts) + 3,
                                (on_counts, off_counts))

    def test_planted_loop_mismatch_aborts(self):
        planted = self.run_fixture(self.c4(), AGX_WIN32_REUSE_PLANT='loop')
        self.assertNotEqual(planted.returncode, 0)
        self.assertIn('AGX_WIN32_REUSE_MISMATCH chosen', planted.stderr)

    def test_planted_mismatch_aborts(self):
        reusing = 0
        for args in self.jobs:
            clean = self.run_fixture(args)
            if not sum(int(m[2]) for m in COUNTS.findall(clean.stderr)):
                continue
            reusing += 1
            with self.subTest(kernel=Path(args[0]).name):
                planted = self.run_fixture(args, AGX_WIN32_REUSE_PLANT='1')
                self.assertNotEqual(planted.returncode, 0)
                self.assertIn('AGX_WIN32_REUSE_MISMATCH', planted.stderr)
        self.assertGreater(reusing, 0)


if __name__ == '__main__':
    unittest.main()
