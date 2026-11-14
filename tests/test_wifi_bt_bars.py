"""G1b BAR sizing (offline): decode, restore, refusal on enabled decode/bus mastering."""
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
sys.path.insert(0, str(ROOT / "tests"))
import wbt_bars as wb  # noqa: E402
from test_wifi_bt_wbt000b import synthetic  # noqa: E402

ROW = json.loads((ROOT / "config/wireless-machines.json").read_text())["machines"]["j313"]
ECAM, PORT = 0x690000000, 0x681000000


class Bench:
    """Link up after pcie_init; fn0/fn1 with 64-bit BAR0 (32 KiB) and BAR2 (4 MiB)."""

    SIZES = {0: (0x8000, 0x4), 2: (0x400000, 0x4)}  # bar index -> (size, type bits)

    def __init__(self, command=0):
        self.exc, self.up, self.busno, self.writes = 0, False, 0, []
        self.bars = {fn: [0] * 6 for fn in (0, 1)}
        self.sizing = {fn: [False] * 6 for fn in (0, 1)}
        self.command = command

    def get_exc_count(self):
        return self.exc

    def pcie_init(self):
        self.up = True
        return 0

    def pcie_shutdown(self):
        self.up = False
        return 0

    def _bar(self, fn, i):
        if self.sizing[fn][i]:
            if i in self.SIZES:
                size, t = self.SIZES[i]
                return (~(size - 1) & 0xFFFFFFFF) | t
            if i - 1 in self.SIZES:
                return 0xFFFFFFFF  # upper half of a 64-bit BAR below 4 GiB size
            return 0
        return self.bars[fn][i] | (self.SIZES[i][1] if i in self.SIZES else 0)

    def write32(self, addr, val):
        self.writes.append((addr, val))
        if addr == ECAM + 0x18:
            self.busno = val
            return
        off = addr - ECAM
        bus, fn, reg = off >> 20, (off >> 12) & 7, off & 0xFFF
        if bus == 1 and 0x10 <= reg < 0x28:
            i = (reg - 0x10) // 4
            self.sizing[fn][i] = val == 0xFFFFFFFF
            if val != 0xFFFFFFFF:
                self.bars[fn][i] = val & ~0xF if i in self.SIZES else val

    def read32(self, addr):
        if addr == PORT + 0x208:
            return 0x99000001 if self.up else 0xA9000200
        off = addr - ECAM
        if 0 <= off < 0x10000000:
            bus, fn, reg = off >> 20, (off >> 12) & 7, off & 0xFFF
            if bus == 0:
                return {0: 0x100C106B, 0x18: self.busno}.get(reg, 0)
            if bus == 1 and self.up and ((self.busno >> 8) & 0xFF) == 1:
                if reg == 0:
                    return [0x442514E4, 0x5F6914E4][fn]
                if reg == 4:
                    return self.command
                if 0x10 <= reg < 0x28:
                    return self._bar(fn, (reg - 0x10) // 4)
            return 0xFFFFFFFF
        return 0


class Bars(unittest.TestCase):
    def test_sizes_decoded_and_restored(self):
        b = Bench()
        r = wb.run(b, ROW, synthetic())
        self.assertEqual(r["verdict"], "BARS_SIZED")
        bars = r["functions"]["wlan"]["bars"]
        self.assertEqual([(x["bar"], x["kind"], x["size"]) for x in bars],
                         [(0, "mem64", "0x8000"), (2, "mem64", "0x400000")])
        self.assertTrue(r["functions"]["bt"]["restored_ok"])
        self.assertEqual(b.busno, 0)
        self.assertFalse(b.up, "pcie_shutdown at the end")
        self.assertFalse(any(a == ECAM + (1 << 20) + 4 for a, _ in b.writes), "COMMAND never written")

    def test_enabled_function_is_skipped(self):
        r = wb.run(Bench(command=0x6), ROW, synthetic())
        self.assertIn("skipped", r["functions"]["wlan"])
        self.assertEqual(r["verdict"], "BAR_RESTORE_MISMATCH")

    def test_decode_types(self):
        bars = wb.decode_bars([0xC, 0, 0x1, 0, 0, 0], [0xFFFF800C, 0xFFFFFFFF, 0xFFFFFF01, 0, 0, 0])
        self.assertEqual(bars[0], {"bar": 0, "kind": "mem64", "prefetchable": True, "base": "0x0",
                                   "size": "0x8000"})
        self.assertEqual(bars[1]["kind"], "io")


if __name__ == "__main__":
    unittest.main()
