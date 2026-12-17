"""PWR11 zone controller predicates (architect 2026-11-27): tools/smc_receipt_decode.py --zone-gate.

Replay of the EXP2995 TZCP log (TZ1003: _PSV 3832, _TC1 1, _TC2 1, _TSP 10, MTL 50) shows what the
new criterion says about that run. EXP2995's recorded verdict (predicate 6 FAIL) is not relabelled;
this is the criterion for runs after it. Synthetic logs check each FAIL path."""
import contextlib
import datetime
import importlib.util
import io
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("smc_dec", ROOT / "tools/smc_receipt_decode.py")
dec = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dec)
FIX = ROOT / "tests/fixtures/exp2995_tzcp_typeperf.csv"
BLOCKS = [("gm1", "gm", "06:01:42", "06:04:48"), ("gm2", "gm", "06:04:59", "06:08:04"),
          ("gm3", "gm", "06:08:15", "06:11:19"), ("all8", "cpu", "06:26:34", "06:36:41"),
          ("p4", "cpu", "06:51:53", "07:01:56")]
PSV = 3832


def run(blocks, path=FIX):
    argv = ["x", "--zone-gate", str(path), "--zone", "TZCP", "--psv", str(PSV), "--tc1", "1", "--tc2", "1",
            "--mtl", "50", "--utc-offset-min", "60"]
    for b in blocks:
        argv += ["--block", *b]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = dec.main(argv)
    return rc, out.getvalue()


class Exp2995Replay(unittest.TestCase):
    def test_blocks(self):
        rc, out = run(BLOCKS)
        lines = {l.split()[1]: l for l in out.splitlines() if l.startswith("ZONE_GATE ")}
        self.assertEqual(rc, 0, out)
        for name in ("gm1", "gm2", "gm3", "all8", "p4"):
            self.assertIn(f"ZONE_GATE {name} PASS", lines[name], out)
        # CPU blocks: law conformance judged on nearly every engaged sample, all within 3 points
        self.assertIn("ZONE_BLOCK all8 kind=cpu zone=TZCP samples=448 engaged=194 conform=100.0% judged=188", out)
        self.assertIn("ZONE_BLOCK p4 kind=cpu zone=TZCP samples=603 engaged=259 conform=100.0% judged=247", out)
        self.assertIn("reentries=1 G=0.277K/% last300_engaged_mean=109.94C", out)
        self.assertIn("reentries=1 G=0.246K/% last300_engaged_mean=110.06C", out)
        # GM: re-entries reported with the GPU statement; conformance not observable at 1 s
        self.assertIn("ZONE_NOTE gm3 re-entries 9 (reported, not gated): TZCP cannot control GPU-origin heat", out)
        self.assertIn("ZONE_NOTE gm3 (a) not observable from a 1 s logger: 9 of 80", out)
        self.assertIn("max_step=16 step_bound=20.0", out)  # the FULL3 06:10:10-12 steps stay inside (b)

    def test_bad_block_time_is_a_usage_fail(self):
        rc, out = run([("all8", "cpu", "1795768000", "1795768600")])
        self.assertEqual(rc, 1)
        self.assertIn("expected NAME cpu|gm HH:MM:SS HH:MM:SS", out)

    def test_lag1_only_would_fail(self):
        # without the phase tolerance the same law fits all8 on 77.3 % only: why (a) accepts either phase
        _, out = run([BLOCKS[3]])
        self.assertIn("lag1_only_all=77.3%", out)


def synth(tmp, temps, limits):
    t0 = datetime.datetime(2026, 11, 27, 8, 0, 0)
    lines = ['"(PDH-CSV 4.0)","\\\\HOST\\Thermal Zone Information(\\_SB.TZCP)\\High Precision Temperature",'
             '"\\\\HOST\\Thermal Zone Information(\\_SB.TZCP)\\% Passive Limit"']
    for i, (t, p) in enumerate(zip(temps, limits)):
        ts = (t0 + datetime.timedelta(seconds=i)).strftime("%m/%d/%Y %H:%M:%S.000")
        lines.append(f'"{ts}","{int(round(t * 10))}","{p}"')
    path = pathlib.Path(tmp) / "tp.csv"
    path.write_text("\n".join(lines) + "\n")
    return path


