"""allcore_law.py: preregistered all-core passive law from a macOS twin with smclog (PWR11, 2026-11-27)."""
import contextlib
import datetime as dt
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools", "macos_smclog"))
sys.path.insert(0, os.path.dirname(__file__))
import allcore_law  # noqa: E402
import test_twin_check as tw  # noqa: E402

A8 = tw.T0 + dt.timedelta(hours=1)


def smc(folder, tag, start, temp_at, n=620):
    with open(os.path.join(folder, "smc-%s.csv" % tag), "w") as f:
        f.write("utc,t_s,key,value,raw_hex,type,status\n")
        for i in range(n):
            t = start - dt.timedelta(seconds=5) + dt.timedelta(seconds=i)
            u = t.strftime("%Y-%m-%dT%H:%M:%S.000Z")
            for k, v in temp_at(i).items():
                f.write("%s,%d,%s,%.3f,00,flt ,0\n" % (u, i, k, v))


def run(folder):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = allcore_law.main([folder])
    return rc, buf.getvalue()


class AllCore(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        tw.write_block(self.d, "p4", tw.T0, 615, 1.0, lambda i: 2988)

    def all8(self, slide=True):
        tw.write_block(self.d, "all8", A8, 615, 1.0, (lambda i: 2988 if i < 250 else max(2791, 2988 - (i - 250) * 1.0)) if slide else (lambda i: 2988))

    def test_law_on_te3z_when_it_separates(self):
        self.all8()
        smc(self.d, "p4", tw.T0, lambda i: {"TCMz": 112.0, "Te3z": 101.0})
        # Te3z rises to 106 at the onset (sample ~250) and 2 K above it afterwards; TCMz 113 at the onset (no separation)
        smc(self.d, "all8", A8, lambda i: {"TCMz": 113.0, "Te3z": 100.0 + 0.02 * i})
        rc, out = run(self.d)
        self.assertEqual(rc, 0, out)
        # slide starts where f < 99 % of 2988 (i ~ 280 in powermetrics samples, 5 s before LOAD_START) -> Te3z ~ 105.5
        law = [l for l in out.splitlines() if l.startswith("ALLCORE_LAW")][0]
        self.assertIn("key=Te3z", law)
        psv = float(law.split("psv_c=")[1].split()[0])
        self.assertTrue(105.0 <= psv <= 106.0, law)

    def test_no_separation(self):
        self.all8()
        smc(self.d, "p4", tw.T0, lambda i: {"TCMz": 112.0, "Te3z": 101.0})
        smc(self.d, "all8", A8, lambda i: {"TCMz": 113.5, "Te3z": 102.5})
        rc, out = run(self.d)
        self.assertEqual(rc, 3)
        self.assertIn("NO_TEMPERATURE_SEPARATION", out)

    def test_macos_p4_maximum_counts(self):
        self.all8()
        smc(self.d, "p4", tw.T0, lambda i: {"TCMz": 112.0, "Te3z": 105.0})  # macOS P-only reached 105.0 on Te3z
        smc(self.d, "all8", A8, lambda i: {"TCMz": 113.0, "Te3z": 100.0 + 0.02 * i})
        rc, out = run(self.d)
        self.assertEqual(rc, 3, out)

    def test_no_slide(self):
        self.all8(slide=False)
        smc(self.d, "p4", tw.T0, lambda i: {"TCMz": 112.0, "Te3z": 101.0})
        smc(self.d, "all8", A8, lambda i: {"TCMz": 113.0, "Te3z": 106.0})
        rc, out = run(self.d)
        self.assertEqual(rc, 3)
        self.assertIn("NO_SLIDE", out)


if __name__ == "__main__":
    unittest.main()
