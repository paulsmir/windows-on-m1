"""b17_verdict.py: preregistered B17 rule and B18 per-thread classes (PWR11, 2026-11-27)."""
import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools", "b17_cpubench"))
import b17_verdict  # noqa: E402

HDR = "cluster,block,thread,proc_mask,thread_mask,work,wall_s,user_s,kernel_s,cycles,rate,fpre_mhz,cpu_hist,error\n"
FIX = os.path.join(os.path.dirname(__file__), "fixtures", "b17_x64_smoke.csv")


def row(cl, blk, t, rate, fpre, user=60.0, kern=0.0, cpu=None):
    cpu = 4 + t if cpu is None else cpu
    return "%s,%s,%d,0xf0,0xf0,1,60.000,%.3f,%.3f,0,%.1f,%.1f,%d:100,0\n" % (cl, blk, t, user, kern, rate, fpre, cpu)


def make(rates, f=2988.0, fpre=None, extra=""):
    """rates: {block: [r0..r3]}; F block rows carry the clock."""
    s = "# b17bench 1 synthetic\n" + HDR
    for t in range(4):
        s += row("P", "F", t, f if not isinstance(f, list) else f[t], 0.0)
    for blk in ("C8", "C64", "I8", "I64"):
        for t, r in enumerate(rates[blk]):
            s += row("P", blk, t, r, (fpre or {}).get(blk, f if not isinstance(f, list) else f[0]))
    return s + extra


def run(text, *args):
    d = tempfile.mkdtemp()
    p = os.path.join(d, "b17.csv")
    with open(p, "w") as fh:
        fh.write(text)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = b17_verdict.main([p] + list(args))
    return rc, buf.getvalue()


BASE = {"C8": [1940] * 4, "C64": [1960] * 4, "I8": [1700] * 4, "I64": [1710] * 4}


class Rule(unittest.TestCase):
    def test_pending_imac_when_clock_full_memory_flat_library_not_slower(self):
        rc, out = run(make(BASE))
        self.assertEqual(rc, 0)
        self.assertIn("B17_VERDICT LIBRARY_OR_CORE_PENDING_IMAC", out)

    def test_clock_steal(self):
        rc, out = run(make(BASE, f=[2700, 2700, 2700, 3000]))
        self.assertEqual(rc, 0)
        self.assertIn("B17_VERDICT CLOCK_STEAL", out)

    def test_memory_path(self):
        r = dict(BASE, C64=[2100] * 4)
        rc, out = run(make(r))
        self.assertIn("B17_VERDICT MEMORY_PATH", out)

    def test_library(self):
        r = dict(BASE, I64=[2120] * 4)
        rc, out = run(make(r))
        self.assertIn("B17_VERDICT LIBRARY", out)
        self.assertNotIn("PENDING", out)

    def test_memory_checked_before_library(self):
        r = dict(BASE, C64=[2100] * 4, I64=[2400] * 4)
        rc, out = run(make(r))
        self.assertIn("B17_VERDICT MEMORY_PATH", out)

    def test_drift_is_inconclusive(self):
        rc, out = run(make(BASE, fpre={"I64": 2800}))
        self.assertEqual(rc, 2)
        self.assertIn("INCONCLUSIVE drift", out)

    def test_model_invalid_on_the_x64_builder_smoke(self):
        # the real x64 smoke run (2 threads, 2 s) has every block; its 5.3 GHz chain is outside the t8103 window
        rc, out = run(open(FIX).read())
        self.assertEqual(rc, 2)
        self.assertIn("INCONCLUSIVE model", out)
        self.assertIn("B17_E C8", out)

    def test_half_thread_does_not_move_the_median(self):
        r = dict(BASE, C8=[1940, 1940, 1060, 1940])
        rc, out = run(make(r))
        self.assertIn("C8=1940.0", out)
        self.assertIn("B18_HALF P/C8 thread=2", out)

    def test_missing_block_is_input_error(self):
        text = "".join(ln for ln in make(BASE).splitlines(True) if ",I64," not in ln)
        rc, out = run(text)
        self.assertEqual(rc, 1)


class B18(unittest.TestCase):
    def classify(self, user, kern, cpu):
        s = "# x\n" + HDR
        for t in range(4):
            s += row("P", "F", t, 2988, 0.0)
        for blk in ("C8", "C64", "I8", "I64"):
            for t in range(4):
                if blk == "C8" and t == 2:
                    s += row("P", blk, t, 1000, 2988, user=user, kern=kern, cpu=cpu)
                else:
                    s += row("P", blk, t, 1940, 2988)
        return run(s)[1]

    def test_charged_full_is_invisible_time(self):
        self.assertIn("time invisible to Windows", self.classify(59.0, 0.5, 6))

    def test_sharing_a_core(self):
        self.assertIn("core sharing", self.classify(30.0, 0.0, 5))

    def test_not_charged_not_shared_is_dpc_hypothesis(self):
        self.assertIn("hypothesis DPC/ISR", self.classify(30.0, 0.0, 9))


if __name__ == "__main__":
    unittest.main()
