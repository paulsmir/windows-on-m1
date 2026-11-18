import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import agx_dram_fast_arm as m

# Real receipt lines (EXP2468 full.log / prio-pk1, prio-ctl1 m1n1-cppc.txt).
FAST_TR22 = ("TTY> HV: CPPC dt_ms=77279 rd=128 E wr=40 want=600..2064 tr=10 ps=5 "
             "| P wr=88 want=600..2988 tr=22 ps=12 | dram_fast=1")
SLOW_TR3 = ("TTY> HV: CPPC dt_ms=10050 rd=280 E wr=264 want=600..2064 tr=64 ps=1 "
            "| P wr=16 want=600..2988 tr=3 ps=1 | dram_fast=0")
SLOW_TR0 = ("TTY> HV: CPPC dt_ms=11190 rd=172 E wr=172 want=600..2064 tr=41 ps=1 "
            "| P wr=0 want=0..0 tr=0 ps=1 | dram_fast=0")
FAST_TR0 = FAST_TR22.replace("tr=22 ps=12", "tr=0 ps=12")  # the shape a saturated core must give
FP_SLOW = "\n".join("FP 12:06:%02d \\processor information(0,%d)\\processor frequency %d" % (s, c, 2064 if c < 4 else 664)
                    for s in range(40) for c in range(8))
FP_ONE_FAST = FP_SLOW + "\nFP 12:07:00 \\processor information(0,6)\\processor frequency 2988"


def verdict(*lines, **kw):
    return m.classify(m.parse("\r\n".join(lines)), **kw)["verdict"]