def law_series(temps, tt=383.2, mtl=50):
    """Limits a conforming zone would log (lag 1)."""
    p = [100, 100]
    for n in range(2, len(temps)):
        a, b, prev = temps[n - 1], temps[n - 2], p[-1]
        if a > tt or prev < 100:
            p.append(int(round(max(mtl, min(100, prev - (a - b) - (a - tt))))))
        else:
            p.append(100)
    return p


class Synthetic(unittest.TestCase):
    def setUp(self):
        import tempfile
        self.tmp = tempfile.mkdtemp()

    def blk(self, kind="cpu", n=400):
        end = (datetime.datetime(2026, 11, 27, 7, 0, 0) + datetime.timedelta(seconds=n - 1)).strftime("%H:%M:%S")
        return [("s", kind, "07:00:00", end)]  # local 08:00 = UTC 07:00 with offset 60

    def test_regulated_passes(self):
        # a step that pulls the limit down, then a +-0.3 K ripple around _PSV: integral holds it < 100
        temps = [386.0] * 8 + [383.2 + (0.3 if i % 4 < 2 else -0.3) for i in range(392)]
        rc, out = run(self.blk(), synth(self.tmp, temps, law_series(temps)))
        self.assertEqual(rc, 0, out)

    def test_nonconforming_limit_fails_a(self):
        temps = [386.0] * 8 + [383.2 + (0.3 if i % 4 < 2 else -0.3) for i in range(392)]
        lim = [max(50, x - 10) if i % 3 == 0 else x for i, x in enumerate(law_series(temps))]
        rc, out = run(self.blk(), synth(self.tmp, temps, lim))
        self.assertEqual(rc, 1)
        self.assertIn("(a) law conformance", out)

    def test_offset_fails_c(self):
        temps = [385.5 + (0.3 if i % 2 else -0.3) for i in range(400)]
        lim = [90] * 400  # held, not integrating: mean 2.3 K above _PSV
        rc, out = run(self.blk(), synth(self.tmp, temps, lim))
        self.assertEqual(rc, 1)
        self.assertIn("(c) last-300 s engaged mean", out)

    def test_reentries_fail_c_on_cpu_only(self):
        temps, lim = [], []
        for i in range(400):
            hot = i % 5 in (0, 1)
            temps.append(384.5 if hot else 382.5)
            lim.append(95 if i % 5 in (1, 2, 3) else 100)
        rc, out = run(self.blk(), synth(self.tmp, temps, lim))
        self.assertIn("(c) re-entries", out)
        rc, out = run(self.blk("gm"), synth(self.tmp, temps, lim))
        self.assertNotIn("(c) re-entries", out)
        self.assertIn("TZCP cannot control GPU-origin heat", out)


TT = PSV / 10.0
T0 = datetime.datetime(2026, 11, 27, 7, 0, 0)


def zone_law(tz, p, tc1=1.0, tc2=1.0, prop=True, freeze=False, lag=1):
    """One zone evaluation on the zone's own reads tz (the law uses the read `lag` back)."""
    a, b, prev = tz[-lag], tz[-lag - 1], p[-1]
    if not (a > TT or prev < 100):
        return 100
    if freeze and prev < 100:
        return prev
    dp = (tc1 * (a - b) if prop else 0.0) + tc2 * (a - TT)
    return int(round(max(50, min(100, prev - dp))))


