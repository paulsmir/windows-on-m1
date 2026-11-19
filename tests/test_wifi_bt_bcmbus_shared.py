"""W1a contract: the bus/firmware layer exists once (drivers/wireless/windows/bcmbus) and every
Windows wireless driver links it; no driver carries its own copy of the bus logic."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "drivers/wireless/windows"
BUS_FUNCS = ["BcmDownload", "BcmMsgbufUp", "BcmIoctl", "BcmPreinit", "BcmScan", "BcmEvtIsr", "BcmEvtDpc"]


class SharedBus(unittest.TestCase):
    def drivers(self):
        return [p for p in WIN.iterdir() if p.is_dir() and p.name != "bcmbus" and list(p.glob("*.vcxproj"))]

    def test_every_driver_links_bcmbus(self):
        ds = self.drivers()
        self.assertTrue(ds)
        for d in ds:
            proj = next(d.glob("*.vcxproj")).read_text()
            self.assertIn(r'<ClCompile Include="..\bcmbus\BcmBus.c" />', proj, d.name)
            self.assertIn(r"..\bcmbus;", proj, d.name)

    def test_no_driver_defines_bus_functions(self):
        for d in self.drivers():
            for src in list(d.glob("*.c")) + list(d.glob("*.cpp")):
                text = src.read_text()
                for fn in BUS_FUNCS:
                    self.assertNotRegex(text, r"\n(static\s+)?\w+\s+" + fn + r"\s*\(", f"{src.name}: {fn}")

    def test_receipts_cleared_first_at_load(self):
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        prep = text[text.index("NTSTATUS\nBcmBusPrepareHardware("):]
        self.assertLess(prep.index("BcmClearReceipts(Device);"), prep.index('BcmWriteReceipt(Device, L"ProbeVersion"'))
        clr = text[text.index("static VOID BcmClearReceipts("):]
        self.assertIn("vi->Name[0] == L'W' && vi->Name[1] == L'd' && vi->Name[2] == L'f'", clr)

    def test_scan_parse_rejections_counted_per_rule(self):
        """EXP2523: ScanParseErrors 1 of 12 without a name; each rule now has its own counter
        and the first rejection's shape is recorded without address or bss_info bytes."""
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        ev = text[text.index("static VOID BcmScanEvent("):]
        ev = ev[:ev.index("\n}\n")]
        self.assertIn("BcmScanParseReject(Ctx, (ULONG)(-rc), Buf, Len, NULL, NULL, 0);", ev)
        self.assertIn("BcmScanParseReject(Ctx, (ULONG)(3 - rc), Buf, Len, &ev, ev.data, ev.datalen);", ev)
        rej = text[text.index("static VOID BcmScanParseReject("):]
        rej = rej[:rej.index("\n}\n")]
        # only header bytes 19..23 (OUI/subtype) are read from the raw buffer: never 0..11 (DA/SA)
        idx = sorted(set(int(i) for i in re.findall(r"Buf\[(\d+)\]", rej)))
        self.assertEqual(idx, [19, 20, 21, 23])
        self.assertNotIn("bssid", rej.lower())
        self.assertNotIn("ssid", rej.lower())
        wr = text[text.index("VOID BcmBusWriteScanParseReceipts("):]
        for name in ["ScanParseEvShort", "ScanParseEvOui", "ScanParseEvDatalen", "ScanParseResShort",
                     "ScanParseResBuflen", "ScanParseResCount", "ScanParseResBilen", "ScanParseFirstRule"]:
            self.assertIn(f'L"{name}"', wr)
        scan = text[text.index("static VOID BcmScan("):]
        self.assertIn("BcmBusWriteScanParseReceipts(Device, Ctx);", scan)
        mp = (WIN / "miniport/AppleBcmWlan.cpp").read_text()
        self.assertIn("BcmBusWriteScanParseReceipts(device, bus);", mp)

    def test_escan_owned_by_unique_sync_id(self):
        """EXP2524: after an accepted abort, later escans ended at once.  Each escan now
        carries its own sync_id; an earlier scan's events are dropped, idle events counted."""
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        run = text[text.index("ULONG BcmBusEscanRunEx("):]
        run = run[:run.index("\n}\n")]
        self.assertNotIn("bcm_escan_build(prm", run)
        # 0.1.28.0: the list form carries the same per-scan sync_id
        self.assertIn("bcm_escan_build_list_ssids(prm, sizeof(prm), ver, syncId,", run)   # 0.1.70.4: + directed SSIDs
        self.assertLess(run.index("syncId = bcm_scan_sm_arm(&Ctx->ScanSm);"),
                        run.index("InterlockedExchange(&Ctx->ScanActive, 1);"))
        self.assertLess(run.index("InterlockedExchange(&Ctx->ScanActive, 0);"),
                        run.index("bcm_scan_sm_disarm(&Ctx->ScanSm);"))
        ev = text[text.index("static VOID BcmScanEvent("):]
        ev = ev[:ev.index("\n}\n")]
        idle = ev[:ev.index("Ctx->ScanEvents++;")]
        self.assertIn("bcm_scan_sm_event(&Ctx->ScanSm", idle)
        self.assertNotIn("ScanHook", idle)
        self.assertNotIn("ScanDone", idle)
        self.assertIn("if (act == BCM_SCAN_EV_STALE || act == BCM_SCAN_EV_IDLE)\n        return;", ev)
        self.assertLess(ev.index("BCM_SCAN_EV_STALE"), ev.index("Ctx->ScanFinal = ev.status;"))
        dpc = text[text.index("BcmEvtDpc(_In_ WDFINTERRUPT"):]
        self.assertNotIn("if (InterlockedCompareExchange(&ctx->ScanActive, 0, 0))\n                    BcmScanEvent", dpc)
        wr = text[text.index("VOID BcmBusWriteScanParseReceipts("):]
        for name in ["ScanIdStale", "ScanIdUnknown", "ScanIdNone", "ScanIdleFinals", "ScanIdleLastId", "ScanRing"]:
            self.assertIn(f'L"{name}"', wr)
        self.assertIn("bcm_scan_sm_init(&Ctx->ScanSm);", text)
        self.assertIn("BcmBusNoteScanAbort(Ctx);", run)

    def test_host_side_abort_order(self):
        """EXP2525: the aborted scan waited out the 15 s host timeout.  rev 5 drops the
        request first, then sends the firmware abort, then returns (brcmfmac order)."""
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        run = text[text.index("ULONG BcmBusEscanRunEx("):]
        run = run[:run.index("\n}\n")]
        ab = run[run.index("if (InterlockedExchange(&Ctx->ScanAbortReq, 0))"):]
        ab = ab[:ab.index("break;")]
        order = ["InterlockedExchange(&Ctx->ScanActive, 0);", "bcm_scan_sm_abort(&Ctx->ScanSm);",
                 "Ctx->ScanFinal = BCM_SCAN_FINAL_HOST_ABORT;", "BcmIoctl(Ctx, BCM_C_SCAN"]
        pos = [ab.index(o) for o in order]
        self.assertEqual(pos, sorted(pos))
        mp = (WIN / "miniport/AppleBcmWlan.cpp").read_text()
        pump = mp[mp.index("static VOID WlanScanPump("):]
        pump = pump[:pump.index("\n}\n")]
        self.assertNotIn("BCM_C_SCAN", pump)
        self.assertIn("BcmBusRequestScanAbort(BcmBusGetContext(Device));", mp)
        self.assertLess(mp.index("InterlockedExchange(&bus->ScanAbortReq, 0);  /* before the transaction is visible */"),
                        mp.index("InterlockedExchange((volatile LONG *)&w->ScanTransaction, (LONG)(self ? 0u : work->Hdr.TransactionId));"))

    def test_event_buffers_reposted_from_dpc_under_lock(self):
        """rev 5 change B: event buffers go back from the DPC, as brcmfmac's completion path;
        every control-submit ring writer holds CtrlLock."""
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        dpc = text[text.index("BcmEvtDpc(_In_ WDFINTERRUPT"):]
        dpc = dpc[:dpc.index("\n}\n")]
        self.assertIn("BcmPostBuffers(ctx, 0, evMask)", dpc)
        self.assertNotIn("InterlockedOr(&ctx->EventRepost, (LONG)(1u << (d.request_id - 0x100u)));", dpc)
        post = text[text.index("ULONG BcmPostBuffers("):]
        post = post[:post.index("\n}\n")]
        self.assertIn("KeAcquireSpinLock(&Ctx->CtrlLock, &irql);", post)
        io = text[text.index("NTSTATUS BcmIoctl("):]
        io = io[:io.index("\n}\n")]
        self.assertLess(io.index("KeAcquireSpinLock(&Ctx->CtrlLock, &irql);"), io.index("bcm_mb_encode_ioctl("))
        self.assertLess(io.index("BcmRingBell(Ctx, cs);"), io.index("KeReleaseSpinLock(&Ctx->CtrlLock, irql);\n    timeout"))
        self.assertIn("KeInitializeSpinLock(&Ctx->CtrlLock);", text)
        # the only unlocked writer left is the init-time buffer post before any event can arrive
        self.assertEqual(text.count("bcm_mb_encode_buf_post("), 2)

    def test_bus_functions_live_in_bcmbus(self):
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        for fn in BUS_FUNCS:
            self.assertRegex(text, r"\n(static\s+)?\w+\s*\n?" + fn + r"\s*\(", fn)


if __name__ == "__main__":
    unittest.main()
