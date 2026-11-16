"""AppleBcmProbe rev 17 (R6): passive escan in brcmfmac order, counts-only receipts,
no SSID/BSSID written anywhere, event buffers scrubbed before re-post."""
import re
import unittest
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "drivers/wireless/windows/probe/AppleBcmProbe.c").read_text()


def body(sig):
    i = SRC.index(sig)
    return SRC[i:SRC.index("\n}\n", i)]


class Rev17(unittest.TestCase):
    def test_order(self):
        b = body("static VOID ProbeScan(")
        seq = ['"scan_ver"', '"event_msgs_ext", zero, 4', "BCM_C_UP", "BCM_C_SET_INFRA",
               '"mpc", 0', '"escan"', "ProbePostBuffers(Ctx, 0", '"mpc", 1']
        pos = [b.index(t) for t in seq]
        self.assertEqual(pos, sorted(pos))
        self.assertNotIn('"country"', b.split('"escan"')[0].split("scan_ver")[1])

    def test_receipts_counts_only(self):
        b = body("static VOID ProbeScan(") + body("static VOID ProbeScanEvent(")
        for line in b.splitlines():
            if "ProbeWriteReceipt" in line:
                self.assertNotRegex(line, r"[Ss]sid|Bssid|bssid|ev\.data|\bb\.", line)
        self.assertNotIn("ProbeConsoleTail", body("static VOID ProbeScan("))
        self.assertIn("RtlSecureZeroMemory(Ctx->Bss, sizeof(Ctx->Bss));", body("static VOID ProbeScan("))

    def test_event_buffer_scrubbed_before_repost(self):
        dpc = body("ProbeEvtDpc(_In_")
        z = dpc.index("RtlZeroMemory(eb, BCM_MB_CTRL_BUF_LEN);")
        r = dpc.index("InterlockedOr(&ctx->EventRepost")
        self.assertLess(z, r)

    def test_no_country_set(self):
        self.assertNotRegex(SRC, r'bcm_iovar_build\([^;]*"country"[^;]*\);\s*st = ProbeIoctl\(Ctx, BCM_C_SET_VAR')


if __name__ == "__main__":
    unittest.main()
