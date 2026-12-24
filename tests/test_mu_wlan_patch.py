"""muwlanmac01.patch: the Mu side (J313_WIFI_MAC_ACPI) on the source of the standing Mu
170a91b4.  The shared byte code is the host-tested copy, the change is inert with the flag off,
and the DXE prints lengths and status codes only.  Offline."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers/wifi-bt/mu-wireless"
PATCH = (SHARED / "muwlanmac01.patch").read_text()
DXE = "Silicon/Apple/AppleSiliconPkg/Drivers/AppleWirelessDataDxe/"
FILES = {}
for part in PATCH.split("diff --git ")[1:]:
    name = re.match(r"a/(\S+) b/", part)[1]
    FILES[name] = part


def added(name):
    body = FILES[name].split("\n@@", 1)[1].split("\n")[1:]
    return "".join(l[1:] + "\n" for l in body if l.startswith("+"))


class MuPatch(unittest.TestCase):
    def test_shared_code_is_the_tested_copy(self):
        for f in ("wlan_acpi_mac.c", "wlan_acpi_mac.h", "wlan_acpi_cal.c", "wlan_acpi_cal.h"):
            self.assertEqual(added(DXE + "WlanAcpi/" + f), (SHARED / f).read_text(), f)

    def test_existing_files_change_only_behind_the_flag(self):
        changed = [n for n, p in FILES.items() if "new file mode" not in p]
        self.assertEqual(sorted(Path(n).name for n in changed), ["MacBookAirMid2020.dsc", "MacBookAirMid2020.fdf"])
        for n in changed:
            lines = [l for l in FILES[n].split("\n") if re.match(r"[-+](?![-+]{2} )", l)]
            self.assertFalse([l for l in lines if l.startswith("-")], n)
            on = [l[1:].strip() for l in lines]
            i = on.index("!if $(J313_WIFI_MAC_ACPI) == TRUE")
            self.assertEqual(on[-2:], ["!else", "!endif"])
            for l in on[:i]:
                self.assertTrue(l.startswith("#") or re.fullmatch(r"J313_WIFI_MAC_ACPI\s+= FALSE", l), l)
        # the audio line's recipe (MUAUDHP001) changes the DSDT only
        self.assertFalse([n for n in FILES if "DSDT" in n])

    def test_calibration_table_needs_the_wireless_table(self):
        c = added(DXE + "AppleWirelessDataDxe.c")
        f = c[c.index("PublishCalibration ("):]
        self.assertLess(f.index("(FindWirelessSsdt (Sdt, &Key) == NULL)"), f.index("InstallAcpiTable"))
        self.assertLess(c.rindex("PublishAddress (Sdt"), c.rindex("PublishCalibration (Sdt"))

    def test_nothing_private_is_printed(self):
        c = added(DXE + "AppleWirelessDataDxe.c")
        calls = re.findall(r"DEBUG \(\((.*?)\)\);", c, re.S)
        self.assertGreater(len(calls), 7)
        for d in calls:
            self.assertNotRegex(d, r"%0?2?x|%a|\bMac\b|\bCal\b|\bCopy\b(?!, Length)|\*", d)
        self.assertIn("ZeroMem (Copy, Length);", c)
        self.assertIn("ZeroMem (Table, Length);", c)


if __name__ == "__main__":
    unittest.main()
