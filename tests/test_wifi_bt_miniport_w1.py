"""AppleBcmWlan W1 contract: WiFiCx skeleton on the shared bus, no transmit-capable action,
country gate untouched, external-SAE capability recorded, INF and version consistent."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MP = ROOT / "drivers/wireless/windows/miniport"
SRC = (MP / "AppleBcmWlan.cpp").read_text()
INF = (MP / "AppleBcmWlan.inf").read_text()
PROJ = (MP / "AppleBcmWlan.vcxproj").read_text()


class MiniportW1(unittest.TestCase):
    def test_wificx_init_order(self):
        add = SRC[SRC.index("NTSTATUS WlanEvtDeviceAdd("):]
        order = ["NetDeviceInitConfig(", "WifiDeviceInitConfig(", "WdfDeviceCreate(", "WifiDeviceInitialize("]
        pos = [add.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))
        ca = SRC[SRC.index("NTSTATUS WlanEvtCreateAdapter("):]
        order = ["NetAdapterInitSetDatapathCallbacks(", "NetAdapterCreate(", "WifiAdapterInitialize(", "NetAdapterStart("]
        pos = [ca.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))

    def test_no_transmit_capable_or_country_action(self):
        for forbidden in ['"escan"', '"country"', "BcmScan", "STAGE_SCAN", "WDI_TASK_SCAN:", "WDI_TASK_CONNECT:",
                          "C_SET_SSID", '"join"', '"wsec_key"']:
            self.assertNotIn(forbidden, SRC, forbidden)
        self.assertEqual(re.search(r"#define WLAN_BUS_STAGES (0x[0-9A-Fa-f]+)u", SRC).group(1).upper(), "0XDFF")

    def test_unsupported_commands_counted_and_refused(self):
        self.assertIn("WlanCompleteM3(Request, NDIS_STATUS_NOT_SUPPORTED);", SRC)
        self.assertIn('L"WlanCmdIds"', SRC)

    def test_sae_capability_recorded_not_claimed(self):
        self.assertIn('strstr((const char *)out, "sae_ext")', SRC)
        self.assertIn("dev.SAEAuthenticationSupported = FALSE;", SRC)

    def test_mac_never_a_receipt(self):
        for line in SRC.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"->Mac\b|addr\.", line)

    def test_inf_native_80211_and_versions(self):
        self.assertIn("Class=Net", INF)
        for k in ("*IfType,            0x00010001, 71", "*MediaType,         0x00010001, 16",
                  "*PhysicalMediaType, 0x00010001, 9", "Characteristics=0x84", "BusType=5"):
            self.assertIn(k, INF, k)
        self.assertNotRegex(INF, r"DEV_5F6|DEV_5F7")  # the Bluetooth function is not bound
        ver = re.search(r"DriverVer=[^,]+,(\S+)", INF).group(1)
        self.assertIn("<TimeStamp>%s</TimeStamp>" % ver, PROJ)
        self.assertIn("<WifiDriver>true</WifiDriver>", PROJ)
        self.assertLess(PROJ.index("<WifiDriver>"), PROJ.index('<Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />'))


if __name__ == "__main__":
    unittest.main()
