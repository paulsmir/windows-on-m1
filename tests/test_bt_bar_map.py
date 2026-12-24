"""AppleBcmBt BAR mapping: write-combining (Normal-NC at stage 1) as in AppleBcmWlan 0.1.73.0, because
both functions share the one 16 MiB window that a stage-2 Device-nGnRE mapping would cover.  The type
Windows really used is measured, not assumed."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = (ROOT / "drivers/apple-bcm-bt/windows/AppleBcmBt.c").read_text()


def body(sig):
    i = SRC.index(sig)
    return SRC[i:SRC.index("\n}\n", i)]


class BarMap(unittest.TestCase):
    def test_one_mapper_for_both_bars(self):
        m = body("static PVOID BtMapBar(")
        self.assertEqual(SRC.count("MmMapIoSpaceEx("), m.count("MmMapIoSpaceEx("))
        self.assertEqual(SRC.count("BtMapBar(wc != 0"), 2)

    def test_write_combine_by_default_then_the_old_type(self):
        m = body("static PVOID BtMapBar(")
        self.assertLess(m.index("PAGE_READWRITE | PAGE_WRITECOMBINE"), m.index("PAGE_READWRITE | PAGE_NOCACHE"))
        self.assertIn('if (!BtParamUlong(Ctx->Device, L"BarMapWc", &wc))\n        wc = 1;', SRC)

    def test_type_is_measured(self):
        m = body("static ULONG BtStage1Attr(")
        pos = [m.index(s) for s in ("KeRaiseIrql(HIGH_LEVEL", "__sys(ARM64_SYSINSTR(1, 0, 7, 8, 0)", "__isb(",
                                    "ARM64_SYSREG(3, 0, 7, 4, 0)", "KeLowerIrql(")]
        self.assertEqual(pos, sorted(pos))
        self.assertIn("bcmbt_par_attr(", m)
        for r in ("BarMapWc", "Bar0Stage1Attr", "Bar2Stage1Attr", "BarMapPostedOk"):
            self.assertIn('BtReceipt(Ctx->Device, L"%s"' % r, SRC)

    def test_the_posted_window_gate_is_unchanged(self):
        self.assertIn("Ctx->BarWritesAllowed = g == BCMBT_OK;", SRC)
        self.assertIn("|| !Ctx->BarWritesAllowed)", body("static VOID BtWr("))

    def test_bars_are_reached_through_register_macros_only(self):
        for line in SRC.splitlines():
            if re.search(r"(RtlCopyMemory|RtlZeroMemory|memcpy|memset)\(", line):
                self.assertNotRegex(line, r"->Bar[02]\b")


if __name__ == "__main__":
    unittest.main()
