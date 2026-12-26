"""Execute the production bounds of ResolveSubresourceRegion.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A rectangle reaching outside
either level goes to the GPU blit unchecked (writes outside the destination),
unsigned wrap-around admits such a rectangle, or a whole-level resolve
(ResolveSubresource, no rectangle) stops requiring equal extents.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
FIXTURE = r'''
#include <cassert>
/* PRODUCTION */
int main() {
    using R = AGX_D3D12_RESOLVE_REGION;
    assert(resolve_region_valid(64, 32, 64, 32, nullptr));
    assert(!resolve_region_valid(128, 32, 64, 32, nullptr) && !resolve_region_valid(64, 32, 64, 16, nullptr));
    auto ok = [](R r) { return resolve_region_valid(128, 64, 64, 32, &r); };
    assert(ok(R{0, 0, 0, 0, 64, 32}) && ok(R{64, 32, 0, 0, 64, 32}) && ok(R{127, 63, 63, 31, 1, 1}));
    assert(!ok(R{65, 0, 0, 0, 64, 32}) && !ok(R{0, 33, 0, 0, 64, 32}));
    assert(!ok(R{0, 0, 1, 0, 64, 32}) && !ok(R{0, 0, 0, 1, 64, 32}));
    assert(!ok(R{0, 0, 0, 0, 0, 32}) && !ok(R{0, 0, 0, 0, 64, 0}));
    assert(!ok(R{0xffffffffu, 0, 0, 0, 2, 2}) && !ok(R{0, 0xffffffffu, 0, 0, 2, 2}));
    assert(!ok(R{0, 0, 0xffffffffu, 0, 2, 2}) && !ok(R{0, 0, 0, 0xffffffffu, 2, 2}));
    return 0;
}
'''


class ResolveRegion(unittest.TestCase):
    def test_rectangles_stay_inside_both_levels(self):
        header = (WINSYS / 'agx_d3d12_windows.h').read_text()
        end = header.index('} AGX_D3D12_RESOLVE_REGION;')
        struct = header[header.rindex('typedef struct {', 0, end):end] + '} AGX_D3D12_RESOLVE_REGION;'
        source = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        body = block(source, 'static bool resolve_region_valid(')
        with tempfile.TemporaryDirectory() as directory:
            unit, program = Path(directory) / 'region.cpp', Path(directory) / 'region'
            unit.write_text(FIXTURE.replace('/* PRODUCTION */', struct + '\n' + body))
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror', unit, '-o', program],
                           check=True)
            subprocess.run([program], check=True)


if __name__ == '__main__':
    unittest.main()
