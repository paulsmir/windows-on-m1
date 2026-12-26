"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Since EXP2335 the first compute batch of an execution also holds the
stream-expansion kernels of the render behind it (PF1), and the fold mark
refused every lead: the cross-execution lead (N4c) could never act. The mark
may be lifted only against the kept render of the previous execution, and only
when nothing that render may write is an input of those kernels (arguments,
count, index buffer of the counted draws). A wrong 'independent' here expands a
draw from arguments that are still being written. An input the tracker could
not place, or driver launches nobody named, must keep refusing; and the mark
must still refuse the same-execution verdicts.
"""
import unittest

from test_ov2_n4c_v4_vb_layout import COMMON, D3D12, OWNER
from test_ov2_no_hazard_lead import build_run

SOURCE = COMMON + r"""
#include <assert.h>
#define ARGS (AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_IND_ARGS)
#define CNT (AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_IND_CNT)
#define IB (AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_IB)
#define F AGX_D3D12_JOB_FOLDED
static int W, C;
/* an execution that ends with a render writing RT and W[1024, 2048) and reading V */
static void previous(void) {
  AgxD3d12JobBarriersInit(&j);
  AgxD3d12JobBarrierExecution(&j, 1);
  AgxD3d12JobCrossBegin(&j, 0);
  AgxD3d12JobBarrierBegin(&j, DRAW);
  AgxD3d12JobBarrierDrawRange(&j, &RT, 0, 4096, TARGET);
  AgxD3d12JobBarrierDrawRange(&j, &W, 1024, 2048, 1u | VIEW);
  AgxD3d12JobBarrierDrawRange(&j, &V, 0, 256, VB);
  AgxD3d12JobBarrierEnd(&j);
  batch(1u, 1u);
  AgxD3d12JobCrossEnd(&j, 1);
  AgxD3d12JobBarrierExecution(&j, 1);
  AgxD3d12JobCrossBegin(&j, 0);
  AgxD3d12JobBarrierBegin(&j, DISPATCH);
  AgxD3d12JobBarrierDispatchRange(&j, &A, 0, 64, 1u | VIEW);
  AgxD3d12JobBarrierEnd(&j);
}
/* the counted draw of the render behind the compute batch; its batch submits
 * the compute batch first, so its accesses are recorded by then */
