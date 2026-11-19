"""0.1.70.1 (EXP2771 / EXP2728 L1-d): LINK_STATE_CHANGE must carry the mandatory LinkInfo.

WiFiCxModel.xml (WDK 10.0.26100, km/wlan/2.0) declares for WDI_INDICATION_LINK_STATE_CHANGE:
WDI_TLV_LINK_INFO optional="false" multiContainer="true" versionAdded="WDI_VERSION_2_0_5", and
the driver's TLV context carries the OS's WDI version.  The bench saw WlanLinkQLast set (an
indication was due) with WlanLinkQIndications 0 (never generated).  The field values come from
bcm_link_info_fill (host-tested in common/tests/test_bcm_msgbuf.c); this checks the wiring."""
import re
import unittest
from pathlib import Path

MINI = Path(__file__).resolve().parents[1] / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp"


class LinkStateLinkInfo(unittest.TestCase):
    def setUp(self):
        self.src = MINI.read_text()
        self.fn = re.search(r"static VOID WlanIndicateLinkState\(.*?\n\}\n", self.src, re.S).group(0)

    def test_one_link_info_assigned_before_generate(self):
        fn = self.fn
        self.assertIn("d.LinkInfo.SimpleAssign(&li, 1)", fn)
        self.assertLess(fn.index("d.LinkInfo.SimpleAssign(&li, 1)"),
                        fn.index("GenerateWdiIndicationLinkStateChangeFromIhv("))
        # detached again before li (a stack variable) goes out of scope
        self.assertLess(fn.index("GenerateWdiIndicationLinkStateChangeFromIhv("),
                        fn.index("d.LinkInfo.SimpleAssign(NULL, 0)"))
        for field in ("li.LinkID", "li.PeerLinkMACAddress", "li.ChannelNumber", "li.BandId", "li.RSSI",
                      "li.Bandwidth"):
            self.assertIn(field, fn)
        self.assertIn("bcm_link_info_fill(&info,", fn)

    def test_generator_status_and_wdi_version_are_receipts(self):
        self.assertIn("InterlockedExchange(&w->LinkQGenStatus, (LONG)gs)", self.fn)
        self.assertIn('L"WlanLinkQGenStatus"', self.src)
        self.assertIn('L"WlanOsWdiVersion"', self.src)
        self.assertIn("InterlockedExchange(&w->LinkQGenStatus, -1)", self.src)   # "never ran" at start

    def test_sample_passes_rssi(self):
        self.assertRegex(self.src, r"WlanIndicateLinkState\(Device, w->ConnPort, w->LinkQ\.tx, w->LinkQ\.rx, "
                                   r"\(UINT8\)\(q > 100u \? 100u : q\), rssi\)")


if __name__ == "__main__":
    unittest.main()
