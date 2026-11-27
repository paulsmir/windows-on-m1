"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B19 conformance set (architect 2026-11-27): the per-process selection APPLE_AGX_D3D12_CONFORMANCE must map exactly
1 C2 / 2 C3 / 4 C5 / 8 C6 onto the ABI flags 1<<24..1<<27 and fail closed (absent, empty, non-hex, more than two
digits or above 0xf = none), the winsys and ABI constants must agree, the KMD's two flag checks (submit view parser and
builder refusal 9) must accept exactly the UAPI bits plus the conformance mask, and the UMD must OR the selection into
the native render only after the UAPI flags (the builder patches are pinned by tests/apple_agx_g4_builder_test.c).
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'


@unittest.skipUnless(shutil.which('clang'), 'no clang')
class Parser(unittest.TestCase):
    def test_parse(self):
        src = r'''
#include <assert.h>
#include "agx_win32_conformance.h"
int main(void) {
  assert(agx_win32_conformance_parse(0) == 0u);
  assert(agx_win32_conformance_parse("") == 0u);
  assert(agx_win32_conformance_parse("1") == 1u << 24);
  assert(agx_win32_conformance_parse("2") == 1u << 25);
  assert(agx_win32_conformance_parse("4") == 1u << 26);
  assert(agx_win32_conformance_parse("8") == 1u << 27);
  assert(agx_win32_conformance_parse("0xf") == 0xfu << 24);
  assert(agx_win32_conformance_parse("F") == 0xfu << 24);
  assert(agx_win32_conformance_parse("10") == 0u);
  assert(agx_win32_conformance_parse("0x") == 0u);
  assert(agx_win32_conformance_parse("g") == 0u);
  assert(agx_win32_conformance_parse("1 ") == 0u);
  assert(agx_win32_conformance_parse("001") == 0u);
  assert(AGX_WIN32_CONF_MASK == (0xfu << 24));
  return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 't.c'
            c.write_text(src)
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I', str(WINSYS), str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


class Wiring(unittest.TestCase):
    def test_abi_and_checks(self):
        h = (ROOT / 'drivers/apple-agx/shared/include/apple_agx_g4_submit.h').read_text()
        for name, bit in (('TPC_SIZE', 24), ('VTX_UNK_F0', 25), ('UNK_290', 26), ('AUX_FB', 27)):
            self.assertIn(f'#define APPLE_AGX_G4_RENDER_CONF_{name} (1u << {bit})', h)
        self.assertIn('#define APPLE_AGX_G4_RENDER_UAPI_FLAGS ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 18))', h)
        sub = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_g4_submit.c').read_text()
        self.assertIn('(render.Flags & ~APPLE_AGX_G4_RENDER_FLAGS_ALLOWED) != 0u', sub)
        bld = (ROOT / 'drivers/apple-agx/shared/src/apple_agx_g4_builder.c').read_text()
        self.assertIn('G4_REFUSE(9u, (render.Flags & ~APPLE_AGX_G4_RENDER_FLAGS_ALLOWED) != 0u);', bld)

    def test_umd_sets_selection_after_uapi_flags(self):
        b = (WINSYS / 'agx_win32_gpuva_batch.c').read_text()
        i = b.index('native_render.Flags|=1u<<2;')
        j = b.index('native_render.Flags|=agx_win32_conformance_flags();')
        self.assertLess(i, j)
        self.assertLess(j, b.index('if(!prepare_process_buffers(b,g,&native_render,ranges))'))
        self.assertIn('_Static_assert(AGX_WIN32_CONF_MASK == APPLE_AGX_G4_RENDER_CONF_MASK', b)
        w = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-conformance", S_OK, v, 1u);', w)


if __name__ == '__main__':
    unittest.main()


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
