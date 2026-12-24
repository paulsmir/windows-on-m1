"""The calibration's source order in BcmBus: ACPI WLAN.WCAL, then Parameters CalBlob, then
skipped; and no byte of it (or of the reply) reaches a receipt."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()


def fn(head):
    s = SRC.index(head)
    return SRC[s:SRC.index("\n}\n", s)]


class PlatformCal(unittest.TestCase):
    def test_order_and_receipts(self):
        b = SRC[SRC.index("/* calibration: device-unique;"):SRC.index('BcmWriteReceipt(Device, L"CalLen", len);')]
        self.assertLess(b.index("BcmAcpiCal("), b.index('L"CalBlob"'))
        self.assertIn("if (cal && !len && NT_SUCCESS(", b)             # the override only when ACPI has none
        self.assertIn('L"CalSource", src', b)
        self.assertIn('L"CalAcpiStatus", (ULONG)as', b)

    def test_reply_is_bounded_and_wiped(self):
        b = fn("static ULONG BcmAcpiCal(")
        self.assertIn("bcm_acpi_buffer(out, got, Cap, &data, &n) == 0", b)
        self.assertLess(b.index("RtlSecureZeroMemory(out"), b.index("ExFreePoolWithTag(out"))
        for f in (b, fn("static int BcmAcpiDsdMac("), fn("static NTSTATUS BcmAcpiEval(")):
            self.assertNotRegex(f, r"BcmWriteReceipt|DbgPrint|KdPrint")

    def test_mu_and_driver_agree_on_the_name_and_bound(self):
        h = (ROOT / "drivers/wifi-bt/mu-wireless/wlan_acpi_cal.h").read_text()
        c = (ROOT / "drivers/wifi-bt/mu-wireless/wlan_acpi_cal.c").read_text()
        self.assertIn("{'W', 'C', 'A', 'L', 0}", c)
        self.assertIn('BcmAcpiEval(Device, "WCAL"', SRC)
        self.assertEqual(int(re.search(r"WLAN_ACPI_CAL_MAX\s+(\d+)u", h)[1]), 8192)
        self.assertIn("BcmAcpiCal(Device, cal, 8192, &as)", SRC)


if __name__ == "__main__":
    unittest.main()
