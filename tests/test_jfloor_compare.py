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


def lines(spans, periods=None, status='AGX_D3D12_JFLOOR: PASS', bound=(), ladder=None):
    out = []
    for s in j.SHAPES:
        sp = spans[s]
        pe = (periods or {}).get(s, sp + 1.0)
        out.append(f"JFLOOR_SHAPE {s} n 64 period_us {pe:.2f} p10 {pe:.2f} p90 {pe:.2f} span_us {sp:.2f} gap_us 1.00 "
                   f"ta_us -1.00 pre_us -1.00 submit_us 3.00 lost 0{' SUBMIT_BOUND' if s in bound else ''}")
    if ladder is not None:
        a, rungs, r2 = ladder
        for k, m in zip(j.LADDER_SHAPES, (1, 2, 4, 8)):
            pe = a + 250.0 * m
            out.append(f"JFLOOR_SHAPE {k} n 64 period_us {pe:.2f} p10 {pe:.2f} p90 {pe:.2f} span_us {pe:.2f} gap_us -1.00 "
                       f"ta_us -1.00 pre_us -1.00 submit_us 3.00 lost 0")
        out.append(f"JFLOOR_LADDER rungs {rungs} intercept_us {a:.2f} slope_us_per_kinst 250.000 r2 {r2:.4f} "
                   f"r1_period_us 10.00")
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


class Ladder(unittest.TestCase):
    """v2: the render floor comes from the ladder intercepts when both sides carry a valid ladder (the D3D12 render
    Start stamp is stale, so the R1 span is not a render floor)."""
    def classify(self, ours_ladder, apple_ladder, ours=None, periods=None):
        o = j.load(write(lines(ours or {k: v + 5 for k, v in APPLE.items()}, periods, ladder=ours_ladder)))[0]
        a = j.load(write(lines(APPLE, status='METAL_JFLOOR: PASS', ladder=apple_ladder)))[0]
        return j.classify(o, a)

    def test_ladder_floor_excess_is_firmware_job(self):
        v, d = self.classify((60.0, 4, 1.0), (8.0, 4, 1.0))
        self.assertEqual(v, 'FIRMWARE_JOB')
        self.assertAlmostEqual(d['render_floor_excess'], 52.0)

    def test_ladder_overrides_stale_r1_span(self):
        # stale render Start: span reads as a large excess while the burst period is at Apple's (+ 1 us)
        stale = dict({k: v + 5 for k, v in APPLE.items()}, R1=APPLE['R1'] + 300, R1B=APPLE['R1B'] + 300)
        periods = {k: v + 1.0 for k, v in APPLE.items()}
        self.assertEqual(self.classify((10.0, 4, 1.0), (8.0, 4, 1.0), ours=stale, periods=periods)[0], 'NEITHER')
        # without a ladder the same stale span is read as a render floor (the v1 rule)
        o = j.load(write(lines(stale, periods)))[0]
        a = j.load(write(lines(APPLE, status='METAL_JFLOOR: PASS')))[0]
        self.assertEqual(j.classify(o, a)[0], 'FIRMWARE_JOB')

    def test_invalid_ladder_falls_back(self):
        v, d = self.classify((60.0, 1, 1.0), (8.0, 4, 1.0))
        self.assertTrue(d.get('ladder_invalid'))
        self.assertNotIn('render_floor_excess', d)
        self.assertEqual(self.classify((60.0, 4, 0.90), (8.0, 4, 1.0))[1].get('ladder_invalid'), True)


