"""Offline contract tests for the external display / Type-C work
(docs/drivers/tb-extdisplay/DESIGN.md)."""

import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from tb_extdisplay import adt as adtmod  # noqa: E402
from tb_extdisplay import extract_contract, hpm_decode  # noqa: E402
from tb_extdisplay.stage0_hpm_readout import ReadOnlyBus, smbus_block_read, snapshot  # noqa: E402

COMMON = ROOT / "drivers/apple-extdisplay/common"
CONTRACT = ROOT / "config/j313-tb-extdisplay.json"
LIVE_ADT = Path(os.environ.get(
    "J313_ADT_BIN",
    "/Volumes/pwdev/public_windows/.worktrees/ans-native/.local/ans-native/ANSDART001-R3/adt.bin"))


def _prop(name, value):
    name_b = name.encode().ljust(32, b"\0")
    pad = (-len(value)) % 4
    return name_b + struct.pack("<I", len(value)) + value + b"\0" * pad


def _node(props, children=()):
    blob = struct.pack("<II", len(props), len(children))
    for name, value in props:
        blob += _prop(name, value)
    for child in children:
        blob += child
    return blob


class HostCTests(unittest.TestCase):
    def test_c_modules_under_sanitizers(self):
        cc = shutil.which("clang") or shutil.which("cc")
        self.assertIsNotNone(cc, "a C compiler is required")
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "axd"
            subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wpedantic",
                            "-Wconversion", "-Wsign-conversion",
                            "-fsanitize=address,undefined", "-I", str(COMMON / "include"),
                            "-I", str(COMMON / "platform"),
                            str(ROOT / "tests/axd_extdisplay_test.c"),
                            *[str(p) for p in sorted((COMMON / "src").glob("*.c"))],
                            "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("OK", run.stdout)

    def test_kmd_target_table_under_sanitizers(self):
        cc = shutil.which("clang") or shutil.which("cc")
        self.assertIsNotNone(cc, "a C compiler is required")
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "axdt"
            subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wpedantic",
                            "-Wconversion", "-Wsign-conversion",
                            "-fsanitize=address,undefined", "-I", str(COMMON / "include"),
                            str(ROOT / "tests/axd_targets_test.c"),
                            *[str(p) for p in sorted((COMMON / "src").glob("*.c"))],
                            "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("OK", run.stdout)

    def test_common_sources_are_freestanding(self):
        allowed = {"stdbool.h", "stddef.h", "stdint.h", "axd_hpm.h", "axd_dptx.h", "axd_altmode.h",
                   "axd_extconn.h", "axd_targets.h", "axd_coldplug.h"}
        for path in list((COMMON / "src").glob("*.c")) + list((COMMON / "include").glob("*.h")):
            for line in path.read_text().splitlines():
                if line.startswith("#include"):
                    header = line.split()[1].strip('<>"')
                    self.assertIn(header, allowed, "%s includes %s" % (path.name, header))


class PlatformTableTests(unittest.TestCase):
    def test_generated_table_matches_the_contract(self):
        from tb_extdisplay import gen_platform
        contract = json.loads(CONTRACT.read_text())
        text = gen_platform.render(contract, gen_platform.build(contract))
        committed = (COMMON / "platform/axd_platform_j313.h").read_text()
        self.assertEqual(text, committed)

    def test_no_machine_names_in_common_logic(self):
        # Portability rule: machine/SoC names only in tables and generated
        # platform headers, never in the policy or protocol code.
        for path in list((COMMON / "src").glob("*.c")) + list((COMMON / "include").glob("*.h")):
            text = path.read_text()
            for name in ("J313", "j313", "T8103", "t8103"):
                self.assertNotIn(name, text, "%s mentions %s" % (path.name, name))


class AdtParserTests(unittest.TestCase):
    def test_parses_nested_nodes_and_flagged_lengths(self):
        child = _node([("name", b"hpm1\0"), ("hpm-iic-addr", struct.pack("<I", 0x3f))])
        # bit 31 of a property length is a flag, not part of the length
        flagged = b"weird".ljust(32, b"\0") + struct.pack("<I", 0x80000004) + b"\x01\x02\x03\x04"
        root = struct.pack("<II", 2, 1) + _prop("name", b"device-tree\0") + flagged + child
        tree = adtmod.load_adt(root)
        self.assertEqual(tree.name, "device-tree")
        self.assertEqual(tree.props["weird"], b"\x01\x02\x03\x04")
        node = adtmod.find(tree, "/hpm1")
        self.assertEqual(node.u32("hpm-iic-addr"), 0x3f)
        self.assertEqual([p for p, _ in adtmod.walk(tree)], ["/hpm1"])

    def test_truncated_blob_is_rejected(self):
        with self.assertRaises(ValueError):
            adtmod.load_adt(struct.pack("<II", 1, 0) + b"name")


class J313ContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.c = json.loads(CONTRACT.read_text())

    def test_one_external_pipe_two_ports(self):
        self.assertEqual(len(self.c["crossbars"]), 1)
        xbar = self.c["crossbars"][0]
        self.assertEqual(xbar["ufp_endpoints"], ["dispext0"])
        self.assertEqual(xbar["dfp_endpoints"], ["atc0", "atc1"])
        self.assertEqual(len(self.c["pipes"]), 1)
        pipe = self.c["pipes"][0]
        self.assertEqual(pipe["crossbar"], "/arm-io/display-crossbar0")
        self.assertEqual(pipe["dcp"]["path"], "/arm-io/dcpext")
        self.assertEqual(pipe["dcp"]["role"], "DCPEXT")
        self.assertTrue(pipe["dcp"]["has_rtkit_nub"])

    def test_values_match_asahi_t8103_device_tree(self):
        # arch/arm64/boot/dts/apple/t8103.dtsi and t8103-jxxx.dtsi (Asahi)
        dcp = self.c["pipes"][0]["dcp"]
        self.assertEqual(dcp["reg"][0]["addr"], "0x271c00000")
        self.assertEqual(sorted(dcp["aic_irqs"]), [466, 467, 468, 469])
        bus = self.c["hpm_buses"][0]
        self.assertEqual(bus["bus_path"], "/arm-io/i2c0")
        self.assertEqual(bus["bus_reg"][0]["addr"], "0x235010000")
        self.assertEqual(bus["manager_gpio_pin"], 106)
        # Same AP GPIO controller as AppleInput's SPI enable pin (D3).
        apple_input = json.loads((ROOT / "config/j313-apple-input.json").read_text())
        self.assertEqual(bus["gpio_reg"][0]["addr"], "0x23c100000")
        self.assertIn('"base": "0x23c100000"', json.dumps(apple_input, indent=2))
        ports = self.c["ports"]
        self.assertEqual([p["hpm"]["i2c_addr"] for p in ports], [0x38, 0x3f])
        self.assertEqual([p["location"] for p in ports], ["left-back", "left-front"])
        self.assertEqual([p["dpxbar"]["reg"][0]["addr"] for p in ports], ["0x38304c000", "0x50304c000"])
        lpdptx = [[r["addr"] for r in p["atc_phy"]["reg"]] for p in ports]
        self.assertIn("0x383050000", lpdptx[0])
        self.assertIn("0x503050000", lpdptx[1])
        self.assertEqual([p["usb_drd"]["reg"][0]["addr"] for p in ports], ["0x382280000", "0x502280000"])

    def test_native_and_tunnelled_dp_paths(self):
        for idx, port in enumerate(self.c["ports"]):
            self.assertEqual(port["dpphy_native"]["transport_tunneled"], 0)
            self.assertEqual(port["dpphy_native"]["dp_switch_dfp_port"], 0)
            self.assertEqual(port["dpphy_native"]["dp_switch_dfp_endpoint"], idx)
            self.assertEqual(port["dpphy_native"]["atc_phy"], "/arm-io/atc-phy%d" % idx)
            self.assertEqual([d["transport_tunneled"] for d in port["dpin_tunneled"]], [1, 1])
            self.assertEqual([d["dp_switch_dfp_port"] for d in port["dpin_tunneled"]], [1, 2])
            self.assertEqual(port["hpm"]["acio_parent"], "/arm-io/acio%d" % idx)
            self.assertEqual(port["acio"]["atc_phy_parent"], "/arm-io/atc-phy%d" % idx)
            self.assertEqual(port["apciec"]["acio_parent"], "/arm-io/acio%d" % idx)
            # Both HPMs list transport types 1..5; the DP adapters (dpphy, dpin*)
            # carry transport-type 5, so DP is offered on both ports.  The
            # meaning of types 1..4 is not established.
            self.assertEqual(port["dpphy_native"]["transport_type"], 5)
            self.assertEqual(port["hpm"]["transports_supported"], [1, 2, 3, 4, 5])

    def test_contract_is_sanitized(self):
        text = CONTRACT.read_text()
        for forbidden in ("serial-number", "mac-address", "nonce", "thunderbolt-drom", "unique"):
            self.assertNotIn(forbidden, text)

    @unittest.skipUnless(LIVE_ADT.exists(), "live J313 adt.bin not present on this host")
    def test_contract_regenerates_from_live_adt(self):
        blob = LIVE_ADT.read_bytes()
        regenerated = extract_contract.extract(blob)
        self.assertEqual(regenerated, self.c)


