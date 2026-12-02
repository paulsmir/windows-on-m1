"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The K48 timing verdict is fixed before the run: the k48 job is the first job submitted after the k48 split replay and
at or before the next split replay (not a neighbour job); code_share = D / gap with CODE_OWNS >= 0.7, NOT_CODE <= 0.3,
MIXED between; INVALID on a CI wider than 0.02 ms, off-arm drift > 0.02 ms, or fewer than 500 k48 jobs in an arm.
"""
import io
import pathlib
import random
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_k48_timing as t  # noqa: E402

K48, NXT, C, R = 0x97efffb3, 0xb1db88bf, 2, 1


class Jobs(unittest.TestCase):
    def test_job_between_the_splits(self):
        # frame: job A (before k48), split replay k48 at 100, job K submitted 150, split replay next at 200, job N at 250
        jobs = [dict(sub=90, cmp=95, kind=C, exact=0.5), dict(sub=150, cmp=180, kind=C, exact=0.87),
                dict(sub=250, cmp=260, kind=C, exact=0.3), dict(sub=160, cmp=170, kind=R, exact=None)]
        replays = [(100, K48), (200, NXT)]
        self.assertEqual(t.k48_times(jobs, replays, K48, C), [(180, 0.87)])

    def test_no_job_before_the_next_split(self):
        jobs = [dict(sub=250, cmp=260, kind=C, exact=0.3)]
        self.assertEqual(t.k48_times(jobs, [(100, K48), (200, NXT)], K48, C), [])

    def test_window(self):
        jobs = [dict(sub=150, cmp=180, kind=C, exact=0.87)]
        self.assertEqual(t.k48_times(jobs, [(100, K48), (200, NXT)], K48, C, 200, 300), [])


class UmdClockMapping(unittest.TestCase):
    """K48 audit 2026-11-27 (real EXP2310 b / EXP2315 c1 traces, 81791 / 76547 jobs VA-matched): the completion
    record's submit QPC is the KMD DdiSubmitCommandVirtual time, 7-20 ms (p50 12.3 ms) after the UMD submit returns,
    so it cannot be compared with the UMD-clock split replay QPC. The k48 job is the one UMD submit between the k48
    replay and the next split replay (measure-umd-submit, aligned with the completions by order and command VA).
    On the real traces with the replay receipts placed where the driver writes them, the first version picked other
    jobs (n 1743, median 0.7038 ms) and this one exactly the k48 job (n 2362, median 0.7392 ms)."""
    LAG = 12000   # KMD submit 12 ms after the UMD return (ticks of 1 us)

    def frame(self):
        # UMD: job A submitted [0, 10] by the k48 split (replay at 15); job K (k48) submitted [100, 110] by the next
        # split (replay at 115); job N [200, 210]. KMD submit QPCs lag by LAG.
        jobs = [dict(seq=1, va=0xa, sub=10 + self.LAG, cmp=20 + self.LAG, kind=C, exact=0.5),
                dict(seq=2, va=0xb, sub=110 + self.LAG, cmp=130 + self.LAG, kind=C, exact=0.87),
                dict(seq=3, va=0xc, sub=210 + self.LAG, cmp=230 + self.LAG, kind=C, exact=0.3)]
        subs = [(0xa, 0, 10), (0xb, 100, 110), (0xc, 200, 210)]
        return jobs, subs, [(15, K48), (115, NXT)]

    def test_k48_is_the_submit_between_the_replays(self):
        jobs, subs, rep = self.frame()
        self.assertEqual(t.align(jobs, subs), 1.0)
        self.assertEqual(t.k48_times_umd(jobs, subs, rep, K48, C), [(130 + self.LAG, 0.87)])

    def test_first_version_misses_it_with_the_kmd_lag(self):
        jobs, subs, rep = self.frame()
        self.assertEqual(t.k48_times(jobs, rep, K48, C), [])     # RED form: KMD submits all lie after both replays

    def test_two_submits_between_the_replays_are_refused(self):
        jobs, subs, rep = self.frame()
        self.assertEqual(t.k48_times_umd(jobs, subs, [(15, K48), (215, NXT)], K48, C), [])

    def test_misaligned_streams_report_low_share(self):
        jobs, subs, _ = self.frame()
        self.assertLess(t.align(jobs, subs[1:] + [(0xd, 300, 310)]), 0.99)

    def test_unusable_log_is_invalid_not_a_traceback(self):
        import contextlib
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = t.main(["--off", "/nonexistent/a", "/nonexistent/b", "--on", "/nonexistent/c", "/nonexistent/d"])
        self.assertEqual(rc, 1)
        self.assertIn("K48_TIMING_VERDICT INVALID (arm log unusable", buf.getvalue())


def arm(center, n=800, sd=0.01, seed=1):
    r = random.Random(seed)
    return [r.gauss(center, sd) for _ in range(n)]


class Verdict(unittest.TestCase):
    def v(self, *a, **k):
        return t.verdict(*a, out=io.StringIO(), n_boot=400, **k)

    def test_code_owns(self):
        self.assertEqual(self.v(arm(0.87), arm(0.87, seed=2), arm(0.68, seed=3), arm(0.68, seed=4))[0], "CODE_OWNS")

    def test_not_code_and_mixed(self):
        self.assertEqual(self.v(arm(0.87), arm(0.87, seed=2), arm(0.85, seed=3), arm(0.85, seed=4))[0], "NOT_CODE")
        self.assertEqual(self.v(arm(0.87), arm(0.87, seed=2), arm(0.77, seed=3), arm(0.77, seed=4))[0], "MIXED")

    def test_invalid(self):
        self.assertEqual(self.v(arm(0.87), arm(0.92, seed=2), arm(0.68, seed=3), arm(0.68, seed=4))[0], "INVALID")
        self.assertEqual(self.v(arm(0.87, n=100), arm(0.87, seed=2), arm(0.68, seed=3), arm(0.68, seed=4))[0], "INVALID")
        wide = [arm(0.87, sd=0.3, seed=s) for s in range(4)]
        self.assertEqual(self.v(*wide)[0], "INVALID")


class MutationSeries(unittest.TestCase):
    """Architect 2026-11-27: each mutation of Apple's binary is priced against the pooled off arms; OWNS >= 0.05 ms,
    CONTRIBUTES 0.02-0.05, NONE below; residual rule M1+M2+M3 < 0.6 x 0.189; M_all interaction; M4a/M4b iterations."""
    def v(self, off, var):
        return t.verdict_arms(off, var, 0.189, out=io.StringIO(), n_boot=300)

    def test_classes_and_sum(self):
        off = [arm(0.541, seed=1), arm(0.541, seed=2)]
        r = self.v(off, {"M1": arm(0.546, seed=3), "M2": arm(0.571, seed=4), "M3": arm(0.611, seed=5),
                         "M_all": arm(0.651, seed=6), "M4a": arm(0.600, seed=7), "M4b": arm(0.551, seed=8)})
        self.assertEqual(r["M1"][0], "NONE")
        self.assertEqual(r["M2"][0], "CONTRIBUTES")
        self.assertEqual(r["M3"][0], "OWNS")
        out = io.StringIO()
        t.verdict_arms(off, {"M1": arm(0.546, seed=3), "M2": arm(0.571, seed=4), "M3": arm(0.631, seed=5),
                             "M4a": arm(0.600, seed=7), "M4b": arm(0.551, seed=8)}, 0.189, out=out, n_boot=300)
        self.assertIn("-> EXPLAINED", out.getvalue())
        self.assertRegex(out.getvalue(), r"K48_MUT_ITER M4a/M4b = [56]\.\d\d")

    def test_iteration_proxy_undefined_inside_noise(self):
        """EXP3023: M4a 0.0009 and M4b -0.0006 (CIs include 0) printed K48_MUT_ITER M4a/M4b = -1.35."""
        off = [arm(0.5416, seed=1), arm(0.5418, seed=2)]
        out = io.StringIO()
        t.verdict_arms(off, {"M4a": arm(0.5426, seed=7), "M4b": arm(0.5410, seed=8)}, 0.189, out=out, n_boot=300)
        self.assertIn("K48_MUT_ITER undefined", out.getvalue())

    def test_residual_and_invalid(self):
        off = [arm(0.541, seed=1), arm(0.541, seed=2)]
        out = io.StringIO()
        t.verdict_arms(off, {"M1": arm(0.546, seed=3), "M2": arm(0.546, seed=4), "M3": arm(0.546, seed=5)}, 0.189,
                       out=out, n_boot=300)
        self.assertIn("RESIDUAL", out.getvalue())
        r = self.v([arm(0.541, seed=1), arm(0.571, seed=2)], {"M1": arm(0.55, seed=3)})
        self.assertEqual(r["M1"][0], "INVALID")
        r = self.v(off, {"M1": arm(0.55, n=100, seed=3)})
        self.assertEqual(r["M1"][0], "INVALID")


import struct  # noqa: E402
import tempfile  # noqa: E402


class InstrumentArmRefused(unittest.TestCase):
    """MT0: an arm whose shader-replace receipt (code_size, FNV-1a of the code) is an instrument blob's is never a D
    input, in the on/off, per-launch and variant-series modes; the built-in fingerprints are those of the MT0 blobs and
    blob_receipt() computes the loader's fingerprint from an AGXR file (the transplant receipt of EXP3048,
    0x1ce0 / a37fc72b, checks the hash)."""

    def log(self, size, fnv):
        d = pathlib.Path(tempfile.mkdtemp())
        p = d / "arm-umd.log"
        p.write_text("measure-d3d12-shader-replace hr=0x00000000 pid=1 tid=1 session=1 qpc=5 97ae4b02 7aa43c6c 00000001 "
                     f"{size:08x} {fnv:08x} 00000092\n")
        return str(p)

    def run_main(self, argv):
        buf, old = io.StringIO(), sys.stdout
        sys.stdout = buf
        try:
            rc = t.main(argv)
        finally:
            sys.stdout = old
        return rc, buf.getvalue()

    def test_compressed_arm_log_reads_like_the_plain_one(self):
        """Old kits' UMD logs are gzip-compressed by the bench (PATH.gz): receipts and the instrument refusal must not change."""
        import gzip
        plain = self.log(0x1CF8, 0x72FA5673)
        packed = plain.replace("arm-umd.log", "packed-umd.log")
        with open(plain, "rb") as src, gzip.open(packed + ".gz", "wb") as dst:
            dst.write(src.read())
        self.assertEqual(t.replace_receipts(packed), t.replace_receipts(plain))
        self.assertEqual(t.replace_receipts(packed + ".gz"), t.replace_receipts(plain))
        rc, out = self.run_main(["--off", plain, plain, "--variant", f"MT0={packed}"])
        self.assertEqual(rc, 3, out)
        with self.assertRaises(FileNotFoundError):
            t.replace_receipts(plain + ".absent")

    def test_every_mode_refuses_the_instrument_arm(self):
        plain, instr = self.log(0x1CE0, 0xA37FC72B), self.log(0x1CF8, 0x72FA5673)
        for argv in (["--off", plain, plain, "--on", instr, plain],
                     ["--off", plain, plain, "--on", plain, instr, "--per-launch"],
                     ["--off", plain, plain, "--variant", f"MT0={instr}"],
                     ["--off", instr, plain, "--on", plain, plain]):
            rc, out = self.run_main(argv)
            self.assertEqual(rc, 3, out)
            self.assertIn("K48_TIMING_REFUSED INSTRUMENT_ARM MT0 traversal", out)
        rc, out = self.run_main(["--off", plain, plain, "--on", self.log(0x15AC, 0x75FB46C6), plain])
        self.assertIn("MT0-k48", out)

    def test_plain_transplant_is_not_refused(self):
        plain = self.log(0x1CE0, 0xA37FC72B)
        rc, out = self.run_main(["--off", plain, plain, "--on", plain, plain])
        self.assertNotIn("REFUSED", out)

    def test_declared_blob_fingerprint(self):
        d = pathlib.Path(tempfile.mkdtemp())
        code = bytes(range(64))
        blob = struct.pack("<4sIIIIIII", b"AGXR", 1, 0, 0, 8, 8, 2, len(code)) + code
        (d / "x.agxr").write_bytes(blob)
        n, h = t.blob_receipt(str(d / "x.agxr"))
        self.assertEqual(n, 64)
        rc, out = self.run_main(["--off", self.log(1, 2), self.log(1, 2), "--on", self.log(n, h), self.log(1, 2),
                                 "--instrument-blob", str(d / "x.agxr")])
        self.assertEqual(rc, 3, out)
        self.assertIn("declared instrument blob", out)


