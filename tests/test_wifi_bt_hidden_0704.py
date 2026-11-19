"""0.1.70.4 (P2 hidden SSID) wiring: Windows' scan SSID list reaches the escan as directed SSIDs
(active scans only), is held only in memory for the scan and zeroed, and never reaches a
receipt.  The escan bytes are host-tested in test_bcm_escan.c."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()
BUS = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()


class Hidden0704(unittest.TestCase):
    def test_scan_task_copies_the_ssid_list(self):
        scan = MINI[MINI.index("case WDI_TASK_SCAN: {"):MINI.index("case WDI_TASK_DOT11_RESET: {")]
        self.assertIn("WLAN_SCAN_SSID_MAX", scan)
        self.assertIn("WlanQueueWorkData(Device, WLAN_WORK_SCAN, wantActive, &req, ss, NULL)", scan)
        self.assertLess(scan.index("params.SSIDList.pElements"), scan.index("CleanupParsedWdiTaskScanToIhv(&params)"))

    def test_worker_hands_them_to_the_bus_and_clears(self):
        self.assertIn("bus->ScanSsidN = ", MINI)
        self.assertIn("RtlSecureZeroMemory(bus->ScanSsid, sizeof(bus->ScanSsid))", MINI)
        self.assertIn("sizeof(WLAN_SCAN_SSIDS)", MINI)     # generic free knows the scan data size
        self.assertIn("bcm_escan_build_list_ssids(prm, sizeof(prm),", BUS)
        self.assertIn("2 * BCM_CHAN_MAX + (1u + BCM_SCAN_SSID_MAX) * BCM_SSID_LE_LEN", BUS)

    def test_dropped_queued_scan_frees_its_data(self):
        ab = MINI[MINI.index("case WDI_ABORT_TASK: {"):MINI.index("case WDI_SET_LOCATION_PRIVACY: {")]
        self.assertIn("WlanFreeWorkData(hit)", ab)

    def test_no_ssid_bytes_in_receipts(self):
        for src in (MINI, BUS):
            for line in src.splitlines():
                if "BcmWriteReceipt" in line:
                    self.assertNotRegex(line, r"ScanSsid\[|->Ssid\b|ScanSsidLen", line)
        self.assertIn('L"WlanScanSsidUsed"', MINI)


    def test_escan_raw_receipt_ends_before_the_ssid_entries(self):
        # architect review of 0.1.70.4: the binary EscanReqRaw records only the fixed part of the
        # escan request (header + params up to the channel list); the directed SSID entries
        # follow the channel list, so no name can enter it (bytes pinned in test_bcm_escan.c)
        self.assertEqual(BUS.count('L"EscanReqRaw"'), 1)
        m = re.search(r"SIZE_T fl = bcm_escan_fixed_len\(Ctx->EscanVerUsed\);\n\s+if \(fl && fl <= pl\)\n"
                      r"\s+BcmWriteReceiptBinary\(Device, L\"EscanReqRaw\", prm, \(ULONG\)fl\);", BUS)
        self.assertIsNotNone(m)
        esc = (ROOT / "drivers/wireless/common/bcm_escan.c").read_text()
        self.assertIn("return 8u + lay[scan_ver].end;", esc)

if __name__ == "__main__":
    unittest.main()
