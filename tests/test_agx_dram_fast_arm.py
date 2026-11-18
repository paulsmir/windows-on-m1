import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import agx_dram_fast_arm as m

# Real receipt lines (EXP2468 prio-pk1 and prio-ctl1 m1n1-cppc.txt).
FAST = ("TTY> HV: CPPC dt_ms=77279 rd=128 E wr=40 want=600..2064 tr=10 ps=5 "
        "| P wr=88 want=600..2988 tr=22 ps=12 | dram_fast=1")
SLOW = ("TTY> HV: CPPC dt_ms=10050 rd=280 E wr=264 want=600..2064 tr=64 ps=1 "
        "| P wr=16 want=600..2988 tr=3 ps=1 | dram_fast=0")


class DramFastArm(unittest.TestCase):
    def test_parse_takes_the_p_cluster_state(self):
        self.assertEqual(m.parse(FAST + "\r\n" + SLOW), [(77279, 12, 1), (10050, 1, 0)])

    def test_fast_arm(self):
        r = m.classify(m.parse(FAST + "\n" + FAST))
        self.assertEqual((r["verdict"], r["fast_frac"], r["p_ps_min"]), ("FAST", 1.0, 12))

    def test_slow_arm(self):
        self.assertEqual(m.classify(m.parse(SLOW))["verdict"], "SLOW")

    def test_one_slow_line_makes_the_arm_mixed(self):
        r = m.classify(m.parse(FAST + "\n" + SLOW))
        self.assertEqual(r["verdict"], "MIXED")
        self.assertAlmostEqual(r["fast_frac"], 77279 / (77279 + 10050))

    def test_fast_flag_below_the_threshold_state_is_mixed(self):
        self.assertEqual(m.classify(m.parse(FAST.replace("ps=12", "ps=7")))["verdict"], "MIXED")

    def test_no_line(self):
        self.assertEqual(m.classify(m.parse("HV: other\n"))["verdict"], "NO_DATA")


if __name__ == "__main__":
    unittest.main()