class HpmEvidenceMapTests(unittest.TestCase):
    def setUp(self):
        self.regmap = hpm_decode.load_map()

    def test_verified_registers_match_c_header(self):
        header = (COMMON / "include/axd_hpm.h").read_text()
        for reg in self.regmap["registers"]:
            if reg["evidence"] == "verified-source" and reg["name"] != "INT_EVENT1":
                self.assertIn("AXD_HPM_REG_%s 0x%02xu" % (reg["name"], reg["addr"]), header)
        self.assertIn("AXD_HPM_REG_INT_EVENT1 0x14u", header)
        self.assertIn("AXD_HPM_IRQ_WIDTH 9u", header)

    def test_policy_fields_are_source_verified_and_match_c(self):
        # DESIGN.md U1: resolved from Asahi tipd (D1).  Every field the C
        # decoder acts on must be verified and carry the same bit position.
        header = (COMMON / "include/axd_hpm.h").read_text()
        fields = {(f["register"], f["name"]): f for f in self.regmap["fields"]}
        expect = {
            ("STATUS", "plug_present"): "AXD_HPM_STATUS_PLUG_PRESENT (1u << 0)",
            ("STATUS", "plug_upside_down"): "AXD_HPM_STATUS_UPSIDE_DOWN (1u << 4)",
            ("DATA_STATUS", "usb3_connection"): "AXD_HPM_DATA_USB3 (1u << 5)",
            ("DATA_STATUS", "dp_connection"): "AXD_HPM_DATA_DP_CONNECTION (1u << 8)",
            ("DATA_STATUS", "dp_pin_assignment"): "AXD_HPM_DATA_DP_PIN_SHIFT 10u",
            ("DATA_STATUS", "hpd_irq"): "AXD_HPM_DATA_HPD_IRQ (1u << 14)",
            ("DATA_STATUS", "hpd_level"): "AXD_HPM_DATA_HPD_LEVEL (1u << 15)",
            ("DATA_STATUS", "thunderbolt_connection"): "AXD_HPM_DATA_TBT_CONNECTION (1u << 16)",
            ("DATA_STATUS", "usb4_connection"): "AXD_HPM_DATA_USB4_CONNECTION (1u << 23)",
            ("INT_EVENT1", "plug_event"): "AXD_HPM_INT_PLUG_EVENT 1u",
            ("INT_EVENT1", "status_update"): "AXD_HPM_INT_STATUS_UPDATE 8u",
            ("INT_EVENT1", "data_status_update"): "AXD_HPM_INT_DATA_STATUS_UPDATE 10u",
        }
        for key, define in expect.items():
            f = fields[key]
            self.assertIn(f["evidence"], hpm_decode.VERIFIED, key)
            self.assertIn(define, header)
            self.assertIn(str(f["bit"]), define, key)
        self.assertNotIn(fields[("DP_SID_STATUS", "hpd_state_vdo")]["evidence"], hpm_decode.VERIFIED)

    def test_decoder_refuses_unverified_fields(self):
        snap = {"registers": {"0x5f": "03810000", "0x1a": "11000000"}}
        result = hpm_decode.decode(snap, self.regmap)
        values = {r["field"]: r["value"] for r in result["decoded"]}
        self.assertEqual(values["data_connection"], 1)
        self.assertEqual(values["dp_connection"], 1)
        self.assertEqual(values["hpd_level"], 1)
        self.assertEqual(values["plug_upside_down"], 1)
        self.assertTrue(any(r["field"] == "hpd_state_vdo" for r in result["refused"]))
        self.assertTrue(all(r["verified"] for r in result["decoded"]))

    def test_verified_field_requires_bit_position(self):
        bad = json.loads(json.dumps(self.regmap))
        bad["fields"].append({"register": "DATA_STATUS", "name": "x", "bit": None,
                              "width": None, "evidence": "verified-hardware"})
        with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
            json.dump(bad, f)
        try:
            with self.assertRaises(ValueError):
                hpm_decode.load_map(Path(f.name))
        finally:
            os.unlink(f.name)


class Stage0ReadoutTests(unittest.TestCase):
    class FakeBus:
        def __init__(self):
            self.reads = []

        def read_reg(self, addr, reg, nbytes):
            self.reads.append((addr, reg, nbytes))
            return bytes([nbytes - 1]) + bytes(range(nbytes - 1))

        def write_reg(self, *a):  # must never be reached
            raise AssertionError("write reached the bus")

    def test_readout_is_read_only_and_strips_length_byte(self):
        fake = self.FakeBus()
        bus = ReadOnlyBus(fake)
        with self.assertRaises(PermissionError):
            bus.write_reg(0x3f, 0x08, b"SSPS")
        contract = json.loads(CONTRACT.read_text())
        result = snapshot(bus, contract, 1, hpm_decode.load_map())
        self.assertEqual(result["i2c_addr"], 0x3f)
        self.assertEqual(result["errors"], {})
        self.assertEqual(result["registers"]["0x14"], bytes(range(9)).hex())
        self.assertNotIn("0x09", result["registers"])  # DATA1 mailbox skipped
        self.assertEqual(len(bytes.fromhex(result["registers"]["0x58"])), 17)
        self.assertTrue(all(addr == 0x3f for addr, _, _ in fake.reads))

    def test_bus_is_found_from_the_contract(self):
        from tb_extdisplay.stage0_hpm_readout import bus_for_port
        contract = json.loads(CONTRACT.read_text())
        self.assertEqual(bus_for_port(contract, 1), "/arm-io/i2c0")
        spmi = json.loads(json.dumps(contract))
        spmi["hpm_buses"][0]["bus_compatible"] = ["spmi,t8122"]
        self.assertIsNone(bus_for_port(spmi, 1))

    def test_short_block_is_reported(self):
        class Short:
            def read_reg(self, addr, reg, nbytes):
                return bytes([1, 0xaa]) + bytes(nbytes - 2)
        entry = smbus_block_read(Short(), 0x3f, 0x14, 9)
        self.assertIn("error", entry)


