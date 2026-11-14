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
              perst_pin=152):
    smcpmu = ([("name", b"smc-pmu\0"), ("AAPL,phandle", struct.pack("<I", 0x97))], [])
    nub = ([("name", b"iop-smc-nub\0")], [smcpmu])
    smc = ([("name", b"smc\0")], [nub])
    gpio = ([("name", b"gpio\0"), ("AAPL,phandle", struct.pack("<I", 0x6a)),
             ("reg", struct.pack("<QQ", 0x3C100000, 0x100000))], [])
    bridge = ([("name", b"pci-bridge0\0"),
               ("function-perst", fn(0x6a, "GPIO", perst_pin, 0))], [])
    apcie = ([("name", b"apcie\0")], [bridge])
    other = []
    if extra_consumer:
        other = [([("name", b"other\0"),
                   ("function-enable", fn(0x97, "pKW4", 0x67503064, 0x800000))], [])]
    arm = ([("name", b"arm-io\0"), ("ranges", struct.pack("<QQQ", 0, 0x200000000, 0x100000000))],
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
        }
        for why, nodes in cases.items():
            for mode in wb.MODES:
                r, _, made, p, _ = self.go(mode, nodes=nodes)
                self.assertEqual(r["verdict"], "GATE_REFUSED", (why, mode))
                self.assertEqual((made, p.calls, p.writes), ([], [], []), (why, mode))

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