class MtSeries(unittest.TestCase):
    """MT1..MT4 per-launch variant series (architect 2026-12-02): ratio = variant / Apple base per class with a bootstrap
    CI, read against the registered load-count and depth ratios: LOAD_COUNT / DEPTH when the CI holds exactly one of
    them, TIED both, MIXED between and neither, NEITHER outside; a class without its registration, with < 500 jobs or an
    overflow is INVALID."""

    @staticmethod
    def arm(center, n=800, pos=2, sd=0.001, seed=1, overflow=0):
        import collections as c
        rng = random.Random(seed)
        return {"times": {pos: [center + rng.gauss(0, sd) for _ in range(n)]}, "seen": c.Counter({pos: n}),
                "observed": c.Counter({pos: n}), "overflow": c.Counter({pos: overflow})}

    def run_series(self, centers, prices, **k):
        base = [self.arm(1.0, seed=1), self.arm(1.0, seed=2)]
        var = {name: self.arm(c, seed=3 + i, **k) for i, (name, c) in enumerate(centers.items())}
        buf = io.StringIO()
        return t.verdict_per_launch_series(base, var, prices, out=buf), buf.getvalue()

    def test_readings(self):
        reg = {"2": {"load": 1.2222, "depth": 1.0}}
        res, out = self.run_series({"MT1a": 1.2222, "MT1b": 1.0, "MT1c": 1.11, "MT1d": 1.5},
                                   {k: reg for k in ("MT1a", "MT1b", "MT1c", "MT1d")})
        self.assertEqual({k: v[2] for k, v in res.items()},
                         {"MT1a": "LOAD_COUNT", "MT1b": "DEPTH", "MT1c": "MIXED", "MT1d": "NEITHER"}, out)
        self.assertIn("registered load 1.2222 depth 1.0000 -> LOAD_COUNT", out)

    def test_tied_when_the_predictions_are_inside_one_ci(self):
        _, out = self.run_series({"MTx": 1.0}, {"MTx": {"2": {"load": 2.0, "depth": 3.0}}})
        r = float(out.split(" ratio ")[1].split()[0])          # the measured ratio; both predictions within 1e-6 of it
        res, out = self.run_series({"MTx": 1.0}, {"MTx": {"2": {"load": r * (1 + 1e-6), "depth": r * (1 - 1e-6)}}})
        self.assertEqual(res["MTx"][2], "TIED", out)

    def test_invalid_cases(self):
        res, out = self.run_series({"MT2": 1.1}, {"MT2": {"2": {"load": 1.0, "depth": 1.1}}}, n=100)
        self.assertEqual(res["MT2"][2], "INVALID")
        self.assertIn("n 100 < 500", out)
        res, out = self.run_series({"MT2": 1.1}, {"MT2": {"2": {"load": 1.0, "depth": 1.1}}}, overflow=3)
        self.assertEqual(res["MT2"][2], "INVALID")
        res, out = self.run_series({"MT3": 1.1}, {})
        self.assertEqual(res["MT3"], {})
        self.assertIn("MT3 INVALID (no registered prices)", out)

    def test_reading_rule_edges(self):
        self.assertEqual(t.mt_reading((1.0, 1.1), 1.2, 0.9), "MIXED")
        self.assertEqual(t.mt_reading((1.3, 1.4), 1.2, 0.9), "NEITHER")
        self.assertEqual(t.mt_reading((0.8, 1.25), 1.2, 0.9), "TIED")
        self.assertEqual(t.mt_reading((1.15, 1.25), 1.2, 0.9), "LOAD_COUNT")
        self.assertEqual(t.mt_reading((0.85, 0.95), 1.2, 0.9), "DEPTH")

    def test_cli_needs_prices(self):
        with self.assertRaises(SystemExit):
            t.main(["--per-launch", "--off", "a", "b", "--variant", "MT1=c"])


if __name__ == "__main__":
    unittest.main()
