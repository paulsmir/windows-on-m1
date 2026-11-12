"""J313 ISP contract: config/j313-isp.json, the generated ACPI device and the
generated Windows header must agree with each other, with the protocol
constants and with the guest layout.

Catches: an address edited in one place only (wrong MMIO handed to Windows),
a stale generated file, an ASL that iasl rejects, a boot-time sentinel that
Mu could not patch exactly once, and a DMA window that disagrees with the
guest layout the hypervisor actually builds."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import generate_j313_isp_contract as gen  # noqa: E402

HEADER = ROOT / "drivers/webcam/protocol/include/apple_isp.h"
DSDT = ROOT / "mu/Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl"


def defines(path):
    out = {}
    for name, value in re.findall(r"#define (AISP_\w+)\s+(0x[0-9a-fA-F]+|\d+)(?:ULL|ull|u)?\b",
                                  path.read_text()):
        out[name] = int(value, 0)
    return out


class AppleIspContract(unittest.TestCase):
    def setUp(self):
        self.c = gen.load()
        self.h = defines(HEADER)

    def test_generated_files_are_current(self):
        self.assertEqual(gen.main(["--check"]), 0, "run tools/generate_j313_isp_contract.py")

    def test_header_matches_contract(self):
        self.assertEqual(self.h["AISP_ISP_BASE_T8103"], int(self.c["isp_base"], 16))
        self.assertEqual(self.h["AISP_PMGR_BASE_T8103"], int(self.c["pmgr_base"], 16))
        self.assertEqual(self.h["AISP_REVISION_T8103"], int(self.c["revision"], 16))
        self.assertEqual(self.h["AISP_PMGR_PS_RMX"], int(self.c["pmgr_parent_domains"]["ps_rmx"], 16))
        self.assertEqual(self.h["AISP_PMGR_PS_ISP_SYS"], int(self.c["pmgr_parent_domains"]["ps_isp_sys"], 16))
        windows = {w[0]: (w[1], w[2]) for w in self.c["_windows"]}
        self.assertEqual(windows["coproc"][0], int(self.c["isp_base"], 16))
        ps = windows["pmgr-isp-ps"][0]
        self.assertEqual(ps, int(self.c["pmgr_base"], 16) + 0x4000)
        self.assertEqual(int(self.c["soc_addresses_for_firmware"]["pmu_base"], 16), ps)

    def test_dma_window_matches_guest_layout(self):
        layout = json.loads((ROOT / "config/j313-guest-layout.json").read_text())
        self.assertEqual(self.h["AISP_GUEST_LOW_IPA"], int(layout["low_mem_ipa"], 16))
        self.assertEqual(self.h["AISP_GUEST_LOW_PA"], int(layout["low_mem_pa"], 16))
        self.assertEqual(self.h["AISP_GUEST_LOW_SIZE"], int(layout["low_mem_size"], 16))
        self.assertEqual(self.h["AISP_GUEST_RAM_END"], int(layout["ram_end"], 16))
        self.assertLessEqual(self.h["AISP_GUEST_RAM_BASE"], int(layout["phys_base"], 16))
        text = (ROOT / "drivers/storage/appleans/common/ans_direct.h").read_text()
        self.assertIn(f"#define ANSD_RAM_BASE 0x{self.h['AISP_GUEST_RAM_BASE']:x}ULL", text)

    def test_interrupts_do_not_collide_with_known_guest_vintids(self):
        used = {64, 857, 865} | set(range(880, 889))  # NVMe synthetic, xHCI, input, AGX G2
        for irq in self.c["interrupts"]:
            self.assertNotIn(irq["guest_vintid"], used, irq["name"])
            self.assertTrue(irq["level"])

    def test_hid_is_unique_in_the_platform_dsdt(self):
        if not DSDT.exists():
            self.skipTest("mu checkout not present in this worktree")
        for inc in DSDT.parent.glob("*.asl*"):
            self.assertNotIn(f'"{self.c["acpi_hid"]}"', inc.read_text(errors="ignore"), inc.name)

    def test_asl_compiles_and_sentinels_patch_exactly_once(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        with tempfile.TemporaryDirectory() as tmp:
            asl = Path(tmp) / "t.asl"
            asl.write_text('DefinitionBlock ("", "DSDT", 2, "TEST", "ISPTEST", 1)\n{\n Scope (\\_SB)\n {\n'
                           + gen.ASL_OUT.read_text() + " }\n}\n")
            run = subprocess.run([iasl, "-vs", str(asl)], cwd=tmp, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            aml = (Path(tmp) / "t.aml").read_bytes()
        self.assertIn(b"APPL0004", aml)
        values = {name: 0x1000 + i for i, name in enumerate(self.c["_sentinels"])}
        patched = gen.patch_aml(aml, values, self.c["_sentinels"])
        for name, sentinel in self.c["_sentinels"].items():
            self.assertNotIn(sentinel.to_bytes(8, "little"), patched, name)
            self.assertIn(b"\x0e" + values[name].to_bytes(8, "little"), patched)
        with self.assertRaises(ValueError):
            gen.patch_aml(patched, values, self.c["_sentinels"])  # already patched
        with self.assertRaises(KeyError):
            gen.patch_aml(aml, {}, self.c["_sentinels"])

    def test_loader_rejects_overlapping_windows(self):
        bad = json.loads(gen.CONTRACT.read_text())
        bad["mmio_windows"].append({"name": "x", "base": "0x22c0e8000", "size": "0x4000", "source": "t"})
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "c.json"
            p.write_text(json.dumps(bad))
            with self.assertRaises(ValueError):
                gen.load(p)


if __name__ == "__main__":
    unittest.main()
