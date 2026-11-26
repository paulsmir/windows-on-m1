"""R6-ADMIT receipt: per-position OV5 verdict buckets for renders after a compute batch.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The R||C overlap verdict (GMCPU follow-up 2026-11-26) reads position 2 (GravityMark's R6)
of this receipt: reason 9 (CDM prelude) and reason 10 (vertex-stage conflict) must land in
separate buckets, the no-prelude column must show the range verdict the prelude hides, a
render that is not behind a compute must not be counted, and positions restart per
execution. A mix-up would send the overlap line down the wrong branch.
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

D3D12 = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/d3d12'
SCENARIO = r'''
#include <assert.h>
#include "agx_d3d12_job_barriers.h"
static AGX_D3D12_JOB_BARRIERS j;
static AGX_D3D12_JOB_ADMISSION a;
static unsigned values[AGX_D3D12_JOB_BARRIER_VALUES];
#define A ((const void *)0xA)
static void compute(void) {
  AgxD3d12JobBarrierBegin(&j, 2);
  AgxD3d12JobBarrierDispatchRange(&j, A, 0, 64, 1u | AGX_D3D12_JOB_SRC_ROOT);
  AgxD3d12JobBarrierEnd(&j);
  AgxD3d12JobBarrierBatch(&j, 2u, values);
}
/* the winsys order: verdicts first (owner_batch_kind), then the batch */
static void render(unsigned long long lo, unsigned long long hi, unsigned flags, unsigned prelude) {
  AgxD3d12JobBarrierBegin(&j, 5);
  AgxD3d12JobBarrierDrawRange(&j, A, lo, hi, flags);
  AgxD3d12JobBarrierEnd(&j);
  if (j.PreviousKind == 2u)
    AgxD3d12JobAdmitNote(&a, AgxD3d12JobRenderTaRefusal(&j, prelude), AgxD3d12JobRenderTaRefusal(&j, 0u));
  AgxD3d12JobBarrierBatch(&j, 1u, values);
}
int main(void) {
  unsigned row[AGX_D3D12_JOB_ADMIT_VALUES];
  AgxD3d12JobBarriersInit(&j);
  AgxD3d12JobBarrierExecution(&j, 1u);
  render(0, 16, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 0u);   /* no compute before: not counted */
  compute(); render(64, 128, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 0u); /* position 0: admitted */
  compute(); render(0, 32, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 0u);   /* position 1: reason 10 */
  compute(); render(0, 32, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 1u);   /* position 2: 9, hides 10 */
  compute(); render(64, 96, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 1u);  /* position 3: 9, ranges clean */
  assert(AgxD3d12JobAdmitExecution(&a) == 1u);
  assert(a.Executions == 1u && a.Renders == 4u && a.Position == 0u);
  assert(a.Real[0][0] == 1u && a.NoPrelude[0][0] == 1u);
  assert(a.Real[1][2] == 1u && a.NoPrelude[1][2] == 1u);
  assert(a.Real[2][1] == 1u && a.NoPrelude[2][2] == 1u && a.Real[2][2] == 0u);
  assert(a.Real[3][1] == 1u && a.NoPrelude[3][0] == 1u);
  /* a second execution restarts the positions */
  AgxD3d12JobBarrierExecution(&j, 1u);
  compute(); render(0, 32, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB, 1u);
  assert(AgxD3d12JobAdmitExecution(&a) == 1u && a.Real[0][1] == 1u && a.Executions == 2u);
  assert(AgxD3d12JobAdmitExecution(&a) == 0u && a.Executions == 2u); /* empty execution */
  AgxD3d12JobAdmitValues(&a, 2u, row);
  assert(row[0] == 2u && row[1] == 2u && row[2] == 5u && row[3 + 1] == 1u && row[3 + 6 + 2] == 1u);
  assert(AgxD3d12JobAdmitBucket(11u) == 3u && AgxD3d12JobAdmitBucket(6u) == 4u && AgxD3d12JobAdmitBucket(13u) == 5u);
  /* positions past the last are counted in Renders only */
  for (unsigned i = 0; i < AGX_D3D12_JOB_ADMIT_POSITIONS + 2u; ++i) AgxD3d12JobAdmitNote(&a, 0u, 0u);
  assert(a.Renders == 5u + AGX_D3D12_JOB_ADMIT_POSITIONS + 2u);
  a.Real[0][0] = 0xffffffffu; AgxD3d12JobAdmitCount(&a.Real[0][0]); assert(a.Real[0][0] == 0xffffffffu);
  return 0;
}
'''


class R6AdmissionReceipt(unittest.TestCase):
    def test_buckets(self):
        with tempfile.TemporaryDirectory(prefix='r6adm-') as tmp:
            src = Path(tmp) / 't.c'
            src.write_text(SCENARIO)
            exe = Path(tmp) / 't'
            built = subprocess.run(['clang', '-std=c99', '-Wall', '-Wextra', '-Werror',
                                    '-fsanitize=address,undefined', '-I', str(D3D12), str(src), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_winsys_counts_without_ov2_feature(self):
        """the receipt must not hide behind the OV2 feature gate (standing profile has it off)"""
        text = (D3D12.parent / 'mesa/winsys/agx_d3d12_windows.cpp').read_text()
        at = text.index('/* R6-ADMIT (receipt only): every render-after-compute batch')
        block = text[at:at + 400]
        self.assertIn('if (kind == 1u && owner_job_barriers.PreviousKind == 2u)', block)
        self.assertNotIn('Ov2Feature', block.split('AgxD3d12JobAdmitNote')[0])


if __name__ == '__main__':
    unittest.main()
