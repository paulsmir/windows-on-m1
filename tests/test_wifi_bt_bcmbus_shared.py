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

    def test_bus_functions_live_in_bcmbus(self):
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        for fn in BUS_FUNCS:
            self.assertRegex(text, r"\n(static\s+)?\w+\s*\n?" + fn + r"\s*\(", fn)


if __name__ == "__main__":
    unittest.main()
