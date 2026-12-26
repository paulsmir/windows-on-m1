"""The wait placement (one slot, state across blocks) and the jump cost of 4, default on since EXP3218 (30.0.3089.0 pair, FULL and
PERF both higher).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- the default compile is not the one EXP3218 measured (the three switches set to 1, 1 and 4), or the three kill words
  (0, 0 and 19) do not give the compile before the promotion, for any captured GravityMark compute kernel;
- the defaults cost a kernel threads, registers, spills, fills or scratch.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, ROOT_VIEWS, WAIT_JUMP_KILL, clean_env

MEASURED = {'APPLE_AGX_WAIT_SINGLE_SLOT': '1', 'APPLE_AGX_WAIT_GLOBAL': '1', 'APPLE_AGX_JMP_NONE_COST': '4'}
STANDING = {'APPLE_AGX_SCHED_ROW': None, 'APPLE_AGX_LAYER_LICM': None}


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class WaitJumpDefaults(unittest.TestCase):
    def test_default_is_the_measured_compile(self):
        with tempfile.TemporaryDirectory(prefix='wait-jump-') as tmp:
            binary = load(ROOT / 'tools/agx_shader_cost.py', 'wj_shader_cost').build(Path(tmp))
            if not binary:
                self.skipTest('host Mesa / dxil-spirv trees not available')
            views = json.loads(ROOT_VIEWS.read_text())['root_views']

            def cost(name, words):
                r = subprocess.run([str(binary), str(CAPS / name), '--production', '--soft-fault-loads', f'--root-views={views[name]}',
                                    f'--tag={name[8:16]}'], env=clean_env(**STANDING, **words), capture_output=True, text=True, timeout=300)
                self.assertEqual(r.returncode, 0, r.stderr[-2000:])
                line = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
                return {k: re.search(rf'\b{k} (\S+)', line).group(1) for k in ('binary-fnv', 'threads', 'gprs', 'spills', 'fills', 'scratch')}

            names = sorted(n for n in views if (CAPS / n).exists())
            self.assertEqual(len(names), 82)
            unset = dict.fromkeys(MEASURED)
            with ThreadPoolExecutor(6) as pool:
                rows = list(pool.map(lambda n: (n, cost(n, unset), cost(n, MEASURED), cost(n, WAIT_JUMP_KILL)), names))
            changed = 0
            for name, default, measured, killed in rows:
                with self.subTest(capture=name):
                    self.assertEqual(default, measured)
                    self.assertGreaterEqual(int(default['threads']), int(killed['threads']))
                    for k in ('gprs', 'spills', 'fills', 'scratch'):
                        self.assertLessEqual(int(default[k]), int(killed[k]), k)
                changed += default['binary-fnv'] != killed['binary-fnv']
            self.assertGreaterEqual(changed, 70)


if __name__ == '__main__':
    unittest.main()
