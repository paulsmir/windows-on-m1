"""Descriptor ranges a shader indexes at run time (SM 5.1 and later).

Microsoft's rule: ConstantBuffer<T>, ByteAddressBuffer, StructuredBuffer and
every other descriptor array may be indexed at run time at every binding tier
("Dynamic Indexing using HLSL 5.1"); a stage's tables hold at most 14 CBVs
below binding tier 3 and the full heap at tier 3 ("Hardware Tiers").

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With raw SRV slots read as shader buffers (the owner's default) a raw or
  structured SRV range indexed at run time was refused ("dynamically indexed
  shader buffer"): pipeline creation failed for a valid shader.
- That translation must leave every other shader as it is: a single raw SRV
  beside such a range stays a shader buffer.
- An SM 5.1 constant-buffer range (DXBC) was refused at every tier; at tier 3
  one that is unbounded or does not fit the slots must read the heap, never a
  slot of another buffer.
- An unbounded CBV range below tier 3 has no descriptor form to read and is
  refused, never half bound.
"""
from pathlib import Path
import re
import subprocess
import unittest

from tests import test_dxil_to_nir as base

DXIL = base.ROOT / 'tests/fixtures/dxil/bindless'
DXBC = base.ROOT / 'tests/fixtures/dxbc'


class BindlessShaders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        base.DxilToNir.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, binary, path, *args):
        r = subprocess.run([str(binary), str(path), *args], capture_output=True, text=True, timeout=120)
        self.assertGreaterEqual(r.returncode, 0, r.stderr[-2000:])
        return r.stdout

    def test_raw_srv_ranges_are_indexed_at_run_time(self):
        out = self.run_fixture(self.dxil, DXIL / 'buffer_arrays_cs.dxil', '--srv-ssbo', '--print-final')
        self.assertRegex(out, r'TRANSLATED stage MESA_SHADER_COMPUTE .* textures 9 ssbos 1 ')
        # each register keeps its slot, whose texel-buffer view is bound
        self.assertEqual(re.findall(r'^BINDING kind 1 id \d+ space (\d) reg (\d) slot (\d) flags 0$', out, re.M),
                         [('0', '2', '0'), ('0', '3', '1'), ('0', '4', '2'), ('0', '5', '3'), ('1', '0', '4'),
                          ('1', '1', '5'), ('1', '2', '6'), ('1', '3', '7'), ('1', '4', '8')])
        self.assertRegex(out, r'txf %\d+ \(texture_offset\), %\d+ \(coord\), 4 \(texture\), texture non-uniform, Buf')
        self.assertRegex(out, r'txs %\d+ \(texture_offset\), 0 \(texture\), Buf')
        self.assertNotIn('@load_ssbo', out)

    def test_a_single_raw_srv_beside_a_range_stays_a_shader_buffer(self):
        out = self.run_fixture(self.dxil, DXIL / 'mixed_arrays_cs.dxil', '--srv-ssbo', '--print-final')
        self.assertIn('TRANSLATED', out)
        # t0 is shader buffer 16; the only other shader buffer is u0
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        self.assertEqual({int(constants[b], 16) for b in re.findall(r'@load_ssbo \((%\d+) ', out)}, {16})
        self.assertEqual(sorted(re.findall(r'^BINDING kind 2 id \d+ space 0 reg (\d+) slot \d+ flags 2$', out, re.M)),
                         ['1', '4', '6', '8'])

    def test_translation_without_shader_buffers_is_the_same(self):
        # the second translation is the one a process without SRV shader
        # buffers always had
        name = DXIL / 'buffer_arrays_cs.dxil'
        self.assertEqual(self.run_fixture(self.dxil, name, '--srv-ssbo', '--print-final'),
                         self.run_fixture(self.dxil, name, '--print-final'))

    def test_dxbc_constant_buffer_range_in_slots(self):
        for tier in ('--d3d12', '--d3d12-heap', '--d3d12-tier3'):
            out = self.run_fixture(self.dxbc, DXBC / 'cs51cbvrange2.dxbc', tier, '--print-final')
            self.assertIn('TRANSLATED', out, tier)
            self.assertRegex(out, r'num_ubos: 3\b')
            # b1..b3 fill slots 0..2 (the unused b0 is gone): b3, register 2 of it, and a computed slot
            self.assertRegex(out, r'@load_ubo \(%\d+ \(0x2\), %\d+ \(0x20\)\)')
            self.assertRegex(out, r'@load_ubo \(%\d+, %\d+\)')
            self.assertNotIn('txf', out)

    def test_dxbc_constant_buffer_ranges_in_the_heap(self):
        out = self.run_fixture(self.dxbc, DXBC / 'cs51cbvrange.dxbc', '--d3d12-tier3', '--print-final')
        self.assertIn('TRANSLATED', out)
        self.assertIn('BINDING kind 0 id 2 space 1 reg 0 slot 0 flags 2', out)
        self.assertIn('BINDING kind 0 id 3 space 2 reg 2 slot 1 flags 2', out)
        self.assertEqual(len(re.findall(r'\(uint32\)txf .*\(texture_handle\)', out)), 4)
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        named = {int(constants[b], 16) for b in re.findall(r'@load_ubo \((%\d+) ', out)}
        self.assertEqual(named, {0, 3, 14})  # Root, three[2] and the heap table

    def test_unbounded_constant_buffer_range_needs_tier_3(self):
        for tier in ('--d3d12', '--d3d12-heap'):
            self.assertIn('REFUSED', self.run_fixture(self.dxbc, DXBC / 'cs51cbvrange.dxbc', tier), tier)
        self.assertIn('REFUSED status 2 unbounded register range outside the heap (space 1 register 0 ',
                      self.run_fixture(self.dxil, DXIL / 'heap_cbv_types_cs.dxil', '--srv-ssbo'))


if __name__ == '__main__':
    unittest.main()
