"""J313 Wi-Fi/Bluetooth firmware staging and selection (offline, synthetic inputs only).

Catches: a staged vendor file landing in the repository; a symlink in the macOS
firmware tree escaping its directory; the Python stager and the C driver code
disagreeing on the macOS file-name grammar (the driver would then look for a file the
stager never copied); NVRAM/selection regressions in drivers/wireless/common.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMMON = ROOT / "drivers/wireless/common"
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import macos_firmware_extract as fx  # noqa: E402

NAMES = [
    "P-shikoku-X3_M-RASP_V-m__m-6.11.txt",
    "P-shikoku_M-RASP_V-u__m-3.7.txt",
    "P-atlantisb-ID_M-RASP_V-m__m-6.1.txt",
    "P-Shikoku_M-RASP_V-m__m-6.1.txt",
    "P-shikoku_M-RASP_V-m__m-6..1.txt",
    "shikoku.trx",
    "shikoku-X0.clmb",
    "shikoku.txcb",
    "shikoku-.trx",
    "shikoku-PlatformConfig.plist",
    "BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin",
    "BCM4378B1_24.1.548.4087_UART_macOS_Shikoku_OS_MUR_20251217.bin",
    "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_MUR_K_R_20200902.ptb",
    "BCM4378B1_3ANT_PCAP13_TXBF_PCIE_macOS_Capri_OS_USI_K_R.ptb",
    "BCM4388B0_1.2_PCIE_macOS_Willamette_Tokara_OS_MUR.bin",
    "BCM4387C2_1.2_PCIE_macOS_ShikokuES2_OS_GEN.bin",
    "BCM4378B1_1.2_PCIE_Shikoku_AMKOR.bin",
    "BCM4377B3__PCIE_Formosa_MFG_GEN__DEVK_R_.ptb",
    "BCM4378B1_1_PCIE_macOS_Shikoku_OS_MUR_USI.bin",
    "BCM4378b1_1_PCIE_macOS_Shikoku_OS_MUR.bin",
    "BCM20703-MiniDriver-uart.hex",
    "20702_8289.dfu",
]


def write(path: Path, data: bytes = b"x"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def synthetic_tree(root: Path) -> Path:
    fw = root / "usr/share/firmware"
    b1 = fw / "wifi/C-4378__s-B1"
    write(b1 / "honshu.trx", b"FW-HONSHU")
    os.symlink("honshu.trx", b1 / "shikoku.trx")
    os.symlink("shikoku.trx", b1 / "shikoku-X3.trx")
    write(b1 / "shikoku.clmb", b"CLM")
    write(b1 / "shikoku.txcb", b"TXCAP")
    write(b1 / "P-shikoku_M-RASP_V-m__m-6.1.txt", b"boardrev=0x1\n")
    os.symlink("P-shikoku_M-RASP_V-m__m-6.1.txt", b1 / "P-shikoku-X3_M-RASP_V-m__m-6.1.txt")
    write(b1 / "P-capri_M-RASP_V-m__m-6.1.txt", b"other board\n")
    write(b1 / "capri.trx", b"FW-CAPRI")
    write(fw / "wifi/C-4378__s-B3/shikoku.trx", b"FW-B3")
    write(fw / "wifi/C-4387__s-C2/shikoku.trx", b"other chip")
    write(fw / "wifi/shikoku-PlatformConfig.plist", b"plist")
    write(fw / "bluetooth/BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin", b"BT-M")
    write(fw / "bluetooth/BCM4378B1_24.1.548.4088_PCIE_macOS_Shikoku_OS_USI_20251217.bin", b"BT-U")
    write(fw / "bluetooth/BCM4378B1_24.1.548.4081_PCIE_macOS_Capri_OS_MUR_20251217.bin", b"BT-C")
    write(fw / "bluetooth/BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_MUR_K_R_20200902.ptb", b"PTB-M")
    write(fw / "bluetooth/BCM4377B3__PCIE_Formosa_MFG_GEN__DEVK_R_.ptb", b"dev")
    write(fw / "bluetooth/BCM4387C2_25.1.1.1_PCIE_macOS_Shikoku_OS_MUR_20251217.bin", b"BT-4387")
    return fw


class CommonC(unittest.TestCase):
    def test_c_unit_tests(self):
        r = subprocess.run(["sh", str(COMMON / "tests/run.sh")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("all tests passed", r.stdout)

    def test_python_and_c_grammar_agree(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "parse_names"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                            str(COMMON / "bcm_fw.c"), str(COMMON / "tests/parse_names.c"),
                            "-o", str(exe)], check=True)
            lines = subprocess.run([str(exe), *NAMES], capture_output=True, text=True,
                                   check=True).stdout.splitlines()
        self.assertEqual(len(lines), len(NAMES))
        for name, line in zip(NAMES, lines):
            py = fx.parse_name(name)
            if line == "none":
                self.assertIsNone(py, name)
                continue
            kind, board, ant, module, vendor, version, chip, chiprev, date = line.split("|")
            self.assertIsNotNone(py, name)
            self.assertEqual(py["kind"], kind, name)
            self.assertEqual(py["board"], board, name)
            self.assertEqual(py.get("antenna", ""), ant, name)
            self.assertEqual(py.get("module", ""), module, name)
            self.assertEqual(py.get("vendor", ""), vendor, name)
            self.assertEqual(py.get("version", ""), version, name)
            self.assertEqual(py.get("chip", ""), chip, name)
            self.assertEqual(py.get("chiprev", ""), chiprev, name)
            self.assertEqual(py.get("date", ""), date, name)

    # D-1 (2026-11-15): the six files the J313 uses, as named in its own macOS 15.7.8
    # (24G824) set.  Both parsers must accept every one with the expected kind; the BT
    # pair carries the USI vendor token that macOS reported running.
    J313_15_7_8 = {
        "shikoku.trx": ("wlan_firmware", ""),
        "P-shikoku_M-RASP_V-u__m-6.1.txt": ("wlan_nvram", "u"),
        "shikoku.clmb": ("wlan_clm", ""),
        "shikoku.txcb": ("wlan_txcap", ""),
        "BCM4378B1_22.5.539.3932_PCIE_macOS_Shikoku_OS_USI_20241009.bin": ("bt_firmware", "USI"),
        "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_USI_K_R_20200902.ptb": ("bt_patch", "USI"),
    }

    def test_j313_own_macos_set_parses_in_c_and_python(self):
        names = list(self.J313_15_7_8)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "parse_names"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                            str(COMMON / "bcm_fw.c"), str(COMMON / "tests/parse_names.c"),
                            "-o", str(exe)], check=True)
            lines = subprocess.run([str(exe), *names], capture_output=True, text=True,
                                   check=True).stdout.splitlines()
        for name, line in zip(names, lines):
            kind, vendor = self.J313_15_7_8[name]
            self.assertNotEqual(line, "none", name)
            fields = line.split("|")
            self.assertEqual(fields[0], kind, name)
            self.assertEqual(fields[4], vendor, name)
            py = fx.parse_name(name)
            self.assertEqual(py["kind"], kind, name)
            self.assertEqual(py.get("vendor", ""), vendor, name)


class MachineTable(unittest.TestCase):
    """Machine rows must name chips the C chip table knows; no row may be silently
    usable before it is validated."""

    def test_rows_reference_known_chips(self):
        chips = {c for c, _, _ in chip_rows()}
        table = json.loads((ROOT / "config/wireless-machines.json").read_text())
        self.assertEqual(table["schema"], "apple-wireless-machines/1")
        for name, row in table["machines"].items():
            self.assertIn(f"{int(row['chip_id'], 16):04x}", chips, name)
            self.assertRegex(row["board"], r"^[a-z0-9]+$", name)
            self.assertFalse(row["hardware_validated"] and not row["validated"], name)

    def test_machine_lookup(self):
        self.assertEqual(fx.machine_target("j313"), ("shikoku", "4378"))
        with self.assertRaisesRegex(fx.StageError, "not in"):
            fx.machine_target("j999")


def chip_rows():
    """(chip_id, wlan_pci_device, bt_pci_device) for every row of bcm_chips.c."""
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "dump"
        src = Path(tmp) / "dump.c"
        src.write_text('#include "bcm_chip.h"\n#include <stdio.h>\nint main(void){size_t n;'
                       'const bcm_chip_desc*t=bcm_chip_table(&n);for(size_t i=0;i<n;i++)'
                       'printf("%04x %04x %04x\\n",t[i].chip_id,t[i].wlan_pci_device,'
                       't[i].bt_pci_device);return 0;}\n')
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-I", str(COMMON), str(src),
                        str(COMMON / "bcm_chips.c"), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout
    return [tuple(line.split()) for line in out.splitlines()]


class Portability(unittest.TestCase):
    """Chip and machine data live only in bcm_chips.c and config/wireless-machines.json."""

    def test_inf_lists_exactly_the_table_wlan_and_bt_devices(self):
        # probe rev 4 (BT-1) binds the Bluetooth function as well
        import re
        inf = (ROOT / "drivers/wireless/windows/probe/AppleBcmProbe.inf").read_text()
        ids = set(re.findall(r"PCI\\VEN_14E4&DEV_([0-9A-F]{4})", inf))
        self.assertEqual(ids, {d.upper() for _, w, b in chip_rows() for d in (w, b)})

    def test_no_machine_or_chip_constants_in_driver_logic(self):
        import re
        chips = {c for c, _, _ in chip_rows()}
        devices = {d for _, w, b in chip_rows() for d in (w, b)}
        machine = re.compile(r"j313|t8103|shikoku", re.I)
        literal = re.compile(r"0x(" + "|".join(sorted(chips | devices)) + r")u?\b", re.I)
        for path in (ROOT / "drivers/wireless").rglob("*"):
            if path.suffix not in {".c", ".h"} or "tests" in path.parts:
                continue
            if path.name == "bcm_chips.c":
                continue
            text = path.read_text()
            self.assertIsNone(machine.search(text), f"{path}: machine name outside tables")
            self.assertIsNone(literal.search(text), f"{path}: chip/device literal outside table")


class Stager(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.fw = synthetic_tree(self.tmp / "vol")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_board_and_chip_filter_and_aliases(self):
        out = self.tmp / "stage"
        m = fx.stage(self.fw, "shikoku", "4378", out, repo_root=self.tmp / "repo")
        rels = sorted(f["relpath"] for f in m["files"])
        self.assertEqual(rels, [
            "bluetooth/BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin",
            "bluetooth/BCM4378B1_24.1.548.4088_PCIE_macOS_Shikoku_OS_USI_20251217.bin",
            "bluetooth/BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_MUR_K_R_20200902.ptb",
            "wifi/C-4378__s-B1/P-shikoku-X3_M-RASP_V-m__m-6.1.txt",
            "wifi/C-4378__s-B1/P-shikoku_M-RASP_V-m__m-6.1.txt",
            "wifi/C-4378__s-B1/shikoku-X3.trx",
            "wifi/C-4378__s-B1/shikoku.clmb",
            "wifi/C-4378__s-B1/shikoku.trx",
            "wifi/C-4378__s-B1/shikoku.txcb",
            "wifi/C-4378__s-B3/shikoku.trx",
        ])
        by = {f["relpath"]: f for f in m["files"]}
        self.assertEqual(by["wifi/C-4378__s-B1/shikoku.trx"]["alias_of"], "honshu.trx")
        self.assertEqual(by["wifi/C-4378__s-B1/shikoku-X3.trx"]["alias_of"], "honshu.trx")
        self.assertEqual((out / "wifi/C-4378__s-B1/shikoku-X3.trx").read_bytes(), b"FW-HONSHU")
        self.assertFalse((out / "wifi/C-4378__s-B1/shikoku.trx").is_symlink())
        self.assertEqual(by["wifi/C-4378__s-B3/shikoku.trx"]["fields"]["chiprev"], "B3")
        import hashlib
        self.assertEqual(by["wifi/C-4378__s-B3/shikoku.trx"]["sha256"],
                         hashlib.sha256(b"FW-B3").hexdigest())
        disk = json.loads((out / "manifest.json").read_text())
        self.assertEqual(disk["schema"], fx.SCHEMA)
        self.assertEqual(disk["files"], m["files"])

    def test_refuses_staging_inside_repository(self):
        repo = self.tmp / "repo"
        repo.mkdir()
        with self.assertRaisesRegex(fx.StageError, "inside the repository"):
            fx.stage(self.fw, "shikoku", "4378", repo / "fw", repo_root=repo)

    def test_refuses_escaping_and_absolute_symlinks(self):
        b1 = self.fw / "wifi/C-4378__s-B1"
        os.symlink("../C-4378__s-B3/shikoku.trx", b1 / "shikoku-X0.trx")
        with self.assertRaisesRegex(fx.StageError, "escapes"):
            fx.stage(self.fw, "shikoku", "4378", None)
        os.unlink(b1 / "shikoku-X0.trx")
        os.symlink("/etc/hosts", b1 / "shikoku-X0.trx")
        with self.assertRaisesRegex(fx.StageError, "absolute"):
            fx.stage(self.fw, "shikoku", "4378", None)

    def test_missing_board_fails_closed(self):
        with self.assertRaisesRegex(fx.StageError, "no Wi-Fi firmware"):
            fx.stage(self.fw, "kyushu", "4378", None)

    def test_dry_run_cli_copies_nothing(self):
        r = subprocess.run([sys.executable, "-I", str(ROOT / "tools/wifi_bt/macos_firmware_extract.py"),
                            "--firmware-root", str(self.fw), "--machine", "j313", "--dry-run"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["board"], "shikoku")


if __name__ == "__main__":
    unittest.main()