class Stage1aProbeTests(unittest.TestCase):
    def test_probe_targets_match_the_j313_contract(self):
        from tb_extdisplay import stage1a_dcpext_probe as probe
        contract = json.loads(CONTRACT.read_text())
        paths = probe.pipe_paths(contract)
        self.assertEqual(paths, {"dcp": "/arm-io/dcpext", "disp": "/arm-io/dispext0",
                                 "dcp_dart": "/arm-io/dart-dcpext",
                                 "disp_dart": "/arm-io/dart-dispext0"})
        self.assertEqual(probe.ENDPOINTS, (0x20, 0x23, 0x24, 0x27, 0x28, 0x29, 0x2a))

    def test_collect_is_bounded_and_lists_services(self):
        from tb_extdisplay import stage1a_dcpext_probe as probe

        class Ep:
            def __init__(self, names):
                self.serv_map = {n: object() for n in names}

        class Dcp:
            # Mirrors m1n1 proxyclient: the client has work(); .asc is the
            # register block, which has no work() (EXP2397).
            def __init__(self):
                self.calls = 0
                self.asc = object()
                self.epmap = {0x2a: Ep(["dcpdptx-port-epic0", "dcpdptx-port-epic1"]), 0x20: Ep(["system"])}

            def work(self):
                self.calls += 1

        dcp = Dcp()
        out = probe.collect(dcp, 0.01)
        self.assertGreater(dcp.calls, 0)
        self.assertEqual(list(out), ["0x20", "0x2a"])
        self.assertEqual(out["0x2a"]["services"], ["dcpdptx-port-epic0", "dcpdptx-port-epic1"])


class Stage0cS0Tests(unittest.TestCase):
    class FakeHpm:
        """A CD321x-like register file over SMBus framing."""

        def __init__(self, power_state=7, answer=b"\0\0\0\0", busy_polls=1):
            self.regs = {0x20: bytes([power_state]), 0x1a: (0x10000000).to_bytes(4, "little"),
                         0x5f: bytes(4), 0x08: bytes(4)}
            self.answer = answer
            self.busy_polls = busy_polls
            self.polls = 0
            self.raw_writes = []

        def read_reg(self, addr, reg, nbytes):
            if reg == 0x08 and self.regs[0x08] == b"SSPS":
                self.polls += 1
                if self.polls > self.busy_polls:
                    self.regs[0x08] = self.answer
                    if self.answer == bytes(4):
                        self.regs[0x20] = b"\0"
                        self.regs[0x1a] = (0x108282ff).to_bytes(4, "little")
                        self.regs[0x5f] = (0x00008573).to_bytes(4, "little")
                    return bytes([4]) + b"SSPS"
            data = self.regs.get(reg, bytes(nbytes - 1))
            return bytes([nbytes - 1]) + data.ljust(nbytes - 1, b"\0")[:nbytes - 1]

        def write_reg(self, addr, reg, data):
            self.raw_writes.append((reg, bytes(data)))
            self.regs[reg] = bytes(data)[1:]

    def _run(self, fake):
        from tb_extdisplay import stage0c_hpm_s0 as s0c
        bus = s0c.SspsOnlyBus(fake)
        contract = json.loads(CONTRACT.read_text())
        return s0c.run(bus, contract, 1, hpm_decode.load_map(), settle=0, sleep=lambda _s: None), bus

    def test_ssps_brings_the_port_up(self):
        fake = self.FakeHpm()
        result, bus = self._run(fake)
        self.assertEqual(result["command"], "done")
        self.assertEqual((result["power_state_before"], result["power_state_after"]), (7, 0))
        self.assertEqual(fake.raw_writes, [(0x09, bytes([1, 0])), (0x08, bytes([4]) + b"SSPS")])
        values = {d["field"]: d["value"] for d in result["decoded_after"]}
        self.assertEqual((values["dp_connection"], values["hpd_level"]), (1, 1))

    def test_no_command_when_already_s0(self):
        fake = self.FakeHpm(power_state=0)
        result, _ = self._run(fake)
        self.assertEqual(result["command"], "not sent: already S0")
        self.assertEqual(fake.raw_writes, [])

    def test_invalid_answer_and_bounded_poll(self):
        result, _ = self._run(self.FakeHpm(answer=b"!CMD"))
        self.assertEqual(result["command"], "invalid")
        self.assertEqual(result["cmd1_last"], "0x444d4321")
        result, _ = self._run(self.FakeHpm(busy_polls=10 ** 6))
        self.assertEqual(result["command"], "timeout")

    def test_bus_refuses_anything_but_one_ssps(self):
        from tb_extdisplay import stage0c_hpm_s0 as s0c
        bus = s0c.SspsOnlyBus(self.FakeHpm())
        with self.assertRaises(PermissionError):
            bus.write_reg(0x3f, 0x08, bytes([4]) + b"SWSr")
        bus.write_reg(0x3f, 0x09, bytes([1, 0]))
        with self.assertRaises(PermissionError):
            bus.write_reg(0x3f, 0x09, bytes([1, 0]))
        with self.assertRaises(PermissionError):
            bus.clear_fifos()


class Stage1bAtcPhyTests(unittest.TestCase):
    # EXP2408 (TBX-S0c, USB session tool) "after" registers of port 1.
    S0C = {"after": {"0x1a": "ef828210", "0x5f": "71850000", "0x20": "00"}}

    def _model(self, apply_mode=True, ret=0):
        from tb_extdisplay import stage1b_atcphy_dp as s1b
        regs = {}
        calls = []

        def read32(addr):
            return regs.get(addr, 0)

        def request(op, instance, mode, flipped):
            calls.append((op, instance, mode, flipped))
            core = 0x503000000
            if apply_mode and ret == 0:
                proto, both, lanes = s1b.EXPECTED[(mode, bool(flipped))]
                regs[core + s1b.ACIOPHY_CROSSBAR] = proto | ((1 << 17) if both else 0)
                regs[core + s1b.ACIOPHY_LANE_MODE] = lanes
                regs[core + s1b.ATCPHY_POWER_CTRL] = s1b.POWER_PHY_RESET_N
            return ret & ((1 << 64) - 1)

        return s1b, read32, request, calls

    def test_pin_d_from_exp2408_and_pass(self):
        s1b, read32, request, calls = self._model()
        contract = json.loads(CONTRACT.read_text())
        result = s1b.run(read32, request, contract, 1, self.S0C)
        self.assertEqual((result["pin"], result["mode"], result["flipped"]), ("D", 3, False))
        self.assertEqual(calls, [(0x1400, 1, 3, 0)])
        self.assertEqual(result["core"], "0x503000000")
        self.assertEqual(result["verdict"], "PASS")

    def test_expected_table_matches_atc_c(self):
        from tb_extdisplay import stage1b_atcphy_dp as s1b
        # same values the m1n1 atcphy_test asserts against the ported tables
        self.assertEqual(s1b.EXPECTED[(3, True)], (0x11, False, 0x252))
        self.assertEqual(s1b.EXPECTED[(6, False)], (0x14, True, 0x492))
        self.assertEqual(s1b.EXPECTED[(3, False)], (0x10, False, 0x489))

    def test_failures_are_reported(self):
        s1b, read32, request, _ = self._model(apply_mode=False)
        contract = json.loads(CONTRACT.read_text())
        result = s1b.run(read32, request, contract, 1, self.S0C)
        self.assertEqual(result["verdict"], "FAIL")
        s1b, read32, request, _ = self._model(ret=-1001)
        result = s1b.run(read32, request, contract, 1, self.S0C)
        self.assertEqual((result["request_ret"], result["verdict"]), (-1001, "FAIL"))
        with self.assertRaises(SystemExit):
            s1b.plan_from_s0c({"after": {"0x1a": "00000010", "0x5f": "00000000"}})


