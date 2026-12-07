"""test_g3_bind_phase_decode.py (package 3064): Wom1G3BindPhase v1 decoder on a real-shaped launch delta (EXP3130 p1's
Wom1G3PagingProfile: 3237 UpdatePageTable builds, 4257 ms, 3.51 M entries), the 5 % rule both ways, the pre/post delta, the wait and
entry counters, and the refusals."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import agx_g3_bind_phase_decode as D  # noqa: E402


AGE = (900, 2337, 1500000, 2009914, 1300000, 1700000, 2500000, 1757000, 340000, 10000)


def build(calls, pool, us, prep=0, entries=0, groups=0, published=0, tail=(89, 350000, 3000000, 509914), version=1, size=240,
          parent=40, repeat=3, age=AGE):
    return struct.pack("<8I4Q8Q4Q10Q", version, size, calls, pool, 8192, 0, repeat, parent,
                       entries, groups, published, prep, *us, *tail, *age)


# call_total, leaf, parent, mirror, post_receipts, validate, publish, invalidate
LAUNCH = [4257000, 3500000, 60000, 40000, 5000, 400000, 2100000, 200000]   # overhead 652000 (holds the 350 ms wait)
PREP = 700000                                                               # release = 3500000-700000-400000-2100000-200000 = 100000


class T(unittest.TestCase):
    def test_layout_and_split(self):
        b = build(3237, 3000, LAUNCH, prep=PREP, entries=3509914, groups=877478, published=877478)
        self.assertEqual(len(b), 240)
        d = D.decode(b)
        self.assertEqual((d["calls"], d["pool_calls"], d["parent_calls"], d["prep_us"]), (3237, 3000, 40, PREP))
        self.assertEqual((d["upt_waits"], d["upt_wait_us"], d["upt_valid_entries"], d["upt_invalid_entries"]),
                         (89, 350000, 3000000, 509914))
        s = D.split(d)
        self.assertEqual(s["overhead"], 652000)
        self.assertEqual(s["release"], 100000)
        self.assertTrue(s["ok"])
        r = D.report(d)
        self.assertIn("BIND_SUM OK", r)
        self.assertIn("UPT_WAITS n=89 ms=350.0", r)
        self.assertIn("UPT_ENTRIES valid=3000000 invalid=509914", r)
        self.assertIn("BIND_PART leaf.prep ms=700.0", r)
        self.assertIn("UPT_AGE first20s calls=900 entries=1500000 valid=1300000 invalid=200000 ms=2500.0 wait_ms=340.0", r)
        self.assertIn("UPT_AGE after20s calls=2337 entries=2009914 valid=1700000 invalid=309914 ms=1757.0 wait_ms=10.0", r)
        rate = D.steady_rate(d, 70.0)
        self.assertAlmostEqual(rate["calls"], 2337 / 70.0)
        with self.assertRaises(ValueError):
            D.steady_rate(d, 0)

    def test_delta(self):
        base = [100000, 80000, 5000, 1000, 200, 10000, 50000, 8000]
        pre = D.decode(build(1000, 900, base, prep=10000, entries=900, groups=100, published=100, tail=(5, 1000, 800, 100)))
        pre = D.decode(build(1000, 900, base, prep=10000, entries=900, groups=100, published=100, tail=(5, 1000, 800, 100),
                             age=(10,) * 10))
        post = D.decode(build(4237, 3900, [a + b for a, b in zip(LAUNCH, base)], prep=PREP + 10000, entries=3000, groups=400,
                              published=400, tail=(94, 351000, 3000800, 510014), age=tuple(x + 10 for x in AGE)))
        d = D.delta(post, pre)
        self.assertEqual((d["calls"], d["prep_us"], d["upt_waits"], d["upt_invalid_entries"]), (3237, PREP, 89, 509914))
        self.assertEqual(d["us"]["call_total"], 4257000)
        self.assertEqual((d["age_calls1"], d["age_us0"]), (2337, 2500000))
        with self.assertRaises(ValueError):
            D.delta(pre, post)

    def test_sum_fail(self):
        bad = list(LAUNCH)
        bad[1] = 5500000          # leaf larger than the call: overhead -36 % -> refused
        self.assertFalse(D.sum_rule(D.decode(build(3237, 3000, bad, prep=PREP))))
        self.assertFalse(D.sum_rule(D.decode(build(3237, 3000, LAUNCH, prep=1500000))))   # internals exceed leaf by 23 %

    def test_refusals(self):
        with self.assertRaises(ValueError):
            D.decode(build(1, 1, LAUNCH)[:-8])
        with self.assertRaises(ValueError):
            D.decode(build(1, 1, LAUNCH, version=2))
        with self.assertRaises(ValueError):
            D.decode(build(1, 1, LAUNCH, size=160))


if __name__ == "__main__":
    unittest.main()
