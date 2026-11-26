"""JFLOOR reading rule (tools/agx_jfloor_compare.py) and the probe/Metal wiring.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The job-floor run decides whether row 1 (per-job GPU work deficit) is SGX power-on state, firmware job parameters
or neither. The rule was fixed before either run: a common excess that moves across the tun-agx-full pair is SGX,
a structural excess (CDM barrier, render floor, indirect prelude) that does not move is firmware job parameters,
excess below 20 us everywhere is neither, period-only excess is the between-job path. A wrong branch would send the
next experiment to the wrong layer. The probe step, its named-step entry and the Metal twin's output format must
stay aligned with the parser.
"""
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import agx_jfloor_compare as j  # noqa: E402


def lines(spans, periods=None, status='AGX_D3D12_JFLOOR: PASS', bound=()):
    out = []
    for s in j.SHAPES:
        sp = spans[s]
        pe = (periods or {}).get(s, sp + 1.0)
        out.append(f"JFLOOR_SHAPE {s} n 64 period_us {pe:.2f} p10 {pe:.2f} p90 {pe:.2f} span_us {sp:.2f} gap_us 1.00 "
                   f"ta_us -1.00 pre_us -1.00 submit_us 3.00 lost 0{' SUBMIT_BOUND' if s in bound else ''}")
    out.append(status + ' shapes_complete=7/7')
    return '\n'.join(out) + '\n'


APPLE = {'D1': 2.0, 'D2N': 2.0, 'D2B': 3.0, 'R1': 8.0, 'R1B': 8.0, 'EI': 7.0, 'EIB': 7.0}


def write(text):
    f = tempfile.NamedTemporaryFile('w', suffix='.txt', delete=False)
    f.write(text)
    f.close()
    return f.name


class Rule(unittest.TestCase):
    def run_rule(self, ours, pair=None, periods=None):
        o = j.load(write(lines(ours, periods)))[0]
        a = j.load(write(lines(APPLE, status='METAL_JFLOOR: PASS')))[0]
        p = j.load(write(lines(pair)))[0] if pair else None
        return j.classify(o, a, p)[0]

    def test_neither(self):
        self.assertEqual(self.run_rule({k: v + 5 for k, v in APPLE.items()}), 'NEITHER')

    def test_between_jobs(self):
        ours = {k: v + 5 for k, v in APPLE.items()}
        self.assertEqual(self.run_rule(ours, periods={k: v + 100 for k, v in ours.items()}), 'BETWEEN_JOBS')

    def test_firmware_barrier_render_prelude(self):
        barrier = dict(APPLE, D2B=APPLE['D2B'] + 60)
        self.assertEqual(self.run_rule({k: v + 5 for k, v in barrier.items()}), 'FIRMWARE_JOB')
        render = dict(APPLE, R1=APPLE['R1'] + 50, R1B=APPLE['R1B'] + 50, EI=APPLE['EI'] + 50, EIB=APPLE['EIB'] + 50)
        self.assertEqual(self.run_rule(render), 'FIRMWARE_JOB')
        prelude = dict(APPLE, EI=APPLE['EI'] + 40, EIB=APPLE['EIB'] + 40)
        self.assertEqual(self.run_rule(prelude), 'FIRMWARE_JOB')

    def test_sgx_needs_the_pair(self):
        common = {k: v + 60 for k, v in APPLE.items()}
        self.assertEqual(self.run_rule(common), 'COMMON_UNATTRIBUTED')
        self.assertEqual(self.run_rule(common, pair={k: v + 5 for k, v in APPLE.items()}), 'SGX_POWER_ON')
        self.assertEqual(self.run_rule(common, pair=common), 'COMMON_NOT_SGX')

    def test_invalid_and_incomplete(self):
        out = io.StringIO()
        sys_stdout = sys.stdout
        try:
            sys.stdout = out
            rc = j.main([write(lines(APPLE, status='AGX_D3D12_JFLOOR: FAIL')), write(lines(APPLE, status='METAL_JFLOOR: PASS'))])
        finally:
            sys.stdout = sys_stdout
        self.assertEqual(rc, 2)
        self.assertIn('INVALID', out.getvalue())
        partial = j.load(write('\n'.join(l for l in lines(APPLE).splitlines() if not l.startswith('JFLOOR_SHAPE R1 '))))[0]
        apple = j.load(write(lines(APPLE, status='METAL_JFLOOR: PASS')))[0]
        self.assertEqual(j.classify(partial, apple)[0], 'INCOMPLETE')

    def test_submit_bound_period_not_used(self):
        ours = {k: v + 5 for k, v in APPLE.items()}
        o = j.load(write(lines(ours, periods={k: v + 100 for k, v in ours.items()}, bound=j.SHAPES)))[0]
        a = j.load(write(lines(APPLE, status='METAL_JFLOOR: PASS')))[0]
        self.assertEqual(j.classify(o, a)[0], 'NEITHER')


class Wiring(unittest.TestCase):
    def test_probe_step_and_metal_format(self):
        probe = (ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe.c').read_text(errors='replace')
        self.assertIn('#include "agx_d3d12_probe_jfloor.h"', probe)
        self.assertIn('{"JFLOOR", jfloor},', probe)
        self.assertLess(probe.index('static int clk_twin('), probe.index('#include "agx_d3d12_probe_jfloor.h"'))
        h = (ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe_jfloor.h').read_text()
        for name in j.SHAPES:
            self.assertIn(f'"{name}"', h)
        self.assertIn('AGX_D3D12_JFLOOR: %s', h)
        metal = (ROOT / 'tools/macos/jfloor_metal.m').read_text()
        self.assertIn('METAL_JFLOOR: %s', metal)
        # both print the same JFLOOR_SHAPE field order the parser expects
        fmt = 'JFLOOR_SHAPE %s n %u period_us %.2f p10 %.2f p90 %.2f span_us %.2f gap_us %.2f'
        self.assertIn(fmt, h)
        self.assertIn(fmt, metal)
        self.assertIn('submit_us %.2f lost %u%s', h)
        self.assertIn('submit_us %.2f lost %u%s', metal)
        self.assertIn('#define JFLOOR_N 64u', h)
        self.assertIn('const unsigned N = quick ? 8u : 64u;', metal)


if __name__ == '__main__':
    unittest.main()
