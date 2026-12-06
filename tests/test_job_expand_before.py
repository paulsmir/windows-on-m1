"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B-E (option B): AgxD3d12JobExpandBeforeRefusal (drivers/apple-agx/d3d12/agx_d3d12_job_barriers.h) decides per counted draw
whether its GPU stream expansion may run before the OPEN compute batch (RangeCompute + Cross.Compute). The test fails if it hoists when that batch
may write the draw's indirect arguments, count or index buffer (also by a sub-range of one heap), or when a set is unplaceable,
the barriers are unknown or the draw recorded no argument range; or if it refuses when the compute batch writes only another heap
or a disjoint range of the same heap, or only reads the arguments. A planted wrong expectation must fail, with and without
-DNDEBUG (live checks).
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'

FIXTURE = r'''
#include <stdio.h>
#include <string.h>
#include "agx_d3d12_job_barriers.h"
static AGX_D3D12_JOB_BARRIERS j;
static int fails;
static void reset(void) { memset(&j, 0, sizeof(j)); j.DispatchesSince = 1u; /* Wb open */ }
static void check(const char *name, unsigned want) {
  const unsigned got = AgxD3d12JobExpandBeforeRefusal(&j);
  printf("CASE %s got %u want %u %s\n", name, got, want, got == want ? "PASS" : "FAIL");
  if (got != want) ++fails;
}
int main(void) {
  static int heap_a, heap_b; /* identities */
  const unsigned args = AGX_D3D12_JOB_SRC_IND_ARGS, cnt = AGX_D3D12_JOB_SRC_IND_CNT, ib = AGX_D3D12_JOB_SRC_IB;
  /* the R5 shape: arguments in heap A [0x1000, 0x1000 + 120000 * 20), count A [0x40, 0x44); C4 writes one image in heap B */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x1000 + 120000ull * 20, args);
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_b, 0, 0x400000, 1u);
  check("independent_other_heap", 0);
  /* C4 writes the same heap, a disjoint range */
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_a, 0x400000, 0x800000, 1u);
  check("same_heap_disjoint", 0);
  /* C4 only READS the arguments */
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_a, 0x1000, 0x2000, 0u);
  check("compute_reads_args", 0);
  /* planted: C4 writes the count */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x2000, args);
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_a, 0x40, 0x48, 1u);
  check("compute_writes_count", 1);
  /* planted: C4 writes a sub-range of the arguments */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x2000, args);
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_a, 0x1ff0, 0x3000, 1u);
  check("compute_writes_args_subrange", 1);
  /* planted: C4 writes the index buffer */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x2000, args);
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_b, 0x0, 0x10000, ib);
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_b, 0x8000, 0x9000, 1u);
  check("compute_writes_index_buffer", 1);
  /* unplaceable compute set (a NULL heap access) */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x2000, args);
  AgxD3d12JobRangeAdd(&j.RangeCompute, NULL, 0, 0, 1u);
  check("compute_unplaceable", 4);
  /* barriers unknown */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x1000, 0x2000, args);
  j.Unknown = 1u;
  check("barriers_unknown", 4);
  /* the draw recorded no argument range */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_b, 0, 0x100, 1u);
  check("no_argument_range", 4);
  /* Wb writes the count through a placed descriptor table (Cross.Compute) */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  AgxD3d12JobRangeAdd(&j.Cross.Compute, &heap_a, 0x0, 0x100, 1u);
  check("table_write_hits_count", 1);
  /* a write in the already SUBMITTED compute batch is ordered before E either way: must not refuse */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  AgxD3d12JobRangeAdd(&j.RangeLastCompute, &heap_a, 0x0, 0x100, 1u);
  check("stale_submitted_write_ignored", 0);
  /* Wb reached a table without placement */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  j.Cross.TableCompute = 1u;
  check("unplaced_table_in_wb", 4);
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  j.Cross.TableDispatch = 1u;
  check("unplaced_table_active_dispatch", 4);
  /* driver work in Wb */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  j.ComputeForeign = 1u;
  check("driver_work_in_wb", 4);
  /* no open compute work */
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  j.DispatchesSince = 0u;
  check("no_open_compute", 4);
#ifdef PLANT_FALSE
  reset();
  AgxD3d12JobRangeAdd(&j.RangeDraw, &heap_a, 0x40, 0x44, cnt);
  AgxD3d12JobRangeAdd(&j.RangeCompute, &heap_a, 0x40, 0x48, 1u);
  check("planted_false_expectation", 0);
#endif
  printf("JOB_EB_FIXTURE %s\n", fails ? "FAIL" : "PASS");
  return fails ? 1 : 0;
}
'''


def run(tmp, *defines):
    src = Path(tmp) / 'jeb.c'
    src.write_text(FIXTURE)
    exe = Path(tmp) / ('jeb' + ''.join(d.replace('-', '_') for d in defines))
    subprocess.run(['clang', '-std=c99', '-Wall', '-I', str(D3D12), *defines, str(src), '-o', str(exe)],
                   check=True, capture_output=True, text=True)
    return subprocess.run([str(exe)], capture_output=True, text=True)


class JobExpandBefore(unittest.TestCase):
    def test_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            for extra in ((), ('-DNDEBUG',)):
                r = run(tmp, *extra)
                self.assertEqual(r.returncode, 0, r.stdout)
                self.assertEqual(r.stdout.count('CASE '), 15)
                self.assertIn('JOB_EB_FIXTURE PASS', r.stdout)

    def test_planted_false_check_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            for extra in ((), ('-DNDEBUG',)):
                r = run(tmp, '-DPLANT_FALSE', *extra)
                self.assertNotEqual(r.returncode, 0, r.stdout)
                self.assertIn('CASE planted_false_expectation got 1 want 0 FAIL', r.stdout)


if __name__ == '__main__':
    unittest.main()
