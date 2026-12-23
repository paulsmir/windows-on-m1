"""The register switches and C-ORDER, default on for compute since EXP3244 (30.0.3097.0, FULL with against without them).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- the default compile is not the one EXP3244 measured (RA_DEMAND=cs, NARROW_TEX=cs, SCHED_TIGHT=1, SHARED_MIX=1,
  SCHED_ORDER=1), or the kill words "0" do not give the compile before the promotion, for any captured GravityMark compute kernel;
- the defaults cost a kernel threads, spills, fills or scratch, or registers beyond 32 half registers (vectorized
  workgroup stores take aligned groups: 4376591760395f11 has 31 for 23, as measured in EXP3244);
- the defaults reach a pixel shader: NARROW_TEX and RA_DEMAND are only proven on compute.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, REGISTER_KILL, ROOT_VIEWS, WAIT_JUMP_KILL, clean_env

MEASURED = {'APPLE_AGX_RA_DEMAND': 'cs', 'APPLE_AGX_NARROW_TEX': 'cs', 'APPLE_AGX_SCHED_TIGHT': '1',
            'APPLE_AGX_SHARED_MIX': '1', 'APPLE_AGX_SCHED_ORDER': '1'}
STANDING = {'APPLE_AGX_SCHED_ROW': None, 'APPLE_AGX_LAYER_LICM': None, **dict.fromkeys(WAIT_JUMP_KILL)}
UNSET = dict.fromkeys(MEASURED)


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class RegisterDefaults(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='register-defaults-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = load(ROOT / 'tools/agx_shader_cost.py', 'rd_shader_cost').build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.views = json.loads(ROOT_VIEWS.read_text())['root_views']

    def cost(self, name, flags, words):
        r = subprocess.run([str(self.binary), str(CAPS / name), *flags], env=clean_env(**STANDING, **words),
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            return None
        line = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        return {k: re.search(rf'\b{k} (\S+)', line).group(1)
                for k in ('binary-fnv', 'threads', 'gprs', 'spills', 'fills', 'scratch')}

    def test_default_is_the_measured_compile(self):
        names = sorted(n for n in self.views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)

        def row(name):
            flags = ('--production', '--soft-fault-loads', f'--root-views={self.views[name]}')
            return name, *(self.cost(name, flags, words) for words in (UNSET, MEASURED, REGISTER_KILL))
        with ThreadPoolExecutor(6) as pool:
            rows = list(pool.map(row, names))
        changed = 0
        for name, default, measured, killed in rows:
            with self.subTest(capture=name):
                self.assertIsNotNone(default)
                self.assertEqual(default, measured)
                self.assertGreaterEqual(int(default['threads']), int(killed['threads']))
                for k in ('spills', 'fills', 'scratch'):
                    self.assertLessEqual(int(default[k]), int(killed[k]), k)
                self.assertLessEqual(int(default['gprs']), max(int(killed['gprs']), 32))
            changed += default['binary-fnv'] != killed['binary-fnv']
        self.assertGreaterEqual(changed, 40)

    def test_pixel_shaders_keep_their_code(self):
        names = sorted(p.name for p in CAPS.glob('*-s4-r0.bin'))

        def row(name):
            return name, *(self.cost(name, ('--fs-backend',), words)
                           for words in (UNSET, REGISTER_KILL, {**UNSET, 'APPLE_AGX_NARROW_TEX': '1'}))
        with ThreadPoolExecutor(6) as pool:
            rows = [r for r in pool.map(row, names) if r[1]]
        self.assertGreaterEqual(len(rows), 8)
        for name, default, killed, _ in rows:
            with self.subTest(capture=name):
                self.assertEqual(default, killed)
        self.assertTrue(any(narrow != default for _, default, _, narrow in rows), 'the switch reaches no pixel shader here')


if __name__ == '__main__':
    unittest.main()
