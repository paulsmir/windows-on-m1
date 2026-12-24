"""AppleBcmWlan 0.1.75.0: deeper TX queue (packets returned after the copy), batched doorbells, ring receipts.

The Windows packet ring has 256 entries (receipt WlanTxRingElements) and one 802.11ax aggregate can hold 256
packets.  The driver copies every frame into its own pool, so a packet can go back to Windows at once and the
depth is the pool's, not the ring's.  The risk of that change is a lost wake-up when the pool runs empty: the
model below runs every interleaving of the three code paths."""
import itertools
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / "drivers/wireless"
MP = (W / "windows/miniport/AppleBcmWlan.cpp").read_text()
BUS = (W / "windows/bcmbus/BcmBus.c").read_text()


def body(src, sig):
    i = src.index(sig)
    return src[i:src.index("\n}\n", i)]


def lost_wakeups(enable_rechecks):
    """Advance (sees no room, sets Blocked, returns), then the framework enables notifications; the DPC frees
    slots and runs the hook at any point.  Returns the interleavings that end blocked, with room, un-notified."""
    adv = ["block", "enable"] + (["recheck"] if enable_rechecks else [])
    dpc = ["free", "hook"]
    lost = []
    for pos in itertools.combinations(range(len(adv) + len(dpc)), len(dpc)):
        a, d = iter(adv), iter(dpc)
        order = [next(d) if i in pos else next(a) for i in range(len(adv) + len(dpc))]
        room = blocked = notify = woken = False
        for s in order:
            if s == "free":
                room = True
            elif s == "block":
                blocked = True
            elif s == "enable":
                notify = True
            elif blocked and room and notify:      # "hook" and "recheck": the same WlanTxWake
                notify = blocked = False
                woken = True
        if not woken:
            lost.append(order)
    return lost


class TxDepth(unittest.TestCase):
    def test_model_no_lost_wakeup(self):
        self.assertEqual(lost_wakeups(True), [])
        self.assertTrue(lost_wakeups(False))       # the model can see the fault it guards against

    def test_code_is_the_model(self):
        wake = body(MP, "static BOOLEAN WlanTxWake(")
        self.assertLess(wake.index("w->TxBlocked"), wake.index("BcmTxRoom(bus, "))
        self.assertLess(wake.index("BcmTxRoom(bus, "), wake.index("InterlockedCompareExchange(&Q->Notify, 0, 1) == 1"))
        self.assertLess(wake.index("&Q->Notify, 0, 1) == 1"), wake.index("InterlockedExchange(&w->TxBlocked, 0)"))
        en = body(MP, "VOID WlanEvtQueueSetNotificationEnabled(")
        self.assertLess(en.index("InterlockedExchange(&q->Notify"), en.index("WlanTxWake(q)"))
        self.assertIn("WlanTxWake(q)", body(MP, "static VOID WlanTxStatusHook("))
        # the second line of defence, counted: must stay 0
        lt = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn("TxRescues", lt)

    def test_blocked_set_on_both_busy_exits(self):
        adv = body(MP, "static VOID WlanTxAdvance(")
        self.assertEqual(adv.count("WlanTxBlock(w, "), 2)
        for m in re.finditer(r"WlanTxBlock\(w, ", adv):
            self.assertIn("break;", adv[m.start():m.start() + 160])

    def test_early_return_only_for_copied_non_eapol(self):
        adv = body(MP, "static VOID WlanTxAdvance(")
        e = adv.index("early = w->TxEarly && !(t.eth[12] == 0x88 && t.eth[13] == 0x8e)")
        self.assertLess(adv.index("RtlCopyMemory(bounce + total, va, len);"), e)
        self.assertLess(e, adv.index("BcmTxPost("))
        self.assertIn("early ? NULL : (PVOID)", adv)       # no ring index travels with an early packet
        ok = adv[adv.index("InterlockedIncrement(&w->TxPosted);"):]
        self.assertIn("if (early)\n                Q->Done[idx] = 1;", ok)
        hook = body(MP, "static VOID WlanTxStatusHook(")
        self.assertLess(hook.index("if (!v)"), hook.index("q->Done[idx] = 1;"))
        self.assertIn('WlanReadVarOr(Device, L"TxEarlyDone", 1, 1)', MP)

    def test_every_pass_ends_with_a_doorbell(self):
        adv = body(MP, "static VOID WlanTxAdvance(")
        loop = adv.index("while (pr->NextIndex != pr->EndIndex)")
        flush = adv.index("BcmTxFlush(bus);")
        self.assertLess(loop, flush)
        self.assertLess(flush, adv.index("/* in-order return"))
        self.assertNotIn("return;", adv[loop:flush])
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        self.assertIn("bcm_tx_bell_due(Ctx->TxBellBatch, ++Ctx->TxUnrung[FlowId], eapol)", tx)
        bell = body(BUS, "static VOID BcmTxBellLocked(")
        self.assertLess(bell.index("BcmIdxWr16("), bell.index("BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);"))
        self.assertLess(bell.index("BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);"), bell.index("InterlockedIncrement(&Ctx->TxBells);"))
        dele = body(BUS, "NTSTATUS BcmFlowDelete(")
        self.assertLess(dele.index("BcmTxBellLocked("), dele.index("bcm_flow_delete_begin("))
        self.assertIn("Ctx->TxUnrung[flow] = 0;", body(BUS, "NTSTATUS BcmFlowCreate("))
        fl = body(BUS, "VOID BcmTxFlush(")
        self.assertIn("BcmBusHwOk(Ctx)", fl)

    def test_receipts(self):
        for r in ("TxInFlightMax", "TxBellBatch", "RxFreeMin", "RxPostedMin", "RxStarved"):
            self.assertIn(f'L"{r}"', BUS)
        for r in ("TxEarlyReturned", "TxWakes", "TxRescues", "LinkRateTxMbps", "LinkRateRxMbps"):
            self.assertIn(f'L"{r}"', MP)


if __name__ == "__main__":
    unittest.main()
