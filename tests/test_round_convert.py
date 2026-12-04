"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
ROUND-CONVERT (gap review 2026-12-04; APPLE_AGX_ROUND_CONVERT=1 exactly, default OFF, a process switch outside the
keep rule; mesa/scripts/native-asahi-latency-schedule.py):
the texture lowering's array-layer sequence is fround_even -> fmax(., 0) -> f2u32: round to even, then convert with
truncation. Rounding is monotonic and keeps zero, so the sequence equals fmax(x, 0) converted in
round-to-nearest-even mode, one instruction fewer per array sample. The switch emits that form when the rounded value
and the maximum have no other use.
HARDWARE CAVEAT, the reason it is not a default: Apple's own compiled code never converts float to integer in any
mode but truncation, so that the convert instruction honours round-to-nearest-even in this direction is a fact only
the layer probe can establish. This test pins the offline form only. It fails if:
- with the switch unset or any value other than exactly "1" the lighting kernel (806ee7b1bdb1944a) is not the recorded
  default compile (tests/data/layer_licm_fnv.json "off");
- with the switch on the kernel still holds a round-to-even instruction of a layer sequence, does not convert those
  24 layers in round-to-nearest-even mode, does not lose exactly one instruction per sequence, or changes threads,
  half-registers or spills;
- with the switch on any of the 82 GravityMark compute compiles gains instructions, half-registers or spills or loses
  threads, or the set of kernels it changes or their binaries differ from tests/data/round_convert_fnv.json;
- it does not compose with LAYER-LICM (both on: the kernel must keep LAYER-LICM's loop bodies and lose the same 24).
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

PIN = ROOT / 'tests/data/round_convert_fnv.json'
OFF = ROOT / 'tests/data/layer_licm_fnv.json'
C4 = '806ee7b1bdb1944a'
LAYERS = 24


class RoundConvert(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='round-convert-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'round_convert_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('GravityMark captures or root views missing')
        with open(ROOT_VIEWS) as f:
            cls.rv = json.load(f)['root_views']
        with open(PIN) as f:
            cls.pin = json.load(f)
        with open(OFF) as f:
            cls.off = json.load(f)['off']
        cls.cache = {}

    def compile(self, h, rc=None, layer=None):
        if (h, rc, layer) in self.cache:
            return self.cache[(h, rc, layer)]
        name = f'{h}-s5-r0.bin'
        r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                            f'--root-views={self.rv[name]}', '--print-selected', f'--tag={h[8:]}'],
                           env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_ROUND_CONVERT=rc,
                                         APPLE_AGX_LAYER_LICM=layer),
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-400:])
        cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        main = r.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        out = dict(instrs=int(f('instrs')), code=int(f('code')), gprs=int(f('gprs')), threads=int(f('threads')),
                   spills=int(f('spills')), fnv=f('binary-fnv'),
                   rint=len(re.findall(r'\brint\b', main)),
                   rte=sum(1 for l in main.splitlines() if 'f_to_u32' in l and l.rstrip().endswith('rte')))
        self.cache[(h, rc, layer)] = out
        return out

    def test_off_is_the_recorded_compile(self):
        for value in (None, '0', '2', 'on', '11'):
            self.assertEqual(self.compile(C4, value)['fnv'], self.off[C4], f'APPLE_AGX_ROUND_CONVERT={value}')

    def test_lighting_kernel_converts_its_layers_in_round_to_nearest_even(self):
        off, on = self.compile(C4), self.compile(C4, '1')
        self.assertEqual(off['rint'], LAYERS, 'RED: the standing compile rounds every layer before converting')
        self.assertEqual(off['rte'], 0)
        self.assertEqual(on['rint'], 0)
        self.assertEqual(on['rte'], LAYERS)
        self.assertEqual(on['instrs'], off['instrs'] - LAYERS)
        self.assertEqual((on['threads'], on['gprs'], on['spills']), (off['threads'], off['gprs'], off['spills']))

    def test_composes_with_layer_licm(self):
        layer, both = self.compile(C4, None, '1'), self.compile(C4, '1', '1')
        self.assertEqual(both['instrs'], layer['instrs'] - LAYERS)
        self.assertEqual(both['rint'], 0)
        self.assertEqual((both['threads'], both['gprs'], both['spills']),
                         (layer['threads'], layer['gprs'], layer['spills']))

    def test_switch_on_costs_nothing_and_changes_the_recorded_set(self):
        changed = {}
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h), self.compile(h, '1')
                self.assertLessEqual(on['instrs'], off['instrs'])
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])
                if on['fnv'] != off['fnv']:
                    changed[h] = [on['instrs'], on['code'], on['threads'], on['gprs'], on['fnv']]
        self.assertEqual(changed, self.pin['on'])


if __name__ == '__main__':
    unittest.main()
