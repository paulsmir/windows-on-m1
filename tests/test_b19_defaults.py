"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B19 defaults (architect 2026-11-27 after EXP3021: C2/C3/C5/C6 NO_REGRESSION, KEEP on parity): the four fields are the
builder's default on every render (byte values pinned by tests/apple_agx_g4_builder_test.c), and the experiment plumbing
is gone - no APPLE_AGX_D3D12_CONFORMANCE word, no agx_win32_conformance.h, no measure-d3d12-conformance receipt, no
render flags above the UAPI bits (the KMD's submit view parser and builder refusal 9 accept exactly the UAPI bits). A
stale per-process switch would make the standing driver behave differently per process.
"""
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'


class Defaults(unittest.TestCase):
    def test_plumbing_removed(self):
        self.assertFalse((WINSYS / 'agx_win32_conformance.h').exists())
        for f in ('agx_win32_gpuva_batch.c', 'agx_d3d12_windows.cpp'):
            t = (WINSYS / f).read_text()
            for needle in ('agx_win32_conformance', 'APPLE_AGX_D3D12_CONFORMANCE', 'measure-d3d12-conformance'):
                self.assertNotIn(needle, t, f)
        h = (ROOT / 'drivers/apple-agx/shared/include/apple_agx_g4_submit.h').read_text()
        self.assertNotIn('APPLE_AGX_G4_RENDER_CONF_', h)
        self.assertIn('#define APPLE_AGX_G4_RENDER_UAPI_FLAGS ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 18))', h)
        self.assertIn('#define APPLE_AGX_G4_RENDER_FLAGS_ALLOWED APPLE_AGX_G4_RENDER_UAPI_FLAGS', h)
        sub = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_g4_submit.c').read_text()
        self.assertIn('(render.Flags & ~((1u << 0) | (1u << 1) | (1u << 2) |', sub)
        bld = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_g4_builder.c').read_text()
        rules = (ROOT / 'drivers/apple-agx/shared/include/apple_agx_g4_render_rules.h').read_text()
        self.assertIn('if ((render->Flags & ~APPLE_AGX_G4_RENDER_FLAGS_ALLOWED) != 0u) return 9u;', rules)
        for user in (bld, sub):
            self.assertIn('AppleAgxG4RenderRefusal(&render, ', user)

    def test_builder_applies_the_four_fields_unconditionally(self):
        bld = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_g4_builder.c').read_text()
        i = bld.index('B19 defaults (architect 2026-11-27')
        block = bld[i:bld.index('return APPLE_AGX_TRUE;', i)]
        self.assertNotIn('Render->Flags', block)
        for site in ('ta + 0x46cu', 'ta + 0x130u', 'work + 0x658u', 'work + 0xb8u', 'work + 0xbcu', 'work + 0x6e0u',
                     'work + 0x6e4u'):
            self.assertIn(site, block)
        self.assertIn('if (!tpc || !known) return APPLE_AGX_FALSE;', block)


class Verdict(unittest.TestCase):
    def run_v(self, lines):
        import io
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_b19_verdict as v
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'run.log'
            p.write_text(''.join(lines))
            out = io.StringIO()
            return v.verdict(v.parse(str(p)), 119, out)

    @staticmethod
    def arm(name, mask, sp=119, sf=0, fps=55.6, conf=None, faults=0, defender=0):
        conf = mask if conf is None else conf
        return (f"12:00:00Z B19_ARM {name} mask {mask:x} suite {sp}/{sf} fps {fps} conf_receipt {conf:x} "
                f"faults {faults} resets 0 tdr 0 defender {defender}\n")

    def test_rules(self):
        base = [self.arm('off_a', 0, fps=55.6), self.arm('C2', 1), self.arm('C3', 2, fps=55.2),
                self.arm('C5', 4, sf=1), self.arm('C6', 8, fps=54.0), self.arm('off_b', 0, fps=55.7)]
        r = self.run_v(base)
        self.assertEqual(r, {'C2': 'NO_REGRESSION', 'C3': 'NO_REGRESSION', 'C5': 'INCORRECT', 'C6': 'REGRESSION'})
        r = self.run_v([self.arm('off_a', 0), self.arm('C2', 1, conf=0), self.arm('C3', 2, defender=1),
                        self.arm('C5', 4), self.arm('C6', 8, faults=1), self.arm('off_b', 0)])
        self.assertEqual(r, {'C2': 'INVALID', 'C3': 'INVALID', 'C5': 'NO_REGRESSION', 'C6': 'INCORRECT'})
        r = self.run_v([self.arm('off_a', 0, fps=55.0), self.arm('C2', 1), self.arm('off_b', 0, fps=57.0)])
        self.assertEqual(set(r.values()), {'INVALID'})


if __name__ == '__main__':
    unittest.main()
