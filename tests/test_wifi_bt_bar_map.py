"""BAR mapping contract (docs/drivers/wifi-bt/NO_HV_LAYER.md): both BARs of the Wi-Fi function are
mapped write-combining (Normal-NC at stage 1), so that a stage-2 Device-nGnRE window makes every
write posted without a trap; the type Windows really used is proven by a receipt."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUS = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()


def body(sig):
    i = BUS.index(sig)
    return BUS[i:BUS.index("\n}\n", i)]


class BarMap(unittest.TestCase):
    def test_one_mapper_for_both_bars(self):
        m = body("static PVOID BcmMapBar(")
        self.assertEqual(BUS.count("MmMapIoSpaceEx("), m.count("MmMapIoSpaceEx("))
        self.assertEqual(BUS.count("= BcmMapBar("), 2)

    def test_write_combine_first_then_the_old_type(self):
        m = body("static PVOID BcmMapBar(")
        self.assertLess(m.index("PAGE_READWRITE | PAGE_WRITECOMBINE"), m.index("PAGE_READWRITE | PAGE_NOCACHE"))
        self.assertIn('BcmParamDwordOr(WdfDeviceGetDriver(Device), L"BarMapWc", 1, 1)', BUS)

    def test_type_is_measured_not_assumed(self):
        m = body("static ULONG BcmStage1Attr(")
        order = ["KeRaiseIrql(HIGH_LEVEL", "__sys(ARM64_SYSINSTR(1, 0, 7, 8, 0)", "__isb(",
                 "ARM64_SYSREG(3, 0, 7, 4, 0)", "KeLowerIrql("]
        pos = [m.index(s) for s in order]
        self.assertEqual(pos, sorted(pos))
        self.assertIn("bcm_par_attr(", m)
        for r in ("Bar0Stage1Attr", "TcmStage1Attr", "BarMapPostedOk"):
            self.assertIn('L"%s"' % r, BUS)

    def test_device_window_is_reached_through_register_macros_only(self):
        # Device memory: no memcpy / RtlCopyMemory on a BAR (unaligned or merged accesses)
        for line in BUS.splitlines():
            if re.search(r"(RtlCopyMemory|RtlZeroMemory|memcpy|memset)\(", line):
                self.assertNotRegex(line, r"->(Tcm|Bar0)\b(?!\w)")


if __name__ == "__main__":
    unittest.main()
