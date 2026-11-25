"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The promotion lineage (gpu/promote-range) carries, beyond the accepted 30.0.2481.0: the GP1/GP1b/GP1c instrument
(receipts only, on by default, Wom1GpuPerfReceipt = 0 stops them), TH1 / HWS3 / CAL1 firmware levers, the BAR1 counts,
the ACCESS-SET / LAUNCH-KINDS / COPY-RUNS receipts and RESOLVE-RANGE. Exactly one of them changes behaviour by default:
RESOLVE-RANGE (promoted after EXP2878 IMPROVES). Every other switch must be inert unless its exact value is set, and the
BAR1 omit mode (EXP2862: GPU hang -> 0x116) must be unreachable. A reader loosened to "any value" or a default flipped
by a merge would silently change the production package; this pins every reader's exact accepted value in one place.
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
CDM = ROOT / 'drivers/apple-agx/mesa/winsys/agx_win32_cdm_barrier.h'
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
KMD = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'


class DefaultSwitches(unittest.TestCase):
    def test_umd_switches(self):
        owner, cdm, ddi = OWNER.read_text(), CDM.read_text(), DDI.read_text()
        # the one default-on behaviour change: exactly "0" restores the per-query resolve
        self.assertIn('return !(GetEnvironmentVariableA("APPLE_AGX_D3D12_RESOLVE_RANGE", value, sizeof(value)) == 1 && '
                      "value[0] == '0');", owner)
        # receipts and the job tracker: exact "1" only
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_ACCESS_SET", value, sizeof(value)) == 1 && value[0] == \'1\'', owner)
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_JOB_BARRIERS", value, sizeof(value)) == 1 && value[0] == \'1\' &&', owner)
        self.assertIn("on = v && v[0] == '1' && !v[1];", cdm)  # APPLE_AGX_D3D12_CDM_JOB_RECEIPT
        self.assertIn('AgxD3d12CopyRuns *const runs = job_receipt ? &copy_runs : nullptr;', ddi)
        # CDM barrier mode: unset / anything = Asahi's full barrier; "3" (BAR1 omit) is closed
        parse = cdm[cdm.index('agx_win32_lean_cdm_parse(const char *value)'):]
        parse = parse[:parse.index('\n}\n')]
        self.assertIn("value[0] == '2' ? AGX_WIN32_LEAN_CDM_MEMORY : AGX_WIN32_LEAN_CDM_OFF;", parse)
        self.assertNotIn('AGX_WIN32_LEAN_CDM_OMIT', parse)

    def test_kmd_switches(self):
        kmd = KMD.read_text()
        # firmware levers: absent = profile unchanged; only an exact / in-range value is applied
        self.assertIn('if (AdmissionPlatformDwordValue(Context, L"Wom1FastDieReleaseCc", &cc)) {', kmd)
        self.assertIn('if (AgxFastDieReleaseValid(cc))', kmd)
        self.assertIn('if (AdmissionPlatformDwordValue(Context, L"Wom1Hws3Off", &off)) {\n      if (off == 1u)', kmd)
        self.assertIn('if (AdmissionPlatformDwordValue(Context, L"Wom1PowerModel", &on)) {\n      if (on == 1u)', kmd)
        for lever in ('runtime->FastDieReleaseCc = 0u;', 'runtime->Hws3Off = 0u;', 'runtime->PowerModel = 0u;'):
            self.assertIn(lever, kmd)
        for guard in ('if(runtime->FastDieReleaseCc) {', 'if(runtime->Hws3Off) {', 'if(runtime->PowerModel) {'):
            self.assertIn(guard, kmd)
        # the GP1 instrument stays default on (receipts only) and is stopped only by an explicit 0
        self.assertIn('AdmissionPlatformSwitchDisabled(Context, L"Wom1GpuPerfReceipt")', kmd)

    def test_leaf_batch_switch(self):
        """LB: batched GPUVA publication is off unless Wom1GpuvaLeafBatch is exactly 1 (and the broker
        advertises the capability); off, no capability query is sent and every graph keeps LeafBatch 0."""
        g3 = (ROOT / 'drivers/apple-agx/render-admission/src/gpuva_g3_windows.c').read_text()
        reader = g3[g3.index('static BOOLEAN AdmissionGpuvaLeafBatchRequested('):]
        reader = reader[:reader.index('\n}\n')]
        self.assertIn('RtlInitUnicodeString(&name, L"Wom1GpuvaLeafBatch");', reader)
        self.assertIn('*(const ULONG *)value->Data == 1u)', reader)
        self.assertIn('context->GpuvaLeafBatch = 0u;\n  if (AdmissionGpuvaLeafBatchRequested(context)) {', g3)
        self.assertIn('process->Graph.LeafBatch = (unsigned int)adapter->GpuvaLeafBatch;', g3)
        paging = (ROOT / 'drivers/apple-agx/render-admission/src/gpuva_g3_paging_windows.c').read_text()
        self.assertIn('if (process->Graph.LeafBatch && groups) {', paging)


if __name__ == '__main__':
    unittest.main()
