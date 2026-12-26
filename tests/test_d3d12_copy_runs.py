"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

COPY-RUNS receipt (GPU-COLD-3 §11b): before draft (C) merges the application's CopyBufferRegion runs into one launch,
the receipt must count exactly what the planner would merge: runs end at an application barrier and at any GPU-work
command (bind-only records keep a run open), a copy conflicting with one already in the run (WAW, WAR, RAW on the same
heap) or the 64-copy cap starts a new run, aligned / tail copies match Asahi's uint4 / uchar launch split, and taking
the receipt resets it. The replay hook is receipt-only: it never changes which owner calls are made.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include "agx_d3d12_copy_runs.h"
static AgxD3d12CopyRuns r;
static void take(uint32_t *o) { AgxD3d12CopyRunsTake(&r, o); }
int main() {
  int H1, H2, H3; const void *a = &H1, *b = &H2, *c = &H3; uint32_t o[9];
  /* 3 back-to-back copies, a barrier, 2 copies, a dispatch, 1 copy */
  AgxD3d12CopyRunsCopy(&r, a, 0, b, 0, 4096); AgxD3d12CopyRunsCopy(&r, a, 4096, b, 4096, 4096);
  AgxD3d12CopyRunsCopy(&r, c, 16, b, 8192, 100);   /* tail: size not a multiple of 16 */
  AgxD3d12CopyRunsBreak(&r);
  AgxD3d12CopyRunsCopy(&r, a, 8, b, 0, 64);        /* tail: unaligned dst */
  AgxD3d12CopyRunsCopy(&r, c, 1024, a, 1 << 20, 16);
  AgxD3d12CopyRunsBreak(&r);
  AgxD3d12CopyRunsCopy(&r, b, 0, a, 0, 8);         /* tail: size < 16 */
  take(o);
  assert(o[0] == 6 && o[1] == 3 && o[2] == 3 && o[3] == 2 && o[4] == 5 && o[5] == 3 && o[6] == 3 && o[7] == 0);
  assert(o[8] == (4096 * 2 + 100 + 64 + 16 + 8) >> 10);
  take(o); for (int i = 0; i < 9; ++i) assert(o[i] == 0); /* reset */
  /* conflicts split: WAW, WAR, RAW on the same heap; disjoint ranges or other heaps do not */
  AgxD3d12CopyRunsCopy(&r, a, 0, b, 0, 256);
  AgxD3d12CopyRunsCopy(&r, a, 256, b, 0, 256);     /* same source read twice: fine */
  AgxD3d12CopyRunsCopy(&r, c, 0, a, 300, 16);      /* RAW: reads a destination of the run */
  AgxD3d12CopyRunsCopy(&r, b, 128, c, 512, 64);    /* the open run is {c <- a}: b is not in it, no conflict */
  AgxD3d12CopyRunsCopy(&r, c, 8, b, 4096, 16);     /* WAW with c[0..16) */
  take(o);
  assert(o[0] == 5 && o[7] == 2 && o[1] == 3);
  /* WAR proper: write a range an earlier copy of the same run read */
  AgxD3d12CopyRunsCopy(&r, a, 0, b, 0, 256); AgxD3d12CopyRunsCopy(&r, b, 64, c, 0, 64);
  take(o); assert(o[1] == 2 && o[7] == 1);
  /* the cap: 65 disjoint copies are two runs */
  for (unsigned i = 0; i < 65; ++i) AgxD3d12CopyRunsCopy(&r, a, i * 64ull, b, i * 64ull, 64);
  take(o); assert(o[0] == 65 && o[1] == 2 && o[2] == 64 && o[3] == 1 && o[4] == 64 && o[7] == 0);
  AgxD3d12CopyRunsCopy(&r, a, 0, b, 0, 0); AgxD3d12CopyRunsCopy(0, a, 0, b, 0, 16); AgxD3d12CopyRunsBreak(0);
  take(o); assert(o[0] == 0);
  puts("COPY_RUNS_OK"); return 0; }
'''


class CopyRuns(unittest.TestCase):
    def test_runs_conflicts_cap_and_reset(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 't.cpp'; src.write_text(PROGRAM); exe = Path(d) / 't'
            subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/d3d12'), str(src), '-o', str(exe)], check=True)
            self.assertIn('COPY_RUNS_OK', subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout)

    def test_replay_hook_is_receipt_only(self):
        text = DDI.read_text()
        self.assertIn('AgxD3d12CopyRuns *const runs = job_receipt ? &copy_runs : nullptr;', text)
        self.assertIn('static thread_local AgxD3d12CopyRuns copy_runs;', text)
        hook = text[text.index('            if (runs) {'):text.index('            if (c >= deferred_first && c < deferred_end) {')]
        self.assertIn('AgxD3d12CopyRunsCopy(runs, command.copy.dst, command.copy.dst_offset', hook)
        self.assertIn('command.kind != kCommandGsBind && command.kind != kCommandHsBind', hook)
        self.assertNotIn('Owner', hook)  # no owner call inside the receipt hook
        barrier = text[text.index('AgxD3d12OwnerJobBarrierRange(r.type, r.id, r.heap, r.lo, r.hi);\n                AgxD3d12CopyRunsBreak(runs);'):][:200]
        self.assertIn('ReplayResolveBarrier', barrier)
        self.assertIn('if (copy_receipt[0]) AdmissionUmdDiagnostic("measure-d3d12-copy-runs", S_OK, copy_receipt, AGX_D3D12_COPY_RUN_VALUES);', text)


if __name__ == '__main__':
    unittest.main()
