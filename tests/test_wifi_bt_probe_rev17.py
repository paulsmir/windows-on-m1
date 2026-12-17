"""AppleBcmProbe rev 17 (R6): passive escan in brcmfmac order, counts-only receipts,
no SSID/BSSID written anywhere, event buffers scrubbed before re-post."""
import re
import unittest
from pathlib import Path

SRC = "".join((Path(__file__).resolve().parents[1] / "drivers/wireless/windows/bcmbus" / f).read_text() for f in ("BcmBus.h", "BcmBus.c"))


def body(sig):
    i = SRC.index(sig, SRC.index("BcmBus implementation"))
    return SRC[i:SRC.index("\n}\n", i)]


class Rev17(unittest.TestCase):
    def test_order(self):
        # W2 split the scan into the shared primitives BcmBusScanPrepare + BcmBusEscanRun
        b = body("NTSTATUS BcmBusScanPrepare(_In_ WDFDEVICE") + body("ULONG BcmBusEscanRunEx(_In_ WDFDEVICE")
        # 0.1.27.0: no mpc around the escan (brcmf_scan_config_mpc: NEED_MPC quirk, 4329 only)
        seq = ['"scan_ver"', '"event_msgs_ext", zero, 4', "BCM_C_UP", "BCM_C_SET_INFRA",
               '"escan"', "BcmRepostDeferred(Ctx, 0)"]
        pos = [b.index(t) for t in seq]
        self.assertEqual(pos, sorted(pos))
        self.assertNotIn('"country"', b.split('"escan"')[0].split("scan_ver")[1])
        self.assertIn("BcmBusScanPrepare(Device, Ctx, &ver)", body("static VOID BcmScan("))
        self.assertIn("BcmBusEscanRun(Device, Ctx, ver, 15000, NULL, NULL)", body("static VOID BcmScan("))

    def test_receipts_counts_only(self):
        b = (body("static VOID BcmScan(") + body("static VOID BcmScanEvent(") +
             body("NTSTATUS BcmBusScanPrepare(_In_ WDFDEVICE") + body("ULONG BcmBusEscanRunEx(_In_ WDFDEVICE"))
        for line in b.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"[Ss]sid|Bssid|bssid|ev\.data|\bb\.", line)
        self.assertNotIn("BcmConsoleTail", body("static VOID BcmScan("))
        self.assertIn("RtlSecureZeroMemory(Ctx->Bss, sizeof(Ctx->Bss));", body("static VOID BcmScan("))

    def test_event_buffer_scrubbed_before_repost(self):
        dpc = body("BcmEvtDpc(_In_")
        z = dpc.index("RtlZeroMemory(eb, BCM_MB_CTRL_BUF_LEN);")
        r = dpc.index("InterlockedOr(&ctx->EventRepost")
        self.assertLess(z, r)

    def test_no_country_set(self):
        # W3: the only country SET is in BcmCountrySetVerify.  0.1.72.0: its callers are
        # BcmCountryStep (reachable only from the miniport: StageMaskFixed + STAGE_COUNTRY) and
        # BcmBusCountryApply, which only the automatic policy reaches - and that policy starts OFF
        # (BcmBusInitDevice) and becomes AUTO only in BcmCountryStep.  The probe never sets a country.
        sv = body("static ULONG BcmCountrySetVerify(")
        rest = SRC.replace(sv, "")
        self.assertNotRegex(rest, r'bcm_iovar_build\([^;]*"country"[^;]*\);\s*st = BcmIoctl\(Ctx, BCM_C_SET_VAR')
        self.assertRegex(sv, r'bcm_iovar_build\([^;]*"country"[^;]*\);\s*st = BcmIoctl\(Ctx, BCM_C_SET_VAR')
        callers = re.findall(r"BcmCountrySetVerify\(Device, Ctx,", SRC)
        self.assertEqual(len(callers), 2)
        self.assertIn("BcmCountrySetVerify(Device, Ctx, iso, &setOk);", body("static VOID BcmCountryStep("))
        self.assertIn("BcmCountrySetVerify(Device, Ctx, Iso, &setOk);", body("static VOID BcmBusCountryApply("))
        self.assertIn("bcm_cc_auto_init(&Ctx->CcAuto, BCM_CCM_OFF, NULL);", body("VOID BcmBusInitDevice("))
        self.assertEqual(SRC.count("BcmCountryStep(Device, Ctx)"), 1)
        self.assertIn("if ((Ctx->StageMask & STAGE_COUNTRY) && Ctx->StageMaskFixed)   /* miniport only */\n        BcmCountryStep(Device, Ctx);", SRC)
        probe = (Path(__file__).resolve().parents[1] / "drivers/wireless/windows/probe/AppleBcmProbe.c").read_text()
        self.assertNotRegex(probe, r"BcmBusCountry(ScanEnd|AtConnect|Vote|ScanStart|RadioUp)\(")

if __name__ == "__main__":
    unittest.main()
