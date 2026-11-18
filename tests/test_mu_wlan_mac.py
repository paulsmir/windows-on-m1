"""D17: the Wi-Fi MAC from the platform (Mu MUCPCWIFI002, J313_WIFI_MAC_ACPI).

Covers the SSDT template (generator variant g3-mac), the shared patch code that Mu's
AppleWirelessDataDxe runs at ReadyToBoot (drivers/wifi-bt/mu-wireless/wlan_acpi_mac.c, built here
with the host compiler), and the privacy rule: the template and every fixture carry only the
placeholder; on a bench host the real address is searched in every form and must appear in
none of the D17 files (only file names are ever printed).

Only fake, locally administered addresses (02:...) are used here.
"""
import ctypes
import hashlib
import json
import os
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
FIXTURE = ROOT / "tests/fixtures/wlan_pci1_mac_ssdt.aml"   # MUCPCWIFI002 build output, template only
SRC = ROOT / "drivers/wifi-bt/mu-wireless"
PLACEHOLDER = bytes(g.WLAN_MAC_PLACEHOLDER)
SLOT = b"".join(b"\x0a" + bytes([v]) for v in PLACEHOLDER)
FAKE = bytes([0x02, 0x00, 0x5E, 0x10, 0x00, 0x01])          # locally administered, test only
FAKE_01 = bytes([0x02, 0x00, 0x01, 0x00, 0x01, 0x00])       # 0x00 / 0x01 bytes stay BytePrefix
# sha256 of generator variant g3 = the J313WifiPci1Ssdt.asl that MUCPCWIFI001 (fd94b781) builds.
G3_SHA256 = "e2e3b94f454fc46c6544740e35933a6b5451768194d18180640e8ddc369db43d"
FORBIDDEN = ("_PRW", "_PS0", "_PS1", "_PS2", "_PS3", "_PR0", "_PR1", "_PR2", "_PR3", "_RST",
             "_STA", "_S0W", "_S0D", "_DSM", "_DSD", "_DEP", "_CRS")


def wlan_block(text: str) -> str:
    start = text.index("Device (WLAN)")
    depth, i = 0, text.index("{", start)
    for j in range(i, len(text)):
        depth += {"{": 1, "}": -1}.get(text[j], 0)
        if depth == 0:
            return text[start:j + 1]
    raise AssertionError("unterminated WLAN block")


class Template(unittest.TestCase):
    def test_default_variant_is_unchanged(self):
        t = g.ssdt(SEG, "g3")
        self.assertEqual(hashlib.sha256(t.encode()).hexdigest(), G3_SHA256,
                         "g3 output changed: fd94b781's wireless SSDT would no longer rebuild")
        self.assertNotIn("WLAN", t)
        self.assertIn('DefinitionBlock ("J313WifiPci1Ssdt.aml"', t)
        self.assertEqual(g.SSDT_FILE["g3"], "J313WifiPci1Ssdt.asl")
        self.assertEqual(g.SSDT_FILE["g3-mac"], "J313WifiPci1MacSsdt.asl")

    def test_wlan_node_is_data_only(self):
        t = g.ssdt(SEG, "g3-mac")
        self.assertEqual(t.replace(g.wlan_node(), "").replace(
            'DefinitionBlock ("J313WifiPci1MacSsdt.aml"', 'DefinitionBlock ("J313WifiPci1Ssdt.aml"'
        ).split("DefinitionBlock", 1)[1], g.ssdt(SEG, "g3").split("DefinitionBlock", 1)[1])
        w = wlan_block(t)
        self.assertIn("Name (_ADR, 0x00000000)", w)            # bus 1, device 0, function 0
        self.assertIn("Name (XDSD,", w)
        self.assertIn(g.DEVICE_PROPERTIES_UUID, w)
        for name in FORBIDDEN:
            self.assertNotIn(name, w, name)                     # no power/wake/reset, no _DSD yet
        self.assertEqual(t.count("Device (WLAN)"), 1)
        self.assertEqual(t.index("Device (WLAN)") > t.index("Device (RP00)"), True)

    def test_placeholder_can_never_be_an_address(self):
        self.assertEqual(len(PLACEHOLDER), 6)
        self.assertTrue(PLACEHOLDER[0] & 1)                     # multicast: fails the unicast rule
        self.assertNotIn(PLACEHOLDER, (bytes(6), b"\xff" * 6))

    def test_fixture_is_the_compiled_template(self):
        aml = FIXTURE.read_bytes()
        self.assertEqual(aml[:4], b"SSDT")
        self.assertEqual(int.from_bytes(aml[4:8], "little"), len(aml))
        self.assertEqual(aml[16:24], b"J313WPC1")
        self.assertEqual(sum(aml) & 0xFF, 0)
        self.assertEqual(aml.count(SLOT), 1)
        self.assertEqual(aml.count(b"\x08XDSD"), 1)
        self.assertNotIn(b"_DSD", aml)                          # no _DSD until Mu fills it
        self.assertIn(b"local-mac-address\x00", aml)