def closed_loop(ctl, seed, slip=0.25, n=600):
    """Synthetic CPU block: first-order plant toward 390 K - 0.6 K per % of throttle, 0.7 K noise
    (EXP2995 CPU ripple). The 1 s logger row i shows limit p[i] and the zone's read t[i]; with
    probability `slip` the logger samples after the next read (t[i+1]: the lag-0 phase)."""
    import random
    rnd = random.Random(seed)
    t, p = [380.0] * 4, [100] * 4
    for _ in range(4, n):
        tss = 390.0 - 0.6 * (100 - p[-1])
        t.append(round(t[-1] + 0.3 * (tss - t[-1]) + rnd.gauss(0, 0.7), 1))
        p.append(ctl(t, p))
    tl = [t[i + 1] if i + 1 < n and rnd.random() < slip else t[i] for i in range(n)]
    return [(T0 + datetime.timedelta(seconds=i), tl[i], p[i]) for i in range(n)]


class NegativeControls(unittest.TestCase):
    """Architect 2026-11-27: with the phase and observability tolerances on, a controller that
    violates the declared law (TC1 = TC2 = 1) must FAIL. Several seeds per case."""
    SEEDS = (1, 2, 3, 4, 5)

    def verdict(self, ctl, seed):
        r, f, _ = dec.zone_eval(closed_loop(ctl, seed), PSV, 1, 1, 50, "cpu")
        return r, f

    def test_correct_law_passes(self):
        for seed in self.SEEDS:
            r, f = self.verdict(lambda t, p: zone_law(t, p), seed)
            self.assertEqual(f, [], (seed, r))
            self.assertFalse(r["inconclusive"], (seed, r))

    def test_i_no_proportional_term_fails(self):
        for seed in self.SEEDS:
            r, f = self.verdict(lambda t, p: zone_law(t, p, prop=False), seed)
            self.assertTrue(any("(a) model check" in x for x in f), (seed, r, f))

    def test_ii_lag_3_fails(self):
        for seed in self.SEEDS:
            r, f = self.verdict(lambda t, p: zone_law(t, p, lag=3), seed)
            self.assertTrue(f, (seed, r))

    def test_iii_frozen_while_hot_fails(self):
        for seed in self.SEEDS:
            r, f = self.verdict(lambda t, p: zone_law(t, p, freeze=True), seed)
            self.assertTrue(f, (seed, r))
        # the frozen limit holds while the temperature rises 5 K over the trip
        ramp = [TT - 1.0 + 0.5 * i for i in range(14)] + [TT + 5.5] * 386
        lim = [100, 100] + [100 if x <= TT else 95 for x in ramp[1:-1]]
        s = [(T0 + datetime.timedelta(seconds=i), ramp[i], lim[i]) for i in range(400)]
        r, f, _ = dec.zone_eval(s, PSV, 1, 1, 50, "cpu")
        self.assertTrue(any(x.startswith("(a)") for x in f), (r, f))

    def test_iv_gains_2_2_fails(self):
        for seed in self.SEEDS:
            r, f = self.verdict(lambda t, p: zone_law(t, p, 2.0, 2.0), seed)
            self.assertTrue(f, (seed, r))


class Inconclusive(unittest.TestCase):
    def test_cpu_block_mostly_unobservable(self):
        # the law obeyed, but T swings 4 K between logger rows: (a) cannot be evaluated
        temps = [386.0] * 8 + [TT + (2.0 if i % 2 else -2.0) for i in range(392)]
        s = [(T0 + datetime.timedelta(seconds=i), temps[i], 0) for i in range(400)]
        p = [100, 100]
        for n in range(2, 400):
            a, b, prev = temps[n - 1], temps[n - 2], p[-1]
            p.append(int(round(max(50, min(100, prev - (a - b) - (a - TT))))) if (a > TT or prev < 100) else 100)
        s = [(x[0], x[1], p[i]) for i, x in enumerate(s)]
        r, f, _ = dec.zone_eval(s, PSV, 1, 1, 50, "cpu")
        self.assertTrue(r["inconclusive"] and "instrument" in r["inconclusive"][0], r)
        self.assertLess(r["judged_share"], 0.8)


if __name__ == "__main__":
    unittest.main()
