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
        # W2: scans only through the shared passive escan (BcmBusEscanRun, bcm_escan_build is
        # passive by construction); still no connect, no keys, no country (gate)
        # W5: TASK_CONNECT is handled, but every firmware association/key command lives in the
        # bus behind the country gate (test_wifi_bt_w5_connect); none is issued from here
        for forbidden in ['"country"', "STAGE_SCAN", "C_SET_SSID", '"join"', '"wsec_key"',
                          "BCM_SCANTYPE_ACTIVE", "bcm_escan_build("]:
            self.assertNotIn(forbidden, SRC, forbidden)
        # W3: the request type is passed; the bus honours "active" only with the country applied
        # 0.1.29.0: probing still only when Windows allowed it (work->Arg), never forced on
        self.assertIn("BcmBusEscanRunEx(device, bus, w->ScanVer, WLAN_SCAN_TIMEOUT_MS,\n                                             probe, WlanScanPump, device)", SRC)
        self.assertIn("BOOLEAN probe = (work->Arg & 1u) && mode != 3 ? TRUE : FALSE;", SRC)   # 0.1.59.0: bit 31 = self-scan
        # W4 4b adds only STAGE_RXPOST (0x2000: RX buffer posts, proven no-transmit in EXP2527);
        # W3 adds STAGE_COUNTRY (0x8000); never STAGE_FLOWRING (the probe's create/delete test)
        # or STAGE_SCAN
        self.assertEqual(re.search(r"#define WLAN_BUS_STAGES (0x[0-9A-Fa-f]+)u", SRC).group(1).upper(), "0XADFF")

    def test_unsupported_commands_counted_and_refused(self):
        self.assertIn("WlanCompleteM3(Request, NDIS_STATUS_NOT_SUPPORTED);", SRC)
        self.assertIn('L"WlanCmdIds"', SRC)

    def test_sae_capability_recorded_not_claimed(self):
        self.assertIn('strstr((const char *)out, "sae_ext")', SRC)
        self.assertIn("dev.SAEAuthenticationSupported = FALSE;", SRC)

    def test_w2_scan_contract(self):
        # SendCommand never blocks: firmware work runs on the passive worker
        sc = SRC[SRC.index("VOID WlanEvtSendCommand("):SRC.index("\n}\n", SRC.index("VOID WlanEvtSendCommand("))]
        self.assertNotIn("BcmIoctl(", sc)
        self.assertNotIn("BcmBusEscanRun(", sc)
        for k in ("WLAN_WORK_SCAN", "WLAN_WORK_RESET", "WLAN_WORK_RADIO"):
            self.assertIn("WlanQueueWork(Device, " + k, sc)
        # every requested scan type is counted, and the performed scan is passive
        for k in ("ScanReqActive", "ScanReqPassive", "ScanReqAuto", 'L"WlanScanPerformedPassive"'):
            self.assertIn(k, SRC)
        # live updates are unsolicited, then SCAN_COMPLETE; DOT11_RESET_COMPLETE after reset
        self.assertIn("m->TransactionId = 0; /* unsolicited */", SRC)
        self.assertIn("WDI_INDICATION_SCAN_COMPLETE", SRC)
        self.assertIn("WDI_INDICATION_DOT11_RESET_COMPLETE", SRC)
        # no SSID/BSSID ever reaches a receipt
        for line in SRC.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"->Bssid|->Frame\b|\.ssid|\.bssid|batch\[|entries\[", line)

    def test_w2r2_abort_location_ids(self):
        self.assertIn("#define WLAN_MSGID_SLOTS 256u", SRC)
        self.assertIn("ParseWdiAbortTaskToIhv(", SRC)
        ab = SRC[SRC.index("case WDI_ABORT_TASK:"):SRC.index("case WDI_SET_LOCATION_PRIVACY:")]
        self.assertIn('WlanCompleteM3(Request, NDIS_STATUS_SUCCESS); /* "a status of NDIS_STATUS_SUCCESS" */', ab)
        self.assertIn("NDIS_STATUS_REQUEST_ABORTED", ab)
        self.assertNotIn("BcmIoctl(", ab)  # the firmware abort runs in the bus scan loop (rev 5)
        self.assertIn("BcmBusRequestScanAbort(", ab)
        self.assertIn("ParseWdiSetLocationPrivacyToIhv(", SRC)

    def test_mac_never_a_receipt(self):
        for line in SRC.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"->Mac\b|addr\.", line)

    def test_inf_native_80211_and_versions(self):
        self.assertIn("Class=Net", INF)
        # NetAdapterCx form (Microsoft in-box rtucx21x64.inf): the eight NDIS interface
        # keywords are install-section directives, never HKR values (EXP2520 0xC000000D)
        directives = {"*IfType": 71, "*MediaType": 16, "*PhysicalMediaType": 9, "*IfConnectorPresent": 1,
                      "*ConnectionType": 1, "*DirectionType": 0, "*AccessType": 2, "*HardwareLoopback": 0,
                      "Characteristics": "0x84", "BusType": 5}
        install = INF[INF.index("[AppleBcmWlan_Install.NT]"):INF.index("[AppleBcmWlan_CopyFiles]")]
        for k, v in directives.items():
            self.assertRegex(install, r"(?m)^" + re.escape(k) + r"\s*=\s*" + str(v) + r"\b", k)
        self.assertNotRegex(INF, r"(?m)^HKR,.*\*(IfType|MediaType|PhysicalMediaType)")
        self.assertIn("LoadOrderGroup=NDIS", INF)
        self.assertNotRegex(INF, r"DEV_5F6|DEV_5F7")  # the Bluetooth function is not bound
        ver = re.search(r"DriverVer=[^,]+,(\S+)", INF).group(1)
        self.assertIn("<TimeStamp>%s</TimeStamp>" % ver, PROJ)
        self.assertIn("<WifiDriver>true</WifiDriver>", PROJ)
        self.assertLess(PROJ.index("<WifiDriver>"), PROJ.index('<Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />'))


if __name__ == "__main__":
    unittest.main()