class DramFastArm(unittest.TestCase):
    def test_parse_takes_the_p_cluster_fields(self):
        self.assertEqual(m.parse(FAST_TR22 + "\r\n" + SLOW_TR3),
                         [(77279, 22, 12, 1), (10050, 3, 1, 0)])

    def test_fast_needs_no_transition_in_any_window(self):
        self.assertEqual(verdict(FAST_TR0, FAST_TR0), "FAST")

    def test_fast_at_print_with_transitions_in_the_window_is_mixed(self):
        # ps and dram_fast are print-time values; tr=22 can hide slow stretches (bench review).
        self.assertEqual(verdict(FAST_TR0, FAST_TR22), "MIXED")

    def test_fast_flag_below_the_threshold_state_is_mixed(self):
        self.assertEqual(verdict(FAST_TR0, FAST_TR0.replace("ps=12", "ps=7")), "MIXED")

    def test_slow_strict(self):
        self.assertEqual(verdict(SLOW_TR0, SLOW_TR0), "SLOW")

    def test_slow_with_transitions_needs_the_guest_samples(self):
        self.assertEqual(verdict(SLOW_TR0, SLOW_TR3), "MIXED")
        share = m.fast_sample_share(FP_SLOW)
        self.assertEqual(share, 0.0)
        self.assertEqual(verdict(SLOW_TR0, SLOW_TR3, fast_share=share), "SLOW_SAMPLED")
        self.assertEqual(verdict(SLOW_TR0, SLOW_TR3, fast_share=0.2), "MIXED")

    def test_fast_with_transitions_needs_the_guest_samples(self):
        self.assertEqual(verdict(FAST_TR0, FAST_TR22, fast_share=0.95), "FAST_SAMPLED")
        self.assertEqual(verdict(FAST_TR0, FAST_TR22, fast_share=0.80), "MIXED")

    def test_fast_sample_share_counts_seconds_with_any_p_core_fast(self):
        self.assertAlmostEqual(m.fast_sample_share(FP_ONE_FAST), 1 / 41)
        self.assertIsNone(m.fast_sample_share("no samples"))

    def test_one_slow_line_makes_a_fast_arm_mixed(self):
        self.assertEqual(verdict(FAST_TR0, SLOW_TR0), "MIXED")

    def test_first_line_may_be_dropped_as_the_boundary_window(self):
        # the first line's window can start before the arm and carry the upward transition
        self.assertEqual(verdict(FAST_TR22, FAST_TR0, FAST_TR0, skip_first=True), "FAST")
        self.assertEqual(verdict(FAST_TR22, FAST_TR0, FAST_TR0), "MIXED")

    def test_too_few_whole_windows(self):
        self.assertEqual(verdict(FAST_TR0), "INSUFFICIENT")
        self.assertEqual(verdict(FAST_TR22, FAST_TR0, skip_first=True), "INSUFFICIENT")
        self.assertEqual(m.classify(m.parse("HV: other\n"))["verdict"], "INSUFFICIENT")

    def test_held_arm_needs_the_policy_line_after_every_window_line(self):
        pol_fast = "TTY> HV: CPPC dram policy=1 dram_fast=1"
        pol_slow = "TTY> HV: CPPC dram policy=2 dram_fast=0"
        held = lambda text, which: m.classify_held(m.parse_held(text), which)
        # transitions do not matter while the hold is proven for each window
        self.assertEqual(held("\n".join([FAST_TR22, pol_fast, FAST_TR22, pol_fast]), "fast"), "FAST_HELD")
        self.assertEqual(held("\n".join([SLOW_TR3, pol_slow, SLOW_TR3, pol_slow]), "slow"), "SLOW_HELD")
        # a window without its policy line, or with the other policy, is not proven
        self.assertEqual(held("\n".join([FAST_TR22, pol_fast, FAST_TR22]), "fast"), "MIXED")
        self.assertEqual(held("\n".join([SLOW_TR3, pol_fast.replace("dram_fast=1", "dram_fast=0"), SLOW_TR3, pol_slow]), "slow"), "MIXED")
        self.assertEqual(held("\n".join([FAST_TR22, pol_fast]), "fast"), "INSUFFICIENT")

    def test_one_long_window_is_a_valid_arm_when_it_lies_inside_the_load(self):
        # EXP2722 shape: a pegged P cluster gives one line of ~110 s for the whole arm.
        long_fast = "@1210000 TTY> HV: CPPC dt_ms=110000 rd=4 E wr=0 want=0..0 tr=0 ps=5 | P wr=4 want=2988..2988 tr=0 ps=12 | dram_fast=1"
        rows = m.parse_stamped(long_fast)
        self.assertEqual(rows, [(1210000, 110000, 0, 12, 1)])
        # load (spinner) from 1,095,000; arm 1,105,000..1,215,000: window 1,100,000..1,210,000 is inside the load
        kept, cover = m.select_by_window(rows, 1095000, 1105000, 1215000)
        self.assertEqual(len(kept), 1)
        self.assertAlmostEqual(cover, 105000 / 110000)
        self.assertEqual(m.classify(kept, min_lines=1)["verdict"], "FAST")
        # the same line is not evidence when its window starts before the load did
        kept, cover = m.select_by_window(rows, 1101000, 1105000, 1215000)
        self.assertEqual((kept, cover), ([], 0.0))
        # a line printed after the arm ended, and an unstamped line, never count
        self.assertEqual(m.select_by_window(rows, 1095000, 1105000, 1209999)[0], [])
        self.assertEqual(m.select_by_window(m.parse_stamped(FAST_TR0), 0, 0, 10**15)[0], [])

    def test_window_mode_reports_low_coverage_as_insufficient(self):
        short = "@1120000 TTY> HV: CPPC dt_ms=10000 rd=4 E wr=0 want=0..0 tr=0 ps=5 | P wr=4 want=2988..2988 tr=0 ps=12 | dram_fast=1"
        kept, cover = m.select_by_window(m.parse_stamped(short), 1095000, 1105000, 1215000)
        self.assertEqual(len(kept), 1)
        self.assertLess(cover, 0.8)


if __name__ == "__main__":
    unittest.main()
