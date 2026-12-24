"""W4 4b miniport data path contract: no transmission is reachable before W5 association,
TX is copied into the window-bounded bounce pool, RX is converted in place and returned via
the return context, packets go back to NetAdapter in ring order."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()


def body(sig):
    i = SRC.index(sig)
    return SRC[i:SRC.index("\n}\n", i)]


class W4Miniport(unittest.TestCase):
    def test_no_tx_before_association(self):
        # W5: Associated becomes 1 at exactly one place, after a successful association result
        sets = re.findall(r"InterlockedExchange\(&w->Associated, 1\)|->Associated\s*=\s*1", SRC)
        self.assertEqual(len(sets), 1)
        dc = body("static VOID WlanDoConnect(")
        self.assertLess(dc.index("if (as == WDI_ASSOC_STATUS_SUCCESS) {"), dc.index("InterlockedExchange(&w->Associated, 1);"))
        tx = body("static VOID WlanTxAdvance(")
        gate = tx.index("if (!InterlockedCompareExchange(&w->Associated, 0, 0) || !BcmBusCountryApplied(bus))")
        self.assertLess(gate, tx.index("BcmTxSlotAlloc("))
        self.assertLess(gate, tx.index("BcmTxPost("))
        self.assertLess(gate, tx.index("WlanWantFlow("))
        self.assertEqual(SRC.count("BcmTxPost("), 1)
        self.assertIn("InterlockedExchange(&w->Associated, 0);", body("NTSTATUS WlanEvtReleaseHardware("))

    def test_tx_bounce_and_order(self):
        tx = body("static VOID WlanTxAdvance(")
        self.assertIn("RtlCopyMemory(bounce + total, va, len);", tx)
        self.assertIn("if (len > BCM_RX_BUF_LEN - total)", tx)
        self.assertIn("bcm_frame_tx_from_80211(bounce, total, &t)", tx)
        self.assertNotIn("LogicalAddress", tx)
        ret = tx[tx.index("/* in-order return"):]
        self.assertIn("while (pr->BeginIndex != pr->NextIndex && Q->Done[pr->BeginIndex])", ret)
        hook = body("static VOID WlanTxStatusHook(")
        self.assertIn("(LONG)(v >> 16) == (q->Gen & 0x7fff)", hook)

    def test_rx_driver_managed(self):
        self.assertIn("NET_ADAPTER_RX_CAPABILITIES_INIT_DRIVER_MANAGED(&rx, WlanEvtReturnRxBuffer, BCM_RX_BUF_LEN, 1);", SRC)
        rx = body("static BOOLEAN WlanRxHook(")
        self.assertIn("bcm_frame_rx_rewrite(base, BCM_RX_BUF_LEN", rx)
        adv = body("static VOID WlanRxAdvance(")
        self.assertIn("NetPacketLayer2TypeIeee80211", adv)
        self.assertIn("(NET_FRAGMENT_RETURN_CONTEXT_HANDLE)(ULONG_PTR)(w->RxPend[i].Buf + 1u)", adv)
        self.assertIn("BcmDataReturnRx(BcmBusGetContext(g_WlanDevice), buf - 1u);", body("VOID WlanEvtReturnRxBuffer("))

    def test_exemption_recorded_and_flows_on_demand(self):
        tx = body("static VOID WlanTxAdvance(")
        self.assertIn("WifiExtensionGetExemptionAction(&Q->ExemptExt, idx)", tx)
        self.assertIn("NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME", SRC)
        self.assertIn("case WLAN_WORK_FLOW:", SRC)
        self.assertIn("BcmFlowCreate(bus, g_Fifo2Prio[f], 0, w->FlowDa[f], &id, &fw)", SRC)

    def test_receipts_counts_only(self):
        for line in SRC.splitlines():
            if "BcmWriteReceipt" in line and "Wlan" in line:
                self.assertNotRegex(line, r"Bssid|FlowDa|->Mac\b")


if __name__ == "__main__":
    unittest.main()
