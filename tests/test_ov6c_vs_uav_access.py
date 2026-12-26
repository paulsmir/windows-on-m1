"""OV6c: a VS UAV binding is a write only when the compiled VS really stores.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP2280: GravityMark's R6 was refused (OV5 reason 10) because a vertex-stage root UAV
*binding* was counted as a write against the compute's write. OV6c classifies the
compiled VS (dxbc_nir_memory_access: none / read / write) and feeds the job tracker:
none -> the VS UAV bindings are left out, read -> read ranges, write or unknown ->
write ranges as before. The tracker must still refuse a real read-after-write
(compute writes, VS reads) and must default to "write" whenever the VS was not
compiled; only the tracker sees this, never the command stream.
"""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
DDI = D3D12 / 'agx_d3d12_ddi.cpp'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
WINSYS_H = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.h'
DXBC_C = ROOT / 'drivers/apple-agx/mesa/dxbc/dxbc_to_nir.c'
DXBC_H = ROOT / 'drivers/apple-agx/mesa/dxbc/dxbc_to_nir.h'

SCENARIO = r'''
#include <assert.h>
#include "agx_d3d12_job_barriers.h"
static AGX_D3D12_JOB_BARRIERS j;
static unsigned values[AGX_D3D12_JOB_BARRIER_VALUES];
#define A ((const void *)0xA)
static void compute(unsigned flags) {
  AgxD3d12JobBarriersInit(&j); AgxD3d12JobBarrierExecution(&j, 1u);
  AgxD3d12JobBarrierBegin(&j, 2);
  AgxD3d12JobBarrierDispatchRange(&j, A, 0, 1024, flags);
  AgxD3d12JobBarrierEnd(&j);
  AgxD3d12JobBarrierBatch(&j, 2u, values);
}
static void vs_uav(unsigned write) {
  AgxD3d12JobBarrierBegin(&j, 5);
  AgxD3d12JobBarrierDrawRange(&j, A, 0, 1024, write | AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_ROOT);
  AgxD3d12JobBarrierEnd(&j);
}
static void vs_none(void) { /* OV6c "none": the VS UAV bindings are not fed */
  AgxD3d12JobBarrierBegin(&j, 5);
  AgxD3d12JobBarrierDrawRange(&j, A, 4096, 4160, AGX_D3D12_JOB_VERTEX | AGX_D3D12_JOB_SRC_VB);
  AgxD3d12JobBarrierEnd(&j);
}
int main(void) {
  /* compute writes: a VS read of the same bytes is a real conflict, OV6c or not */
  compute(1u | AGX_D3D12_JOB_SRC_ROOT); vs_uav(1u); assert(AgxD3d12JobRenderTaRefusal(&j, 0u) == 10u);
  compute(1u | AGX_D3D12_JOB_SRC_ROOT); vs_uav(0u); assert(AgxD3d12JobRenderTaRefusal(&j, 0u) == 10u);
  /* compute writes, the VS reaches no UAV memory: its binding is not an access */
  compute(1u | AGX_D3D12_JOB_SRC_ROOT); vs_none(); assert(AgxD3d12JobRenderTaRefusal(&j, 0u) == 0u);
  /* compute only reads: a VS binding counted as a write conflicts, a read does not */
  compute(AGX_D3D12_JOB_SRC_ROOT); vs_uav(1u); assert(AgxD3d12JobRenderTaRefusal(&j, 0u) == 10u);
  compute(AGX_D3D12_JOB_SRC_ROOT); vs_uav(0u); assert(AgxD3d12JobRenderTaRefusal(&j, 0u) == 0u);
  return 0;
}
'''


class Ov6cVsUavAccess(unittest.TestCase):
    def test_tracker_semantics(self):
        with tempfile.TemporaryDirectory(prefix='ov6c-') as tmp:
            src = Path(tmp) / 't.c'
            src.write_text(SCENARIO)
            exe = Path(tmp) / 't'
            built = subprocess.run(['clang', '-std=c99', '-Wall', '-Wextra', '-Werror',
                                    '-fsanitize=address,undefined', '-I', str(D3D12), str(src), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_classifier_contract(self):
        h = DXBC_H.read_text()
        self.assertIn('#define DXBC_NIR_MEMORY_NONE 0u', h)
        self.assertIn('#define DXBC_NIR_MEMORY_READ 1u', h)
        self.assertIn('#define DXBC_NIR_MEMORY_WRITE 2u', h)
        c = DXBC_C.read_text()
        body = c[c.index('unsigned dxbc_nir_memory_access(const struct nir_shader *nir)'):]
        body = body[:body.index('\n}\n')]
        self.assertIn('if (!nir) return DXBC_NIR_MEMORY_WRITE;', body)
        self.assertIn('nir_intrinsic_writes_external_memory(intr)) return DXBC_NIR_MEMORY_WRITE', body)
        reads = c[c.index('static bool dxbc_nir_intrinsic_reads_memory'):]
        reads = reads[:reads.index('\n}\n')]
        for word in ('"image"', '"ssbo"', '"global"', '"atomic"', 'nir_var_mem_ssbo', 'nir_var_mem_global',
                     'nir_var_image'):
            self.assertIn(word, reads)

    def test_wiring_defaults_to_write(self):
        w = WINSYS.read_text()
        self.assertIn('if (memory_access) *memory_access = dxbc_nir_memory_access(nir);', w)
        self.assertIn('NULL, &graphics->VsMemoryAccess);', w)
        self.assertIn('if (!graphics->Vs) graphics->VsMemoryAccess = DXBC_NIR_MEMORY_WRITE;', w)
        self.assertIn('unsigned VsMemoryAccess;', WINSYS_H.read_text())
        d = DDI.read_text()
        self.assertIn('static void JobStageRanges(JobRangeSink sink, const AgxD3d12Dispatch &b, unsigned stage, unsigned uav = 2u,\n                           unsigned no_store = 0u)', d)
        self.assertIn('const unsigned uav_write = uav >= 2u ? 1u : 0u;', d)
        self.assertIn('for (UINT u = 0; uav && u < kUavSlots; ++u)', d)
        self.assertIn('if (d.pso && d.pso->graphics.Vs && d.pso->graphics.VsMemoryAccess < 2u) vs_uav = d.pso->graphics.VsMemoryAccess;', d)
        self.assertIn('JobStageRanges(sink, d.vs_bind, vertex, vs_uav);', d)
        # the PS and compute stages keep the old (write) rule
        self.assertIn('JobStageRanges(sink, d.ps_bind, 0u);', d)
        self.assertIn('JobStageRanges(AgxD3d12OwnerJobDispatchRange, dispatch, 0u, 2u, no_store);', d)
        self.assertIn('const unsigned no_store = dispatch.pso ? dispatch.pso->compute.UavNoStore : 0u;', d)
        # the classification never reaches the owner draw (command stream);
        # it also decides whether a draw of zero indices has an effect
        self.assertIn('RecordGraphics(pso).VsMemoryAccess < DXBC_NIR_MEMORY_WRITE;', d)
        self.assertEqual(len(re.findall(r'VsMemoryAccess', d)), 3)


if __name__ == '__main__':
    unittest.main()
