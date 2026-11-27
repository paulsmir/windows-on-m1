"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C4 (architect 2026-11-27; the B8 lever of B6L ported alone onto the standing-candidate lineage): REG_DWORD
Wom1TaCoreMask = 1 puts the present-core mask from the GPU ID registers (Asahi core_masks_packed = raw CORE_MASK_0/1)
in the TA work item instead of the template's all-ones, never a constant; absent = template words, no new registry
write. The mask must pass the topology check, the template words must be the captured all-ones form (or the same
mask) before anything is written, a refusal keeps the template and the job, it is applied per job between the arena
retarget and StageJob, and the words actually written are read back from the TA object and exported
(Wom1TaCoreMaskSent - never under the switch's own name, which would overwrite the switch - {1, receipt, refusal, packed0, packed1, sent0, sent1, jobs}) only when the switch is present.
"""
from pathlib import Path
import re
import shutil
import struct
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


class C4CoreMask(unittest.TestCase):
    @unittest.skipUnless(shutil.which('clang'), 'no clang')
    def test_shared_contract(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                            str(ROOT / 'tests/agx_c4_coremask_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_template_ta_core_mask_is_the_captured_all_ones(self):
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
        self.assertEqual(struct.unpack('<I', image[ta + 0x88:ta + 0x8c])[0], 0xa000)

    def test_switch_exact_and_default_absent(self):
        text = BACKEND.read_text()
        self.assertIn('if (AdmissionPlatformDwordValue(Context, L"Wom1TaCoreMask", &on)) {\n      if (on == 1u)\n'
                      '        runtime->TaCoreMask = 1u;', text)
        for reset in ('runtime->TaCoreMask = 0u;', 'runtime->TaCoreMaskReceipt = 0u;', 'runtime->TaCoreMaskJobs = 0u;'):
            self.assertIn(reset, text)
        self.assertIn('sample.Reserved |= runtime->TaCoreMaskReceipt;', text)
        perf = PERF.read_text()
        bits = {}
        for line in perf.splitlines():
            m = re.match(r'#define ADMISSION_GPU_PERF_([A-Z0-9_]+) (0x[0-9a-fA-F]+)u', line)
            if m and int(m.group(2), 16) >= 0x10000:
                bits[m.group(1)] = int(m.group(2), 16)
        self.assertEqual(bits['TACM_APPLIED'], 0x02000000)
        self.assertEqual(bits['TACM_IGNORED'], 0x04000000)
        values = list(bits.values())
        self.assertEqual(len(set(values)), len(values))   # no bit shared with another receipt
        for v in values:
            self.assertEqual(v & (v - 1), 0)

    def test_applied_per_job_between_retarget_and_stage_with_read_back(self):
        text = BACKEND.read_text()
        build = text[text.index('if (!AdmissionBackendImageRetargetVmSlot(&runtime->Adapter->BackendImage,'):]
        self.assertLess(build.index('AdmissionTaCoreMaskApplyWindows(runtime);'),
                        build.index('if (!AdmissionBackendImageStageJob('))
        apply = body(text, 'static VOID AdmissionTaCoreMaskApplyWindows(')
        self.assertIn('APPLE_AGX_EXP208_TA_WORK_OBJECT', apply)
        self.assertIn('AppleAgxTaCoreMaskApply(', apply)
        self.assertIn('runtime->TaCoreMaskReady = FALSE;', apply)
        self.assertLess(apply.index('AppleAgxTaCoreMaskApply('), apply.index('runtime->TaCoreMaskSent[k] = AppleAgxTaCoreMaskRd('))
        power = body(text, 'static unsigned char AdmissionFirmwarePowerOn(')
        self.assertLess(power.index('AppleAgxG13CoreTopology('), power.index('AppleAgxTaCoreMaskPacked('))
        self.assertIn('runtime->TaCoreMask &&', power)

    def test_read_back_export_only_with_the_switch(self):
        text = BACKEND.read_text()
        self.assertNotIn('RtlInitUnicodeString(&name, L"Wom1TaCoreMask");', text)   # the switch's own name
        exp = body(text, 'static VOID AdmissionTaCoreMaskExportWindows(')
        self.assertIn('(!runtime->TaCoreMask && !runtime->TaCoreMaskReceipt))\n    return;', exp)
        self.assertIn('RtlInitUnicodeString(&name, L"Wom1TaCoreMaskSent");', exp)
        for k, field in enumerate(('1u', 'TaCoreMaskReceipt', 'TaCoreMaskRefusal', 'TaCoreMaskPacked[0]',
                                   'TaCoreMaskPacked[1]', 'TaCoreMaskSent[0]', 'TaCoreMaskSent[1]', 'TaCoreMaskJobs')):
            self.assertRegex(exp, rf'tacm\[{k}\] = (runtime->)?{re.escape(field)};')
        job = body(text, 'static VOID AdmissionJobTimingExportWindows(')
        self.assertIn('AdmissionTaCoreMaskExportWindows(runtime, key);', job)

class Decode(unittest.TestCase):
    def run_d(self, words, expect=0xfe):
        import io
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_tacm_decode as d
        with tempfile.TemporaryDirectory() as t:
            p = Path(t) / 'r.txt'
            lines = 'Wom1TaCoreMask = 1\n'
            if words is not None:
                lines += 'Wom1TaCoreMaskSent ' + struct.pack('<8I', *words).hex() + '\n'
            p.write_text(lines)
            out = io.StringIO()
            return d.decode(str(p), expect, out)

    def test_verdicts(self):
        self.assertEqual(self.run_d([1, 0x02000000, 0, 0xfe, 0, 0xfe, 0, 1234]), 'APPLIED')
        self.assertEqual(self.run_d([1, 0x02000000, 0, 0xfe, 0, 0xff, 0, 1234]), 'MISMATCH')
        self.assertEqual(self.run_d([1, 0x02000000, 0, 0xff, 0, 0xff, 0, 1234]), 'MISMATCH')   # not the expected mask
        self.assertEqual(self.run_d([1, 0x04000000, 3, 0xfe, 0, 0, 0, 0]), 'REFUSED')
        self.assertEqual(self.run_d(None), 'ABSENT')


class Verdict(unittest.TestCase):
    def v(self, sums, sig='CRCRCRCR', tacm=None, invalid=()):
        import io
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_c4_verdict as cv
        fake = {a: {'signature': sig, 'frames': 500, 'ta': [1.4, 1.4, s / 2, s / 2], 'sum': s, 'r7': s / 2}
                for a, s in sums.items()}
        out = io.StringIO()
        return cv.verdict({a: a for a in sums}, tacm, invalid, out, measure=lambda a: fake[a])

    def test_rules(self):
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.602, 'on1': 0.55, 'on2': 0.552}), 'LEVER')
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.602, 'on1': 0.598, 'on2': 0.605}), 'NO_EFFECT')
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.602, 'on1': 0.65, 'on2': 0.66}), 'REGRESSION')
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.63, 'on1': 0.55, 'on2': 0.55}), 'INVALID')   # spread
        # effect inside 2 x spread -> NO_EFFECT, not LEVER
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.615, 'on1': 0.59, 'on2': 0.59}), 'NO_EFFECT')
        self.assertEqual(self.v({'off1': 0.60, 'off2': 0.602, 'on1': 0.55, 'on2': 0.552}, invalid=['on1']), 'INVALID')

    def test_read_back_required(self):
        with tempfile.TemporaryDirectory() as t:
            ok = Path(t) / 'on.txt'
            ok.write_text('Wom1TaCoreMaskSent ' + struct.pack('<8I', 1, 0x02000000, 0, 0xfe, 0, 0xfe, 0, 9).hex() + '\n')
            off = Path(t) / 'off.txt'
            off.write_text('Wom1GpuPerf 00\n')
            sums = {'off1': 0.60, 'off2': 0.602, 'on1': 0.55, 'on2': 0.552}
            good = {'off1': str(off), 'off2': str(off), 'on1': str(ok), 'on2': str(ok)}
            self.assertEqual(self.v(sums, tacm=good), 'LEVER')
            bad = dict(good, on2=str(off))
            self.assertEqual(self.v(sums, tacm=bad), 'INVALID')


class RealTrace(unittest.TestCase):
    LOG = Path('/Volumes/pwdev/public_windows/.local/experiments/EXP3007-k48/evidence/gate/gm-gm3007p1/gm3007p1-umd.log')

    @unittest.skipUnless(LOG.exists(), 'EXP3007 trace not present')
    def test_standing_trace_gives_r5_r7(self):
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_c4_verdict as cv
        r = cv.arm_ta(str(self.LOG))
        self.assertEqual(r['signature'], 'CRCRCRCR')
        self.assertAlmostEqual(r['ta'][2], 0.191, delta=0.01)
        self.assertAlmostEqual(r['r7'], 0.186, delta=0.01)
        two = cv.arm_ta(str(self.LOG) + ',' + str(self.LOG).replace('3007p1', '3007p2'))
        self.assertAlmostEqual(two['sum'], (r['sum'] + cv.arm_ta(str(self.LOG).replace('3007p1', '3007p2'))['sum']) / 2, places=9)
