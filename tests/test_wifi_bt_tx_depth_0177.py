"""AppleBcmWlan 0.1.75.0: deeper TX queue (packets returned after the copy), batched doorbells, ring receipts.

The Windows packet ring has 256 entries (receipt WlanTxRingElements) and one 802.11ax aggregate can hold 256
packets.  The driver copies every frame into its own pool, so a packet can go back to Windows at once and the
depth is the pool's, not the ring's.  The risk of that change is a lost wake-up when the pool runs empty: the
model below runs every interleaving of the three code paths."""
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


def stuck_states(clear_in_wake, enable_rechecks):
    """Every interleaving of the send pass, the framework's notification switch, the DPC (frees slots, then the hook)
    and one extra pass Windows starts by itself.  A notification that arrives while the framework is not waiting for
    one is taken as swallowed.  Returns the number of end states where a packet waits, there is room, and nobody
    will ever run the pass."""
    wake = ["rd_blocked", "rd_room", "take"] + (["clear"] if clear_in_wake else []) + ["deliver"]
    frame = ([] if clear_in_wake else ["clear"]) + ["test", "block", "arm"] + (wake if enable_rechecks else [])
    dpc = ["free"] + wake
    start = dict(fp=0, dp=0, fskip=False, dskip=False, room=False, blocked=False, notify=False, armed=False,
                 woken=False, waits=False, extra=1)
    todo, seen, bad = [start], set(), 0

    def step(s, op, who):
        s = dict(s)
        s[who] += 1
        skip = "fskip" if who == "fp" else "dskip"
        if op in ("rd_blocked", "rd_room", "take", "clear", "deliver") and s[skip]:
            return s
        if op == "free":
            s["room"] = True
        elif op == "test":
            s["waits"] = not s["room"]
        elif op == "block":
            s["blocked"] = s["blocked"] or s["waits"]
        elif op == "arm":
            s["armed"] = s["notify"] = True
        elif op == "clear":
            s["blocked"] = False
        elif op == "rd_blocked":
            s[skip] = not s["blocked"]
        elif op == "rd_room":
            s[skip] = not s["room"]
        elif op == "take":
            s[skip] = not s["notify"]
            s["notify"] = False
        elif op == "deliver" and s["armed"]:
            s["woken"] = True
        return s

    while todo:
        s = todo.pop()
        key = tuple(sorted(s.items()))
        if key in seen:
            continue
        seen.add(key)
        nxt = []
        if s["dp"] < len(dpc):
            nxt.append(step(s, dpc[s["dp"]], "dp"))
        if s["fp"] < len(frame):
            nxt.append(step(s, frame[s["fp"]], "fp"))
        else:
            if s["woken"]:
                nxt.append(dict(s, fp=0, fskip=False, woken=False, armed=False))
            if s["extra"]:
                nxt.append(dict(s, fp=0, fskip=False, armed=False, extra=0))
        if not nxt and s["waits"] and s["room"]:
            bad += 1
        todo += nxt
    return bad


