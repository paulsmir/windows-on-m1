"""test_pool_start_hold_decode.py: Wom1PoolStartHold v1 decoder and its invariants on real-shaped receipts (a GravityMark-like
launch: one hold, 323 MiB of large creations -> target 162, ended by the process exit), plus the failure cases and refusals."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import agx_pool_start_hold_decode as D  # noqa: E402


def build(holds=1, active=0, timeout=0, memory=0, exit_=1, gone=0, stop=0, pid=7892, last=3, target=162, held=162, dropped=161,
          dlast=161, max_ms=9100, last_ms=9100, mib=323, us=12, version=1, size=96):
    return struct.pack("<16I4Q", version, size, holds, active, timeout, memory, exit_, gone, stop, pid, last, target, held, dropped,
                       dlast, 0, max_ms, last_ms, mib * 1048576, us)


class T(unittest.TestCase):
    def test_launch_pass(self):
        b = build()
        self.assertEqual(len(b), 96)
        d = D.decode(b)
        ok, warns, fails = D.check(d, after_exit=True)
        self.assertTrue(ok, fails)
        self.assertEqual(warns, [])
        r = D.report(d, ok, warns, fails)
        self.assertIn("last_end=exit", r)
        self.assertIn("hold_mib_last=323", r)
        self.assertIn("HOLD_CHECK PASS", r)

    def test_unbalanced_ends_fail(self):
        ok, _, fails = D.check(D.decode(build(holds=2)))        # one hold without an end and not active
        self.assertFalse(ok)
        self.assertTrue(any(f.startswith("I1") for f in fails))

    def test_overlong_hold_fail(self):
        self.assertTrue(D.check(D.decode(build(max_ms=15500)))[0])          # 15 s + one 500 ms tick
        self.assertFalse(D.check(D.decode(build(max_ms=15501)))[0])

    def test_cap_fail(self):
        self.assertFalse(D.check(D.decode(build(target=257)))[0])

    def test_gone_is_warning(self):
        ok, warns, _ = D.check(D.decode(build(exit_=0, gone=1, last=4)))
        self.assertTrue(ok)
        self.assertTrue(warns and warns[0].startswith("I4"))

    def test_active_after_exit_fail(self):
        ok, _, fails = D.check(D.decode(build(holds=1, active=1, exit_=0, last=0)), after_exit=True)
        self.assertFalse(ok)
        self.assertTrue(any(f.startswith("I5") for f in fails))
        self.assertTrue(D.check(D.decode(build(holds=1, active=1, exit_=0, last=0)))[0])   # active is fine while the app runs

    def test_refusals(self):
        with self.assertRaises(ValueError):
            D.decode(build()[:-8])
        with self.assertRaises(ValueError):
            D.decode(build(version=2))
        with self.assertRaises(ValueError):
            D.decode(build(size=80))


if __name__ == "__main__":
    unittest.main()
