"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
3048 FNV receipt (measure-d3d12-shader-binary; native-asahi-batch-lifecycle.py project_shader_binary, agx_d3d12_windows.cpp
shader_binary_receipt). Kits compare the hardware FNV of every compiled part with the cost fixture's binary-fnv
(tests/dxil_agx_cost_fixture.c binary_fnv over part.binary / part.info.binary_size right after agx_compile_shader_nir); a
formula or byte-range drift would silently void every hint-bit kit (KIT-DMASK, later hint switches). The test fails if:
- the driver's hash function is not the fixture's FNV-1a 32 statement for statement, or the two differ on any buffer
  (both compiled with the host C compiler and run on fixed and random buffers, empty and odd lengths included);
- the driver hashes anything but the part the fixture hashes (compiled->b.binary / compiled->b.info.binary_size, right after
  agx_compile_shader_nir in agx_compile_nir), or the hook is called before the compile;
- the receipt is not {hash hi, hash lo, stage | 0x100 untagged, bytes, fnv} under its name, or the hook is set anywhere but
  beside the shader-stats callback (standing: no switch, no diagnostic define).
"""
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py'
FIXTURE = ROOT / 'tests/dxil_agx_cost_fixture.c'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'


def body(src, name):
    m = re.search(r'\n(?:static\s+)?unsigned\s*\n' + name + r'\(const void \*data, unsigned size\)\s*\{(.*?)\n\}', src, re.S)
    assert m, name
    return re.sub(r'\s+', ' ', m.group(1)).strip()


class ShaderBinaryReceipt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.script = SCRIPT.read_text()
        cls.fixture = FIXTURE.read_text()
        cls.owner = OWNER.read_text()
        i = cls.script.index('def project_shader_binary(out,save):')
        cls.proj = cls.script[i:cls.script.index('\ndef ', i + 10)].replace("\\'", "'")

    def test_formula_is_the_fixture_formula(self):
        self.assertEqual(body(self.proj, 'agx_win32_binary_fnv'), body(self.fixture, 'binary_fnv'))
        self.assertIn('binary_fnv(part.binary, part.info.binary_size)', self.fixture)

    def test_formulas_agree_when_run(self):
        cc = shutil.which('cc')
        if not cc:
            raise unittest.SkipTest('no host C compiler')
        src = ('#include <stdio.h>\n#include <stdlib.h>\n'
               'static unsigned\nbinary_fnv(const void *data, unsigned size)\n{' + body(self.fixture, 'binary_fnv') + '\n}\n'
               'static unsigned\nagx_win32_binary_fnv(const void *data, unsigned size)\n{' +
               body(self.proj, 'agx_win32_binary_fnv') + '\n}\n'
               'int main(void){unsigned char b[70000]; unsigned s=12345; int bad=0;\n'
               ' for (unsigned n = 0; n < sizeof(b); ++n) { s = s * 1103515245u + 12345u; b[n] = (unsigned char)(s >> 16); }\n'
               ' unsigned lens[] = {0, 1, 3, 4, 127, 128, 7392, 40244, 69999};\n'
               ' for (unsigned i = 0; i < 9; ++i) { unsigned a = binary_fnv(b, lens[i]), d = agx_win32_binary_fnv(b, lens[i]);\n'
               '   printf("%u %08x\\n", lens[i], d); bad |= a != d; }\n return bad; }\n')
        with tempfile.TemporaryDirectory() as t:
            Path(t, 'h.c').write_text(src)
            subprocess.run([cc, '-O1', '-o', str(Path(t, 'h')), str(Path(t, 'h.c'))], check=True)
            r = subprocess.run([str(Path(t, 'h'))], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn('0 811c9dc5', r.stdout)   # FNV-1a 32 offset basis for the empty binary

    def test_hashed_part_and_order(self):
        call = ('   agx_compile_shader_nir(nir, &key, &compiled->b);\n   if (AgxWin32ShaderBinaryHook)\n'
                '      AgxWin32ShaderBinaryHook(compiled->b.info.stage, compiled->b.info.binary_size,\n'
                '                               agx_win32_binary_fnv(compiled->b.binary, compiled->b.info.binary_size));\n')
        self.assertIn(call, self.proj)
        self.assertIn("a,b=function(state,'agx_compile_nir')", self.proj)
        self.assertIn('    project_soft_faults(out,save)\n    project_shader_binary(out,save)\n', self.script)
        self.assertNotIn('#ifdef', self.proj)

    def test_receipt_layout_and_hook(self):
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-shader-binary", S_OK, v, 5);', self.owner)
        self.assertIn('static_cast<UINT>(stage) | (tag ? 0u : 0x100u), static_cast<UINT>(size), static_cast<UINT>(fnv)};',
                      self.owner)
        self.assertEqual(self.owner.count('AgxWin32ShaderBinaryHook = shader_binary_receipt;'), 1)
        i = self.owner.index('static void install_shader_stats(struct pipe_context *pipe) {')
        self.assertIn('AgxWin32ShaderBinaryHook = shader_binary_receipt;', self.owner[i:i + 400])


if __name__ == '__main__':
    unittest.main()
