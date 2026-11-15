"""AppleBcmProbe rev 14 MAC contract (EXP2513): the platform address reaches the NVRAM
image, the download refuses without it, and no receipt writer can emit it unredacted."""
import re
import unittest
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "drivers/wireless/windows/probe/AppleBcmProbe.c").read_text()


class ProbeMac(unittest.TestCase):
    def test_refuses_without_mac(self):
        self.assertRegex(SRC, r"DlNoMac = 12,")
        body = SRC[SRC.index("Ctx->MacValid = ProbeParamMac"):]
        self.assertLess(body.index("st = DlNoMac;"), body.index("ProbeTcmWrite("))

    def test_image_uses_platform_mac(self):
        self.assertIn("bcm_nvram_build_image_mac((const char *)nvText, nvTextLen, Ctx->Mac,", SRC)
        self.assertNotRegex(SRC, r"bcm_nvram_build_image\(")

    def test_receipt_writers_redact(self):
        for fn in ("ProbeWriteReceiptBinary", "ProbeWriteReceiptText"):
            start = SRC.index("static VOID " + fn + "(")
            body = SRC[start:SRC.index("\n}\n", start)]
            self.assertIn("ProbeRedactedCopy(Device,", body, fn)
            self.assertNotRegex(body, r"WdfRegistryAssign\w+\([^;]*\b(Data|SrcRaw)\b", fn)

    def test_mac_bytes_never_passed_to_a_writer(self):
        for line in SRC.splitlines():
            if re.search(r"ProbeWriteReceipt\w*\(", line):
                self.assertNotRegex(line, r"->Mac\b|\bMac\[", line)


if __name__ == "__main__":
    unittest.main()
