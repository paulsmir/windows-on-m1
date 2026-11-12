"""J313 audio contract: generated files, DT cross-check, ASL compile, safety gates."""
from pathlib import Path
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import generate_j313_audio_contract as gen  # noqa: E402

DT_REL = Path(".local/reference/asahi-linux-asahi/arch/arm64/boot/dts/apple")


def _dt_dir():
    common = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                            cwd=ROOT, text=True, capture_output=True).stdout.strip()
    roots = [ROOT]
    if common:
        main = Path(common).parent
        roots += [main, main / ".worktrees" / "integration-ad04-windows-compiler"]
    for r in roots:
        if (r / DT_REL / "t8103.dtsi").exists():
            return r / DT_REL
    return None


class J313AudioContractTests(unittest.TestCase):
    def setUp(self):
        self.c = gen.load_contract()

    def test_generated_outputs_are_current(self):
        rendered = gen.render_all(self.c)
        for name, path in gen.OUTPUTS.items():
            self.assertTrue(path.exists(), path)
            self.assertEqual(path.read_text(), rendered[name], f"{name} stale: run tools/generate_j313_audio_contract.py")

    def test_speakers_cannot_be_enabled_by_the_contract(self):
        data = json.loads(gen.CONTRACT.read_text())
        data["speakers"]["enabled"] = True
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "c.json"
            p.write_text(json.dumps(data))
            with self.assertRaises(ValueError):
                gen.load_contract(p)
        self.assertIn("SPEAKERS_ENABLED 0x0ULL", gen.render_all(self.c)["windows"])

    def test_hid_and_vintids_do_not_collide_with_existing_contracts(self):
        self.assertEqual(self.c["acpi_hid"], "APPL0006")
        used = {857, 865, 64} | set(range(880, 889))  # usb-drd1, input, NVMe synth, AGX G2
        for irq in self.c["interrupts"].values():
            self.assertNotIn(irq["guest_vintid"], used)

    def test_resources_match_asahi_device_tree(self):
        dt = _dt_dir()
        if dt is None:
            self.skipTest("Asahi DT reference not present")
        soc = (dt / "t8103.dtsi").read_text()
        board = (dt / "t8103-j313.dts").read_text()

        def reg_of(label):
            m = re.search(label + r":[^{]*\{(.*?)\n\t\t\};", soc, re.S)
            self.assertIsNotNone(m, label)
            return m.group(1)

        def regs(body):
            return [(int(a, 16) << 32 | int(b, 16), int(s, 16))
                    for a, b, s in re.findall(r"<0x(\w+) 0x(\w+) 0x0 0x(\w+)>", body)]

        mca = reg_of("mca")
        mm = self.c["mmio"]
        self.assertEqual(regs(mca)[0], (int(mm["mca_cluster"]["base"], 16), int(mm["mca_cluster"]["size"], 16)))
        self.assertEqual(regs(mca)[1], (int(mm["mca_switch"]["base"], 16), int(mm["mca_switch"]["size"], 16)))
        admac = reg_of("admac")
        self.assertEqual(regs(admac)[0], (int(mm["admac"]["base"], 16), int(mm["admac"]["size"], 16)))
        self.assertIn("AIC_IRQ 626", admac)
        self.assertIn("iommus = <&sio_dart 2>", admac)
        self.assertNotIn("dma-coherent", admac)
        nco = reg_of("nco")
        self.assertEqual(regs(nco)[0], (int(mm["nco"]["base"], 16), int(mm["nco"]["size"], 16)))
        i2c3 = reg_of("i2c3")
        self.assertEqual(regs(i2c3)[0], (int(mm["i2c3"]["base"], 16), int(mm["i2c3"]["size"], 16)))
        self.assertIn("AIC_IRQ 630", i2c3)
        # Board wiring: jack codec on i2c3 @0x48, amps on i2c1 @0x31 / i2c3 @0x34,
        # SDZ AP GPIO 181, amp IRQ 182, codec IRQ 183, codec reset nub GPIO 11,
        # headphone on MCA port 2, speakers on ports 0 and 1.
        self.assertRegex(board, r"jack_codec: codec@48")
        self.assertIn("reset-gpios = <&pinctrl_nub 11 GPIO_ACTIVE_HIGH>", board)
        self.assertIn("interrupts = <183 IRQ_TYPE_LEVEL_LOW>", board)
        self.assertEqual(board.count("shutdown-gpios = <&pinctrl_ap 181 GPIO_ACTIVE_HIGH>"), 2)
        self.assertIn("sound-dai = <&mca 2>", board)
        self.assertIn("sound-dai = <&mca 0>, <&mca 1>", board)
        self.assertIn("ti,imon-slot-no = <4>", board)
        self.assertIn("clock-frequency = <900000000>", (dt / "t8103-jxxx.dtsi").read_text())

    def test_asl_compiles(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        body = gen.OUTPUTS["asl"].read_text()
        dsdt = ('DefinitionBlock ("", "DSDT", 2, "TEST", "AUDIO", 1)\n{\n'
                '    Scope (\\_SB)\n    {\n' + body + '    }\n}\n')
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / "dsdt.asl"
            src.write_text(dsdt)
            out = subprocess.run([iasl, "-p", str(Path(d) / "dsdt"), str(src)],
                                 capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            aml = (Path(d) / "dsdt.aml").read_bytes()
        self.assertEqual(aml.count(b"APPL0006"), 1)
        for name in gen.MMIO_ORDER:
            self.assertIn(int(self.c["mmio"][name]["base"], 16).to_bytes(8, "little"), aml)
        for name in gen.IRQ_ORDER:
            self.assertIn(self.c["interrupts"][name]["guest_vintid"].to_bytes(4, "little"), aml)


if __name__ == "__main__":
    unittest.main()