static void draw(const void *heap, unsigned long long lo, unsigned long long hi, unsigned flags, unsigned ended) {
  AgxD3d12JobBarrierBegin(&j, DRAW);
  AgxD3d12JobBarrierDrawRange(&j, heap, lo, hi, flags);
  if (ended) AgxD3d12JobBarrierEnd(&j);
}
int main(void) {
  unsigned detail, ended;
  for (ended = 0; ended < 2u; ++ended) { /* the active draw counts like an ended one */
    previous();
    draw(&A, 0, 20, ARGS, ended);
    assert(AgxD3d12JobCrossFirst(&j) && AgxD3d12JobCrossRefusal(&j, &detail) == 0u);
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 0u);
    assert(AgxD3d12JobCrossFold(&j, F, 0x4000u) == 3u && AgxD3d12JobCrossFold(&j, 0, 0x4000u) == 3u);
    previous();
    draw(&W, 1024, 1044, ARGS, ended);
    /* the compute's own ranges cannot show it */
    assert(AgxD3d12JobCrossRefusal(&j, &detail) == 0u);
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 2u && AgxD3d12JobCrossFold(&j, 0, 0) == 0u);
    previous();
    draw(&W, 2044, 2052, CNT, ended);
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 2u);
    previous();
    draw(&W, 0, 1025, IB, ended);
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 2u);
    previous();
    draw(&W, 2048, 2068, ARGS, ended); /* next to the written range */
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 0u);
    previous();
    draw(&V, 0, 20, ARGS, ended); /* both only read it */
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 0u);
    previous();
    draw(0, 0, 20, ARGS, ended); /* not placed */
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 1u);
    previous();
    draw(&C, 0, 64, VB, ended); /* folded, but no kernel input was recorded */
    assert(AgxD3d12JobCrossFold(&j, F, 0) == 1u);
  }
  /* an earlier draw's input stays compared behind a later harmless draw */
  previous();
  draw(&W, 1024, 1044, ARGS, 1u);
  draw(&A, 0, 20, ARGS, 1u);
  assert(AgxD3d12JobCrossFold(&j, F, 0) == 2u);
  /* a shareable surface may have a second identity, but only among shareable surfaces: the back buffer alone does not
   * refuse, one on each side does, on every path into the compute's sets */
  for (ended = 0; ended < 4u; ++ended) {
    AgxD3d12JobBarriersInit(&j);
    AgxD3d12JobBarrierExecution(&j, 1);
    AgxD3d12JobCrossBegin(&j, 0);
    AgxD3d12JobBarrierBegin(&j, DRAW);
    AgxD3d12JobBarrierDrawRange(&j, &RT, 0, 4096, TARGET | (ended ? AGX_D3D12_JOB_SHARED : 0u));
    AgxD3d12JobBarrierEnd(&j);
    batch(1u, 1u);
    AgxD3d12JobCrossEnd(&j, 1);
    AgxD3d12JobBarrierExecution(&j, 1);
    AgxD3d12JobCrossBegin(&j, 0);
    AgxD3d12JobBarrierBegin(&j, DISPATCH);
    AgxD3d12JobBarrierDispatchRange(&j, &A, 0, 64, 1u | VIEW | (ended == 2u ? AGX_D3D12_JOB_SHARED : 0u));
    if (ended == 3u) AgxD3d12JobCrossTableRange(&j, 1u, &C, 0, 64, VIEW | AGX_D3D12_JOB_SHARED);
    AgxD3d12JobBarrierEnd(&j);
    assert(AgxD3d12JobCrossRefusal(&j, &detail) == 0u); /* different identities */
    assert(AgxD3d12JobCrossFold(&j, 0, 0) == (ended >= 2u ? 4u : 0u));
    draw(&A, 0, 20, ARGS | AGX_D3D12_JOB_SHARED, 1u); /* a kernel input */
    assert(AgxD3d12JobCrossFold(&j, F, 0) == (ended ? 4u : 0u));
  }
  /* memory of a reserved resource comes unplaced: the ranges verdict refuses on either side */
  previous();
  AgxD3d12JobBarrierBegin(&j, DISPATCH);
  AgxD3d12JobBarrierDispatchRange(&j, 0, 0, 64, VIEW);
  AgxD3d12JobBarrierEnd(&j);
  assert(AgxD3d12JobCrossRefusal(&j, &detail) == 11u);
  puts("CROSS-FOLD PASS");
  return 0;
}
"""


class CrossFold(unittest.TestCase):
    def test_kernel_inputs_against_the_kept_render(self):
        run = build_run(SOURCE, [], [D3D12])
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('CROSS-FOLD PASS', run.stdout)

    def test_owner_wiring(self):
        """The exception needs the apply switch, a zero ranges verdict and a zero fold verdict, belongs to the
        execution-first batch alone, and "0" removes the feature before the owner submits anything."""
        owner = OWNER.read_text()
        hook = owner[owner.index('static unsigned owner_batch_kind(unsigned kind) {'):]
        hook = hook[:hook.index('static void owner_batch_deps(')]
        first = hook[hook.index('if (AgxD3d12JobCrossFirst(&owner_job_barriers)) {'):]
        self.assertLess(first.index('independent = AgxD3d12JobCrossApply('), first.index(
            'const unsigned fold = AgxD3d12JobCrossFold(&owner_job_barriers, folded, unnamed);'))
        self.assertIn('      if (owner_ov2_cross_execution()) {\n        if (fold) independent = 0u;\n'
                      '        cross_fold = independent;\n      }\n', first)
        self.assertIn('const unsigned unnamed = kind & 0x8000u;', hook)
        self.assertEqual(hook.count('cross_fold = '), 2)  # its declaration (0) and this one
        create = owner[owner.index('owner->Screen = AgxWin32AsahiScreenCreateForWindows('):]
        self.assertLess(create.index('if (owner_ov2_cross_off()) AgxWin32Ov2CrossFeature = 0u;'),
                        create.index('owner->Context = AgxWin32AsahiContextCreate('))

    def test_identities(self):
        """Every range the owner hands to the cross sets goes through the alias rule; run on the real function."""
        owner = OWNER.read_text()
        for sink in ('BarrierDrawRange', 'BarrierDispatchRange', 'CrossTableRange', 'BarrierResolveRange', 'CrossCopy',
                     'CrossPlace'):
            calls = owner.split('AgxD3d12Job%s(&owner_job_barriers, ' % sink)[1:]
            self.assertTrue(calls, sink)
            for call in calls:
                self.assertRegex(call[:call.index(';')], r'^(\du, )?(identity|owner_job_identity\()', sink)
        at = owner.index('static const void *owner_job_identity(')
        fn = owner[at:owner.index('\n}\n', at) + 3]
        run = build_run(COMMON + r"""
#include <assert.h>
#define AGX_D3D12_TA_HEAP_TILED 1u
#define AGX_D3D12_TA_HEAP_SHARED 2u
static unsigned AgxWin32Ov2CrossFeature, alias;
static unsigned owner_ta_alias(const void *heap) { return heap ? alias : 0u; }
""" + fn + r"""
int main(void) {
  unsigned f = 1u;
  alias = 3u;
  assert(owner_job_identity(&A, &f) == &A && owner_job_identity(&A, NULL) == &A && f == 1u); /* feature off */
  AgxWin32Ov2CrossFeature = 1u;
  assert(!owner_job_identity(&A, &f) && !owner_job_identity(&A, NULL));
  alias = 2u;
  assert(owner_job_identity(&A, &f) == &A && f == (1u | AGX_D3D12_JOB_SHARED) && !owner_job_identity(&A, NULL));
  alias = 0u; f = 0u;
  assert(owner_job_identity(&A, &f) == &A && !f && owner_job_identity(&A, NULL) == &A);
  puts("IDENTITY PASS");
  return 0;
}
""", [], [D3D12])
        self.assertIn('IDENTITY PASS', run.stdout, run.stderr)


if __name__ == '__main__':
    unittest.main()
