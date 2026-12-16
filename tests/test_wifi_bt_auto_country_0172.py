"""0.1.72.0 automatic country (.local/handoff/wifi-bt/WIFI-AUTO-COUNTRY.md, accepted by the
architect 2026-12-16).  Wiring of the host-tested policy (drivers/wireless/common/bcm_cc.c,
test_bcm_cc.c): votes from every escan result, the decision at scan end, the joined AP's
Country element before a join, forget at radio-on (and D0 via the step), the gate unchanged."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / "drivers/wireless"
BUS = (W / "windows/bcmbus/BcmBus.c").read_text()
BUSH = (W / "windows/bcmbus/BcmBus.h").read_text()
MP = (W / "windows/miniport/AppleBcmWlan.cpp").read_text()
INF = (W / "windows/miniport/AppleBcmWlan.inf").read_text(errors="replace")
PROJ = (W / "windows/miniport/AppleBcmWlan.vcxproj").read_text()
RUN = (W / "common/tests/run.sh").read_text()


def body(src, sig):
    i = src.index(sig)
    return src[i:src.index("\n}\n", i)]


def case(src, label):
    i = src.index(label)
    j = src.index("            break;\n        }\n", i)
    return src[i:j]


class AutoCountry0172(unittest.TestCase):
    def test_build_and_tests_wired(self):
        self.assertIn(r"..\..\common\bcm_cc.c", PROJ)
        self.assertIn('"$here/../bcm_cc.c" "$here/test_bcm_cc.c"', RUN)
        self.assertIn('"$build/test_bcm_cc"', RUN)

    def test_inf_default_auto(self):
        self.assertRegex(INF, r'(?m)^HKR, Ndi\\params\\CountryCode,\s+Default,\s+0, "AUTO"$')
        self.assertRegex(INF, r'(?m)^HKR, Ndi\\params\\CountryCode\\enum, "AUTO",\s+0, "%CountryCode.Auto%"$')
        self.assertRegex(INF, r'(?m)^HKR, Ndi\\params\\CountryCode\\enum, "OFF",\s+0, "%CountryCode.Off%"$')

    def test_votes_from_every_result_under_lock(self):
        v = body(BUS, "VOID BcmBusCountryVote(")
        self.assertIn("bcm_cc_ie_country(Ies, IesLen, cc)", v)
        self.assertLess(v.index("KeAcquireSpinLock(&Ctx->CcLock"), v.index("bcm_cc_votes_add("))
        h = body(MP, "static VOID WlanScanHook(")
        vote = h.index("BcmBusCountryVote(BcmBusGetContext(device), bss.bssid, Data + bss.ie_off, bss.ie_len);")
        self.assertLess(vote, h.index("RtlSecureZeroMemory(&bss, sizeof(bss));"))

    def test_scan_start_and_end(self):
        c = case(MP, "        case WLAN_WORK_SCAN: {")
        st = c.index("BcmBusCountryScanStart(bus);")
        self.assertLess(st, c.index("BcmBusEscanRunEx("))
        en = c.index("BcmBusCountryScanEnd(device, bus,")
        self.assertLess(c.index("WlanFlushBss(device, TRUE);"), en)
        self.assertLess(en, c.index("WDI_INDICATION_SCAN_COMPLETE"))
        e = body(BUS, "VOID BcmBusCountryScanEnd(")
        self.assertIn("bcm_cc_consensus(&Ctx->CcVotes,", e)
        self.assertIn("bcm_cc_after_scan(&Ctx->CcAuto,", e)
        self.assertIn("BcmBusCountryApply(Device, Ctx, out, BCM_CCS_D11);", e)

    def test_connect_ie_before_the_gate(self):
        conn = body(MP, "static VOID WlanDoConnect(")
        ie = conn.index("BcmBusCountryAtConnect(Device, bus, bies, (ULONG)bieLen);")
        self.assertLess(ie, conn.index("} else if (!BcmBusCountryApplied(bus)) {"))
        a = body(BUS, "BOOLEAN BcmBusCountryAtConnect(")
        self.assertIn("bcm_cc_at_connect(&Ctx->CcAuto,", a)
        self.assertIn("BcmBusCountryApply(Device, Ctx, out, BCM_CCS_CONNECT)", a)

    def test_forget_at_radio_on(self):
        c = case(MP, "        case WLAN_WORK_RADIO: {")
        self.assertIn("BcmBusCountryRadioUp(device, bus);", c)
        r = body(BUS, "VOID BcmBusCountryRadioUp(")
        self.assertIn("bcm_cc_auto_reset(&Ctx->CcAuto)", r)
        self.assertIn("InterlockedExchange(&Ctx->CountryState, (LONG)BCM_CC_NOT_SET);", r)
        # D0: the step re-reads the property and re-initialises the policy at every power-up
        self.assertIn("bcm_cc_auto_init(&Ctx->CcAuto, mode, iso);", body(BUS, "static VOID BcmCountryStep("))

    def test_apply_keeps_the_gate_on_refusal(self):
        a = body(BUS, "static VOID BcmBusCountryApply(")
        self.assertIn("state = BcmCountrySetVerify(Device, Ctx, Iso, &setOk);", a)
        self.assertIn("bcm_cc_applied(&Ctx->CcAuto, Iso, Source, ok);", a)
        # a refused SET leaves the firmware (and the gate) as they were; a SET that took but did
        # not read back closes the gate (the firmware holds a code we did not confirm)
        self.assertIn("} else if (setOk) {", a)

    def test_gate_unchanged(self):
        self.assertIn("BOOLEAN active = Active && BcmBusCountryApplied(Ctx);", body(BUS, "ULONG BcmBusEscanRunEx("))
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        self.assertIn("if (!BcmBusCountryApplied(Ctx)) {", tx)
        self.assertIn("ihv = 0x11;", MP)
        self.assertNotIn("CountryState", MP)

    def test_receipts_codes_only(self):
        for r in ("CountryMode", "CountrySource", "CountryDerived", "CountryVotes", "CountryVoteBss",
                  "CountryConsensus", "CountryStreak", "CountryAutoApplies", "CountryAutoRejects",
                  "CountryAutoResets", "CountryRejected"):
            self.assertIn('L"%s"' % r, BUS)
        for fn in ("VOID BcmBusCountryScanEnd(", "static VOID BcmBusCountryApply(", "VOID BcmBusCountryRadioUp("):
            for line in body(BUS, fn).splitlines():
                if "BcmWriteReceipt" in line:
                    self.assertNotRegex(line, r"bssid|Bssid|Ies\b|ssid", line)
        self.assertIn("bcm_cc_votes CcVotes;", BUSH)


if __name__ == "__main__":
    unittest.main()
