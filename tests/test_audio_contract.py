"""Audio machine contracts: generated files, DT cross-check, ASL compile, safety and portability gates."""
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

from tools import generate_audio_contract as gen  # noqa: E402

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


def _registry_path():
    """The architect-owned registry lives in the main checkout's untracked .local."""
    cands = [ROOT / ".local" / "handoff" / "IPA-GSIV-REGISTRY.md"]
    try:
        common = subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=ROOT, text=True,
                                capture_output=True, check=True).stdout.strip()
        cands.append((ROOT / common).resolve().parent / ".local" / "handoff" / "IPA-GSIV-REGISTRY.md")
    except (OSError, subprocess.CalledProcessError):
        pass
    for c in cands:
        if c.exists():
            return c
    return None


def _live_registry_gsivs():
    """GSIV column of every registry table row: (owned by other lines, owned by audio)."""
    p = _registry_path()
    taken, audio = set(), set()
    if p is None:
        return taken, audio
    for line in p.read_text().splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) < 3 or not line.lstrip().startswith("|") or cells[1] in ("GSIV", "---"):
            continue
        nums = {int(n) for n in re.findall(r"\b(\d{2,4})\b", cells[1])}
        (audio if cells[2].lower().startswith("audio") else taken).update(nums)
    return taken, audio


