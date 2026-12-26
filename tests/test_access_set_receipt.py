"""ACCESS-SET (GPU-COLD-3 §4, receipt only): measure-d3d12-access-set simulates, per application dispatch, the
production barrier policy against the Windows contract (a full CDM barrier only where an application-recorded ordering
event since the last emitted barrier applies to the dispatch) on the job tracker's own ranges
(drivers/apple-agx/d3d12/agx_d3d12_job_barriers.h AgxD3d12AccessSet*).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The classification of a recorded sequence (the deterministic part of the production form): no pending event -> no
  barrier; a global UAV or aliasing barrier -> emit; a resource barrier whose range the dispatch touches -> emit; one it
  does not touch -> skip and stay pending until a later dispatch touches it; anything not placeable (a barrier or an access
  without heap, an unplaced descriptor table) -> emit; a compute batch end or a driver launch drops the pending events.
- Barriers recorded after a draw still count (BarriersSinceDispatch drops them; the receipt must not).
- Off by default: with the switch absent nothing is counted, and the receipt never touches the command stream.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include "agx_d3d12_job_barriers.h"
static AGX_D3D12_JOB_BARRIERS j;
static int H, K; /* two heaps (opaque identities) */
static unsigned v[AGX_D3D12_ACCESS_VALUES], bv[AGX_D3D12_JOB_BARRIER_VALUES];
/* as the replay: OwnerJobBarrier (Add) then OwnerJobBarrierRange */
static void barrier(unsigned type, unsigned flags, unsigned id, const void *heap, unsigned long long lo, unsigned long long hi) {
  AgxD3d12JobBarrierAdd(&j, type, flags, 0, 0, id);
  AgxD3d12JobBarrierRange(&j, type, id, heap, lo, hi);
}
/* a dispatch: Begin(2), its ranges, End; heap NULL = an access the tracker cannot place; table 1 = unplaced table */
static void dispatch(const void *heap, unsigned long long lo, unsigned long long hi, unsigned table) {
  AgxD3d12JobBarrierBegin(&j, 2);
  if (heap != (const void *)-1) AgxD3d12JobBarrierDispatchRange(&j, heap, lo, hi, 1u);
  if (table) AgxD3d12JobCrossUnplaced(&j, 1u);
  AgxD3d12JobBarrierEnd(&j);
}
static void command(unsigned kind) { AgxD3d12JobBarrierBegin(&j, kind); AgxD3d12JobBarrierEnd(&j); }
int main(int argc, char **argv) {
  (void)argv;
  j.Access.Enabled = argc > 1;
  AgxD3d12JobBarriersInit(&j);
  assert(j.Access.Enabled == (unsigned)(argc > 1));            /* init keeps the caller's switch */
  dispatch(&H, 0, 64, 0);                                     /* 1 no pending event */
  barrier(2, 0, 7, &H, 0, 100); dispatch(&H, 50, 60, 0);     /* 2 UAV barrier on H, dispatch touches H: emit hit */
  barrier(2, 0, 7, &H, 0, 100); dispatch(&K, 0, 64, 0);      /* 3 touches K only: skip */
  dispatch(&K, 0, 64, 0);                                     /* 4 nothing new, H still pending: skip held */
  dispatch(&H, 99, 120, 0);                                   /* 5 touches H at last: emit hit (held event) */
  barrier(2, 0, 0, (const void *)0, 0, 0); dispatch(&K, 0, 8, 0); /* 6 global UAV barrier: emit global */
  barrier(1, 0, 9, &H, 0, 8); dispatch(&K, 0, 8, 0);          /* 7 aliasing: emit global */
  barrier(3, 0x8, 9, &H, 0, 8); dispatch(&K, 0, 8, 0);        /* 8 ranged aliasing: emit global */
  barrier(0, 0, 5, (const void *)0, 0, 8); dispatch(&K, 0, 8, 0); /* 9 transition without heap: emit unknown */
  barrier(0, 0, 5, &H, 0, 8); dispatch((const void *)0, 0, 8, 0); /* 10 access without heap: emit unknown */
  barrier(0, 0, 5, &H, 0, 8); dispatch(&K, 0, 8, 1);          /* 11 unplaced table: emit unknown */
  barrier(0, 0, 5, &H, 0, 8); AgxD3d12JobBarrierBatch(&j, 2, bv); dispatch(&H, 0, 8, 0); /* 12 batch end: none */
  barrier(0, 0, 5, &H, 0, 8); command(3); dispatch(&H, 0, 8, 0); /* 13 driver launch between: none */
  command(5); barrier(2, 0, 7, &H, 0, 8); dispatch(&H, 0, 8, 0); /* 14 barrier after a draw still counts: hit */
  barrier(0, 0, 5, &H, 0, 8); dispatch((const void *)-1, 0, 0, 0); /* 15 a dispatch with no resources: skip */
  AgxD3d12AccessSetValues(&j.Access, v);
  printf("%u %u %u %u %u %u %u %u\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
  AgxD3d12AccessSetValues(&j.Access, v);                       /* the read resets the counts */
  assert(!v[0] && !v[1] && !v[7]);
  return 0;
}
'''


def run(args):
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / 't.c', Path(tmp) / 't'
        c.write_text(HARNESS)
        subprocess.run(['clang', '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-fsanitize=address,undefined', '-I', str(D3D12), str(c), '-o', str(exe)], check=True)
        return subprocess.run([str(exe)] + args, check=True, capture_output=True, text=True).stdout.split()


class AccessSetReceipt(unittest.TestCase):
    def test_policy_classification(self):
        """dispatches 15; no-barrier {1, 12, 13}; global {6, 7, 8}; unknown {9, 10, 11}; hit {2, 5, 14}; skip {3, 15};
        held {4}; barrier events 12 (every recorded barrier, after a draw too)."""
        self.assertEqual(run(['on']), ['15', '3', '3', '3', '3', '2', '1', '12'])

    def test_off_counts_nothing(self):
        self.assertEqual(run([]), ['0'] * 8)

    def test_wiring(self):
        """Exactly APPLE_AGX_D3D12_ACCESS_SET=1, read before the tracker init that keeps it; the row is written only
        when the tracker runs and the switch is on; the classification runs at the start of a dispatch's End, before
        any of its ranges is merged or cleared."""
        owner = OWNER.read_text()
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_ACCESS_SET", value, sizeof(value)) == 1 && value[0] == \'1\'', owner)
        init = owner[owner.index('static BOOL CALLBACK owner_job_barriers_init'):]
        init = init[:init.index('}') + 1]
        self.assertLess(init.index('owner_job_barriers.Access.Enabled = owner_access_set_enabled()'),
                        init.index('AgxD3d12JobBarriersInit(&owner_job_barriers);'))
        self.assertIn('if (access_on) AdmissionUmdDiagnostic("measure-d3d12-access-set", S_OK, access_set, AGX_D3D12_ACCESS_VALUES);', owner)
        self.assertIn('  owner_access_set_receipt(); /* ACCESS-SET receipt (GPU-COLD-3 §4), only with APPLE_AGX_D3D12_ACCESS_SET=1 */', owner)
        header = (D3D12 / 'agx_d3d12_job_barriers.h').read_text()
        end = header[header.index('static inline void AgxD3d12JobBarrierEnd('):]
        first = end[end.index('{') + 1:].lstrip()
        self.assertTrue(first.startswith('/* ACCESS-SET (receipt only): classify the ending dispatch before its ranges'))
        self.assertIn('AgxD3d12AccessSetBarrier(&j->Access, type, j->Access.LastFlags, id, heap, lo, hi);', header)


if __name__ == '__main__':
    unittest.main()
