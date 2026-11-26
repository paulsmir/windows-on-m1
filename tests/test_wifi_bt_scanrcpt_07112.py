"""0.1.71.2 (EXP2977 A2: NO_VISIBLE_AP with no channel evidence): receipts only.
Per Windows scan: results reported on the last join channel, results reported, channels scanned
passively, channels requested (bcm_scan_ring); since the last radio up: scans and join-channel
results; both rings on a driver-start monotonic ms base.  Nothing here may change what is scanned,
queued, flushed or indicated.  Packing and the passive count are host-tested in
test_bcm_msgbuf.c test_scan_receipts."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()


def body(src, start):
    i = src.index(start)
    j = src.index("\n}\n", i)
    return src[i:j]


def case(src, label):
    i = src.index(label)
    j = src.index("            break;\n        }\n", i)
    return src[i:j]


class ScanReceipts07112(unittest.TestCase):
    def test_hook_counts_only_after_a_successful_queue(self):
        h = body(MINI, "static VOID WlanScanHook(")
        # the match is computed from the entry before it is handed to the queue (the worker may
        # pop it as soon as the lock drops); the counters move only after InsertTailList
        m = h.index("onJoin = e->Channel == (UINT8)InterlockedCompareExchange(&w->JoinChannel, 0, 0) &&")
        ins = h.index("InsertTailList(&w->BssQueue, &e->Link);")
        c1 = h.index("InterlockedIncrement(&w->ScanCurBss);")
        c2 = h.index("InterlockedIncrement(&w->ScanCurJoinBss);")
        self.assertLess(m, ins)
        self.assertLess(ins, c1)
        self.assertLess(ins, c2)
        # the queue logic is unchanged: same limit, same drop path
        self.assertIn("if (w->BssQueued >= WLAN_BSS_QUEUE_MAX) {", h)

    def test_scan_ring_push_per_scan(self):
        c = case(MINI, "        case WLAN_WORK_SCAN: {")
        self.assertIn("InterlockedExchange(&w->ScanCurBss, 0);", c)
        self.assertIn("InterlockedExchange(&w->ScanCurJoinBss, 0);", c)
        self.assertIn("bcm_scan_passive_count(", c)
        push = c.index("bcm_scan_ring_push(&w->ScanRing, WlanMonoMs(w), final,")
        self.assertLess(push, c.index("WDI_INDICATION_SCAN_COMPLETE"))
        # pushed after the escan and the flush, so the counts are complete for that scan
        self.assertLess(c.index("WlanFlushBss(device, TRUE);"), push)

    def test_since_radio_up(self):
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        self.assertIn("WlanScanSinceUpReset(w);", c)
        self.assertIn("WlanScanSinceUpReset(w);", body(MINI, "NTSTATUS WlanEvtD0EntryPostInterruptsEnabled("))

    def test_monotonic_base(self):
        f = body(MINI, "static ULONG WlanMonoMs(")
        self.assertIn("KeQueryInterruptTime() - w->DrvT0", f)
        self.assertIn("w->DrvT0 = KeQueryInterruptTime();", MINI)
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        self.assertIn("(uint32_t)InterlockedCompareExchange(&w->ResetTasks, 0, 0), WlanMonoMs(w));", c)
        self.assertNotIn("BcmBusNowMs(bus));\n            WlanIndicateRadioStatus", c)

    def test_receipts(self):
        for r in ("WlanScanRing", "WlanScanRingSeq", "WlanScansSinceUp", "WlanScanJoinBssSinceUp",
                  "WlanScanJoinKey", "WlanMonoMs"):
            self.assertIn('L"%s"' % r, MINI)
        # channel and counts only: no SSID / BSSID / address in any new receipt line
        for line in MINI.splitlines():
            if re.search(r'L"WlanScan(Ring|JoinKey|JoinBss|sSinceUp)', line):
                self.assertNotRegex(line, r"Ssid|Bssid|Address|->Frame")


if __name__ == "__main__":
    unittest.main()