def build_lib(tmp: Path) -> ctypes.CDLL:
    cc = shutil.which("cc") or shutil.which("clang")
    if not cc:
        raise unittest.SkipTest("no host C compiler")
    out = tmp / "libwlanmac.so"
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                    str(SRC / "wlan_acpi_mac.c"), "-o", str(out)], check=True)
    lib = ctypes.CDLL(str(out))
    lib.wlan_acpi_mac_patch.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
    lib.wlan_acpi_mac_valid.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    return lib


class Patch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.lib = build_lib(Path(cls.tmp.name))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def patch(self, table: bytes, mac):
        buf = ctypes.create_string_buffer(table, len(table))
        rc = self.lib.wlan_acpi_mac_patch(buf, len(table), mac, 0 if mac is None else len(mac))
        return rc, buf.raw

    def test_valid_address_fills_slot_renames_and_checksums(self):
        for mac in (FAKE, FAKE_01):
            rc, out = self.patch(FIXTURE.read_bytes(), mac)
            self.assertEqual(rc, 0)
            self.assertEqual(len(out), len(FIXTURE.read_bytes()))
            self.assertEqual(sum(out) & 0xFF, 0)
            self.assertEqual(out.count(b"".join(b"\x0a" + bytes([v]) for v in mac)), 1)
            self.assertNotIn(SLOT, out)
            self.assertEqual(out.count(b"\x08_DSD"), 1)
            self.assertNotIn(b"XDSD", out)
            # nothing else changed: same bytes outside the slot, the name and the checksum
            base = bytearray(FIXTURE.read_bytes())
            diff = [i for i in range(len(out)) if out[i] != base[i]]
            self.assertTrue(all(i == 9 or base[i:i + 1] in (b"X",) or i in self.slot_value_offsets()
                                for i in diff), diff)

    def slot_value_offsets(self):
        base = FIXTURE.read_bytes()
        s = base.index(SLOT)
        return {s + 1 + 2 * k for k in range(6)}

    def test_invalid_addresses_leave_the_table_unchanged(self):
        base = FIXTURE.read_bytes()
        for mac in (bytes(6), b"\x01" + FAKE[1:], b"\xff" * 6, FAKE[:5], FAKE + b"\x00", None):
            rc, out = self.patch(base, mac)
            self.assertEqual(rc, -1, mac)
            self.assertEqual(out, base)
        self.assertEqual(self.lib.wlan_acpi_mac_valid(PLACEHOLDER, 6), 0)

    def test_malformed_tables_are_refused_unchanged(self):
        base = FIXTURE.read_bytes()
        cases = {
            -2: base[:-1],                                       # stated length != buffer
            -3: base.replace(SLOT, SLOT[:-1] + b"\x00", 1),      # no slot
            -4: base.replace(b"\x08XDSD", b"\x08YDSD", 1),       # no name
        }
        dup = bytearray(base)
        dup += SLOT
        dup[4:8] = len(dup).to_bytes(4, "little")
        cases_dup = bytes(dup)
        for rc_expected, table in list(cases.items()) + [(-3, cases_dup)]:
            rc, out = self.patch(table, FAKE)
            self.assertEqual(rc, rc_expected)
            self.assertEqual(out, table)

    @unittest.skipUnless(shutil.which("iasl"), "iasl not installed")
    def test_patched_table_disassembles_with_a_dsd(self):
        rc, out = self.patch(FIXTURE.read_bytes(), FAKE)
        self.assertEqual(rc, 0)
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "t.aml"
            p.write_bytes(out)
            subprocess.run(["iasl", "-d", str(p)], check=True, capture_output=True)
            dsl = (Path(tmp) / "t.dsl").read_text()
        block = dsl[dsl.index("Device (WLAN)"):]
        self.assertIn("Name (_DSD, Package (0x02)", block)
        self.assertIn('"local-mac-address"', block)
        self.assertIn("0x5E", block)