class Stage1cDcpextConnectTests(unittest.TestCase):
    S1B = {"verdict": "PASS", "atc_instance": 1, "mode": 3, "pin": "D"}
    M1N1_HEADER = ROOT / ".local/m1n1-wt-tbx-atcphy/src/tbx_dcpext.h"

    def _fake(self, **over):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        vals = {name: 0 for name, _ in s1c.FIELDS}
        vals.update(stage=s1c.STAGE_DONE, pipe=0, atc_instance=1, dcp_output=1,
                    max_lanes=2, pump_ms=3000, activate_calls=1, lane_calls=1, last_lanes=2,
                    rate_calls=1, last_rate_mbps=5400, version=4,
                    t_connect_us=4000, t_request_done_us=4510, t_hpd_done_us=4600,
                    t_activate_us=4700, t_rate_us=5200,
                    connect_sent_target=0x8010, connect_resp_target=0x8010)
        vals.update(over)
        raw = struct.pack(s1c.RESULT_FMT, *[vals[n] for n, _ in s1c.FIELDS])
        mem, calls = {}, []

        def alloc(size):
            return 0x10000

        def request(op, pipe, atc, ms, buf):
            calls.append((op, pipe, atc, ms, buf))
            mem[buf] = raw
            return 0

        def readmem(addr, size):
            return mem[addr][:size]

        return s1c, request, readmem, alloc, calls

    REGIONS = [(0x23b3d0000, 0x10, ["/arm-io/disp0"])]

    def _guard(self, change_after=False, volatile_word=False):
        state = {"n": 0}

        def snapshot(regions):
            state["n"] += 1
            words = [0x11111111, 0x22222222, 0x33333333, 0x44444444]
            if volatile_word:
                words[0] = state["n"]          # changes on every read
            if change_after and state["n"] == 3:
                words[2] = 0xdeadbeef          # changed by the request
            return {0x23b3d0000: struct.pack("<4I", *words)}

        return {"regions": self.REGIONS, "snapshot": snapshot, "settle": lambda _: None}

    def test_shared_regions_from_display_nodes(self):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        displays = {
            "/arm-io/disp0": [(0x230000000, 0x3e8000), (0x23b3d0000, 0x4000), (0x23b738000, 0x1000),
                              (0x23bc3c000, 0x1000)],
            "/arm-io/dispext0": [(0x270000000, 0x118000), (0x23b3d0000, 0x4000),
                                 (0x23b738000, 0x1000), (0x23bc3c000, 0x1000)],
        }
        got = s1c.shared_regions("/arm-io/dispext0", displays)
        self.assertEqual([(a, sz) for a, sz, _ in got],
                         [(0x23b3d0000, 0x4000), (0x23b738000, 0x1000), (0x23bc3c000, 0x1000)])
        self.assertEqual(got[0][2], ["/arm-io/disp0"])

    def test_panel_guard_stops_on_a_changed_stable_word(self):
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, _ = self._fake()
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000,
                      **self._guard(change_after=True))
        self.assertEqual(out["verdict"], "FAIL")
        self.assertEqual(out["panel_guard"]["changed"],
                         [{"addr": "0x23b3d0008", "before": "0x33333333", "after": "0xdeadbeef"}])
        s1c, request, readmem, alloc, _ = self._fake()
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000,
                      **self._guard(volatile_word=True))
        self.assertEqual(out["verdict"], "PASS")
        self.assertEqual((out["panel_guard"]["volatile_words"], out["panel_guard"]["changed_count"]), (1, 0))
        with self.assertRaises(SystemExit):
            s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000)

    def test_pass_on_pin_d_port1(self):
        s1c, request, readmem, alloc, calls = self._fake()
        contract = json.loads(CONTRACT.read_text())
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertEqual(calls, [(0x1402, 0, 1, 3000, 0x10000)])
        self.assertEqual(out["remote_port_word"], "0x8010")
        self.assertEqual(out["verdict"], "PASS")
        self.assertEqual(out["outcome"], "CONNECT_LINK_CONFIG")
        self.assertTrue(out["observed"]["ap_link_rate"])
        self.assertFalse(out["observed"]["iboot_hpd_with_modes"])

    def test_connect_without_aux_is_an_accepted_outcome(self):
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, _ = self._fake(activate_calls=0, lane_calls=0, rate_calls=0,
                                                     last_rate_mbps=0, connect_ret=-1,
                                                     connect_resp_unk=0)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        # echo matches; m1n1's unk == 0x100 rule fails but Asahi's does not
        self.assertEqual((out["verdict"], out["outcome"]), ("PASS", "CONNECT_NO_AUX"))
        self.assertFalse(out["observed"]["m1n1_connect_rule_ok"])

    def test_exp2418_shape_is_connect_no_aux_with_late_activate(self):
        # EXP2418: echo with unk 0, REQUEST_DISPLAY -110, one ACTIVATE, nothing else
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, _ = self._fake(
            connect_ret=-1, connect_resp_unk=0, request_ret=-110, lane_calls=0, last_lanes=0,
            rate_calls=0, last_rate_mbps=0, t_rate_us=0xFFFFFFFF, t_activate_us=4900)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertEqual((out["verdict"], out["outcome"]), ("PASS", "CONNECT_ACTIVATE_ONLY"))
        self.assertTrue(out["observed"]["activate_after_request_timeout"])
        self.assertIsNone(out["observed"]["t_rate_us"])
        s1c, request, readmem, alloc, _ = self._fake(request_ret=-5)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertIn("REQUEST_DISPLAY ret -5", out["problems"])

    def test_recover_reads_only_and_completes_the_guard(self):
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, calls = self._fake()
        saved = {}
        guard = self._guard()

        def failing_request(*a):
            request(*a)  # the op ran and wrote its result block ...
            saved["raw"] = readmem(a[-1], 4096)
            raise TimeoutError("UartTimeout")  # ... but the host gave up

        with self.assertRaises(TimeoutError):
            s1c.run(failing_request, readmem, alloc, contract, 1, self.S1B, 3000,
                    save_pending=lambda d: saved.update(pending=json.loads(json.dumps(d))), **guard)
        self.assertEqual(saved["pending"]["buffer"], "0x10000")
        self.assertEqual(len(calls), 1)  # the op was sent exactly once
        out = s1c.recover(lambda addr, size: saved["raw"][:size], guard["snapshot"], saved["pending"])
        self.assertTrue(out["recovered"])
        self.assertEqual(out["request_ret"], None)
        self.assertEqual(out["panel_guard"]["changed_count"], 0)
        self.assertEqual(len(calls), 1)  # recover never sends

    def test_serve_flag_is_sent_only_when_asked(self):
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, calls = self._fake(flags=1, calls_served_in_wait=2)
        sent = []
        out = s1c.run(lambda *a: (sent.append(a), request(*a[:5]))[1], readmem, alloc, contract, 1,
                      self.S1B, 3000, flags=1, **self._guard())
        self.assertEqual(len(sent[0]), 6)
        self.assertEqual(sent[0][5], 1)
        self.assertEqual((out["observed"]["serve_calls_in_wait"], out["observed"]["calls_served_in_wait"]),
                         (True, 2))
        sent.clear()
        s1c, request, readmem, alloc, calls = self._fake()
        s1c.run(lambda *a: (sent.append(a), request(*a))[1], readmem, alloc, contract, 1,
                self.S1B, 3000, **self._guard())
        self.assertEqual(len(sent[0]), 5)  # same call as the S1c2 image expects

    def _v5(self, calls, **over):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        vals = {name: 0 for name, _ in s1c.FIELDS}
        vals.update(version=5, stage=s1c.STAGE_DONE, atc_instance=1, dcp_output=1, max_lanes=2,
                    connect_sent_target=0x8010, connect_resp_target=0x8010, flags=1,
                    t_connect_us=140000, t_request_done_us=141000, t_hpd_done_us=141500,
                    t_activate_us=140500, t_rate_us=0xFFFFFFFF, call_count=len(calls))
        for i, (name, t_us) in enumerate(calls):
            vals["call_log_%d" % i] = s1c.AP_CALL_NAMES.index(name) << 24 | (t_us // 10)
        vals.update(over)
        return s1c, s1c.decode(struct.pack(s1c.RESULT_FMT, *[vals[n] for n, _ in s1c.FIELDS]))

    def test_s1c3_expectation_confirmed_and_rejected(self):
        seq = [("ACTIVATE", 140500), ("GET_MAX_LINK_RATE", 150000), ("GET_MAX_LANE_COUNT", 150100),
               ("WILL_CHANGE_LINK_CONFIG", 160000), ("SET_LINK_RATE", 160100),
               ("SET_ACTIVE_LANE_COUNT", 160200), ("GET_DRIVE_SETTINGS", 161000),
               ("DID_CHANGE_LINK_CONFIG", 170000)]
        s1c, r = self._v5(seq, calls_served_in_wait=1, lane_calls=1, last_lanes=2, rate_calls=1)
        self.assertEqual([c["call"] for c in r["calls"]][:2], ["ACTIVATE", "GET_MAX_LINK_RATE"])
        self.assertEqual(r["calls"][5]["t_us"], 160200)
        chk = s1c.s1c3_checks(r)
        self.assertEqual(chk["verdict"], "CONFIRMED (no modes yet)")
        self.assertEqual(s1c.verdict(r, 2)[3], "CONNECT_LINK_CONFIG")
        # EXP2427 shape with the flag: nothing served, still -110
        s1c, r = self._v5([("ACTIVATE", 642100)], request_ret=-110)
        self.assertTrue(s1c.s1c3_checks(r)["verdict"].startswith("REJECTED: no AP call"))
        self.assertEqual(s1c.verdict(r, 2)[3], "CONNECT_ACTIVATE_ONLY")
        # served, REQUEST_DISPLAY ok, but no link configuration
        s1c, r = self._v5([("ACTIVATE", 140500)], calls_served_in_wait=1)
        self.assertTrue(s1c.s1c3_checks(r)["verdict"].startswith("REJECTED: REQUEST_DISPLAY completes"))
        # link configuration too late (> 2 s after REQUEST_DISPLAY returned)
        s1c, r = self._v5([("ACTIVATE", 140500), ("SET_ACTIVE_LANE_COUNT", 2_500_000)],
                          calls_served_in_wait=1, lane_calls=1, last_lanes=2)
        self.assertFalse(s1c.s1c3_checks(r)["link_config_within_2s"])

    def test_v3_block_still_decodes(self):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        vals = [0] * 36
        vals[0], vals[1] = 3, 12
        r = s1c.decode(struct.pack("<36I", *vals) + bytes(8))
        self.assertEqual((r["version"], r["flags"], r["calls_served_in_wait"], r["calls"]),
                         (3, 0, 0, []))

    def test_host_timeout_exceeds_the_op_deadline(self):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        self.assertEqual(s1c.op_deadline_s(3000), 12.0)
        self.assertEqual(s1c.op_deadline_s(10000), 19.0)
        self.assertGreater(s1c.op_deadline_s(10000) + s1c.HOST_MARGIN_S, 17.0 + 3)

    def test_failures_name_the_unknown(self):
        contract = json.loads(CONTRACT.read_text())
        s1c, request, readmem, alloc, _ = self._fake(connect_resp_target=0x101)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertEqual(out["verdict"], "FAIL")
        self.assertIn("U5", " ".join(out["problems"]))
        s1c, request, readmem, alloc, _ = self._fake(stage=8, error=-1, deadline_hit=1)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertIn("deadline", " ".join(out["problems"]))
        s1c, request, readmem, alloc, _ = self._fake(stage=7, error=-2, max_lanes=0)
        out = s1c.run(request, readmem, alloc, contract, 1, self.S1B, 3000, **self._guard())
        self.assertIn("stopped at PHY", " ".join(out["problems"]))
        with self.assertRaises(SystemExit):
            s1c.run(request, readmem, alloc, contract, 1, {"verdict": "FAIL"}, 3000,
                    **self._guard())

    def test_result_layout_matches_m1n1_header(self):
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        self.assertEqual(s1c.RESULT_SIZE, 63 * 4)
        if not self.M1N1_HEADER.exists():
            self.skipTest("TBX m1n1 worktree not present")
        text = self.M1N1_HEADER.read_text()
        body = text[text.index("struct tbx_dcpext_result {"):text.index("};", text.index("struct tbx_dcpext_result {"))]
        names = re.findall(r"^\s+[su]32 (\w+);", body, re.M)
        trace = (ROOT / ".local/m1n1-wt-tbx-atcphy/src/dcp/dptx_phy.h").read_text()
        tbody = trace[trace.index("struct dptx_phy_trace {"):trace.index("};", trace.index("struct dptx_phy_trace {"))]
        head, tail = body.split("struct dptx_phy_trace trace;")
        names = re.findall(r"^\s+[su]32 (\w+);", head, re.M)
        for line in re.findall(r"^\s+[su]32 ([\w, ]+);", tbody, re.M):
            names += [n.strip() for n in line.split(",")]
        for name, count in re.findall(r"^\s+[su]32 (\w+)(?:\[(\d+)\])?;", tail, re.M):
            names += ["%s_%d" % (name, i) for i in range(int(count))] if count else [name]
        self.assertEqual(names, [n for n, _ in s1c.FIELDS])
        stages = re.findall(r"TBX_DCPEXT_ST_(\w+) = (\d+)", text)
        self.assertEqual([n for n, _ in stages], list(s1c.STAGES))


class PmgrClosureTests(unittest.TestCase):
    ADT = ROOT / ".local/tbx/adt-wbt000.bin"

    def test_dcpext_shares_only_rmx_with_the_panel(self):
        if not self.ADT.exists():
            self.skipTest("J313 ADT dump not present")
        from tb_extdisplay.pmgr_closure import report
        r = report(self.ADT.read_bytes(), ["/arm-io/dcpext", "/arm-io/atc-phy1", "/arm-io/dcp",
                                          "/arm-io/disp0", "/arm-io/ans", "/arm-io/apcie"])
        ext = {(x["die"], x["id"]) for p in ("/arm-io/dcpext", "/arm-io/atc-phy1") for x in r[p]}
        names = {x["name"] for p in ("/arm-io/dcpext", "/arm-io/atc-phy1") for x in r[p]}
        panel = {(x["die"], x["id"]) for p in ("/arm-io/dcp", "/arm-io/disp0") for x in r[p]}
        other = {(x["die"], x["id"]) for p in ("/arm-io/ans", "/arm-io/apcie") for x in r[p]}
        shared = {x["name"] for x in r["/arm-io/dcp"] if (x["die"], x["id"]) in ext}
        self.assertEqual(shared, {"RMX"})
        self.assertFalse(ext & other)
        self.assertIn("DISPEXT_CPU0", names)
        self.assertNotIn("DISP0_CPU0", names)
        self.assertTrue(ext - panel)


class SwitchableDomainTests(unittest.TestCase):
    """Which power domains the Windows drivers may ever switch off (E1, 5)."""

    ADT = LIVE_ADT if LIVE_ADT.exists() else ROOT / ".local/tbx/adt-wbt000.bin"

    @staticmethod
    def _tree(devices, users):
        raw = b""
        for dev_id, (name, parents) in devices.items():
            parents = (list(parents) + [0, 0])[:2]
            raw += (bytes([0, 0, 0, dev_id, *parents]) + bytes(26) + name.encode().ljust(16, b"\0"))
        pmgr = _node([("name", b"pmgr\0"), ("devices", raw)])
        nodes = [_node([("name", n.encode() + b"\0"),
                        ("clock-gates", struct.pack(f"<{len(g)}I", *g))]) for n, g in users.items()]
        blob = _node([("name", b"device-tree\0")], [_node([("name", b"arm-io\0")], [pmgr, *nodes])])
        return adtmod.load_adt(blob)

    def test_rules(self):
        from tb_extdisplay.pmgr_closure import switchable
        devices = {1: ("ROOT", []), 2: ("PANEL", [1]), 3: ("EXT", [1]), 4: ("CPU", [3]),
                   5: ("ORPHAN", [3])}
        users = {"panel": [2], "ext": [4]}
        # ORPHAN has no node, so nobody knows who needs EXT.
        may, stay = switchable(self._tree(devices, users), ["/arm-io/ext"])
        self.assertEqual(may, ["CPU"])
        self.assertEqual(stay, {"ROOT": ["/arm-io/panel"], "EXT": ["domain ORPHAN"]})
        del devices[5]
        may, stay = switchable(self._tree(devices, users), ["/arm-io/ext"])
        self.assertEqual((may, sorted(stay)), (["CPU", "EXT"], ["ROOT"]))
        # Refusal climbs: a user of CPU keeps EXT on as well.
        users["late"] = [4]
        may, stay = switchable(self._tree(devices, users), ["/arm-io/ext"])
        self.assertEqual((may, sorted(stay)), ([], ["CPU", "EXT", "ROOT"]))
        with self.assertRaises(KeyError):
            switchable(self._tree(devices, users), ["/arm-io/nothing"])

    def test_live_machine(self):
        if not self.ADT.exists():
            self.skipTest("J313 ADT dump not present")
        from tb_extdisplay.pmgr_closure import report, switchable
        blob = self.ADT.read_bytes()
        root = adtmod.load_adt(blob)
        display, _ = switchable(root, ["/arm-io/dcpext"])
        port, port_stay = switchable(root, ["/arm-io/atc-phy1", "/arm-io/usb-drd1",
                                            "/arm-io/dart-usb1"])
        self.assertEqual(display, ["DISPEXT_CPU0", "DISPEXT_FE"])
        self.assertIn("ATC1_USB", port)
        self.assertEqual(sorted(port_stay), ["ATC1_COMMON", "ATC1_USB_AON", "USB-AUDIO-V"])
        # Panel, proxy port and storage keep every domain they stand on.
        keep = report(blob, ["/arm-io/disp0", "/arm-io/dcp", "/arm-io/ans", "/arm-io/atc-phy0",
                             "/arm-io/usb-drd0", "/arm-io/dart-usb0", "/arm-io/i2c0"])
        names = {row["name"] for rows in keep.values() for row in rows}
        self.assertFalse(names & set(display + port))


class Stage1c2DpxbarRouteTests(unittest.TestCase):
    S1B = {"verdict": "PASS", "atc_instance": 1, "mode": 3}
    HEADER = ROOT / ".local/m1n1-wt-tbx-atcphy/src/tbx_dpxbar.h"

    def _fake(self, stage=6, error=0, base=0x50304c000, drop=None):
        from tb_extdisplay import stage1c2_dpxbar_route as s2
        ctrl = [0] * s2.CTRL_WORDS
        routed = {s2.SELECT: 0, s2.DFP_ENABLE: 0x100, s2.UFP_ENABLE: 1, s2.OUT_EN: 0x100,
                  s2.OUT_PCLK1: 0x100, s2.OUT_NCLK: 0x011, s2.FIFO_WR_EN: 1, s2.FIFO_RD_EN: 1,
                  s2.FIFO_WR_DPTX_CLK: 1, s2.FIFO_RD_PCLK1: 1, s2.FIFO_WR_NCLK: 2,
                  s2.FIFO_RD_NCLK: 2}
        if drop is not None:
            routed[drop] = 0 if drop != s2.OUT_NCLK else 0x111
        for off, v in routed.items():
            ctrl[off // 4] = v
        words = [1, stage, error & 0xFFFFFFFF, 1, 0, 0, 0, 19, base & 0xFFFFFFFF, base >> 32]
        words += [0] * s2.CTRL_WORDS + [0] + ctrl + [0] + [0] * s2.STATUS_WORDS
        raw = struct.pack("<%dI" % len(words), *words)
        calls = []

        def request(op, pipe, atc, buf):
            calls.append((op, pipe, atc))
            return 0

        return s2, request, (lambda addr, size: raw[:size]), (lambda size: 0x2000), calls

    def test_route_pass_from_contract_data(self):
        contract = json.loads(CONTRACT.read_text())
        s2, request, readmem, alloc, calls = self._fake()
        out = s2.run(request, readmem, alloc, contract, 1, self.S1B)
        self.assertEqual(calls, [(0x1403, 0, 1)])
        self.assertEqual((out["expected_base"], out["expected_state"]), ("0x50304c000", 0))
        self.assertEqual(out["verdict"], "PASS", out["problems"])

    def test_route_failures(self):
        contract = json.loads(CONTRACT.read_text())
        s2, request, readmem, alloc, _ = self._fake(drop=0x070)
        self.assertIn("DFP enable not as planned", s2.run(request, readmem, alloc, contract, 1, self.S1B)["problems"])
        s2, request, readmem, alloc, _ = self._fake(drop=0x048)
        self.assertIn("output nclk ungated not as planned",
                      s2.run(request, readmem, alloc, contract, 1, self.S1B)["problems"])
        s2, request, readmem, alloc, _ = self._fake(stage=3, error=-1)
        self.assertEqual(s2.run(request, readmem, alloc, contract, 1, self.S1B)["problems"],
                         ["stopped at CHECK (error -1)"])
        s2, request, readmem, alloc, _ = self._fake(base=0x38304c000)
        self.assertEqual(s2.run(request, readmem, alloc, contract, 1, self.S1B)["verdict"], "FAIL")
        with self.assertRaises(SystemExit):
            s2.run(request, readmem, alloc, contract, 1, {"verdict": "FAIL"})

    def test_recover_decodes_without_sending(self):
        contract = json.loads(CONTRACT.read_text())
        s2, request, readmem, alloc, calls = self._fake()
        saved = {}
        s2.run(request, readmem, alloc, contract, 1, self.S1B, save_pending=saved.update)
        out = s2.recover(readmem, saved)
        self.assertEqual((out["verdict"], out["recovered"], len(calls)), ("PASS", True, 1))

    def test_layout_matches_m1n1_header(self):
        from tb_extdisplay import stage1c2_dpxbar_route as s2
        if not self.HEADER.exists():
            self.skipTest("TBX m1n1 worktree not present")
        text = self.HEADER.read_text()
        self.assertIn("(12 + 2 * 29 + 19) * 4", text)
        self.assertEqual(s2.RESULT_WORDS, 12 + 2 * 29 + 19)
        stages = re.findall(r"TBX_DPXBAR_ST_(\w+) = (\d+)", text)
        self.assertEqual([n for n, _ in stages], list(s2.STAGES))
        plan = (ROOT / ".local/m1n1-wt-tbx-atcphy/src/tbx_dpxbar_plan.h").read_text()
        for name, off in (("FIFO_RD_EN", s2.FIFO_RD_EN), ("SELECT", s2.SELECT),
                          ("DFP_ENABLE", s2.DFP_ENABLE), ("OUT_NCLK", s2.OUT_NCLK)):
            self.assertRegex(plan, r"XBAR_%s = 0x%03x" % (name, off))


class Stage1eFrameTests(unittest.TestCase):
    HEADER = ROOT / ".local/m1n1-wt-tbx-atcphy/src/tbx_dcpext.h"
    REGIONS = [(0x23b3d0000, 0x10, ["/arm-io/disp0"])]

    def _raw(self, stage=8, calls=(), **over):
        from tb_extdisplay import stage1e_frame as fe
        from tb_extdisplay import stage1c_dcpext_connect as s1c
        vals = {k: 0 for k in fe.HEAD + fe.TAIL}
        vals.update(version=2, stage=stage, hpd=1, timing_cnt=2, color_cnt=1, width=1920,
                    height=1200, fps=60 << 16, bpp=32, fb_iova=0x10000000, colour=0x00ff8000,
                    mode_timeout_ms=8500, set_mode_us=1234000, calls_served_mode=len(calls),
                    call_first=22, call_count=22 + len(calls))
        vals.update(over)
        words = [vals[k] & 0xFFFFFFFF for k in fe.HEAD]
        words += [1920, 1080, 60 << 16, 3840, 2160, 30 << 16] + [0] * (3 * fe.MODES - 6)
        words += [vals[k] & 0xFFFFFFFF for k in fe.TAIL]
        cw = [s1c.AP_CALL_NAMES.index(n) << 24 | (t // 10) for n, t in calls]
        words += cw + [0] * (fe.CALL_WINDOW - len(cw))
        return fe, struct.pack("<%dI" % fe.WORDS, *words)

    def _guard(self, change=False):
        st = {"n": 0}

        def snapshot(regions):
            st["n"] += 1
            w = [1, 2, 3, 4]
            if change and st["n"] == 3:
                w[1] = 9
            return {0x23b3d0000: struct.pack("<4I", *w)}
        return {"regions": self.REGIONS, "snapshot": snapshot, "settle": lambda _: None}

    def test_frame_pass_with_retrain_calls_served(self):
        seq = [("WILL_CHANGE_LINK_CONFIG", 400000), ("SET_LINK_RATE", 400100),
               ("SET_ACTIVE_LANE_COUNT", 400200), ("DID_CHANGE_LINK_CONFIG", 410000)]
        fe, raw = self._raw(calls=seq)
        calls, saved = [], {}
        out = fe.run(lambda *a: (calls.append(a), 0)[1], lambda addr, size: raw[:size],
                     lambda n: 0x3000, 1920, 0x00ff8000, 8500, save_pending=saved.update,
                     **self._guard())
        self.assertEqual(calls, [(0x1404, 1920, 0x00ff8000, 0x3000, 8500)])
        self.assertEqual(out["verdict"], "PASS")
        self.assertEqual(out["observed"]["link_retrain_calls"][1], "SET_LINK_RATE")
        self.assertEqual(out["observed"]["set_mode_outcome"], "OK")
        self.assertEqual(out["result"]["calls"][2], {"call": "SET_ACTIVE_LANE_COUNT", "t_us": 400200})
        rec = fe.recover(lambda addr, size: raw[:size], self._guard()["snapshot"], saved)
        self.assertTrue(rec["recovered"])

    def test_exp2443_shape_and_guard_stop(self):
        fe, raw = self._raw(stage=5, error=-110, set_mode_ret=-110, set_mode_us=500100,
                            mode_timeout_ms=500)
        out = fe.run(lambda *a: 0, lambda addr, size: raw[:size], lambda n: 0, 1920, 0, 0,
                     **self._guard())
        self.assertEqual(out["observed"]["set_mode_outcome"], "TIMEOUT")
        self.assertIn("stopped at SET_MODE (error -110)", out["problems"])
        fe, raw = self._raw()
        out = fe.run(lambda *a: 0, lambda addr, size: raw[:size], lambda n: 0, 1920, 0, 8500,
                     **self._guard(change=True))
        self.assertEqual(out["verdict"], "FAIL")
        with self.assertRaises(SystemExit):
            fe.run(lambda *a: 0, lambda addr, size: raw[:size], lambda n: 0, 1920, 0, 8500)

    def test_height_cap_packing(self):
        from tb_extdisplay import stage1e_frame as fe
        self.assertEqual(fe.pack_limits(1920), 1920)
        self.assertEqual(fe.pack_limits(1920, 1080), (1080 << 16) | 1920)
        with self.assertRaises(SystemExit):
            fe.pack_limits(0)

    def test_v1_block_still_decodes(self):
        from tb_extdisplay import stage1e_frame as fe
        words = [1, 5] + [0] * (fe.WORDS_BY_VERSION[1] - 2)
        r = fe.decode(struct.pack("<%dI" % len(words), *words))
        self.assertEqual((r["version"], r["calls"], r["mode_timeout_ms"]), (1, [], 0))

    def test_layout_matches_m1n1_header(self):
        from tb_extdisplay import stage1e_frame as fe
        if not self.HEADER.exists():
            self.skipTest("TBX m1n1 worktree not present")
        text = self.HEADER.read_text()
        if "tbx_frame_result" not in text:
            self.skipTest("m1n1 worktree is not on a branch with op 0x1404")
        self.assertIn("(21 + 24 + 6 + 32) * 4", text)
        self.assertEqual(fe.WORDS, 21 + 24 + 6 + 32)
        stages = re.findall(r"TBX_FRAME_ST_(\w+) = (\d+)", text)
        self.assertEqual([n for n, _ in stages], list(fe.STAGES))


class Stage1fModesTests(unittest.TestCase):
    def test_decode_and_estimated_fit(self):
        from tb_extdisplay import stage1f_modes as fm
        w = [0] * fm.WORDS
        w[0], w[1], w[2] = 1, 3, 1
        recs = [(1, 1920, 1200, 60 << 16), (1, 2560, 1440, 60 << 16), (1, 3840, 2160, 60 << 16)]
        for i, r in enumerate(recs):
            w[3 + 4 * i:7 + 4 * i] = list(r)
        c = 3 + 4 * fm.MAX_T
        w[c:c + 5] = [1, 1, 1, 1, 32]
        out = fm.decode(struct.pack("<%dI" % fm.WORDS, *w))
        self.assertEqual([t["est_fits"] for t in out["timings"]], [True, True, False])
        self.assertEqual(out["largest_estimated_fit"]["width"], 2560)
        self.assertEqual(out["colours"][0]["bpp"], 32)
        self.assertFalse(out["truncated"])


class Stage1fbColdplugTests(unittest.TestCase):
    HEADER = ROOT / ".local/m1n1-wt-tbx-atcphy/src/tbx_coldplug.h"

    @staticmethod
    def _raw(**kv):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        vals = {n: 0 for n in cp.FIELDS}
        vals.update(version=2, port=1, timing_index=-1)
        vals.update(kv)
        return struct.pack("<%di" % len(cp.FIELDS), *[vals[n] for n in cp.FIELDS])

    def test_exp2477_shaped_done(self):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        raw = self._raw(stage=13, hpm_status=0x108282ef,
                        hpm_data_status=0x8571, pin=ord("D"), phy_mode=3, lanes=2, rate_mbps=5400,
                        link_kbps=8640000, timing_index=32, width=3440, height=1440, fps=3930365,
                        colour_bpp=32, need_kbps=7985519, fb_pa_hi=9, fb_pa_lo=0x5e420000)
        r = cp.decode(raw)
        self.assertEqual((r["stage_name"], r["pin"], r["hz"]), ("DONE", "D", 59.973))
        self.assertEqual(r["fb_pa"], "0x95e420000")
        self.assertEqual(cp.verdict(r), ("PASS", []))

    def test_skip_is_not_failure_and_overbudget_fails(self):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        r = cp.decode(self._raw(stage=2, plan_reason=4))
        self.assertEqual(cp.verdict(r)[0], "SKIPPED")
        self.assertIn("NOT_HOST", cp.verdict(r)[1][0])
        r = cp.decode(self._raw(stage=13, link_kbps=4320000, need_kbps=7985519))
        self.assertEqual(cp.verdict(r)[0], "FAIL")
        r = cp.decode(self._raw(stage=10, error=-110, set_mode_ret=-110))
        self.assertEqual(cp.verdict(r), ("FAIL", ["stopped at SET_MODE (error -110)"]))

    def test_v2_wait_fields_and_v1_record(self):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        # EXP2484 shape after the wait: still NO_DP after 10 s of reads
        r = cp.decode(self._raw(stage=2, plan_reason=2, hpm_status=0x108240ef,
                                hpm_data_status=0x71, hpm_reads=200, hpm_wait_us=10004000))
        self.assertEqual((r["hpm_reads"], r["hpm_wait_us"]), (200, 10004000))
        self.assertEqual(cp.verdict(r), ("SKIPPED", ["port plan NO_DP"]))
        # the EXP2484 record itself (v1) still decodes, without the v2 fields
        vals = {n: 0 for n in cp.FIELDS}
        vals.update(version=1, port=1, stage=2, plan_reason=2, timing_index=-1)
        raw = struct.pack("<%di" % len(cp.FIELDS), *[vals[n] for n in cp.FIELDS])
        r = cp.decode(raw)
        self.assertNotIn("hpm_reads", r)
        self.assertEqual(cp.verdict(r)[0], "SKIPPED")

    def test_op_failure_is_reported_not_decoded(self):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        out = cp.run(lambda *a: (1 << 64) - 2, lambda a, n: b"", lambda n: 0x1000)
        self.assertEqual((out["request_ret"], out["outcome"]), (-2, "FAIL"))

    def test_layout_matches_m1n1_header(self):
        from tb_extdisplay import stage1fb_coldplug_result as cp
        if not self.HEADER.exists():
            self.skipTest("m1n1 worktree is not on a branch with the cold plug")
        text = self.HEADER.read_text()
        self.assertIn("== 43 * 4", text)
        stages = re.findall(r"TBX_CP_ST_(\w+) = (\d+)", text)
        self.assertEqual([n for n, _ in stages], list(cp.STAGES))
        body = text[text.index("struct tbx_coldplug_result {"):text.index("};", text.index("struct tbx_coldplug_result {"))]
        names = re.findall(r"\b(\w+)(?:,|;)", re.sub(r"/\*.*?\*/", "", body, flags=re.S))
        self.assertEqual(names, list(cp.FIELDS))


class DocumentTests(unittest.TestCase):
    def test_extend_mode_and_usb_contract_sections(self):
        text = (ROOT / "docs/drivers/tb-extdisplay/EXTEND_MODE.md").read_text()
        for heading in ("## 1. WINDOWS CONTRACT", "## 2. ASAHI CONTRACT", "## 3. TRANSLATION",
                        "## 4. WHAT IS STILL UNKNOWN", "## 5. PORTABILITY", "ATOMIC CONTRACT",
                        "0x300030000"):
            self.assertIn(heading, text)
        usb = (ROOT / "docs/drivers/tb-extdisplay/USB_CONTRACT_FOR_TBX.md").read_text()
        for item in ("| A1 |", "| A5 |", "| A8 |", "| B1 |", "## PORTABILITY"):
            self.assertIn(item, usb)

    def test_design_has_required_sections(self):
        text = (ROOT / "docs/drivers/tb-extdisplay/DESIGN.md").read_text()
        for heading in ("## 1. WINDOWS CONTRACT", "## 2. HARDWARE / ASAHI CONTRACT",
                        "## 3. TRANSLATION", "## 4. WHAT IS STILL UNKNOWN",
                        "Ownership", "Thunderbolt", "Proposed changes to the GPU driver"):
            self.assertIn(heading, text)

    def test_hardware_plan_has_gate_fields(self):
        text = (ROOT / "docs/drivers/tb-extdisplay/HARDWARE_PLAN.md").read_text()
        for exp in ("TBX-S0", "TBX-S1a", "TBX-S1", "TBX-S2"):
            self.assertIn(exp, text)
        self.assertGreaterEqual(text.count("WHY THIS HYPOTHESIS:"), 3)
        self.assertGreaterEqual(text.count("Recovery:"), 3)


if __name__ == "__main__":
    unittest.main()
