"""Enhanced barriers in ResourceBarrier terms
(drivers/apple-agx/d3d12/agx_d3d12_enhanced_barrier.h, used by Barrier0094).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The overlap logic (agx_d3d12_job_barriers.h) lets a compute job run beside
  a render job when the barriers between them name other resources or only
  order UAVs. A translated barrier that says less than the application's
  would let two dependent jobs overlap: a global barrier must order
  everything unless both its accesses are exactly unordered access, a
  texture that changes its layout is never a mere UAV barrier, and
  ACCESS_COMMON is any access, not none.
- The numbers in the header are the WDK's (read from its header when the
  local reference exists).
"""
import os
from pathlib import Path
import re
import unittest

from tests.test_rc105_barrier_stats import run_c

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_enhanced_barrier.h'
WDK = Path(os.environ.get('AGX_LOCAL_TREE', ROOT / '.local')) / 'reference/wdk26100/d3d12umddi.h'

HARNESS = r'''
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "agx_d3d12_job_barriers.h"
#include "agx_d3d12_enhanced_barrier.h"
#define G AGX_D3D12_ENHANCED_GLOBAL
#define T AGX_D3D12_ENHANCED_TEXTURE
#define B AGX_D3D12_ENHANCED_BUFFER
static AGX_D3D12_LEGACY_BARRIER b;
static int is(unsigned type, unsigned flags, unsigned before, unsigned after) {
  return b.Type == type && b.Flags == flags && b.Before == before && b.After == after;
}
int main(void) {
  static AGX_D3D12_ACCESS_SET set;
  b = AgxD3d12EnhancedBarrier(G, 0x80, 0x80, 0x10, 0x10, 0, 0);
  assert(is(2, 0, 0, 0)); /* compute UAV to compute UAV */
  b = AgxD3d12EnhancedBarrier(G, 0x80, 0x10, 0x10, 0x80, 0, 0);
  assert(is(3, 8, 0, 0)); /* UAV to shader resource */
  b = AgxD3d12EnhancedBarrier(G, 1, 1, 0, 0, 0, 0);
  assert(is(3, 8, 0, 0)); /* everything to everything */
  b = AgxD3d12EnhancedBarrier(G, 0x80, 0x80, 0x10, 0x10 | 0x80, 0, 0);
  assert(is(3, 8, 0, 0)); /* UAV and shader resource after */
  /* and that form orders everything in the overlap logic */
  set.Enabled = 1;
  AgxD3d12AccessSetBarrier(&set, b.Type, b.Flags, 0, 0, 0, 0);
  assert(set.Global);

  b = AgxD3d12EnhancedBarrier(T, 0x40, 0x10, 0x8, 0x80, 2, 6);
  assert(is(0, 0, 0x4, 0x80)); /* render target to pixel shader */
  b = AgxD3d12EnhancedBarrier(T, 0x20, 0x80, 0x20, 0x80, 4, 21);
  assert(is(0, 0, 0x10, 0x40)); /* depth to compute shader */
  b = AgxD3d12EnhancedBarrier(T, 0x80, 0x80, 0x10, 0x10, 3, 3);
  assert(is(2, 0, 0, 0));
  b = AgxD3d12EnhancedBarrier(T, 0x80, 0x80, 0x10, 0x10, 0xffffffffu, 3);
  assert(is(0, 0, 8, 8)); /* a layout change is not only a UAV barrier */
  b = AgxD3d12EnhancedBarrier(T, 1, 1, 0, 0, 2, 6);
  assert(is(0, 0, 0x4, 0xc0)); /* ACCESS_COMMON: from the layout */
  b = AgxD3d12EnhancedBarrier(T, 0, 0x40, 0x80000000u, 0x8, 0xffffffffu, 2);
  assert(is(0, 0, 0, 0x4)); /* first use after an alias */
  b = AgxD3d12EnhancedBarrier(T, 0x40, 0x80000000u, 0x8, 0x80, 2, 6);
  assert(is(0, 1, 0x4, 0xc0)); /* split, begin */
  b = AgxD3d12EnhancedBarrier(T, 0x80000000u, 0x10, 0x8, 0x80, 2, 6);
  assert(is(0, 2, 0x4, 0x80)); /* split, end */

  b = AgxD3d12EnhancedBarrier(B, 0x80, 0x800, 0x10, 0x200, 7, 7);
  assert(is(0, 0, 0x8, 0x200)); /* UAV to indirect argument, no layout */
  b = AgxD3d12EnhancedBarrier(B, 0x80, 0x80, 0x10, 0, 0, 0);
  assert(b.Type == 0); /* any access after: not only a UAV barrier */
  puts("PASS");
  return 0;
}
'''


class EnhancedBarrier(unittest.TestCase):
    def test_translation_never_says_less(self):
        code, out = run_c(HARNESS, HEADER.parent, 'enhanced', ('-Wno-unused-function',))
        self.assertEqual(code, 0, out)
        self.assertIn('PASS', out)

    @unittest.skipUnless(WDK.exists(), 'the WDK header is not here')
    def test_numbers_are_the_wdks(self):
        text = WDK.read_text(errors='replace')

        def values(name):
            body = text[text.index('typedef enum ' + name + '\n'):]
            body = body[body.index('{') + 1:body.index('}')]
            out, value = {}, -1
            for line in body.split('\n'):
                line = line.split('//')[0].strip().rstrip(',').strip()
                if not line:
                    continue
                key, _, number = line.partition('=')
                value = int(number.strip(), 0) if number else value + 1
                out[key.strip().replace(name + '_', '')] = value
            return out

        layout = values('D3D12DDI_BARRIER_LAYOUT')
        source = HEADER.read_text()
        cases = {}
        for line in source[source.index('switch (layout)'):].split('\n'):
            state = re.search(r'return ([^;]+);', line)
            for number in re.findall(r'case (0x[0-9a-f]+|\d+)u:', line):
                cases[int(number, 0)] = state.group(1)
        for suffix, state in (('RENDER_TARGET', '0x4u'), ('UNORDERED_ACCESS', '0x8u'), ('DEPTH_STENCIL_WRITE', '0x10u'),
                              ('DEPTH_STENCIL_READ', '0x20u'), ('COPY_SOURCE', '0x800u'), ('COPY_DEST', '0x400u'),
                              ('RESOLVE_SOURCE', '0x2000u'), ('RESOLVE_DEST', '0x1000u')):
            for key, value in layout.items():
                if re.fullmatch('((DIRECT|COMPUTE)_QUEUE_|LEGACY_)?' + suffix, key):
                    self.assertEqual(cases.get(value), state, key)
        access = values('D3D12DDI_BARRIER_ACCESS')
        self.assertEqual((access['UNORDERED_ACCESS'], access['NO_ACCESS'], access['COMMON']), (0x10, 0x80000000, 0))
        self.assertEqual(values('D3D12DDI_BARRIER_SYNC')['SPLIT'], 0x80000000)


if __name__ == '__main__':
    unittest.main()
