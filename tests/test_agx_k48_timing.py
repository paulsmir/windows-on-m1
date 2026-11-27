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


if __name__ == "__main__":
    unittest.main()
