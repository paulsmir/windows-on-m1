"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The C-ORDER / C-ROW keep receipt (measure-d3d12-order-keep, fixture ORDERKEEP line) is one per-thread record written by
every function compile. The L1 r2 outer rule (agx_compile_shader_nir: L1 compile, then the clone without L1) and SPEC1
(agx_win32_compile_spec: as-is, then hoisted) each compile twice and keep one result, so without care the receipt describes
the LAST inner compile, not the kept one (2026-12-04 fixture: k49 L1(2)+ORDER reported "kept 1" while the binary was the
L1-alone binary; k49 SPEC1+ROW reported "kept 0" while the C-ROW binary was kept; every SPEC1 case reported the discarded
compile's thread count). The test fails if, for k48 and k49 under L1 (level 2, tagged) or SPEC1 with C-ORDER or C-ROW:
- the receipt's kept bit disagrees with whether the final binary differs from the same compile without C-ORDER / C-ROW;
- the receipt's thread count of the kept side (on when kept, off otherwise) is not the final binary's thread count.
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

KERNELS = {'k48': 'a8260e4297efffb3', 'k49': '6cf11e8ab1db88bf'}
RECEIPT = re.compile(r'^ORDERKEEP kept (\d) waits (\d+)->(\d+) threads (\d+)->(\d+) instrs (\d+)->(\d+)$', re.M)


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class OrderReceiptNesting(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='order-nesting-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'nesting_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']

    def compile(self, h, **env):
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={self.rv[f"{h}-s5-r0.bin"]}',
                '--soft-fault-loads', f'--tag={h[8:]}']
        r = subprocess.run([str(self.binary), *args], env=clean_env(**env), capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        m = RECEIPT.search(r.stdout)
        return {'fnv': f('binary-fnv'), 'threads': int(f('threads')), 'receipt': tuple(map(int, m.groups())) if m else None}

    def check(self, name, outer, switch):
        h = KERNELS[name]
        base = self.compile(h, **outer)
        got = self.compile(h, **outer, **switch)
        self.assertIsNotNone(got['receipt'], 'no keep receipt')
        kept, _, _, t_off, t_on, _, _ = got['receipt']
        self.assertEqual(bool(kept), got['fnv'] != base['fnv'], (got, base))
        self.assertEqual(t_on if kept else t_off, got['threads'], got)

    def test_receipt_describes_the_kept_compile(self):
        for name, h in KERNELS.items():
            l1 = {'APPLE_AGX_SHARED_LOAD_CSE': '2', 'APPLE_AGX_SHARED_LOAD_CSE_TAGS': h[8:]}
            spec = {'APPLE_AGX_SPEC_GUARDED': '1'}
            for oname, outer in (('L1', l1), ('SPEC1', spec), ('L1+SPEC1', {**l1, **spec})):
                for sname, switch in (('ORDER', {'APPLE_AGX_SCHED_ORDER': '1'}), ('ROW', {'APPLE_AGX_SCHED_ROW': '1'})):
                    with self.subTest(kernel=name, outer=oname, switch=sname):
                        self.check(name, outer, switch)


if __name__ == '__main__':
    unittest.main()
