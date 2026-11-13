"""WBT000b SMC power step: the gate refuses before any SMC access, exactly one write.

Catches: an SMC write to a key that the live ADT does not attribute to the wireless
module (wrong key, wrong value, a key with a second consumer, a changed provider or
op); any SMC access in the read-only phase; more than one SMC write; the probe not
running pcie_shutdown after the write.
"""
import copy
import json
import struct
import sys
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
    """node = (props: list[(name, bytes)], children: list[node])"""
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
        other = [([("name", b"other\0"), ("function-enable", fn(0x97, "pKW4", 0x67503064, 0x800000))], [])]
    arm = ([("name", b"arm-io\0"), ("ranges", struct.pack("<QQQ", 0, 0x200000000, 0x100000000))],
           [smc, gpio, apcie] + other)
    amfm = ([("name", b"amfm\0"), ("function-reg_on", fn(0x97, op, *reg_on_args))], [])
    return adt_raw.parse(build(([("name", b"device-tree\0")], [arm, amfm])))


class FakeSMC:
    def __init__(self, length=4):
        self.length, self.writes, self.stopped, self.info = length, [], False, []

    def key_length(self, key):
        self.info.append(key)
        return self.length

    def write32(self, key, value):
        self.writes.append((key, value))

    def stop(self):
        self.stopped = True


class Wbt000b(unittest.TestCase):
    def run_power(self, nodes, smc=None, proxy=None):
        smc = smc or FakeSMC()
        made = []

        def factory():
            made.append(1)
            return smc
        r = wb.run(proxy or FakeProxy(), factory, ROW, nodes, "power", sleep=lambda s: None,
                   expected=EXPECTED)
        return r, smc, made

    def test_power_phase_one_write_then_probe(self):
        p = FakeProxy()
        r, smc, made = self.run_power(synthetic(), proxy=p)
        self.assertEqual(smc.writes, [("gP0d", 0x800001)])
        self.assertTrue(smc.stopped)
        self.assertEqual(r["verdict"], "BOTH_FUNCTIONS")
        self.assertEqual(p.calls, ["init", "shutdown"])
        self.assertEqual(r["pre"]["perst_gpio_reg"]["addr"], hex(0x23C100000 + 4 * 152))

    def test_read_phase_never_touches_smc(self):
        made = []
        r = wb.run(FakeProxy(), lambda: made.append(1), ROW, synthetic(), "read")
        self.assertEqual(r["verdict"], "READ_ONLY_DONE")
        self.assertEqual(made, [])

    def test_gate_refusals_make_no_smc_access(self):
        cases = {
            "wrong key": synthetic(reg_on_args=(0x67503065, 0x800000)),
            "wrong base": synthetic(reg_on_args=(0x67503064, 0x1000000)),
            "wrong op": synthetic(op="pKW2"),
            "second consumer": synthetic(extra_consumer=True),
            "perst moved": synthetic(perst_pin=153),
        }
        for why, nodes in cases.items():
            r, smc, made = self.run_power(nodes)
            self.assertEqual(r["verdict"], "GATE_REFUSED", why)
            self.assertEqual(made, [], why)

    def test_row_outside_pmu_gpio_namespace_refused(self):
        row = copy.deepcopy(ROW)
        row["pcie"]["pwren"]["smc_key"] = "CH0B"  # a charging key
        r = wb.run(FakeProxy(), lambda: self.fail("SMC opened"), row, synthetic(), "power")
        self.assertEqual(r["verdict"], "GATE_REFUSED")

    def test_unexpected_key_length_aborts_before_write(self):
        r, smc, _ = self.run_power(synthetic(), smc=FakeSMC(length=1))
        self.assertEqual(r["verdict"], "GATE_REFUSED")
        self.assertEqual(smc.writes, [])
        self.assertTrue(smc.stopped)

    @unittest.skipUnless(LIVE_ADT.is_file(), "EXP2398 ADT not present locally")
    def test_gate_passes_on_the_live_adt(self):
        g = wb.gate(ROW, adt_raw.parse(LIVE_ADT.read_bytes()))
        self.assertEqual((g["key"], g["value"]), ("gP0d", 0x800001))
        self.assertEqual(g["consumer"], "/amfm function-reg_on")


if __name__ == "__main__":
    unittest.main()
