"""Mu ACPI for the wireless PCI segment: generated from the machine table, consistent.

Catches: segment-1 ECAM overlapping the emulator or guest low RAM; a BAR window too
small for the G1b BARs (EXP2431); MCFG segment numbers not matching PCI1 _SEG; the Mu
files drifting from the generator; an ASL syntax error (iasl -we when installed).
"""
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import generate_pci1_acpi as g  # noqa: E402

SEG = json.loads((ROOT / "config/wireless-machines.json").read_text())["machines"]["j313"]["guest_pci_segment"]
MU = ROOT / ".local/mu-wt-wifi/Platform/MacBookAirMid2020Pkg/AcpiTables"
# EXP2431 (G1b): non-prefetchable 64-bit BARs, sizes in bytes
G1B_BARS = [0x10000, 0x800000, 0x8000, 0x400000]


def h(v):
    return int(v, 16)


class Pci1Acpi(unittest.TestCase):
    def test_layout(self):
        ecam = h(SEG["ecam_ipa"])
        ecam_end = ecam + ((SEG["bus_end"] - SEG["bus_start"] + 1) << 20)
        win, size = h(SEG["mem32_window"]["base"]), h(SEG["mem32_window"]["size"])
        self.assertEqual(h(SEG["mem32_window"]["translation"]), 0)
        self.assertLessEqual(win + size, 1 << 32, "non-prefetchable bridge window is 32-bit")
        e0 = h(SEG["emulator_segment0"]["ecam_ipa"])
        for name, (b, s) in {"emulator ECAM": (e0, 1 << 20), "guest low RAM": (0, 0x40000000),
                             "BAR window": (win, size)}.items():
            if name == "BAR window":
                continue
            self.assertFalse(ecam < b + s and b < ecam_end, name)
            self.assertFalse(win < b + s and b < win + size, name)
        self.assertFalse(ecam < win + size and win < ecam_end)
        # naturally aligned placement of the G1b BARs, largest first
        cur = win
        for bar in sorted(G1B_BARS, reverse=True):
            cur = (cur + bar - 1) & ~(bar - 1)
            cur += bar
        self.assertLessEqual(cur, win + size)

    def test_root_port_has_a_line_route(self):
        # EXP2435: without PCI1._PRT the root port (pin INTA, MSI cap) got Problem 12
        for v in ("g2b", "g3"):
            t = g.ssdt(SEG, v)
            head = t.split("Device (RES1)")[0]
            self.assertIn("Package () { 0x0000FFFF, 0, Zero, 695 }", head.split("Device (RP00)")[0], v)
        self.assertNotIn("Device (RP00)", g.ssdt(SEG, "g2b"))
        self.assertIn("Device (RP00)", g.ssdt(SEG, "g3"))

    def test_generated_text(self):
        s, m = g.ssdt(SEG), g.mcfg(SEG)
        self.assertIn('Name (_SEG, 0x1)', s)
        self.assertIn('0x00000000, 0xC0000000, 0xC0FFFFFF, 0x00000000, 0x01000000', s)
        self.assertIn('0x0000000690000000, 0x0000, 0x00, 0x00', m)
        self.assertIn('0x00000000BFE00000, 0x0001, 0x00, 0x01', m)

    @unittest.skipUnless(MU.is_dir(), "Mu worktree not present")
    def test_mu_files_match_generator(self):
        text = (MU / "J313WifiPci1Ssdt.asl").read_text()
        self.assertIn(text, (g.ssdt(SEG, "g2b"), g.ssdt(SEG, "g3")))
        self.assertEqual((MU / "MCFGWifi.aslc").read_text(), g.mcfg(SEG))

    @unittest.skipUnless(shutil.which("iasl"), "iasl not installed")
    def test_iasl_compiles_without_warnings(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "J313WifiPci1Ssdt.asl"
            p.write_text(g.ssdt(SEG, "g3"))
            r = subprocess.run(["iasl", "-we", str(p)], capture_output=True, text=True, cwd=tmp)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
