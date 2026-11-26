"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

B6 audit levers (2026-11-26), each default absent and one variable:
- B8 Wom1TaCoreMask: the TA work item must carry the present-core mask from the ID registers (Asahi core_masks_packed),
  never a constant. A wrong mask could fault the tiler. So:
  - the mask passes the topology check;
  - the template words must be the captured all-ones form (or the same mask) before anything is written;
  - a refusal keeps the template and the job.
  It is applied per job after the arena retarget and before StageJob, because Prepare / snapshot restore bring the
  template words back for every job.
- A4 Wom1IdleOffMs: Globals idle_off_delay_ms. It is written once, profile-guarded, after the profile copy and before
  the firmware starts. The A4 instrument (Wom1FwPower) counts the firmware's power messages before the drain consumes
  them, read-only.
- B9 Wom1ComputeStatsGlobal: compute statistics move to the global StatsCp only when the binding is found. The
  Wom1ComputeStats instrument scans both places read-only.
Each verdict reaches the Wom1GpuPerf sample, so a run can prove the lever was applied without job diagnostics.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BACKEND = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'
PERF = ROOT / 'drivers/apple-agx/render-admission/include/render_gpu_perf.h'
TEMPLATE = ROOT / 'drivers/apple-agx/shared/src/apple_agx_render_template.generated.c'


def body(text, name):
    start = text.index(name)
    brace = text.index('{', start); depth = 1; end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[start:end]


class B6Levers(unittest.TestCase):
    def test_shared_contracts(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                            str(ROOT / 'tests/agx_b6_levers_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_template_ta_core_mask_is_the_captured_all_ones(self):
        """The guard expects this form. If the template changes, the lever refuses instead of writing."""
        import re
        import struct
        src = TEMPLATE.read_text()
        data_text = src.split('AppleAgxRenderTemplateData[] = {')[1].split('};')[0]
        data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', data_text))
        runs = src.split('AppleAgxRenderTemplateRuns[] = {')[1].split('};')[0]
        image = bytearray(6094848)
        for a, b, c in re.findall(r'\{(\d+)u, (\d+)u, (\d+)u\}', runs):
            a, b, c = int(a), int(b), int(c)
            image[a:a + c] = data[b:b + c]
        layout = re.search(r'\{19u, "WorkCommandTA", 0u, 0x[0-9a-f]+ULL, 0x[0-9a-f]+ULL, (\d+)u,', src)
        ta = int(layout.group(1))
        self.assertEqual(struct.unpack('<2I', image[ta + 0xa8:ta + 0xb0]), (0xffffffff, 0xffffffff))
        # utile_config and ppp_multisamplectl, which g4_builder patches, sit where the layout says (JP1 at +0x40)
        self.assertEqual(struct.unpack('<I', image[ta + 0x88:ta + 0x8c])[0], 0xa000)

    def test_switches_exact_and_default_absent(self):
        text = BACKEND.read_text()
        for name, guard in (('Wom1TaCoreMask', 'if (on == 1u)\n        runtime->TaCoreMask = 1u;'),
                            ('Wom1IdleOffMs', 'if (AgxIdleOffValid(ms))\n        runtime->IdleOffMs = ms;'),
                            ('Wom1ComputeStatsGlobal', 'if (on == 1u)\n        runtime->ComputeStatsGlobal = 1u;')):
            self.assertIn(f'AdmissionPlatformDwordValue(Context, L"{name}"', text)
            self.assertIn(guard, text)
        for reset in ('runtime->TaCoreMask = 0u;', 'runtime->IdleOffMs = 0u;', 'runtime->ComputeStatsGlobal = 0u;'):
            self.assertIn(reset, text)
        for receipt in ('TaCoreMaskReceipt', 'IdleOffReceipt', 'ComputeStatsReceipt'):
            self.assertIn(f'sample.Reserved |= runtime->{receipt};', text)
        perf = PERF.read_text()
        bits = {}
        for name in ('TGT_APPLIED', 'TGT_IGNORED', 'TH1_APPLIED', 'TH1_IGNORED', 'HWS3_APPLIED', 'HWS3_IGNORED',
                     'CAL1_APPLIED', 'CAL1_IGNORED', 'CAL1_LEAK_FUSE', 'TACM_APPLIED', 'TACM_IGNORED',
                     'IDLE_APPLIED', 'IDLE_IGNORED', 'CSTAT_APPLIED', 'CSTAT_IGNORED'):
            line = next(l for l in perf.splitlines() if f'#define ADMISSION_GPU_PERF_{name} ' in l)
            bits[name] = int(line.split()[-1].rstrip('u'), 16)
        values = list(bits.values())
        self.assertEqual(len(set(values)), len(values))  # no shared bit
        for v in values:
            self.assertEqual(v & (v - 1), 0)
            self.assertGreaterEqual(v, 0x10000)  # the low half carries the PT1 read-back

    def test_b8_applied_per_job_between_retarget_and_stage(self):
        text = BACKEND.read_text()
        build = text[text.index('if (!AdmissionBackendImageRetargetVmSlot(&runtime->Adapter->BackendImage,'):]
        self.assertLess(build.index('AdmissionTaCoreMaskApplyWindows(runtime);'),
                        build.index('if (!AdmissionBackendImageStageJob('))
        apply = body(text, 'static VOID AdmissionTaCoreMaskApplyWindows(')
        self.assertIn('APPLE_AGX_EXP208_TA_WORK_OBJECT', apply)
        self.assertIn('AppleAgxTaCoreMaskApply(', apply)
        self.assertIn('runtime->TaCoreMaskReady = FALSE;', apply)  # a refused layout disables it for this start
        power = body(text, 'static unsigned char AdmissionFirmwarePowerOn(')
        self.assertLess(power.index('AppleAgxG13CoreTopology('), power.index('AppleAgxTaCoreMaskPacked('))
        self.assertIn('runtime->TaCoreMask &&', power)

    def test_a4_written_with_the_firmware_levers_before_start(self):
        text = BACKEND.read_text()
        prep = body(text, 'static unsigned char AdmissionRetainedPublishGraph(')
        mat = prep.index('valid=AgxHwdataMaterialize(')
        idle = prep.index('AgxIdleOffApply(')
        broker = prep.index('AppleAgxContext0BrokerMap(')
        self.assertLess(mat, idle); self.assertLess(idle, broker)
        self.assertIn('if(runtime->IdleOffMs)', prep[mat:broker])

    def test_a4_power_count_before_drain(self):
        text = BACKEND.read_text()
        drain = body(text, 'static VOID AdmissionFwRxDrainWindows(')
        self.assertLess(drain.index('AppleAgxFwPowerCount('), drain.index('AppleAgxFwRxDrain('))
        self.assertIn('L"Wom1FwPower"', text)

    def test_b9_bound_before_any_compute_build(self):
        text = BACKEND.read_text()
        start = text.index('AdmissionComputeStatsBindWindows(runtime);')
        self.assertLess(start, text.index('return AdmissionExternalBuildComputeJob(runtime, Submission, Plan, Job);'))
        bind = body(text, 'static VOID AdmissionComputeStatsBindWindows(')
        self.assertIn('AppleAgxInitdataMemoryGetComputeStatsBinding(', bind)
        self.assertIn('runtime->ComputeStatsMode != 0u', bind)  # once per start
        self.assertIn('L"Wom1ComputeStats"', text)


if __name__ == '__main__':
    unittest.main()
