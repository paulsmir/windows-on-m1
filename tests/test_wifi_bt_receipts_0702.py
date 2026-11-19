"""0.1.70.2 (receipts only) wiring: the sliding-window TX-status episodes, the connect request
masks / class / BSS MFP class, the scan SSID count and the idle-second counter.  The logic is
host-tested in common/tests (test_bcm_msgbuf.c test_txwin_and_idle, test_bcm_join.c
test_algo_masks); this checks that each receipt is written from the intended source."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()
BUS = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()


def body(src, sig):
    return re.search(re.escape(sig) + r".*?\n\}\n", src, re.S).group(0)


class Receipts0702(unittest.TestCase):
    def test_txwin_in_the_burst_tick(self):
        tick = body(BUS, "static VOID BcmTxBurstTick(")
        self.assertIn("bcm_txwin_tick(&Ctx->TxWin,", tick)
        for n in ('L"TxWinEpisodes"', 'L"TxWinFirst"', 'L"TxWinLast"', 'L"TxWinActive"'):
            self.assertIn(n, tick)
        mark = body(BUS, "VOID BcmBusAssocMark(")
        self.assertIn("bcm_txwin_reset(&Ctx->TxWin)", mark)

    def test_connect_request_receipts(self):
        self.assertIn("bcm_auth_mask(", MINI)
        self.assertIn("bcm_cipher_mask16(", MINI)
        for n in ("WlanConnAuthMask", "WlanConnCipherMask", "WlanConnClass", "WlanConnBssMfp",
                  "WlanScanSsidCount", "WlanIdleSecLastMin", "WlanIdleSecTotal"):
            self.assertIn(f'L"{n}"', MINI, n)
        # the BSS MFP class is recorded where it is computed, before any refusal
        conn = MINI[MINI.index("mfp = bcm_rsn_mfp(rsn,"):]
        self.assertLess(conn.index("ConnBssMfp"), conn.index("ihv = 0x12;"))
        scan = MINI[MINI.index("case WDI_TASK_SCAN: {"):]
        self.assertLess(scan.index("params.SSIDList.ElementCount"), scan.index("CleanupParsedWdiTaskScanToIhv(&params)"))

    def test_idle_counter_in_live_tick(self):
        tick = body(MINI, "VOID WlanEvtLiveTimer(")
        self.assertIn("bcm_idle_tick(&w->Idle,", tick)


if __name__ == "__main__":
    unittest.main()
