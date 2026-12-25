"""The set of living heap objects (drivers/apple-agx/d3d12/agx_d3d12_live_heaps.h).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The replay walks shader-visible heaps that may hold descriptors of
  destroyed resources. If a removed object is still found, or an object at a
  reused address keeps the old serial, the walk reads freed memory; if a
  removal hides another object of the same probe run, a live resource is
  left out of the batch and the GPU faults on it.
"""
from pathlib import Path
import unittest

from tests.test_rc105_barrier_stats import run_c

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "agx_d3d12_live_heaps.h"
#define N 5000u
static char object[N * 16];
static unsigned serial[N];
int main(void) {
  AGX_D3D12_LIVE_HEAPS live = {0};
  unsigned random = 1, round, i, count = 0, last = 0;
  assert(!AgxD3d12LiveSerial(&live, object) && !AgxD3d12LiveRemove(&live, object) && !AgxD3d12LiveAdd(&live, 0));
  for (round = 0; round < 200000u; ++round) {
    random = random * 1664525u + 1013904223u;
    i = (random >> 8) % N;
    if (random >> 31) {
      const unsigned got = AgxD3d12LiveAdd(&live, object + i * 16);
      if (serial[i]) assert(got == serial[i]);
      else { assert(got > last); last = got; ++count; }
      serial[i] = got;
    } else {
      assert(AgxD3d12LiveRemove(&live, object + i * 16) == (serial[i] != 0));
      if (serial[i]) --count;
      serial[i] = 0;
    }
    assert(live.Count == count);
    if (round % 5000u == 0)
      for (i = 0; i < N; ++i) assert(AgxD3d12LiveSerial(&live, object + i * 16) == serial[i]);
  }
  AgxD3d12LiveFree(&live);
  puts("PASS");
  return 0;
}
'''


class LiveHeaps(unittest.TestCase):
    def test_serials_against_a_plain_array(self):
        code, out = run_c(HARNESS, ROOT / 'drivers/apple-agx/d3d12', 'live')
        self.assertEqual(code, 0, out)
        self.assertIn('PASS', out)


if __name__ == '__main__':
    unittest.main()
