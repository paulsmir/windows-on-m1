"""OV2 (UMD): when may a D3D12 compute batch skip the wait on the render
batch submitted just before it (d3d12/agx_d3d12_job_barriers.h
AgxD3d12Ov2Independent, winsys agx_win32_ov2.h)?

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- A compute batch flagged independent although the application recorded a
  barrier that orders it after the render: any barrier between the render's
  first command and the compute's first command (inside the render after a
  writer, or in the gap), or a transition/aliasing barrier inside the
  compute batch; a UAV-bound draw, another GPU command (copy, clear,
  query, resolve, expanded ExecuteIndirect) or a lost barrier record in
  range; a pair from another execution or out of order; a history that
  no longer covers the range.
- A batch counted clean although it holds work of another class, untagged
  work (uploads, flushes) or work of another execution.
- The envelope bit leaking: only the compute envelope, only with the
  device feature and the owner's decision; the v5 prelude stays 0/0.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
DDI = D3D12 / 'agx_d3d12_ddi.cpp'
OWNER = WINSYS / 'agx_d3d12_windows.cpp'
BATCH = WINSYS / 'agx_win32_gpuva_batch.c'
SCENE = WINSYS / 'agx_win32_asahi_scene.c'

TRUTH = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "agx_d3d12_job_barriers.h"
#include "agx_win32_ov2.h"
enum { DRAW = AGX_D3D12_OV2_CLASS_DRAW, DISPATCH = AGX_D3D12_OV2_CLASS_DISPATCH,
       OTHER = AGX_D3D12_OV2_CLASS_OTHER, NONE = AGX_D3D12_OV2_CLASS_NONE };
enum { TRANSITION = 0, ALIASING = 1, UAV = 2, RANGED = 3 };
static AGX_D3D12_OV2 o;
/* winsys side */
static unsigned tag[4], prev[5], r[4], c[4];
static void cmd(unsigned cls, unsigned back) {
  const unsigned seq = AgxD3d12Ov2Command(&o, cls);
  tag[0] = o.Gen; tag[1] = seq - back; tag[2] = seq;
  tag[3] = cls == DRAW ? AGX_WIN32_OV2_CLASS_DRAW : cls == DISPATCH ? AGX_WIN32_OV2_CLASS_DISPATCH : 0u;
}
static void end(void) { tag[3] = 0u; }
static void draw(unsigned *batch, int created) { cmd(DRAW, 0); AgxWin32Ov2Note(tag, batch, AGX_WIN32_OV2_CLASS_DRAW, created); end(); }
static void dispatch(unsigned *batch, int created) { cmd(DISPATCH, 0); AgxWin32Ov2Note(tag, batch, AGX_WIN32_OV2_CLASS_DISPATCH, created); end(); }
static unsigned decide(void) {
  unsigned pair[AGX_WIN32_OV2_PAIR_VALUES];
  AgxWin32Ov2Submitted(prev, r, 1);
  AgxWin32Ov2Pair(prev, c, pair);
  return AgxD3d12Ov2Independent(&o, pair);
}
static void begin(void) {
  AgxD3d12Ov2Begin(&o); memset(r, 0, sizeof(r)); memset(c, 0, sizeof(c)); AgxWin32Ov2Forget(prev);
}
/* R: barriers, 3 draws; then (gap) ; C: 3 dispatches */
static unsigned scenario(int where, unsigned type) {
  begin();
  AgxD3d12Ov2Barrier(&o, TRANSITION); /* the C -> R transitions before R */
  draw(r, 1);
  if (where == 1) AgxD3d12Ov2Barrier(&o, type); /* inside R */
  draw(r, 0); draw(r, 0);
  if (where == 2) AgxD3d12Ov2Barrier(&o, type); /* the R -> C gap */
  dispatch(c, 1);
  if (where == 3) AgxD3d12Ov2Barrier(&o, type); /* inside C */
  dispatch(c, 0); dispatch(c, 0);
  if (where == 4) AgxD3d12Ov2Barrier(&o, type); /* after C: the next boundary */
  return decide();
}
int main(void) {
  unsigned i, t;
  /* EXP2193 GravityMark: no barrier at the boundary */
  assert(scenario(0, 0) == AGX_D3D12_OV2_INDEPENDENT);
  for (t = 0; t < 4; ++t) {
    assert(scenario(1, t) == AGX_D3D12_OV2_GAP_BARRIER);
    assert(scenario(2, t) == AGX_D3D12_OV2_GAP_BARRIER);
    assert(scenario(3, t) == (t == UAV ? AGX_D3D12_OV2_INDEPENDENT : AGX_D3D12_OV2_INNER_BARRIER));
    assert(scenario(4, t) == AGX_D3D12_OV2_INDEPENDENT);
  }
  /* a barrier right before R's first command is outside the pair */
  begin(); AgxD3d12Ov2Barrier(&o, UAV); draw(r, 1); dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_INDEPENDENT);
  /* another GPU command anywhere in [R first, C last] */
  for (i = 0; i < 3; ++i) {
    begin(); draw(r, 1);
    if (i == 0) { cmd(OTHER, 0); end(); }
    draw(r, 0);
    if (i == 1) { cmd(OTHER, 0); end(); }
    dispatch(c, 1);
    if (i == 2) { cmd(OTHER, 0); end(); }
    dispatch(c, 0);
    assert(decide() == AGX_D3D12_OV2_OTHER_COMMAND);
  }
  /* binds and absorbed clears are no work; a draw absorbing clears covers them */
  begin(); cmd(NONE, 0); end(); AgxD3d12Ov2Barrier(&o, TRANSITION); cmd(NONE, 0); end();
  cmd(DRAW, 2); AgxWin32Ov2Note(tag, r, AGX_WIN32_OV2_CLASS_DRAW, 1); end();
  dispatch(c, 1);
  assert(r[1] == 1u && decide() == AGX_D3D12_OV2_GAP_BARRIER);
  begin(); cmd(NONE, 0); end(); cmd(DRAW, 1); AgxWin32Ov2Note(tag, r, AGX_WIN32_OV2_CLASS_DRAW, 1); end();
  dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_INDEPENDENT);
  /* a UAV-bound draw in R (or between R and C) */
  begin(); draw(r, 1); cmd(DRAW, 0); AgxD3d12Ov2DrawUav(&o); AgxWin32Ov2Note(tag, r, AGX_WIN32_OV2_CLASS_DRAW, 0); end();
  dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_UAV_DRAW);
  /* ...but not one before R */
  begin(); cmd(DRAW, 0); AgxD3d12Ov2DrawUav(&o); end(); draw(r, 1); dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_INDEPENDENT);
  /* lost barrier records */
  begin(); draw(r, 1); dispatch(c, 1); AgxD3d12Ov2Poison(&o);
  assert(decide() == AGX_D3D12_OV2_POISONED);
  /* the previous submission is not a render, or not clean */
  {
    unsigned pair[AGX_WIN32_OV2_PAIR_VALUES];
    begin(); draw(r, 1); dispatch(c, 1);
    AgxWin32Ov2Submitted(prev, r, 0); AgxWin32Ov2Pair(prev, c, pair);
    assert(AgxD3d12Ov2Independent(&o, pair) == AGX_D3D12_OV2_NO_RENDER);
    AgxWin32Ov2Forget(prev); AgxWin32Ov2Pair(prev, c, pair);
    assert(AgxD3d12Ov2Independent(&o, pair) == AGX_D3D12_OV2_NO_RENDER);
  }
  /* foreign work: a compute envelope created by an upload (untagged), a
   * dispatch entering a render batch, work of another class */
  begin(); end(); AgxWin32Ov2Note(tag, c, AGX_WIN32_OV2_CLASS_DISPATCH, 1); draw(r, 1); dispatch(c, 0);
  assert(c[3] && decide() == AGX_D3D12_OV2_FOREIGN);
  begin(); draw(r, 1); cmd(DISPATCH, 0); AgxWin32Ov2Note(tag, r, AGX_WIN32_OV2_CLASS_DRAW, 0); end(); dispatch(c, 1);
  assert(r[3] && decide() == AGX_D3D12_OV2_FOREIGN);
  begin(); draw(r, 1); cmd(OTHER, 0); AgxWin32Ov2Note(tag, c, AGX_WIN32_OV2_CLASS_DISPATCH, 1); end(); dispatch(c, 0);
  assert(decide() == AGX_D3D12_OV2_FOREIGN);
  /* another execution: R built in the previous ExecuteCommandLists */
  begin(); draw(r, 1);
  { unsigned keep[4]; memcpy(keep, r, sizeof(keep)); AgxD3d12Ov2Begin(&o); memcpy(r, keep, sizeof(keep)); }
  dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_GENERATION);
  begin(); draw(r, 1); dispatch(c, 1); tag[0] = o.Gen + 1u; tag[3] = AGX_WIN32_OV2_CLASS_DISPATCH;
  AgxWin32Ov2Note(tag, c, AGX_WIN32_OV2_CLASS_DISPATCH, 0);
  assert(decide() == AGX_D3D12_OV2_FOREIGN);
  /* order: R holds a draw recorded after C's first dispatch */
  begin(); draw(r, 1); dispatch(c, 1); draw(r, 0); dispatch(c, 0);
  assert(decide() == AGX_D3D12_OV2_ORDER);
  /* history: more barriers than slots between two old commands */
  begin(); draw(r, 1);
  for (i = 0; i < AGX_D3D12_OV2_HISTORY_SLOTS + 2u; ++i) { AgxD3d12Ov2Barrier(&o, UAV); cmd(NONE, 0); end(); }
  dispatch(c, 1);
  assert(decide() == AGX_D3D12_OV2_GAP_BARRIER); /* the newest still show it */
  begin(); draw(r, 1); dispatch(c, 1); dispatch(c, 0);
  for (i = 0; i < AGX_D3D12_OV2_HISTORY_SLOTS + 2u; ++i) { cmd(OTHER, 0); end(); }
  assert(decide() == AGX_D3D12_OV2_OTHER_COMMAND || decide() == AGX_D3D12_OV2_HISTORY);
  {
    /* only old events dropped: a pair after them is still decided */
    begin();
    for (i = 0; i < AGX_D3D12_OV2_HISTORY_SLOTS + 5u; ++i) { AgxD3d12Ov2Barrier(&o, TRANSITION); cmd(NONE, 0); end(); }
    draw(r, 1); dispatch(c, 1);
    assert(decide() == AGX_D3D12_OV2_INDEPENDENT);
    /* a pair whose start precedes dropped events: unknown */
    begin(); draw(r, 1);
    for (i = 0; i < AGX_D3D12_OV2_HISTORY_SLOTS + 5u; ++i) { cmd(NONE, 0); end(); AgxD3d12Ov2Barrier(&o, UAV); }
    cmd(NONE, 0); end();
    dispatch(c, 1);
    assert(decide() == AGX_D3D12_OV2_GAP_BARRIER);
    {
      AGX_D3D12_OV2_EVENTS e; unsigned k;
      AgxD3d12Ov2EventsClear(&e);
      for (k = 1; k <= AGX_D3D12_OV2_HISTORY_SLOTS + 4u; ++k) AgxD3d12Ov2EventAdd(&e, k * 10u, 0u);
      assert(AgxD3d12Ov2EventIn(&e, 15u, 25u, 0u) == 2u);  /* 20 was dropped */
      assert(AgxD3d12Ov2EventIn(&e, 50u, 55u, 0u) == 0u);  /* (50,55]: none, oldest kept 50 */
      assert(AgxD3d12Ov2EventIn(&e, 50u, 60u, 0u) == 1u);
    }
  }
  /* winsys capsule: created by the class, extended by entries */
  {
    unsigned b[4] = {0}, tg[4] = {3, 5, 7, AGX_WIN32_OV2_CLASS_DRAW};
    AgxWin32Ov2Note(tg, b, AGX_WIN32_OV2_CLASS_DRAW, 1);
    assert(b[0] == 3 && b[1] == 5 && b[2] == 7 && !b[3] && AgxWin32Ov2Clean(b));
    tg[1] = 4; tg[2] = 9; AgxWin32Ov2Note(tg, b, AGX_WIN32_OV2_CLASS_DRAW, 0);
    assert(b[1] == 4 && b[2] == 9 && !b[3]);
    tg[3] = 0; AgxWin32Ov2Note(tg, b, AGX_WIN32_OV2_CLASS_DRAW, 0);
    assert(b[3] && !AgxWin32Ov2Clean(b));
    tg[3] = AGX_WIN32_OV2_CLASS_DRAW; AgxWin32Ov2Note(tg, b, AGX_WIN32_OV2_CLASS_DRAW, 0);
    assert(b[3]); /* foreign stays foreign */
  }
  puts("OV2_UMD_OK");
  return 0;
}
'''


class Ov2UmdIndependence(unittest.TestCase):
    def test_rule_truth_table(self):
        with tempfile.TemporaryDirectory(prefix='ov2-umd-') as d:
            p = Path(d)
            (p / 't.c').write_text(TRUTH)
            for std, extra in (('-std=c99', []), ('-std=c11', ['-Wconversion', '-Wsign-conversion'])):
                build = subprocess.run([os.environ.get('CC', 'clang'), std, '-Wall', '-Wextra', '-Werror', *extra,
                                        '-fsanitize=address,undefined', '-I', str(D3D12), '-I', str(WINSYS),
                                        str(p / 't.c'), '-o', str(p / 't')], capture_output=True, text=True)
                self.assertEqual(build.returncode, 0, build.stderr)
                run = subprocess.run([str(p / 't')], capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn('OV2_UMD_OK', run.stdout)

    def test_replay_feeds_every_position(self):
        ddi = DDI.read_text()
        replay = ddi[ddi.index('static HRESULT ReplayAndSubmit('):]
        replay = replay[:replay.index('\n}\n')]
        # begun once per execution, poisoned by a list that lost a barrier
        self.assertEqual(replay.count('AgxD3d12OwnerOv2Begin(ov2_owner);'), 1)
        self.assertIn('list->job_barrier_gaps', replay)
        # every fed barrier also reaches OV2 (before and after the commands)
        self.assertEqual(replay.count('AgxD3d12OwnerJobBarrier(r.type, r.flags, r.before, r.after, r.id);'), 2)
        self.assertEqual(replay.count('if (ov2_owner) AgxD3d12OwnerOv2Barrier(ov2_owner, r.type);'), 2)
        # every command is tagged and untagged, after the upload boundary
        self.assertLess(replay.index('AgxD3d12OwnerUploadBoundary(owner,'), replay.index('AgxD3d12OwnerOv2Command(ov2_owner'))
        self.assertEqual(replay.count('AgxD3d12OwnerOv2Command(ov2_owner, ov2_class, ov2_back);'), 1)
        self.assertEqual(replay.count('if (ov2_owner) AgxD3d12OwnerOv2CommandEnd(ov2_owner);'), 1)
        self.assertIn('if (deferred_end > deferred_first && c == deferred_draw) ov2_back = c - deferred_first;', replay)
        # only draws and dispatches are work of their own class
        classes = replay[replay.index('unsigned ov2_class'):replay.index('AgxD3d12OwnerOv2Command(ov2_owner')]
        self.assertIn('unsigned ov2_class = AGX_D3D12_OV2_CLASS_OTHER', classes)
        self.assertEqual(classes.count('AGX_D3D12_OV2_CLASS_DISPATCH'), 1)
        self.assertIn('command.kind == kCommandDispatch', classes)
        self.assertNotIn('kCommandIndirectExpand', classes)
        # recording: an unrecorded barrier is a gap, OV2 alone records
        record = ddi[ddi.index('template<class Barrier> static void RecordJobBarriers('):]
        record = record[:record.index('\n}\n')]
        self.assertEqual(record.count('++list->job_barrier_gaps;'), 3)
        self.assertIn('!AgxD3d12OwnerJobBarriersEnabled() && !AgxD3d12OwnerOv2Enabled()', record)
        self.assertIn('list->job_barrier_gaps = 0;', ddi)
        self.assertIn('scratch->job_barrier_gaps = 0;', ddi)
        # the draw reports any UAV it may write
        draw = ddi[ddi.index('HRESULT ReplayDraw(AGX_D3D12_OWNER'):]
        draw = draw[:draw.index('\n}\n')]
        self.assertIn('AgxD3d12OwnerOv2DrawUav(owner)', draw)
        self.assertIn('binding.WriteCount != 0', draw)
        self.assertLess(draw.index('AgxD3d12OwnerOv2DrawUav(owner)'), draw.index('AgxD3d12OwnerDraw(owner, &draw)'))

    def test_envelope_bit_only_for_compute_with_feature(self):
        batch = BATCH.read_text()
        compute = batch[batch.index('int AgxWin32AsahiBatchFinishCompute('):]
        compute = compute[:compute.index('\n}\n')]
        self.assertIn('command_header=agx_cmd_header(true,(uint16_t)ov2_vdm_barrier(b,g),0);', compute)
        self.assertIn('AgxWin32Ov2Submitted(b->Ov2Prev,g->Ov2,0);', compute)
        self.assertIn('AgxWin32Ov2Forget(b->Ov2Prev);', compute)
        render = batch[batch.index('int AgxWin32AsahiBatchFinish('):]
        render = render[:render.index('\n}\n')]
        self.assertIn('command_header=agx_cmd_header(true,0,0);', render)   # v5 prelude unchanged
        self.assertNotIn('ov2_vdm_barrier', render)
        self.assertIn('AgxWin32Ov2Submitted(b->Ov2Prev,g->Ov2,1);', render)
        self.assertIn('AgxWin32Ov2Forget(b->Ov2Prev);', render)
        helper = batch[batch.index('static unsigned ov2_vdm_barrier('):]
        helper = helper[:helper.index('\n}\n')]
        self.assertIn('if(!b->Ov2Feature || !b->Ov2Decide) return 0u;', helper)
        self.assertIn('==0u ? DRM_ASAHI_BARRIER_NONE : 0u', helper)
        for name in ('int AgxWin32AsahiBatchBegin(', 'int AgxWin32AsahiBatchEnter(', 'int AgxWin32AsahiBatchComputeEnter('):
            body = batch[batch.index(name):]
            self.assertIn('ov2_note(batch,', body[:body.index('\n}\n')], name)
        self.assertRegex(SCENE.read_text(), r'backend->Ov2Feature=\(windows->Info\.Features & '
                                            r'AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE\) \? 1u : 0u;')
        owner = OWNER.read_text()
        self.assertRegex(owner, r'if \(owner->Backend\.Ov2Feature\) \{\s*owner->Backend\.Ov2Owner = owner;\s*'
                                r'owner->Backend\.Ov2Decide = owner_ov2_decide;')


if __name__ == '__main__':
    unittest.main()
