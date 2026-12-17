"""W4 4b bus data path contract: the no-transmit checkpoint (probe stages 0x2000/0x4000)
cannot transmit, every DMA address is bounded by the staged window, and the data rings
are drained from the DPC under their own locks."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "drivers/wireless/windows"
BUS = (WIN / "bcmbus/BcmBus.c").read_text()
HDR = (WIN / "bcmbus/BcmBus.h").read_text()
PROBE = (WIN / "probe/AppleBcmProbe.c").read_text()


def body(sig, text=BUS):
    i = text.index(sig)
    return text[i:text.index("\n}\n", i)]


class W4Bus(unittest.TestCase):
    def test_stage_bits(self):
        self.assertIn("#define STAGE_RXPOST   0x2000u", HDR)
        self.assertIn("#define STAGE_FLOWRING 0x4000u", HDR)

    def test_no_tx_post_outside_bcmtxpost(self):
        # TX_POST is encoded in exactly one place, and nothing in the bus or probe calls it
        self.assertEqual(BUS.count("bcm_mb_encode_tx_post("), 1)
        self.assertIn("bcm_mb_encode_tx_post(", body("NTSTATUS BcmTxPost("))
        calls = [m.start() for m in re.finditer(r"BcmTxPost\(", BUS)]
        self.assertEqual(len(calls), 1)  # the definition only
        self.assertNotIn("BcmTxPost(", PROBE)
        self.assertNotIn("BcmTxSlotAlloc(", PROBE)
        chk = body("static VOID BcmNoTxCheck(")
        for forbidden in ["BcmTxPost", "tx_post", "join", "BCM_C_SET_SSID", '"wsec', '"wpa']:
            self.assertNotIn(forbidden, chk)

    def test_no_tx_check_order(self):
        chk = body("static VOID BcmNoTxCheck(")
        self.assertLess(chk.index("BcmDataStart(Device, Ctx)"), chk.index("BcmFlowCreate("))
        self.assertLess(chk.index("BcmFlowCreate("), chk.index("BcmFlowDelete("))
        self.assertLess(chk.index("BcmFlowDelete("), chk.index("BcmDataWriteReceipts(Device, Ctx)"))

    def test_window_bounds(self):
        start = body("NTSTATUS BcmDataStart(")
        self.assertLess(start.index("BcmInWindow(Ctx, Ctx->DataLa, Ctx->DataLen)"), start.index("BcmRxFillLocked(Ctx)"))
        tx = body("NTSTATUS BcmTxPost(")
        self.assertLess(tx.index("BcmInWindow(Ctx, la, DataLen)"), tx.index("bcm_mb_encode_tx_post("))
        # TX always from the bounce pool inside the data buffer (OS memory may be outside the window)
        self.assertIn("la = Ctx->DataLa + BCM_DATA_TX_OFF + (ULONGLONG)Slot * BCM_RX_BUF_LEN + Off;", tx)
        self.assertIn("Ctx->WinBase = wb;", BUS)

    def test_dpc_drains_data_rings_without_nested_locks(self):
        dpc = body("BcmEvtDpc(_In_ WDFINTERRUPT")
        self.assertIn("BcmDataDrain(ctx, BCM_RING_RX_COMPLETE);", dpc)
        self.assertIn("BcmDataDrain(ctx, BCM_RING_TX_COMPLETE);", dpc)
        self.assertIn("BcmFlowCompletion(ctx, &d);", dpc)
        drain = body("static VOID BcmDataDrain(")
        # the RX id is taken under RxLock and the lock released before the hook / return
        rx = drain[drain.index("BCM_MSG_RX_CMPLT"):drain.index("BCM_MSG_TX_STATUS")]
        self.assertLess(rx.index("KeReleaseSpinLock(&Ctx->RxLock, irql);"), rx.index("Ctx->RxHook("))
        self.assertLess(rx.index("KeReleaseSpinLock(&Ctx->RxLock, irql);"), rx.index("BcmDataReturnRx(Ctx, buf);"))
        self.assertIn("d.data_len > BCM_RX_BUF_LEN - BCM_RX_HEADROOM - off", rx)
        self.assertIn("BCM_RX_BUF_LEN + BCM_RX_HEADROOM;", body("static ULONG BcmRxFillLocked("))

    def test_flow_timeout_never_reuses_ring(self):
        for sig in ["NTSTATUS BcmFlowCreate(", "NTSTATUS BcmFlowDelete("]:
            b = body(sig)
            self.assertIn("STATUS_IO_TIMEOUT", b)
            self.assertIn("BCM_FLOW_LEAKED", b)

    def test_receipts_counts_only(self):
        r = body("VOID BcmDataWriteReceipts(")
        for line in r.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"Mac|DataVa|Bssid|->Flows\.f\[")


if __name__ == "__main__":
    unittest.main()