class Sweep(unittest.TestCase):
    """v2.2: per-group launch cost difference x GM group count; thresholds fixed before the run."""
    def verdict(self, ours_ns, apple_ns, r2=0.99, points=4):
        o = {'_sweep': {'points': points, 'per_group_ns': ours_ns, 'intercept': 5.0, 'r2': r2}}
        a = {'_sweep': {'points': 4, 'per_group_ns': apple_ns, 'intercept': 5.0, 'r2': 0.99}}
        return j.sweep_verdict(o, a)

    def test_thresholds(self):
        self.assertEqual(self.verdict(12.0, 2.0)[0], 'LAUNCH_FORM_OWNS')     # 10 ns x 57000 = 0.57 ms
        self.assertEqual(self.verdict(3.0, 2.0)[0], 'LAUNCH_FORM_NOT')       # 0.057 ms
        self.assertEqual(self.verdict(6.0, 2.0)[0], 'LAUNCH_FORM_PART')      # 0.228 ms
        self.assertEqual(self.verdict(12.0, 2.0, r2=0.8)[0], 'SWEEP_INVALID')
        self.assertEqual(self.verdict(12.0, 2.0, points=2)[0], 'SWEEP_INVALID')

    def test_parse(self):
        p = write("JFLOOR_SWEEP points 4 per_group_ns 1.341 intercept_us 4.80 r2 0.9960 threads 1048576\n"
                  "AGX_D3D12_JFLOOR: PASS shapes_complete=15/15\n")
        d = j.load(p)[0]
        self.assertAlmostEqual(d['_sweep']['per_group_ns'], 1.341)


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
        # v2: GPU-gated burst and the render ladder on both sides, same instance counts and fit rule
        self.assertIn('ID3D12CommandQueue_Wait(queue, gate, ++gate_value)', h)
        self.assertIn('ID3D12Fence_Signal(gate, gate_value)', h)
        self.assertLess(h.index('ID3D12CommandQueue_Wait(queue, gate'), h.index('ID3D12Fence_Signal(gate, gate_value)'))
        for k in j.LADDER_SHAPES:
            self.assertIn(f'"{k}"', h)
            self.assertIn(f'"{k}"', metal)
        self.assertIn('{1024u, 2048u, 4096u, 8192u}', h)
        self.assertIn('{1024u, 2048u, 4096u, 8192u}', metal)
        lad = 'JFLOOR_LADDER rungs %u intercept_us %.2f slope_us_per_kinst %.3f r2 %.4f r1_period_us %.2f'
        self.assertIn(lad, h)
        self.assertIn(lad, metal)
        self.assertIn('y <= 2.0 * r1_period', h)
        self.assertIn('y <= 2.0 * r1_period', metal)
        # v2.1: the filler prefix is sized per shape from a measured submit pass (EXP2982: v2 GATE_LATE on every shape)
        self.assertIn('#define JFLOOR_GATE_FILLERS_MAX 96u', h)
        self.assertIn('const double want = 1.5 * pass_us / filler_us + 2.0;', h)
        self.assertIn('for (UINT j = 0; j < fillers && SUCCEEDED(hr); ++j)', h)
        self.assertLess(h.index('pass_us = 1e6'), h.index('hr = q3_completions(device, 0, rec);'))
        # v2.3: the sizing pass sits behind its own gate value (EXP2989: gated submits are 1.5-4.4x slower)
        sz = h[h.index('v2.3 (EXP2989'):h.index('pass_us = 1e6')]
        self.assertIn('ID3D12CommandQueue_Wait(queue, gate, ++gate_value)', sz)
        # v2.2 group sweep on both sides: whole SIMD groups, same thread count, same fit line
        for k in j.SWEEP_SHAPES:
            self.assertIn(f'"{k}"', h)
            self.assertIn(f'"{k}"', metal)
        self.assertIn('{1024u, 256u, 64u, 32u}', h)
        self.assertIn('{1024u, 256u, 64u, 32u}', metal)
        self.assertIn('#define JFLOOR_SWEEP_THREADS 1048576u', h)
        self.assertIn('#define SWEEP_THREADS 1048576u', metal)
        sw = 'JFLOOR_SWEEP points %u per_group_ns %.3f intercept_us %.2f r2 %.4f threads %u'
        self.assertIn(sw, h)
        self.assertIn(sw, metal)
        self.assertIn('const unsigned N = quick ? 8u : 64u;', metal)


if __name__ == '__main__':
    unittest.main()
