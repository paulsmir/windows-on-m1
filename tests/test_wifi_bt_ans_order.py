"""U-14 tool (offline): read-only disk access, both orders, verdict on data equality."""
import io
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import wbt_ans_order as wa  # noqa: E402
import wbt000b_wlan_power as wb  # noqa: E402


class Disk:
    def __init__(self, corrupt_after_pcie=False):
        self.calls, self.mem, self.nvme_up, self.pcie_up = [], {}, False, False
        self.corrupt = corrupt_after_pcie
        self.exc = 0

    def get_exc_count(self):
        return self.exc

    def nvme_init(self):
        self.calls.append("nvme_init")
        self.nvme_up = True
        return 1

    def nvme_shutdown(self):
        self.calls.append("nvme_shutdown")
        self.nvme_up = False
        return 0

    def pcie_init(self):
        self.calls.append("pcie_init")
        self.pcie_up = True
        return 0

    def pcie_shutdown(self):
        self.calls.append("pcie_shutdown")
        self.pcie_up = False
        return 0

    def nvme_read(self, nsid, lba, bfr):
        assert self.nvme_up and nsid == 1
        data = bytes([lba & 0xFF]) * wa.BLOCK
        if self.corrupt and self.pcie_up:
            data = b"\xee" * wa.BLOCK
        self.mem[bfr] = data
        return 1

    def read32(self, addr):
        return 0xDE71CE55 if addr & 0xFFFF == 0x1300 else 0

    def write32(self, *a):
        raise AssertionError("the U-14 tool must not write MMIO")

    def readmem(self, addr, size):
        return self.mem[addr][:size]


class AnsOrder(unittest.TestCase):
    def go(self, disk):
        tmp = Path(tempfile.mkdtemp())
        rec = wb.Recorder(tmp / "r.json", out=io.StringIO())
        return wa.run(disk, disk.readmem, 0x1000, 0x27BCC0000, rec)

    def test_unaffected_and_order(self):
        d = Disk()
        r = self.go(d)
        self.assertEqual(r["verdict"], "SSD_UNAFFECTED")
        self.assertEqual(d.calls, ["nvme_init", "nvme_shutdown", "pcie_init", "nvme_init",
                                   "nvme_shutdown", "pcie_shutdown"])

    def test_never_pcie_shutdown_while_ans_is_up(self):
        d = Disk()
        orig = d.pcie_shutdown

        def guarded():
            assert not d.nvme_up, "pcie_shutdown with ANS initialised (EXP2434 phase 3)"
            return orig()
        d.pcie_shutdown = guarded
        self.assertEqual(self.go(d)["verdict"], "SSD_UNAFFECTED")

    def test_corruption_detected(self):
        self.assertEqual(self.go(Disk(corrupt_after_pcie=True))["verdict"], "SSD_DATA_DIFFERS")

    def test_no_write_or_flush_api_used(self):
        src = (ROOT / "tools/wifi_bt/wbt_ans_order.py").read_text()
        for forbidden in ("nvme_write", "nvme_flush", "write32", "writemem"):
            self.assertNotIn(forbidden, src)


if __name__ == "__main__":
    unittest.main()
