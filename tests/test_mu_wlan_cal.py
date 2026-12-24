"""The Wi-Fi calibration from the platform: the SSDT that Mu's AppleWirelessDataDxe builds at
ReadyToBoot (drivers/wifi-bt/mu-wireless/wlan_acpi_cal.c, built here with the host compiler).
Synthetic blobs only; on a bench host the real blob is searched in the repository files."""
import ctypes
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/wifi-bt/mu-wireless"
FIXTURE = ROOT / "tests/fixtures/wlan_pci1_mac_ssdt.aml"


def blob(n):
    return bytes((i * 37 + 11) & 0xFF for i in range(n))


class Cal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which("cc") or shutil.which("clang")
        if not cc:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        so = Path(cls.tmp.name) / "libcal.so"
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion", "-shared", "-fPIC",
                        str(SRC / "wlan_acpi_cal.c"), "-o", str(so)], check=True)
        cls.lib = ctypes.CDLL(str(so))
        cls.lib.wlan_acpi_cal_table_len.argtypes = [ctypes.c_size_t]
        cls.lib.wlan_acpi_cal_table_len.restype = ctypes.c_size_t
        cls.lib.wlan_acpi_cal_build.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def build(self, cal, size=None):
        n = self.lib.wlan_acpi_cal_table_len(len(cal)) if size is None else size
        buf = ctypes.create_string_buffer(b"\xEE" * (n + 16), n + 16)
        rc = self.lib.wlan_acpi_cal_build(buf, n, cal, len(cal))
        self.assertEqual(buf.raw[n:], b"\xEE" * 16, "wrote past the table")
        return rc, buf.raw[:n]

    def test_header_checksum_and_payload(self):
        for n in (1, 255, 256, 2112, 4095, 4096, 8192):
            rc, t = self.build(blob(n))
            self.assertEqual(rc, 0)
            self.assertEqual(t[:4], b"SSDT")
            self.assertEqual(int.from_bytes(t[4:8], "little"), len(t))
            self.assertEqual(sum(t) & 0xFF, 0)
            self.assertEqual(t[16:24], b"J313WCAL")
            self.assertTrue(t.endswith(blob(n)))

    def test_refused_sizes_write_nothing(self):
        self.assertEqual(self.lib.wlan_acpi_cal_table_len(0), 0)
        self.assertEqual(self.lib.wlan_acpi_cal_table_len(8193), 0)
        for cal, size in ((b"", 76), (blob(10), 85), (blob(10), 87), (blob(8193), 8193 + 76)):
            rc, t = self.build(cal, size)
            self.assertEqual(rc, -1)
            self.assertEqual(t, b"\xEE" * size)

    @unittest.skipUnless(shutil.which("iasl"), "iasl not installed")
    def test_iasl_reads_it_with_the_wireless_table(self):
        for n in (3, 2112, 8192):
            with tempfile.TemporaryDirectory() as d:
                p, base = Path(d) / "cal.aml", Path(d) / "wpc.aml"
                p.write_bytes(self.build(blob(n))[1])
                base.write_bytes(FIXTURE.read_bytes())
                r = subprocess.run(["iasl", "-e", str(base), "-d", str(p)], capture_output=True, text=True)
                dsl = (Path(d) / "cal.dsl").read_text()
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertRegex(dsl, r"Scope \(\\?_SB\.PCI1\.RP00\.WLAN\)")
                self.assertRegex(dsl, r"Method \(WCAL, 0, NotSerialized\)")
                self.assertRegex(dsl, r"Return \(Buffer \(0x%04X\)" % n)
                body = re.sub(r"/\*.*?\*/", "", dsl[dsl.index("Return (Buffer"):])
                got = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-F]{2})\b", body[body.index("{"):]))
                self.assertEqual(got, blob(n))
                self.assertNotIn("Error", r.stderr)

    def test_object_name_is_free_in_the_template(self):
        self.assertNotIn(b"WCAL", FIXTURE.read_bytes())

    def test_real_blob_is_in_no_repository_file(self):
        import sys
        sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
        import wlan_mac_stage as w
        try:
            cal = w.load_cal()
        except SystemExit:
            cal = b""
        if not cal:
            raise unittest.SkipTest("no private calibration file on this host (bench-only check)")
        files = [*SRC.iterdir(), Path(__file__), FIXTURE]
        for f in files:
            data = f.read_bytes()
            self.assertFalse(any(s in data for s in w.cal_slices(cal)), f.name)


if __name__ == "__main__":
    unittest.main()
