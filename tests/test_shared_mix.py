"""APPLE_AGX_SHARED_MIX: vectorized workgroup stores behind a guard per shader (EXP3222).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Vectorized stores need aligned register groups. In f71c9106 that costs a thread step (448 to 384 threads), so the raw
switch must not become a default. With APPLE_AGX_SHARED_MIX=1 (stores) or =2 (stores, store forwarding, C-ORDER and split
memory chains) no shader may lose threads or gain spills, fills or scratch; the two traversal shaders of GravityMark must
get exactly the code of the raw switches that EXP3222 measured; and with the switch off nothing may change.
"""
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d12_shared_load_cse import CAPS, REGISTER_KILL, ROOT, ROOT_VIEWS, load

A = 'APPLE_AGX_'
RAW = {1: {A + 'SHARED_STORE_VECTORIZE': '1'},
       2: {A + 'SHARED_STORE_VECTORIZE': '1', A + 'SHARED_FORWARD': '1', A + 'SPLIT_MEM_CHAINS': '1', A + 'SCHED_ORDER': '1'}}
TRAVERSAL = ('97ae4b027aa43c6c', 'e5ffd902fc968f7a')
REFUSED = 'f71c9106'


class SharedMix(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CAPS.is_dir():
            raise unittest.SkipTest('shader captures not available')
        cls.tmp = tempfile.TemporaryDirectory(prefix='shared-mix-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = load(ROOT / 'tools/agx_shader_cost.py', 'mix_shader_cost').build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.views = json.loads(ROOT_VIEWS.read_text())['root_views']

    def compile(self, name, env):
        # package defaults, except the register switches (tests/test_register_defaults.py)
        run = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                              '--root-views=' + self.views[name]], env={'PATH': '/usr/bin:/bin', **REGISTER_KILL, **env},
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        line = [l for l in run.stdout.splitlines() if l.startswith('COST ')][-1]
        cost = {k: int(re.search(rf'\b{k} (\d+)', line).group(1)) for k in ('threads', 'spills', 'fills', 'scratch')}
        return re.search(r'binary-fnv (\S+)', line).group(1), cost

    def worse(self, cost, plain):
        return cost['threads'] < plain['threads'] or any(cost[k] > plain[k] for k in ('spills', 'fills', 'scratch'))

    def test_traversal_gets_the_measured_code(self):
        for kernel in TRAVERSAL:
            name = kernel + '-s5-r0.bin'
            plain, _ = self.compile(name, {})
            self.assertEqual(self.compile(name, {A + 'SHARED_MIX': '0'})[0], plain)
            for state, raw in RAW.items():
                with self.subTest(kernel=kernel, state=state):
                    code, _ = self.compile(name, {A + 'SHARED_MIX': str(state)})
                    self.assertEqual(code, self.compile(name, raw)[0])
                    self.assertNotEqual(code, plain)

    def test_a_shader_that_would_lose_threads_keeps_its_code(self):
        name = next(p.name for p in CAPS.glob('*' + REFUSED + '-s5-r0.bin'))
        plain, cost = self.compile(name, {})
        for state, raw in RAW.items():
            with self.subTest(state=state):
                self.assertTrue(self.worse(self.compile(name, raw)[1], cost), 'the raw switch no longer costs threads here')
                self.assertEqual(self.compile(name, {A + 'SHARED_MIX': str(state)})[0], plain)


if __name__ == '__main__':
    unittest.main()