class TxDepth(unittest.TestCase):
    def test_model_no_lost_wakeup(self):
        self.assertEqual(stuck_states(clear_in_wake=False, enable_rechecks=True), 0)
        # the model can see the faults it guards against
        self.assertGreater(stuck_states(clear_in_wake=False, enable_rechecks=False), 0)
        self.assertGreater(stuck_states(clear_in_wake=True, enable_rechecks=True), 0)

    def test_code_is_the_model(self):
        wake = body(MP, "static BOOLEAN WlanTxWake(")
        self.assertLess(wake.index("w->TxBlocked"), wake.index("BcmTxRoom(bus, "))
        self.assertLess(wake.index("BcmTxRoom(bus, "), wake.index("InterlockedCompareExchange(&Q->Notify, 0, 1) == 1"))
        self.assertNotIn("InterlockedExchange(&w->TxBlocked", wake)     # only a new pass clears it
        adv = body(MP, "static VOID WlanTxAdvance(")
        self.assertLess(adv.index("InterlockedExchange(&w->TxBlocked, 0);"), adv.index("while (pr->NextIndex"))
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
        self.assertIn("if (early) {\n                Q->Done[idx] = 1;", ok)
        hook = body(MP, "static VOID WlanTxStatusHook(")
        self.assertLess(hook.index("if (!v)"), hook.index("q->Done[idx] = 1;"))
        self.assertIn('BcmParamDwordOr(WdfDeviceGetDriver(Device), L"TxEarlyDone", 1, 0)', MP)       # default: as before
        self.assertIn('bcm_tx_bell_key(BcmParamDwordOr(WdfDeviceGetDriver(Device), L"TxBellBatch", BCM_TX_BELL_MAX, 1))', MP)
        d0 = body(MP, "NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(")
        self.assertLess(d0.index('L"TxEarlyDone"'), d0.index("BcmDataStart(Device, bus)"))
        self.assertLess(d0.index('L"TxBellBatch"'), d0.index("BcmDataStart(Device, bus)"))

    def test_start_switches_survive_the_receipt_clear(self):
        """EXP3291: BcmClearReceipts deletes every device-key value (but Wdf*) in PrepareHardware, so a value read from
        that key later in the same start is always absent.  What a start reads must come from the service's Parameters."""
        clr = body(BUS, "static VOID BcmClearReceipts(")
        self.assertIn("PLUGPLAY_REGKEY_DEVICE", clr)
        self.assertIn("ZwDeleteValueKey(h, &name)", clr)
        self.assertIn("BcmClearReceipts(Device);", body(BUS, "BcmBusPrepareHardware("))
        for sig in ("NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(", "NTSTATUS WlanEvtPrepareHardware("):
            self.assertNotRegex(body(MP, sig), r"WlanReadVar(Or)?\(", sig)
        par = body(BUS, "ULONG BcmParamDwordOr(")
        self.assertIn("WdfDriverOpenParametersRegistryKey(", par)
        self.assertNotIn("PLUGPLAY_REGKEY_DEVICE", par)

    def test_waiting_is_bounded_by_time(self):
        al = body(BUS, "PUCHAR BcmTxSlotAlloc(")
        self.assertIn("!Ctx->TxDeep || bcm_txq_admit(&Ctx->Txq, BcmNowUs())", al)
        self.assertIn("bus->TxDeep = w->TxEarly", MP)
        room = body(BUS, "BOOLEAN BcmTxRoom(")
        self.assertIn("(!Ctx->TxDeep || bcm_txq_room(&Ctx->Txq, BcmNowUs()))", room)
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        self.assertLess(tx.index("STATUS_DEVICE_BUSY"), tx.index("bcm_txq_post(&Ctx->Txq, Slot, DataLen + 14u, BcmNowUs())"))
        self.assertLess(tx.index("bcm_txq_post("), tx.index("BcmTxBellLocked("))
        self.assertIn("bcm_txq_done(&Ctx->Txq, (uint32_t)slot, ", body(BUS, "static VOID BcmDataDrain("))
        self.assertIn("bcm_txq_forget(&Ctx->Txq);", body(BUS, "VOID BcmBusDeleteFlows("))
        self.assertIn("bcm_txq_reset(&Ctx->Txq);", body(BUS, "NTSTATUS BcmDataStart("))

    def test_stop_reset_and_trap(self):
        # a stopped data path is never "room": the sender would be woken in a loop until its queue is cancelled
        room = body(BUS, "BOOLEAN BcmTxRoom(")
        self.assertIn("InterlockedCompareExchange(&Ctx->DataUp, 0, 0) && BcmBusHwOk(Ctx)", room)
        # the copies live in the device's buffer: freed only at release, after the readers stopped and DMA is off
        self.assertEqual(BUS.count("WdfObjectDelete(ctx->DataCb)"), 1)
        rel = body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)")
        for first in ("BcmBusStopReaders(Device, ctx)", "BcmBusQuiesceChip(Device, ctx)", "BcmBusMasterOff(ctx)"):
            self.assertLess(rel.index(first), rel.index("WdfObjectDelete(ctx->DataCb)"))
        self.assertIn("FlowLock", body(BUS, "VOID BcmBusStopReaders("))
        # the pool is handed out anew only after the firmware was loaded again
        d0 = body(MP, "NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(")
        self.assertLess(d0.index("BcmBusD0EntryPostInterruptsEnabled(Device)"), d0.index("BcmDataStart(Device, bus)"))
        self.assertNotIn("BcmTxSlotFree(", BUS.split("VOID BcmTxSlotFree(")[0])     # no early reuse in the bus

    def test_queue_not_used_after_destroy(self):
        for sig in ("static VOID WlanTxStatusHook(", "VOID WlanEvtLiveTimer("):
            f = body(MP, sig)
            a = f.index("KeAcquireSpinLock(&w->TxQueueLock, &irql);")
            self.assertLess(a, f.index("WlanQueueGetContext(w->TxQueue)"))
            self.assertLess(f.index("WlanTxWake("), f.rindex("KeReleaseSpinLock(&w->TxQueueLock, irql);"))
        de = body(MP, "static VOID WlanEvtQueueDestroy(")
        i = de.index("w->TxQueue = NULL;")
        self.assertLess(de.index("KeAcquireSpinLock(&w->TxQueueLock, &irql);"), i)
        self.assertLess(i, de.index("KeReleaseSpinLock(&w->TxQueueLock, irql);"))
        self.assertLess(de.index("KeReleaseSpinLock(&w->TxQueueLock, irql);"), de.index("ExFreePoolWithTag("))
        self.assertEqual(MP.count("KeInitializeSpinLock(&WlanGetContext(device)->TxQueueLock);") +
                         MP.count("KeInitializeSpinLock(&w->TxQueueLock);"), 1)
        # no lock is held when the hook is called, so TxQueueLock -> FlowLock is the only order
        dr = body(BUS, "static VOID BcmDataDrain(")
        h = dr.index("Ctx->TxStatusHook(")
        self.assertGreater(dr.rindex("KeReleaseSpinLock(&Ctx->FlowLock", 0, h), dr.rindex("KeAcquireSpinLock(&Ctx->FlowLock", 0, h))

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
        for r in ("TxInFlightMax", "TxWaitAvgUs", "TxWaitMaxUs", "RxFreeMin", "RxPostedMin", "RxStarved"):
            self.assertIn(f'L"{r}"', BUS)
        for r in ("TxEarlyDoneUsed", "TxBellBatchUsed", "TxEarlyReturned", "TxWakes", "TxRescues", "LinkRateTxMbps", "LinkRateRxMbps"):
            self.assertIn(f'L"{r}"', MP)


if __name__ == "__main__":
    unittest.main()
