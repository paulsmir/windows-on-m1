"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The C84 premise verdict is fixed before the bench run: a waited Execute whose second-context fence passed within the poll
must read PREMISE_FAILS; held waited Executes released by the Signal with every unwaited Execute passing must read
PREMISE_HOLDS; missing setup, missing release or an unwaited Execute held must read INCONCLUSIVE. Windows are cut by the
probe's QWAIT_SIGNAL_QPC lines and the per-queue sequence, so Q2/Q3 receipts never enter the default queue's sets.
"""
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_ingress_verdict as v  # noqa: E402

NONE = 0xffffffff


def line(tag, qpc, words, hr="0x00000000"):
    return f"{tag} hr={hr} pid=1 tid=2 session=1 qpc={qpc} " + " ".join(f"{w & 0xffffffff:08x}" for w in words) + "\n"


def build(waited_pass=NONE, release=True, unwaited_pass=12, setup=(1, 1, 1)):
    umd, q = [line("measure-d3d12-ingress-setup", 10, setup)], 100
    for k in range(1, 9):     # CPULATE, default queue
        umd.append(line("measure-d3d12-ingress-probe", q, [k, NONE, waited_pass, k - 1, k - 1, q, 0])); q += 10
    sig1 = q; q += 10
    for k in range(9, 17):    # OTHERQ
        seen = 8 if release else 0
        umd.append(line("measure-d3d12-ingress-probe", q, [k, NONE, waited_pass if k > 9 else NONE, seen, seen, q, 0])); q += 10
    sig2 = q; q += 10
    for k in range(17, 25):   # ALREADY
        seen = 16 if release else 0
        umd.append(line("measure-d3d12-ingress-probe", q, [k, 30, unwaited_pass, seen, seen, q, 0])); q += 10
    for k in range(25, 29):   # CROSS on the default queue: held until Q2's Signal
        umd.append(line("measure-d3d12-ingress-probe", q, [k, NONE, NONE, 24, 24, q, 0])); q += 10
    for k in range(1, 5):     # CROSS on Q2 (its own sequence 1..4)
        umd.append(line("measure-d3d12-ingress-probe", q, [k, 20, 15, k - 1, k - 1, q, 0])); q += 10
    sig3 = q; q += 10
    umd.append(line("measure-d3d12-ingress-probe", q, [1, NONE, NONE, 0, 0, q, 0]))   # TEARDOWN Q3
    std = f"QWAIT_SIGNAL_QPC CPULATE {sig1}\nQWAIT_SIGNAL_QPC OTHERQ {sig2}\nQWAIT_SIGNAL_QPC TEARDOWN {sig3}\n"
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "u.log").write_text("".join(umd)); (d / "s.txt").write_text(std)
    return str(d / "s.txt"), str(d / "u.log")


class Verdict(unittest.TestCase):
    def run_v(self, **kw):
        out = io.StringIO()
        return v.qwait_verdict(*build(**kw), out=out), out.getvalue()

    def test_holds(self):
        r, o = self.run_v()
        self.assertEqual(r, "PREMISE_HOLDS", o)
        self.assertIn("C84_UNWAITED n 8 held 0 p50 12", o)

    def test_fails_when_a_waited_second_context_passes(self):
        r, o = self.run_v(waited_pass=40)
        self.assertEqual(r, "PREMISE_FAILS", o)

    def test_inconclusive_cases(self):
        self.assertEqual(self.run_v(release=False)[0], "INCONCLUSIVE")
        self.assertEqual(self.run_v(unwaited_pass=NONE)[0], "INCONCLUSIVE")
        self.assertEqual(self.run_v(setup=(1, 0, 0))[0], "INCONCLUSIVE")

    def test_gm_distribution(self):
        d = pathlib.Path(tempfile.mkdtemp())
        rows = [line("measure-d3d12-ingress-probe", 100 + i, [i + 1, 200, 10 + i, i, i, 100 + i, 0]) for i in range(100)]
        rows.append(line("measure-d3d12-ingress-probe", 999, [101, NONE, NONE, 100, 100, 999, 0]))
        (d / "g.log").write_text("".join(rows))
        out = io.StringIO()
        v.gm_report(str(d / "g.log"), out)
        self.assertIn("C84_GM_second_ctx n 101 held 1 p50 60 p90 100", out.getvalue())
        self.assertIn("le50us_share 0.410", out.getvalue())


if __name__ == "__main__":
    unittest.main()
