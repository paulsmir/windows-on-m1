"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-NARROW (APPLE_AGX_NARROW_TEX) allocates only the channels a masked texture or image result writes. The test fails if:
- a value other than exactly "1" or "cs" changes a compile (the switch must be byte-identical when off);
- a GravityMark compute compile with the switch on gains registers, spills, fills or scratch, or loses threads;
- c5af950a stops falling below 56 half registers (its masked results are the reason for the gain in EXP3238);
- a gather or sparse result is narrowed: the hardware writes all of its channels, so the next values would be overwritten.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, SCRIPT, load, local
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env


class NarrowSource(unittest.TestCase):
    def test_gather_and_sparse_keep_their_full_width(self):
        mesa = local('reference', 'mesa')
        if mesa is None:
            self.skipTest('pinned Mesa sources not available')
        files = load(SCRIPT, 'narrow_projection').FILES
        path = 'src/asahi/compiler/agx_compile.c'
        text = files[path]((mesa / path).read_text())
        self.assertIn('sparse ? 8 : agx_win32_tex_channels(b, &intr->def)', text)
        self.assertRegex(text, r'instr->is_sparse \? 8\s*: instr->op == nir_texop_tg4 \? 4\s*: agx_win32_tex_channels')
        self.assertEqual(text.count('agx_win32_tex_channels(b, &'), 2)


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class NarrowCompiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='narrow-tex-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = load(ROOT / 'tools/agx_shader_cost.py', 'narrow_shader_cost').build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.views = json.loads(Path(ROOT_VIEWS).read_text())['root_views']
        cls.captures = sorted(c.name for c in CAPS.glob('*-s5-r0.bin') if c.name in cls.views)

    def compile(self, name, value=None):
        run = subprocess.run([str(self.binary), str(CAPS / name), '--production', f'--root-views={self.views[name]}',
                              '--soft-fault-loads'], env=clean_env(APPLE_AGX_NARROW_TEX=value),
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        cost = next(l for l in run.stdout.splitlines() if l.startswith('COST '))
        get = lambda key: re.search(rf'\b{key} (\S+)', cost).group(1)
        return {'fnv': get('binary-fnv'), **{k: int(get(k)) for k in ('threads', 'gprs', 'spills', 'fills', 'scratch')}}

    def all(self, value):
        with ThreadPoolExecutor(6) as pool:
            return dict(zip(self.captures, pool.map(lambda n: self.compile(n, value), self.captures)))

    def test_only_the_two_exact_values_enable(self):
        name = '0b37088fc5af950a-s5-r0.bin'
        off = self.compile(name)['fnv']
        for value in ('0', '', '2', ' 1', '1 ', 'CS', 'css'):
            with self.subTest(value=value):
                self.assertEqual(self.compile(name, value)['fnv'], off)
        self.assertNotEqual(self.compile(name, '1')['fnv'], off)
        self.assertEqual(self.compile(name, 'cs'), self.compile(name, '1'))

    def test_no_gravitymark_compute_kernel_gets_worse(self):
        self.assertGreaterEqual(len(self.captures), 80)
        off, on = self.all(None), self.all('1')
        for name in self.captures:
            with self.subTest(capture=name):
                self.assertGreaterEqual(on[name]['threads'], off[name]['threads'])
                for key in ('gprs', 'spills', 'fills', 'scratch'):
                    self.assertLessEqual(on[name][key], off[name][key], key)
        self.assertGreater(sum(on[n]['fnv'] != off[n]['fnv'] for n in self.captures), 10)
        self.assertLess(on['0b37088fc5af950a-s5-r0.bin']['gprs'], 56)


if __name__ == '__main__':
    unittest.main()
