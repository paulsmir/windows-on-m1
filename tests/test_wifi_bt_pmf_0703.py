"""0.1.70.3 (P3 PMF, WIFI-PMF-DESIGN.md) wiring.  The plan, the RSN IE bytes, the group
management cipher check and the IGTK key plan are host-tested in test_bcm_join.c test_pmf."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()
BUS = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()


class Pmf0703(unittest.TestCase):
    def test_capability(self):
        self.assertIn("sta.MFPCapable = 1;", MINI)
        self.assertNotIn("sta.MFPCapable = 0;", MINI)

    def test_connect_uses_the_plan(self):
        self.assertIn("cp->ConnectionSettings.MFPEnabled", MINI)
        self.assertIn("bcm_mfp_plan(mfp, ", MINI)
        self.assertIn("bcm_rsn_gmgmt_ok(", MINI)
        self.assertIn("ihv = 0x14;", MINI)
        conn = re.search(r"NTSTATUS BcmBusConnect\(.*?\n\}\n", BUS, re.S).group(0)
        self.assertNotIn('"mfp", 0,', conn)
        self.assertIn('BcmSetVarU32(Ctx, "mfp", Mfp, Fw)', conn)
        self.assertIn("bcm_rsn_ie_psk_ccmp_mfp(ie, sizeof(ie), RsnCaps)", conn)
        # brcmfmac order: wpa_auth before mfp, mfp before join
        self.assertLess(conn.index('"wpa_auth"'), conn.index('"mfp"'))
        self.assertLess(conn.index('"mfp"'), conn.index('"join"'))

    def test_akm_plan_and_key_type_asserts(self):
        # review condition 1: the AP's AKM mask recorded at plan time, refusal 0x15 before any firmware step
        self.assertIn("bcm_rsn_akm_mask(rsn, 2u + (size_t)rsn[1])", MINI)
        self.assertIn('L"WlanConnBssAkmMask"', MINI)
        conn = MINI[MINI.index("mfp = bcm_rsn_mfp(rsn,"):]
        self.assertLess(conn.index("ihv = 0x15;"), conn.index("BcmBusConnect(Device, bus,"))
        # review condition 2: bcm_key_plan's numbers pinned to the WDK header at compile time
        for name, v in (("PAIRWISE_KEY", 1), ("GROUP_KEY", 2), ("IGTK", 3), ("BIGTK", 4)):
            self.assertIn(f"static_assert(WDI_CIPHER_KEY_TYPE_{name} == {v},", MINI)

    def test_assoc_result_and_keys(self):
        self.assertIn("MulticastMgmtCipherAlgorithm = PmfUsed ? WDI_CIPHER_ALGO_BIP : WDI_CIPHER_ALGO_NONE", MINI)
        self.assertIn("WDI_CIPHER_KEY_TYPE_IGTK", MINI)
        self.assertIn("e->Optional.BIPKey_IsPresent", MINI)
        for n in ("WlanMfpPlan", "WlanMfpHost", "WlanMfpSetFw", "KeysIgtk", "KeysIgtkRefused", "IgtkFw"):
            self.assertIn(f'L"{n}"', MINI + BUS, n)


if __name__ == "__main__":
    unittest.main()
