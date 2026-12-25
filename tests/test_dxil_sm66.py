"""Shader Model 6.6 and binding tier 3 shaders through agx_dxil_to_nir
(an interface 0094 process: heap constant buffers on, --sm66).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The root resolver binds a range flagged direct (6: heap and direct) to the
  list's current heap from entry 0. A direct access that lost the flag, or
  took a slot, would read another table's descriptors.
- A heap constant buffer has no slot, so any load of it left as a buffer
  load reads whatever slot its marked index names; every one must go through
  the descriptor's texture-buffer form.
- Asahi's compiler has no derivative and no implicit-LOD sample for a
  kernel: one that reaches it samples with undefined derivatives.
  CalculateLevelOfDetail in compute cannot be kept exact and is refused.
- Without the heap constant buffer flag (every other process) the same
  shaders are refused, never half bound.
"""
from pathlib import Path
import re
import subprocess
import unittest

from tests import test_dxil_to_nir as base

FIXTURES = base.ROOT / 'tests/fixtures/dxil/sm66'


class DxilSm66(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        base.DxilToNir.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, name, *args):
        r = subprocess.run([str(self.dxil), str(FIXTURES / f'{name}.dxil'), *args], capture_output=True, text=True,
                           timeout=120)
        self.assertGreaterEqual(r.returncode, 0, r.stderr[-2000:])
        return r.stdout

    def final(self, name):
        out = self.run_fixture(name, '--sm66', '--print-final')
        self.assertIn('TRANSLATED', out)
        return out

    def test_direct_access_binds_the_whole_heap(self):
        for name, kinds in (('sm66_heap_cs', {0, 1, 2, 3}), ('sm66_heap_ps', {0, 1, 3})):
            out = self.final(name)
            direct = re.findall(r'^BINDING kind (\d) id 4294967295 space 4294967295 reg 4294967295 slot (\d+) flags (\d+)$',
                                out, re.M)
            self.assertEqual({int(k) for k, _, _ in direct}, kinds)
            self.assertEqual({flags for _, _, flags in direct}, {'6'})
            self.assertEqual(sorted(int(s) for _, s, _ in direct), list(range(len(kinds))))
            others = re.findall(r'^BINDING kind \d id \d+ space 0 reg \d+ slot \d+ flags (\d+)$', out, re.M)
            self.assertEqual(set(others), {'0'})

    def test_heap_constant_buffers_are_read_through_their_descriptor(self):
        out = self.final('tier3_cbv_cs')
        self.assertEqual(len(re.findall(r'^BINDING kind 0 id \d+ space [12] reg \d+ slot \d+ flags 2$', out, re.M)), 2)
        # slot 0 (the only bound buffer) and the heap table (14)
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        blocks = {int(constants[b], 16) for b in re.findall(r'@load_ubo \((%\d+) ', out)}
        self.assertEqual(blocks, {0, 14})
        self.assertGreater(len(re.findall(r'\(uint32\)txf ', out)), 5)

    def test_other_processes_refuse_them(self):
        for name in ('sm66_heap_cs', 'sm66_heap_ps', 'tier3_cbv_cs'):
            self.assertIn('REFUSED', self.run_fixture(name), name)

    def test_compute_derivatives_become_quad_operations(self):
        out = self.final('sm66_ops_cs')
        self.assertNotRegex(out, r'@dd[xy]|\)tex |\)txb |\)lod ')
        self.assertEqual(len(re.findall(r'\(float32\)txd ', out)), 2)
        self.assertIn('@quad_broadcast', out)
        self.assertIn('@quad_swap_horizontal', out)
        # an 8x8 group renumbered so that four consecutive threads are a quad
        self.assertIn('workgroup_size: 16, 4, 1', out)
        self.assertRegex(self.run_fixture('sm66_lod_cs', '--sm66'), 'REFUSED status 2 CalculateLevelOfDetail')

    def test_helper_lane_query(self):
        self.assertRegex(self.final('sm66_helper_ps'), '@is_helper_invocation|@load_helper_invocation|@load_sample_mask_in')

    def test_every_final_intrinsic_has_an_asahi_handler(self):
        # as in test_dxil_to_nir (EXP1857)
        known = set()
        for tree in ('src/asahi', 'src/gallium/drivers/asahi', 'src/poly'):
            for source in (self.mesa / tree).rglob('*.[ch]'):
                known.update(re.findall(r'nir_intrinsic_([a-z0-9_]+)', source.read_text(errors='replace')))
        for name in ('sm66_heap_cs', 'sm66_heap_ps', 'tier3_cbv_cs', 'sm66_ops_cs', 'sm66_helper_ps'):
            unhandled = set(re.findall(r'@([a-z0-9_]+)', self.final(name))) - known - base.DxilToNir.LOWERED_OUTSIDE_ASAHI
            self.assertEqual(unhandled, set(), name)


if __name__ == '__main__':
    unittest.main()
