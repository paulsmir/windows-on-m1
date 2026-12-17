"""WBT000b v2: gate before any access, one state-changing action per mode, step trail.

Catches: an SMC write to a key the live ADT does not attribute to the wireless module;
any SMC access in read/pcie modes; more than one write; pcie_init in an SMC mode;
SMCClient.stop() (SMC IOP quiesce) anywhere; a crash that leaves no record of the step
that was running (EXP2410 left none).
"""
import copy
import io
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
sys.path.insert(0, str(ROOT / "tests"))
import adt_raw  # noqa: E402
import wbt000b_wlan_power as wb  # noqa: E402
from test_wifi_bt_wbt000 import FakeProxy, EXPECTED  # noqa: E402

ROW = json.loads((ROOT / "config/wireless-machines.json").read_text())["machines"]["j313"]
LIVE_ADT = ROOT / ".local/wbt000/adt.bin"


def prop(name, value: bytes) -> bytes:
    return name.encode().ljust(32, b"\0") + struct.pack("<I", len(value)) + value + \
        b"\0" * ((-len(value)) % 4)


def build(node) -> bytes:
    props, children = node
    out = struct.pack("<II", len(props), len(children))
    out += b"".join(prop(n, v) for n, v in props)
    return out + b"".join(build(c) for c in children)


def fn(phandle, op, *args):
    return struct.pack("<I", phandle) + op.encode()[::-1] + struct.pack(f"<{len(args)}I", *args)


def synthetic(reg_on_args=(0x67503064, 0x800000), op="pKW4", extra_consumer=False,
              perst_pin=152, port_base_shift=0):
    smcpmu = ([("name", b"smc-pmu\0"), ("AAPL,phandle", struct.pack("<I", 0x97))], [])
    nub = ([("name", b"iop-smc-nub\0")], [smcpmu])
    smc = ([("name", b"smc\0")], [nub])
    gpio = ([("name", b"gpio\0"), ("AAPL,phandle", struct.pack("<I", 0x6a)),
             ("reg", struct.pack("<QQ", 0x3C100000, 0x100000))], [])
    bridge = ([("name", b"pci-bridge0\0"),
               ("function-perst", fn(0x6a, "GPIO", perst_pin, 0))], [])
    apcie_regs = [0x690000000, 0x680000000, 0x680080000, 0x6800C0000, 0x68C000000, 0x3D2BC000]
    for port in range(3):
        base = port_base_shift + 0x681000000 + port * 0x1000000
        apcie_regs += [base, base + 0x10000, 0x680084000 + port * 0x4000, 0x6800C8000, base + 0xC000]
    apcie = ([("name", b"apcie\0"), ("compatible", b"apcie,t8103\0"),
              ("#ports", struct.pack("<I", 3)),
              ("reg", b"".join(struct.pack("<QQ", a, 0x4000) for a in apcie_regs))], [bridge])
    other = []
    if extra_consumer:
        other = [([("name", b"other\0"),
                   ("function-enable", fn(0x97, "pKW4", 0x67503064, 0x800000))], [])]
    arm = ([("name", b"arm-io\0"), ("ranges", struct.pack("<QQQ", 0, 0x200000000, 0x100000000) +
                                              struct.pack("<QQQ", 0x600000000, 0x600000000, 0x100000000))],
           [smc, gpio, apcie] + other)
    amfm = ([("name", b"amfm\0"), ("function-reg_on", fn(0x97, op, *reg_on_args))], [])
    return adt_raw.parse(build(([("name", b"device-tree\0")], [arm, amfm])))


class Reset(Exception):
    """Stands in for the SoC reset: the process stops in the middle of a step."""


class FakeSMC:
    def __init__(self, length=4, reset_on_write=False):
        self.length, self.writes, self.reset_on_write = length, [], reset_on_write

    def key_length(self, key):
        return self.length

    def write32(self, key, value):
        if self.reset_on_write:
            raise Reset()
        self.writes.append((key, value))

    def stop(self):
        raise AssertionError("SMCClient.stop() must never be called")