def find_address(paths, mac: bytes) -> list[str]:
    """Files holding the address as raw bytes, text in any case/separator, UTF-16
    (wlan_mac_stage.scan) or AML package form (BytePrefix-interleaved).  Names only."""
    import wlan_mac_stage as w
    hits = w.scan(paths, mac, bssid_text=False)
    aml = b"".join(b"\x0a" + bytes([v]) for v in mac)
    for p in map(Path, paths):
        for f in ([x for x in p.rglob("*") if x.is_file()] if p.is_dir() else [p]):
            try:
                if aml in f.read_bytes():
                    hits.append(str(f))
            except OSError:
                pass
    return sorted(set(hits))


class Privacy(unittest.TestCase):
    D17_FILES = (
        "drivers/wifi-bt/mu-wireless/wlan_acpi_mac.c", "drivers/wifi-bt/mu-wireless/wlan_acpi_mac.h",
        "tools/wifi_bt/generate_pci1_acpi.py", "tests/test_mu_wlan_mac.py",
        "tests/fixtures/wlan_pci1_mac_ssdt.aml",
    )
    # The Mu candidate tree (sources, build outputs, logs) on the bench host: MUCPCWIFI002_TREE
    # names its directory; without it only the repository files are scanned.
    MU = Path(os.environ["MUCPCWIFI002_TREE"]) if os.environ.get("MUCPCWIFI002_TREE") else None

    def test_template_and_fixtures_carry_only_the_placeholder(self):
        text = g.ssdt(SEG, "g3-mac")
        ph = ", ".join(f"0x{b:02X}" for b in PLACEHOLDER)
        self.assertIn(f'"local-mac-address", Package () {{ {ph} }}', text)
        self.assertEqual(FIXTURE.read_bytes().count(SLOT), 1)

    def test_detector_finds_a_planted_fake_address(self):
        lib = build_lib(Path(tempfile.mkdtemp()))
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            buf = ctypes.create_string_buffer(FIXTURE.read_bytes(), FIXTURE.stat().st_size)
            self.assertEqual(lib.wlan_acpi_mac_patch(buf, len(buf.raw), FAKE, 6), 0)
            (t / "filled.aml").write_bytes(buf.raw)              # AML form only
            (t / "log.txt").write_text("addr 02-00-5e-10-00-01\n")  # text form
            (t / "clean.aml").write_bytes(FIXTURE.read_bytes())
            hits = find_address([tmp], FAKE)
            self.assertEqual([Path(h).name for h in hits], ["filled.aml", "log.txt"])

    def test_real_address_appears_in_no_d17_file(self):
        import wlan_mac_stage as w
        try:
            mac = w.load()
        except SystemExit:
            raise unittest.SkipTest("no private address file on this host (bench-only check)")
        paths = [str(ROOT / f) for f in self.D17_FILES]
        if self.MU is not None and self.MU.exists():
            paths += [str(self.MU / "mac-acpi"), str(self.MU / "dis"),
                      str(self.MU / "work/mu/Silicon/Apple/AppleSiliconPkg/Drivers/AppleWirelessDataDxe"),
                      str(self.MU / "work/mu/Platform/MacBookAirMid2020Pkg/AcpiTables")]
            paths += [str(p) for p in self.MU.glob("*.log")] + [str(p) for p in self.MU.glob("*.md")]
        hits = find_address(paths, mac)
        self.assertEqual(hits, [], "address found in: " + ", ".join(sorted(set(hits))))


if __name__ == "__main__":
    unittest.main()
