"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP3297: layer selection from the vertex or domain shader was offered while the
kernel driver refuses every scene with more than one layer, so a program that
used it lost its device. The capability is offered only when
APPLE_AGX_D3D12_VPRT is exactly "1".
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class LayerViewportSwitch(unittest.TestCase):
    def test_offered_only_when_asked_for(self):
        text = (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()
        start = text.index('static BOOL LayerViewportFromAnyShader()')
        body = text[start:text.index('\n}\n', start) + 3]
        main = r'''
#include <cstring>
typedef int BOOL;
static const char *setting;
static unsigned GetEnvironmentVariableA(const char *name, char *out, unsigned size) {
   if (std::strcmp(name, "APPLE_AGX_D3D12_VPRT") || !setting) return 0;
   const unsigned n = (unsigned)std::strlen(setting);
   if (n >= size) return n + 1;
   std::memcpy(out, setting, n + 1);
   return n;
}
''' + body + r'''
int main() {
   const struct {const char *value; BOOL want;} t[] = {{nullptr, 0}, {"", 0}, {"0", 0}, {"1", 1}, {"10", 0}};
   for (const auto &c : t) { setting = c.value; if (!LayerViewportFromAnyShader() != !c.want) return 1; }
}
'''
        with tempfile.TemporaryDirectory(prefix='vprt-switch-') as td:
            src, exe = Path(td) / 't.cpp', Path(td) / 't'
            src.write_text(main)
            subprocess.run([os.environ.get('CC', 'clang'), '-x', 'c++', '-std=c++17', str(src), '-o', str(exe), '-lc++'], check=True)
            self.assertEqual(subprocess.run([str(exe)]).returncode, 0)


if __name__ == '__main__':
    unittest.main()
