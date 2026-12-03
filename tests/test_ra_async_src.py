"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-WAR (APPLE_AGX_RA_ASYNC_SRC=1, K48-MT-COMPILER-DESIGN.md): Asahi's allocator frees a load's last-read address register
right after the load and first fit gives it to the next value, so an ALU instruction overwrites the address of a
device_load that is still pending (k48 0x144/0x14c: `load .. r11; iadd r11`). Apple's compiler almost never does this (12
distance-1 cases in 2332 loads; ours 263 in 1264 over the 82 GravityMark compute kernels). The test fails if:
- with the switch on, the real k48 and traversal compiles keep their distance-1 overwrites (count must fall) or lose
  threads, gain spills or scratch;
- any of the 82 GravityMark compute compiles loses threads or gains spills / fills / scratch with the switch on (the keep
  rule's occupancy half; the switch only re-picks inside the registers already in use);
- any value other than exactly "1" changes a compile, or APPLE_AGX_RA_ASYNC_SRC_TAGS does not limit the switch to the
  named kernels (an untagged compile and an unparsable list must give the off binary).
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_dxbc_to_nir import local_tree
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env
import json

LINE = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)$')
NOWRITE = ('store', 'stack_store', 'lstore', 'st_tile', 'if', 'else', 'while', 'wait', 'jmp', 'pop', 'stop', 'barrier')


def overwrites(main):
    """(device loads, ALU overwrites of a pending load's register offset before a wait on its slot, at distance 1)."""
    pend = []; loads = h = d1 = n = 0
    for line in main.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        n += 1; op = m.group(2); args = [a.strip() for a in m.group(3).split(',')]
        if op == 'wait':
            pend = [p for p in pend if p[0] != args[0]]; continue
        dest = set()
        if args and re.match(r'^r\d', args[0]) and not op.startswith(NOWRITE):
            dest = {int(x) for x in re.findall(r'r(\d+)', args[0])}
        if op != 'load':
            for p in pend:
                if p[1] in dest:
                    h += 1; d1 += (n - p[2] == 1)
            pend = [p for p in pend if p[1] not in dest]
        if op == 'load' and len(args) >= 6:
            loads += 1
            r = re.match(r'^r(\d+)', args[2]); dd = {int(x) for x in re.findall(r'r(\d+)', args[0])}
            if r and int(r.group(1)) not in dd:
                pend.append((args[-1], int(r.group(1)), n))
    return loads, h, d1


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class RaAsyncSrc(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='ra-async-src-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'cwar_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']   # capture file name -> root views (EXP3068 receipts)

    def compile(self, h, setting=None, tag=None, tags=None):
        rv = self.rv_of(h)
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={rv}', '--soft-fault-loads', '--print-selected']
        if tag:
            args.append(f'--tag={tag}')
        run = subprocess.run([str(self.binary), *args], env=clean_env(APPLE_AGX_RA_ASYNC_SRC=setting, APPLE_AGX_RA_ASYNC_SRC_TAGS=tags),
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        out = run.stdout
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        return {'threads': int(f('threads')), 'spills': int(f('spills')), 'fills': int(f('fills')), 'scratch': int(f('scratch')),
                'fnv': f('binary-fnv'), 'war': overwrites(main)}

    def rv_of(self, h):
        v = self.rv.get(f'{h}-s5-r0.bin')
        self.assertTrue(v, f'no root views for {h}')
        return v

    def test_only_exactly_one_enables(self):
        k48 = 'a8260e4297efffb3'
        off = self.compile(k48)['fnv']
        for value in ('0', '2', ' 1', '1 ', 'true'):
            with self.subTest(value=value):
                self.assertEqual(self.compile(k48, value)['fnv'], off)
        self.assertNotEqual(self.compile(k48, '1')['fnv'], off)

    def test_real_kernels_lose_pending_address_overwrites(self):
        for name, h in (('k48', 'a8260e4297efffb3'), ('traversal', '97ae4b027aa43c6c')):
            with self.subTest(kernel=name):
                a, b = self.compile(h), self.compile(h, '1')
                self.assertLess(b['war'][2], a['war'][2], (name, a['war'], b['war']))
                self.assertGreaterEqual(b['threads'], a['threads'])
                for k in ('spills', 'fills', 'scratch'):
                    self.assertLessEqual(b[k], a[k], (name, k))

    def test_all_gm_compute_compiles_keep_occupancy(self):
        caps = sorted(CAPS.glob('*-s5-r0.bin')); self.assertEqual(len(caps), 82)
        for c in caps:
            h = c.name[:16]
            if f'{h}-s5-r0.bin' not in self.rv:
                continue
            with self.subTest(capture=h):
                a, b = self.compile(h), self.compile(h, '1')
                self.assertGreaterEqual(b['threads'], a['threads'], h)
                for k in ('spills', 'fills', 'scratch'):
                    self.assertLessEqual(b[k], a[k], (h, k))

    def test_tags_limit_the_switch_and_fail_closed(self):
        k48, k49 = 'a8260e4297efffb3', '6cf11e8ab1db88bf'
        off48, off49 = self.compile(k48)['fnv'], self.compile(k49)['fnv']
        self.assertNotEqual(self.compile(k48, '1', tag='97efffb3', tags='97efffb3')['fnv'], off48)
        self.assertEqual(self.compile(k49, '1', tag='b1db88bf', tags='97efffb3')['fnv'], off49)
        self.assertEqual(self.compile(k48, '1', tags='97efffb3')['fnv'], off48)          # untagged compile: no C-WAR
        self.assertEqual(self.compile(k48, '1', tag='97efffb3', tags='zz')['fnv'], off48)  # unparsable list


if __name__ == '__main__':
    unittest.main()