class Wbt000bV2(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.n = 0

    def rec(self):
        self.n += 1
        self.out = io.StringIO()
        return wb.Recorder(self.tmp / f"r{self.n}.json", out=self.out)

    def go(self, mode, nodes=None, smc=None, proxy=None, row=ROW):
        made = []
        smc = smc or FakeSMC()

        def factory():
            made.append(1)
            return smc
        proxy = proxy or FakeProxy()
        rec = self.rec()
        r = wb.run(proxy, factory, row, nodes or synthetic(), mode, rec, sleep=lambda s: None,
                   expected=EXPECTED)
        return r, smc, made, proxy, rec

    def test_read_mode_no_smc_no_pcie(self):
        r, _, made, p, _ = self.go("read")
        self.assertEqual(r["verdict"], "READ_ONLY_DONE")
        self.assertEqual((made, p.calls, p.writes), ([], [], []))
        pre = r["steps"][1]["result"]
        self.assertEqual(pre["perst_gpio_reg"]["addr"], hex(0x23C100000 + 4 * 152))
        self.assertIn("root_port_id", pre)

    def test_smc_attach_makes_no_write(self):
        r, smc, made, p, _ = self.go("smc-attach")
        self.assertEqual(r["verdict"], "SMC_ATTACH_DONE")
        self.assertEqual((made, smc.writes, p.calls), ([1], [], []))

    def test_smc_write_exactly_one_write_no_pcie(self):
        r, smc, made, p, _ = self.go("smc-write")
        self.assertEqual(r["verdict"], "SMC_WRITE_DONE")
        self.assertEqual(smc.writes, [("gP0d", 0x800001)])
        self.assertEqual(p.calls, [])
        self.assertEqual([s["step"] for s in r["steps"]],
                         ["gate", "pre_state", "smc_attach", "smc_key_info", "smc_write",
                          "settle_100ms", "post_state"])

    def test_pcie_mode_no_smc(self):
        r, _, made, p, _ = self.go("pcie")
        self.assertEqual(made, [])
        self.assertEqual(p.calls, ["init", "shutdown"])
        self.assertEqual(r["verdict"], "BOTH_FUNCTIONS")

    def test_reset_during_write_leaves_the_step_on_disk(self):
        with self.assertRaises(Reset):
            self.go("smc-write", smc=FakeSMC(reset_on_write=True))
        disk = json.loads((self.tmp / f"r{self.n}.json").read_text())
        self.assertEqual(disk["last_step"], "smc_write")
        self.assertEqual(disk["steps"][-1]["state"], "begun")
        self.assertIn("STEP smc_write BEGIN", self.out.getvalue())
        self.assertNotIn("STEP smc_write END", self.out.getvalue())

    def test_gate_refusals_make_no_access(self):
        cases = {
            "wrong key": synthetic(reg_on_args=(0x67503065, 0x800000)),
            "wrong base": synthetic(reg_on_args=(0x67503064, 0x1000000)),
            "wrong op": synthetic(op="pKW2"),
            "second consumer": synthetic(extra_consumer=True),
            "perst moved": synthetic(perst_pin=153),
            "port base moved in the ADT": synthetic(port_base_shift=0x100000),
        }
        for why, nodes in cases.items():
            for mode in wb.MODES:
                r, _, made, p, _ = self.go(mode, nodes=nodes)
                self.assertEqual(r["verdict"], "GATE_REFUSED", (why, mode))
                self.assertEqual((made, p.calls, p.writes), ([], [], []), (why, mode))

    def test_row_bases_must_match_the_live_adt(self):
        for key in ("ecam_base", "rc_base", "port_base"):
            row = copy.deepcopy(ROW)
            row["pcie"][key] = hex(int(row["pcie"][key], 16) + 0x1000)
            r, _, made, p, _ = self.go("link", row=row)
            self.assertEqual((r["verdict"], made, p.writes), ("GATE_REFUSED", [], []), key)

    def test_apcie_bases_from_adt(self):
        b = adt_raw.apcie_bases(synthetic(), "/arm-io/apcie", 0)
        self.assertEqual((b["ecam_base"], b["rc_base"], b["port_base"]),
                         (0x690000000, 0x680000000, 0x681000000))
        self.assertEqual(adt_raw.apcie_bases(synthetic(), "/arm-io/apcie", 2)["port_base"],
                         0x683000000)

    def test_charging_key_refused(self):
        row = copy.deepcopy(ROW)
        row["pcie"]["pwren"]["smc_key"] = "CH0B"
        r, _, made, _, _ = self.go("smc-write", row=row)
        self.assertEqual((r["verdict"], made), ("GATE_REFUSED", []))

    def test_unexpected_key_length_aborts_before_write(self):
        r, smc, _, _, _ = self.go("smc-write", smc=FakeSMC(length=1))
        self.assertEqual(r["verdict"], "GATE_REFUSED")
        self.assertEqual(smc.writes, [])

    def test_recorder_refuses_existing_evidence(self):
        path = self.tmp / "exists.json"
        path.write_text("{}")
        with self.assertRaises(FileExistsError):
            wb.Recorder(path, out=io.StringIO())

    @unittest.skipUnless(LIVE_ADT.is_file(), "EXP2398 ADT not present locally")
    def test_gate_passes_on_the_live_adt(self):
        g = wb.gate(ROW, adt_raw.parse(LIVE_ADT.read_bytes()))
        self.assertEqual((g["key"], g["value"]), ("gP0d", 0x800001))


if __name__ == "__main__":
    unittest.main()


GPIO = 0x23C100000
PORT = int(ROW["pcie"]["port_base"], 16)
ECAM = int(ROW["pcie"]["ecam_base"], 16)
PHY = 0x680084000


class FakeBench:
    """Stateful J313 port model: the link trains only if the rail is on, pcie_init ran,
    the PERST# pin is released and LTSSM was started (Asahi pcie-apple order)."""

    def __init__(self, rail=False, inited=False, pin_released=False, trains=True,
                 refclk=False, acks=True):
        self.exc, self.writes, self.calls = 0, [], []
        self.lane_cfg = (1 << 9 | 1 << 10) if refclk else 0
        self.lane_ctl, self.port_refclk, self.acks = 0, (1 if refclk else 0), acks
        self.rail, self.inited, self.trains = rail, inited, trains
        self.gpio = {152: 0x76A02 | (1 if pin_released else 0), 150: 0x76A44}
        self.ltssm = False
        self.busno = 0

    def get_exc_count(self):
        return self.exc

    def pcie_init(self):
        self.calls.append("init")
        self.inited = True
        return 0

    def pcie_shutdown(self):
        self.calls.append("shutdown")
        return 0

    def refclk_on(self):
        return (self.lane_cfg & 0x600) == 0x600 and (self.port_refclk & 1)

    def link_up(self):
        return (self.rail and self.inited and (self.gpio[152] & 1) and self.ltssm and self.trains
                and self.refclk_on())

    def write32(self, addr, val):
        self.writes.append((addr, val))
        if GPIO <= addr < GPIO + 0x1000:
            self.gpio[(addr - GPIO) // 4] = val
        elif addr == PORT + wb.PORT_LTSSMCTL:
            self.ltssm = bool(val & 1)
        elif addr == PHY:
            req = val & 3
            self.lane_cfg = (val & ~0xC) | ((req << 2) if self.acks else 0)
        elif addr == PHY + 4:
            self.lane_ctl = val
        elif addr == PORT + 0x810:
            self.port_refclk = val
        elif addr == ECAM + 0x18:
            self.busno = val

    def read32(self, addr):
        if GPIO <= addr < GPIO + 0x1000:
            return self.gpio.get((addr - GPIO) // 4, 0)
        if addr == PORT + 0x208:
            return (0x200 | (0 if self.rail else 0x8) | (1 if self.link_up() else 0))
        if addr == PORT + 0x804:
            return 0x1 if self.inited else 0x2
        if addr == PORT + 0x100:
            return 0
        if addr == PHY:
            return self.lane_cfg
        if addr == PHY + 4:
            return self.lane_ctl
        if addr == PORT + 0x810:
            return self.port_refclk
        if addr == PORT + 0x800:
            return 1 if self.inited else 0
        off = addr - ECAM
        if 0 <= off < 0x10000000:
            bus, dev, fn, reg = off >> 20, (off >> 15) & 31, (off >> 12) & 7, off & 0xFFF
            if bus == 0 and dev == 0 and fn == 0:
                return {0x00: 0x100C106B, 0x18: self.busno}.get(reg, 0)
            if bus == 1 and self.link_up() and ((self.busno >> 8) & 0xFF) == 1:
                return {0: {0x00: 0x442514E4, 0x08: 0x02800001, 0x3C: 0x100},
                        1: {0x00: 0x5F6914E4, 0x08: 0x02800001}}.get(fn, {}).get(reg, 0xFFFFFFFF if reg == 0 else 0)
            return 0xFFFFFFFF
        return 0


class WbtC(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.n = 0

    def go(self, mode, bench, smc=None):
        self.n += 1
        rec = wb.Recorder(self.tmp / f"c{self.n}.json", out=io.StringIO())
        made = []
        smc = smc or FakeSMC()

        def factory():
            made.append(1)
            if mode == "smc-write":
                bench.rail = True  # the write below powers the rail in the model
            return smc
        r = wb.run(bench, factory, ROW, synthetic(), mode, rec, sleep=lambda s: None,
                   expected=EXPECTED)
        return r, made

    def test_exp2417_sequence_without_refclk_stays_down(self):
        b = FakeBench()
        verdicts = [self.go(m, b)[0]["verdict"] for m in ("smc-write", "pcie-up", "perst-release", "link")]
        self.assertEqual(verdicts, ["SMC_WRITE_DONE", "PCIE_UP_DONE", "PERST_RELEASED", "LINK_DOWN"])

    def test_full_sequence_with_refclk_links_and_reads_both_functions(self):
        b = FakeBench()
        verdicts = [self.go(m, b)[0]["verdict"]
                    for m in ("smc-write", "pcie-up", "refclk", "perst-release", "link")]
        self.assertEqual(verdicts, ["SMC_WRITE_DONE", "PCIE_UP_DONE", "REFCLK_ON", "PERST_RELEASED",
                                    "BOTH_FUNCTIONS"])
        self.assertEqual(b.calls, ["init"], "no pcie_shutdown in the WBT000c sequence")
        self.assertEqual(b.busno, 0, "bus numbers restored")

    def test_refclk_follows_asahi_order_and_stops_on_missing_ack(self):
        b = FakeBench(rail=True, inited=True)
        r, made = self.go("refclk", b)
        self.assertEqual(made, [])
        self.assertEqual([s["step"] for s in r["steps"][2:]],
                         ["lane_ctl_cfgacc_set", "refclk0_req", "refclk0_ack", "refclk1_req",
                          "refclk1_ack", "lane_ctl_cfgacc_clear", "lane_refclken",
                          "port_refclk_en", "post_state"])
        self.assertEqual([a for a, _ in b.writes], [PHY + 4, PHY, PHY, PHY + 4, PHY, PORT + 0x810])
        b2 = FakeBench(rail=True, inited=True, acks=False)
        r2, _ = self.go("refclk", b2)
        self.assertEqual(r2["verdict"], "REFCLK_ACK_TIMEOUT")
        self.assertEqual([a for a, _ in b2.writes], [PHY + 4, PHY], "no write after a missing ACK")

    def test_refclk_refused_when_already_on_or_out_of_order(self):
        for b in (FakeBench(rail=True, inited=True, refclk=True), FakeBench(rail=True),
                  FakeBench(rail=True, inited=True, pin_released=True)):
            r, _ = self.go("refclk", b)
            self.assertEqual((r["verdict"], b.writes), ("REFUSED_STATE", []))

    def test_dump_records_refclk_state(self):
        r, _ = self.go("read", FakeBench(rail=True, inited=True))
        rc = r["steps"][1]["result"]["refclk"]
        self.assertFalse(rc["lane_en"] or rc["port_en"])
        self.assertIn("port_phy_lane_cfg", r["steps"][1]["result"])

    def test_each_mode_one_state_change(self):
        b = FakeBench(rail=True, refclk=True)
        r, made = self.go("pcie-up", b)
        self.assertEqual((made, b.writes, b.calls), ([], [], ["init"]))
        r, made = self.go("perst-release", b)
        self.assertEqual(made, [])
        self.assertEqual(b.writes, [(GPIO + 4 * 152, 0x76A03)])
        n = len(b.writes)
        r, _ = self.go("link", b)
        ltssm = [w for w in b.writes[n:] if w[0] == PORT + wb.PORT_LTSSMCTL]
        self.assertEqual(ltssm, [(PORT + 0x80, 1)])
        self.assertEqual(r["verdict"], "BOTH_FUNCTIONS")

    def test_modes_refuse_without_their_precondition(self):
        # perst-release without rail
        r, _ = self.go("perst-release", FakeBench(rail=False, inited=True))
        self.assertEqual(r["verdict"], "REFUSED_STATE")
        # perst-release before pcie_init
        b = FakeBench(rail=True)
        r, _ = self.go("perst-release", b)
        self.assertEqual((r["verdict"], b.writes), ("REFUSED_STATE", []))
        # link with PERST# still asserted
        b = FakeBench(rail=True, inited=True)
        r, _ = self.go("link", b)
        self.assertEqual((r["verdict"], b.writes), ("REFUSED_STATE", []))
        # pcie-up twice in a boot
        r, _ = self.go("pcie-up", FakeBench(inited=True))
        self.assertEqual(r["verdict"], "REFUSED_STATE")

    def test_link_timeout_reports_link_down_without_config_access(self):
        b = FakeBench(rail=True, inited=True, pin_released=True, trains=False, refclk=True)
        r, _ = self.go("link", b)
        self.assertEqual(r["verdict"], "LINK_DOWN")
        self.assertEqual([w for w in b.writes if w[0] == ECAM + 0x18], [])

    def test_pre_state_attributes_previous_invocations(self):
        b = FakeBench()
        self.go("smc-write", b)
        r, _ = self.go("pcie-up", b)
        pre = r["steps"][1]["result"]
        self.assertTrue(pre["rail_on_hint"])
        self.assertFalse(pre["pcie_init_done"])
        self.assertTrue(pre["perst_pin"]["asserted"])
        self.assertIn("clkreq_pin", pre)