class J313AudioContractTests(unittest.TestCase):
    def setUp(self):
        self.path = gen.CONFIG_DIR / "j313-audio.json"
        self.c = gen.load_contract(self.path)

    def test_speaker_parameter_attribution(self):
        # D7 (2026-11-17): the J313 protection numbers come from speakersafetyd; the commit, the
        # file, its hash and the licence are recorded in the config, the generated table and the notices.
        commit = "a87e6da5627150edd3ac45c622739c5998ebc3a1"
        file_sha = "d406bafc24c42179980db2ea6cb39d8d31aa1c503363a48e8412cc27adf3c890"
        src = json.loads((ROOT / "config" / "j313-audio.json").read_text())["speakers"]["protection"]["source"]
        gen = (ROOT / "drivers" / "audio" / "common" / "src" / "apple_audio_machines.generated.c").read_text()
        notices = (ROOT / "drivers" / "audio" / "THIRD_PARTY_NOTICES.md").read_text()
        for text in (src, gen, notices):
            for needle in (commit, file_sha, "GPL-2.0-only", "D7"):
                self.assertIn(needle, text)

    def test_generated_outputs_are_current(self):
        _, rendered = gen.outputs()
        for path, text in rendered.items():
            self.assertTrue(path.exists(), path)
            self.assertEqual(path.read_text(), text, f"{path.name} stale: run tools/generate_audio_contract.py")

    def test_every_machine_contract_loads_and_is_named_by_file(self):
        contracts, _ = gen.outputs()
        self.assertEqual(len(contracts), len(gen.contract_paths()))
        bad = json.loads(self.path.read_text())
        bad["machine_id"] = "j999"
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "j313-audio.json"
            p.write_text(json.dumps(bad))
            with self.assertRaises(ValueError):
                gen.load_contract(p)

    def test_min_gain_is_computed_from_the_parameters(self):
        self.assertEqual(gen.amp_gain_dbv(self.c), 16.0)
        self.assertEqual(gen.min_gain_cdb(self.c), -1179)
        table = gen.C_TABLE.read_text()
        self.assertIn("10u, 10u, -1179, 200u", table)  # lock 200 ms + 50 ms timer <= 250 (architect 2026-11-17)

    def test_common_code_has_no_machine_or_soc_names(self):
        common = ROOT / "drivers" / "audio" / "common"
        files = [f for f in list((common / "src").glob("*.c")) + list((common / "include").glob("*.h"))
                 if not f.name.endswith(".generated.c")]
        for f in files:
            text = f.read_text()
            self.assertNotRegex(text, r"(?i)\bj\d{3}\b|\bt8\d{3}\b|\bt60\d\d\b|J313_", f.name)
            self.assertNotRegex(text, r"0x2[0-9a-fA-F]{8}", f"{f.name}: physical address literal")

    def test_common_code_names_no_codec_model_outside_codec_files(self):
        # Owner's standing requirement (review track A, portability): common code names no codec or amplifier
        # model outside the codec-specific files (apple_audio_codecs.c/.h); amplifier facts (write list, read
        # list, power and volume codes, plans) come from the amp backend the machine entry selects, machine facts
        # (gain cap, amp count) from the machine table.
        common = ROOT / "drivers" / "audio" / "common"
        codec_files = {"apple_audio_codecs.c", "apple_audio_codecs.h"}
        files = [f for f in list((common / "src").glob("*.c")) + list((common / "include").glob("*.h"))
                 if not f.name.endswith(".generated.c") and f.name not in codec_files]
        for f in files:
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", f.read_text(), flags=re.S)
            self.assertNotRegex(code, r"(?i)tas27\d\d|tas57\d\d|cs42l8\d|sn01277\d", f.name)
        stage = (common / "include" / "speaker_stage.h").read_text()
        self.assertNotRegex(stage, r"GAIN_CAP_STEP|DVC_CODE|0xc8")  # no amp register semantics in the stage header
        for name in ("speaker_amp_gate.h", "speaker_supervisor.h"):
            hdr = (common / "include" / name).read_text()
            self.assertNotRegex(hdr, r"#define (AG|SS)_MAX_AMPS 2u", name)  # one capacity: AA_MAX_AMPS

    def test_stage_s_power_at_each_machines_cap(self):
        # S stays a compile-time ceiling (speaker_stage.h, centi-dB below full scale); what it means in power depends
        # on each machine's gain cap and speaker impedance.  The generator refuses a machine whose cap and impedance
        # put the worst-case signal at S (full-scale square) above the machine's stage_s_max_mw.
        s_cdb = int(re.search(r"#define AA_SPK_STAGE_S_CDB \((-?\d+)\)",
                              (ROOT / "drivers" / "audio" / "common" / "include" / "speaker_stage.h").read_text()).group(1))
        self.assertEqual(gen.stage_s_cdb(), s_cdb)
        mw = gen.stage_s_worst_mw(self.c)
        self.assertAlmostEqual(mw, 16.25, delta=0.1)  # 16 dBV cap, 4.9 ohm, -30 dB (SPEAKER_STAGE3 4.9)
        self.assertGreaterEqual(self.c["speakers"]["stage_s_max_mw"], mw)
        self.assertTrue(self.c["speakers"].get("stage_s_source"))
        data = json.loads(self.path.read_text())
        data["speakers"]["amp_gain_cap_step"] = 20  # +5 dB: S would exceed the bound
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "j313-audio.json"
            p.write_text(json.dumps(data))
            with self.assertRaises(ValueError):
                gen.load_contract(p)
        # the amp count is bounded by the one capacity constant in apple_audio_machine.h
        self.assertEqual(gen.max_amps(), int(re.search(r"#define AA_MAX_AMPS (\d+)u",
                         (ROOT / "drivers" / "audio" / "common" / "include" / "apple_audio_machine.h").read_text()).group(1)))

    def test_speaker_admac_tx_channel_follows_the_channel_rule(self):
        # Track B request 2026-11-19: the speaker link's ADMAC TX channel is cluster 1 TXA = 4 x 1 + 0 = 4 (config
        # admac_channel_rule, t8103.dtsi dma-names; the live ADT shows macOS on channel 4 for mca1a).  Generated, and
        # validated against the rule for both links.
        self.assertEqual(self.c["speakers"]["admac_tx_channel"], 4)
        self.assertEqual(gen.admac_channel(self.c["speakers"]["fe_cluster"], "txa"), 4)
        table = gen.render_c([self.c])
        self.assertIn("    {1u, 1u, 0x3u, 4u, 0u, 8u, 32u, 256u, 24576000u},", table)
        self.assertIn("    {1u, 0u, 0x4u, 0u, 3u, 2u, 32u, 64u, 24576000u},", table)  # headphone unchanged
        for field, value in (("admac_tx_channel", 0), ("admac_tx_channel", 5), (None, None)):
            data = json.loads(self.path.read_text())
            if field is None:
                del data["speakers"]["admac_tx_channel"]
            else:
                data["speakers"][field] = value
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises((ValueError, KeyError)):
                    gen.load_contract(p)
        data = json.loads(self.path.read_text())
        data["headphone"]["admac_tx_channel"] = 1
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "j313-audio.json"
            p.write_text(json.dumps(data))
            with self.assertRaises(ValueError):
                gen.load_contract(p)

    def test_sense_link_follows_the_channel_rule(self):
        # Sense stage 1 (SENSE_CAPTURE_STAGE0.md section 0): the sense FE is cluster 2, a clock consumer of the
        # speaker ports, capturing on RXB (Linux mca.c USE_RXB_FOR_CAPTURE) -> ADMAC rx2b = 4 x 2 + 3 = 11;
        # 16 slots x 16 bits = the speaker link's 256 fs BCLK.  Generated as the machine's `sense` link.
        spk = self.c["speakers"]
        self.assertEqual((spk["sense_fe_cluster"], spk["sense_admac_rx_channel"]), (2, 11))
        self.assertEqual((spk["sense_slots"], spk["sense_slot_width"]), (16, 16))
        self.assertEqual(gen.admac_channel(2, "rxb"), 11)
        table = gen.render_c([self.c])
        self.assertIn("    {1u, 2u, 0x3u, 0u, 11u, 16u, 16u, 256u, 24576000u}, /* sense */", table)
        self.assertIn("    {1u, 1u, 0x3u, 4u, 0u, 8u, 32u, 256u, 24576000u},", table)  # speakers unchanged
        self.assertIn("    {1u, 0u, 0x4u, 0u, 3u, 2u, 32u, 64u, 24576000u},", table)  # headphone unchanged
        for field, value in (("sense_admac_rx_channel", 9), ("sense_admac_rx_channel", 3),
                             ("sense_fe_cluster", 1), ("sense_fe_cluster", 0), ("sense_slots", 8),
                             ("sense_slot_width", 32), ("sense_admac_rx_channel", None)):
            data = json.loads(self.path.read_text())
            if value is None:
                del data["speakers"][field]
            else:
                data["speakers"][field] = value
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises((ValueError, KeyError), msg=f"{field}={value}"):
                    gen.load_contract(p)

    def test_amp_i2c_controller_and_address_pinned(self):
        # F3 (B3 precondition): each amp's (controller, 7-bit address) comes from the machine table: left 0x31 on
        # I2C1 (the amp_i2c MMIO role), right 0x34 on I2C3 (the codec's controller, codec_i2c).
        self.assertEqual([(a["name"], a["i2c_bus"], gen._int(a["addr"])) for a in self.c["speakers"]["amps"]],
                         [("Left", "i2c1", 0x31), ("Right", "i2c3", 0x34)])
        self.assertEqual(gen.amp_i2c_role(self.c, self.c["speakers"]["amps"][0]), "amp_i2c")
        self.assertEqual(gen.amp_i2c_role(self.c, self.c["speakers"]["amps"][1]), "codec_i2c")
        table = gen.render_c([self.c])
        self.assertIn("{AA_AMP_TAS2770, 2u, 10u, {{0u, 2u, 0u, AA_MMIO_AMP_I2C, 0x31u, 100000u}, "
                      "{1u, 6u, 4u, AA_MMIO_CODEC_I2C, 0x34u, 100000u}}},", table)
        for mutate in ({"i2c_bus": "i2c9"}, {"addr": "0x48"}, {"addr": "0x80"}, {"addr": "0x0"}):
            data = json.loads(self.path.read_text())
            data["speakers"]["amps"][1].update(mutate)  # unknown bus, the codec's address, not 7-bit
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    gen.load_contract(p)
        hdr = (ROOT / "drivers" / "audio" / "common" / "include" / "apple_audio_machine.h").read_text()
        self.assertRegex(hdr, r"uint8_t i2c_role;\s+/\*[^*]*\*/\s*uint8_t i2c_addr;")

    def test_amp_bus_speed_from_the_machine_table(self):
        # Review track A item 5 (F-C3): each amp's bus speed is a machine fact with a source (t8103.dtsi gives i2c1
        # no clock-frequency: i2c-pasemi-platform.c falls back to I2C_MAX_STANDARD_MODE_FREQ, 100 kHz); an amp on
        # the codec's controller must use the codec's speed (one controller, one divider).
        self.assertEqual([a["i2c_bus_hz"] for a in self.c["speakers"]["amps"]], [100000, 100000])
        self.assertTrue(self.c["speakers"].get("amp_i2c_hz_source"))
        for amp, hz in ((0, 0), (0, 1000001), (1, 400000)):
            data = json.loads(self.path.read_text())
            data["speakers"]["amps"][amp]["i2c_bus_hz"] = hz
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    gen.load_contract(p)

    def test_speakers_cannot_be_enabled_by_the_contract(self):
        data = json.loads(self.path.read_text())
        data["speakers"]["enabled"] = True
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "j313-audio.json"
            p.write_text(json.dumps(data))
            with self.assertRaises(ValueError):
                gen.load_contract(p)
        self.assertIn("0u, /* speakers_enabled: never set by the generator */", gen.render_c([self.c]))

    def test_hid_and_vintids_do_not_collide_with_existing_contracts(self):
        # Regression: the audio routes used 889, the AGX scanout vINTID, because the old
        # check used a hand-written set (it assumed AGX at 880-888).  Now: the vINTIDs must
        # be audio's own registry reservation and collide with nothing owned by another line.
        self.assertEqual(self.c["acpi_hid"], "APPL0006")
        snap = json.loads((ROOT / "config" / "gsiv-registry-snapshot.json").read_text())
        taken = {int(k) for k in snap["taken"]}
        live_taken, live_audio = _live_registry_gsivs()
        vints = [irq["guest_vintid"] for irq in self.c["interrupts"].values()]
        self.assertEqual(len(set(vints)), len(vints))
        for v in vints:
            self.assertNotIn(v, taken, f"GSIV {v} is owned by another line ({snap['taken'].get(str(v))})")
            self.assertNotIn(v, live_taken, f"GSIV {v} is owned by another line in the live registry")
            self.assertIn(v, snap["audio_reserved"], f"GSIV {v} is not an audio reservation")
            if live_audio:
                self.assertIn(v, live_audio, f"GSIV {v} is not reserved for audio in the live registry")
        # The generated ACPI include and m1n1 header carry exactly these numbers.
        asl = (ROOT / "drivers" / "audio" / "acpi" / "J313AppleAudio.asl.inc").read_text()
        hdr = (ROOT / "drivers" / "audio" / "m1n1" / "hv_apple_audio_j313.generated.h").read_text()
        asl_irqs = {int(x, 16) for x in re.findall(r"Interrupt \([^)]*\)\s*\{\s*0x([0-9A-Fa-f]+)", asl)}
        self.assertEqual(asl_irqs, set(vints))
        for v in vints:
            self.assertIn("0x%x" % v, hdr.lower())
        self.assertFalse(asl_irqs & (taken | live_taken))

    def test_registry_parser_sees_known_rows(self):
        live_taken, live_audio = _live_registry_gsivs()
        if not live_taken and not live_audio:
            self.skipTest("live registry not reachable from this checkout")
        self.assertIn(961, live_taken)
        self.assertEqual({963, 964} & live_audio, {963, 964})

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
        self.assertEqual(regs(i2c3)[0], (int(mm["codec_i2c"]["base"], 16), int(mm["codec_i2c"]["size"], 16)))
        self.assertIn("AIC_IRQ 630", i2c3)
        i2c1 = reg_of("i2c1")  # P1 amp bus: optional role, same base/size as the DT
        self.assertEqual(regs(i2c1)[0], (int(mm["amp_i2c"]["base"], 16), int(mm["amp_i2c"]["size"], 16)))
        self.assertIn("AIC_IRQ 628", i2c1)
        self.assertIn("APPLE_PINMUX(201, 1)", soc)
        self.assertIn("APPLE_PINMUX(199, 1)", soc)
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
        self.assertIn("cirrus,ts-inv = <%d>" % self.c["headphone"]["codec_ts_inv"], board)
        self.assertIn("clock-frequency = <900000000>", (dt / "t8103-jxxx.dtsi").read_text())

    def test_amp_bus_is_an_optional_role(self):
        # P1 (SPEAKER_STAGE3.md 5a): the left amp's I2C1 bus is an optional seventh role.  The six
        # required ranges (MMIO_ORDER) stay what the m1n1 A1 check compares and what the default
        # ACPI table exposes, so the installed driver (exactly six) and MUAUD004 stay valid.
        self.assertEqual(gen.MMIO_ORDER, ["mca_cluster", "mca_switch", "admac", "nco", "codec_i2c", "dart"])
        self.assertEqual(gen.OPTIONAL_MMIO_ORDER, ["amp_i2c", "sdz_guard"])
        amp = self.c["mmio"]["amp_i2c"]
        self.assertEqual((amp["adt_path"], amp["reg_index"], amp["base"], amp["size"], amp["optional"]),
                         ("/arm-io/i2c1", 0, "0x235014000", "0x4000", "amp_bus"))
        self.assertEqual(gen.amp_bus_amp(self.c)["addr"], "0x31")
        self.assertEqual(gen.amp_bus_amp(self.c)["name"], "Left")

        _, rendered = gen.outputs()
        default = rendered[gen.ACPI_DIR / "J313AppleAudio.asl.inc"]
        variant = rendered[gen.ACPI_DIR / "J313AppleAudioAmpBus.asl.inc"]
        prereq = rendered[gen.ACPI_DIR / "J313AppleAudioSpeakerPrereq.asl.inc"]

        def ranges(asl):
            return re.findall(r"0x([0-9A-F]{16}), 0x([0-9A-F]{16}), 0x0,\s+0x([0-9A-F]{16})", asl)

        req = [(int(self.c["mmio"][n]["base"], 16), int(self.c["mmio"][n]["size"], 16)) for n in gen.MMIO_ORDER]
        self.assertEqual([(int(b, 16), int(s, 16)) for b, _, s in ranges(default)], req)
        self.assertEqual([(int(b, 16), int(s, 16)) for b, _, s in ranges(variant)], req + [(0x235014000, 0x4000)])
        self.assertEqual([(int(b, 16), int(s, 16)) for b, _, s in ranges(prereq)],
                         req + [(0x235014000, 0x4000), (0x300020000, 0x1000)])
        self.assertNotIn("235014000", default)
        self.assertNotIn("300020000", default + variant)
        # Same device otherwise: HID, AMID, interrupts (no amp-bus IRQ), properties.
        strip = lambda asl: re.sub(r"(?s)Name \(_CRS.*?\}\)\n|//[^\n]*\n", "", asl)
        self.assertEqual(strip(default), strip(variant))
        self.assertEqual(strip(default), strip(prereq))
        self.assertEqual(re.findall(r"Interrupt \(", variant), re.findall(r"Interrupt \(", default))
        self.assertEqual(re.findall(r"Interrupt \(", prereq), re.findall(r"Interrupt \(", default))
        # The C table carries the optional entries after the six; the m1n1 header names the amp bus.
        table = gen.C_TABLE.read_text()
        self.assertIn("{0x235004000ull, 0x4000ull}, {0x235014000ull, 0x4000ull}, {0x300020000ull, 0x1000ull}}",
                      table)
        hdr = (ROOT / "drivers" / "audio" / "m1n1" / "hv_apple_audio_j313.generated.h").read_text()
        for line in ("#define HV_APPLE_AUDIO_AMP_I2C_BASE 0x235014000ULL",
                     "#define HV_APPLE_AUDIO_AMP_I2C_SIZE 0x4000ULL",
                     "#define HV_APPLE_AUDIO_AMP_I2C_ADDR 0x31ULL",
                     '#define HV_APPLE_AUDIO_AMP_I2C_ADT_PATH "/arm-io/i2c1"'):
            self.assertIn(line, hdr)
        self.assertNotIn("AMP_I2C_AIC", hdr)  # no route: AppleAudio polls the bus

    def test_amp_bus_contract_is_validated(self):
        def broken(mutate):
            data = json.loads(self.path.read_text())
            mutate(data)
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    gen.load_contract(p)

        broken(lambda d: d["mmio"]["amp_i2c"].pop("optional"))                 # not marked optional
        broken(lambda d: d["mmio"]["dart"].__setitem__("optional", "amp_bus"))  # required role marked
        broken(lambda d: d["mmio"]["amp_i2c"].__setitem__("optional", "other"))
        broken(lambda d: d["mmio"]["amp_i2c"].__setitem__("size", "0x1000"))   # not 16 KiB
        broken(lambda d: d["mmio"].__setitem__("extra", dict(d["mmio"]["dart"])))
        broken(lambda d: d["speakers"]["amps"][0].__setitem__("i2c_bus", "i2c3"))  # no amp on the bus
        broken(lambda d: d["speakers"]["amps"][1].__setitem__("i2c_bus", "i2c1"))  # two amps on it
        broken(lambda d: d["speakers"].__setitem__("sdz_adt_node", "/arm-io/i2c3/audio-tas5770L-spkr-r"))
        # Without the optional role: the six-range outputs only, the C entry zero, no variant.  The
        # guard page alone would still give the default table and no AmpBus/SpeakerPrereq variant.
        data = json.loads(self.path.read_text())
        data["mmio"].pop("amp_i2c")
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "j313-audio.json"
            p.write_text(json.dumps(data))
            c = gen.load_contract(p)
        self.assertEqual(gen.render_asl(c), gen.render_asl(self.c))
        self.assertIn("{0x235004000ull, 0x4000ull}, {0x0ull, 0x0ull}, {0x300020000ull, 0x1000ull}}", gen.render_c([c]))
        self.assertNotIn("AMP_I2C", gen.render_m1n1(c))
        for optional in (("amp_i2c",), ("amp_i2c", "sdz_guard")):
            with self.assertRaises(ValueError):
                gen.render_asl(c, optional)
        with self.assertRaises(ValueError):
            gen.render_asl(self.c, ("sdz_guard", "amp_i2c"))  # only the listed variants

    def test_sdz_guard_is_the_m1n1_guard_page(self):
        # P2: the synthetic guard page, one 4 KiB page on a 16 KiB aligned base, no ADT node, and the
        # same IPA/size as m1n1's HV_SDZG_IPA / HV_SDZG_SIZE (src/hv_apple_audio_guard.h).
        g = self.c["mmio"]["sdz_guard"]
        self.assertEqual((g["base"], g["size"], g["optional"]), ("0x300020000", "0x1000", "sdz_guard"))
        self.assertNotIn("adt_path", g)
        self.assertTrue(g["synthetic"])
        hdr = ROOT / ".local" / "m1n1-wt-audio-p2" / "src" / "hv_apple_audio_guard.h"
        if hdr.exists():
            text = hdr.read_text()
            self.assertIn("#define HV_SDZG_IPA %sULL" % g["base"], text)
            self.assertIn("#define HV_SDZG_SIZE %sULL" % g["size"], text)
        # Not in the m1n1 audio header: the guard owns its own constant.
        self.assertNotIn("300020000", gen.render_m1n1(self.c))

        def broken(mutate):
            data = json.loads(self.path.read_text())
            mutate(data)
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    gen.load_contract(p)

        broken(lambda d: d["mmio"]["sdz_guard"].__setitem__("size", "0x4000"))      # not one page
        broken(lambda d: d["mmio"]["sdz_guard"].__setitem__("base", "0x300021000"))  # not 16 KiB aligned
        broken(lambda d: d["mmio"]["sdz_guard"].pop("synthetic"))                    # no ADT, not synthetic
        broken(lambda d: d["mmio"]["sdz_guard"].__setitem__("optional", "amp_bus"))
        broken(lambda d: d["mmio"]["amp_i2c"].pop("adt_path"))                       # only the guard is synthetic
        broken(lambda d: d["mmio"]["sdz_guard"].__setitem__("base", "0x235014000"))  # overlaps the amp bus

    def test_asl_compiles(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        for variant, roles in (("J313AppleAudio.asl.inc", gen.MMIO_ORDER),
                               ("J313AppleAudioAmpBus.asl.inc", gen.MMIO_ORDER + ["amp_i2c"]),
                               ("J313AppleAudioSpeakerPrereq.asl.inc", gen.MMIO_ORDER + gen.OPTIONAL_MMIO_ORDER)):
            body = (gen.ACPI_DIR / variant).read_text()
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
            self.assertEqual(aml.count(b"j313"), 1)  # AMID machine selector
            for name in roles:
                self.assertIn(int(self.c["mmio"][name]["base"], 16).to_bytes(8, "little"), aml)
            if variant == "J313AppleAudio.asl.inc":
                self.assertNotIn((0x235014000).to_bytes(8, "little"), aml)
            if variant != "J313AppleAudioSpeakerPrereq.asl.inc":
                self.assertNotIn((0x300020000).to_bytes(8, "little"), aml)
            for name in gen.IRQ_ORDER:
                self.assertIn(self.c["interrupts"][name]["guest_vintid"].to_bytes(4, "little"), aml)


    # The guarded build (Mu flag J313_AUDIO_STA_GUARD): _STA from the PMGR words m1n1 powers.
    PS_ON, PS_OFF = 0x2FF, 0x200  # read live on J313 (EXP2691): ADMAC on, MCA0/MCA2 off

    def _iasl(self, body, d, *flags, methods=""):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        src = Path(d) / "dsdt.asl"
        src.write_text('DefinitionBlock ("", "DSDT", 2, "TEST", "AUDIO", 1)\n{\n    Scope (\\_SB)\n    {\n'
                       + body + methods + '    }\n}\n')
        out = subprocess.run([iasl, *flags, "-p", str(Path(d) / "dsdt"), str(src)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        return (Path(d) / "dsdt.aml").read_bytes()

    def test_sta_guard_names_the_power_words(self):
        regs = self.c["m1n1_platform_init"]["sta_guard_ps"]
        self.assertEqual(regs, {"ps_i2c3": "0x23b700208", "ps_sio_adma": "0x23b700230",
                                "ps_mca0": "0x23b7002b8", "ps_mca2": "0x23b7002c8"})
        self.assertLessEqual(set(regs), set(self.c["m1n1_platform_init"]["power_domains"]))
        dt = _dt_dir()
        if dt is None:
            self.skipTest("Asahi DT reference not present")
        pmgr = (dt / "t8103-pmgr.dtsi").read_text()
        for name, addr in regs.items():
            offset = re.search(name + r": power-controller@[0-9a-f]+ \{[^}]*?reg = <0x([0-9a-f]+) 4>", pmgr)
            self.assertEqual(int(addr, 16), 0x23B700000 + int(offset.group(1), 16), name)

    def test_sta_guard_is_off_by_default(self):
        # Without the define every table is the unguarded one: a constant _STA and no PMGR access.
        for variant in ("", "SpeakerPrereq"):
            body = (gen.ACPI_DIR / f"J313AppleAudio{variant}.asl.inc").read_text()
            self.assertIn("#ifdef J313_AUDIO_STA_GUARD", body)
            plain = re.sub(r"(?s)#ifdef J313_AUDIO_STA_GUARD\n.*?#else\n(.*?)#endif\n", r"\1", body)
            self.assertEqual(plain.count("Name (_STA, 0x0F)"), 1)
            self.assertNotIn("OperationRegion", plain)
            with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
                self.assertEqual(self._iasl(body, d), self._iasl(plain, e))

    def test_sta_guard_decides_from_the_power_words(self):
        acpiexec = shutil.which("acpiexec")
        if not acpiexec:
            self.skipTest("acpiexec not installed")
        regs = [int(v, 16) for v in self.c["m1n1_platform_init"]["sta_guard_ps"].values()]
        on, off = self.PS_ON, self.PS_OFF
        cases = [([on] * 4, 0x0F), ([0xFF] * 4, 0x0F),       # m1n1 with the audio platform
                 ([off] * 4, 0), ([0] * 4, 0),                # nothing powered
                 ([0xFF, on, off, off], 0),                   # the standing image: I2C3 and ADMAC only
                 ([0xFFFFFFFF] * 4, 0),                       # unmapped read
                 ([on, on, on, 0x20F], 0), ([on, on, on, 0x2F0], 0),    # target or actual state alone
                 ([on, on, on, 0x800002FF], 0), ([on, on, on, 0x6FF], 0)]  # in reset; device disabled
        cases += [([off if i == k else on for i in range(4)], 0) for k in range(4)]
        fields = "".join(f"        OperationRegion (TR{i}, SystemMemory, 0x{a:X}, 4)\n"
                         f"        Field (TR{i}, DWordAcc, NoLock, Preserve) {{ TV{i}, 32 }}\n"
                         for i, a in enumerate(regs))
        calls = "".join("        Method (T%03d, 0, Serialized) { %s Return (\\_SB.AUDI._STA ()) }\n"
                        % (n, " ".join(f"Store (0x{v:X}, TV{i})" for i, v in enumerate(vals)))
                        for n, (vals, _) in enumerate(cases))
        for variant in ("", "SpeakerPrereq"):
            body = (gen.ACPI_DIR / f"J313AppleAudio{variant}.asl.inc").read_text()
            with tempfile.TemporaryDirectory() as d:
                self._iasl(body, d, "-DJ313_AUDIO_STA_GUARD", methods=fields + calls)
                batch = ";".join("execute \\_SB.T%03d" % n for n in range(len(cases)))
                out = subprocess.run([acpiexec, "-b", batch, str(Path(d) / "dsdt.aml")],
                                     capture_output=True, text=True, cwd=d, timeout=60).stdout
            got = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]{16})", out)]
            self.assertEqual(got, [want for _, want in cases], out[-3000:])

    def test_sta_guard_contract_is_validated(self):
        def broken(mutate):
            data = json.loads(self.path.read_text())
            mutate(data["m1n1_platform_init"])
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    gen.load_contract(p)

        broken(lambda i: i.pop("sta_guard_ps"))
        broken(lambda i: i.__setitem__("sta_guard_ps", {}))
        broken(lambda i: i.pop("sta_guard_source"))
        broken(lambda i: i["sta_guard_ps"].__setitem__("ps_other", "0x23b700300"))  # not a domain m1n1 powers
        broken(lambda i: i["sta_guard_ps"].__setitem__("ps_mca0", "0x23b7002ba"))   # not a 32-bit word


if __name__ == "__main__":
    unittest.main()
