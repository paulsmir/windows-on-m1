"""AUDIO-A0 verdict logic, rev 6 (the live part needs the proxy).

Every constant the m1n1 M0/A1 plan writes must have a live-ADT comparison, and a missing
property is a mismatch, never a pass (bench review 2026-11-17).
"""
from pathlib import Path
import copy
import json
import re
import subprocess
import sys
import types
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import audio_a0_inventory as a0  # noqa: E402

AP_PH, NUB_PH, OTHER_PH = 0x41, 0x42, 0x43


def a0_roles(c):
    """The contract MMIO roles A0 compares: those with an ADT node (sdz_guard is synthetic)."""
    return [(role, m) for role, m in c["mmio"].items() if "adt_path" in m]


def gpio_fn(phandle, pin):
    return {"phandle": phandle, "name": "GPIO", "args": [pin, 0]}


def matching_inventory(c):
    """A live inventory that agrees with the contract in every compared field."""
    nodes = {}
    for role, m in a0_roles(c):
        n = nodes.setdefault(m["adt_path"], {"present": True, "reg": [], "interrupts": [], "clock_ids": [],
                                             "clock_gates": [{"id": 1, "name": "ps_x", "ps_value": "0x0"}]})
        while len(n["reg"]) <= m["reg_index"]:
            n["reg"].append(["0x0", "0x0"])
        n["reg"][m["reg_index"]] = [m["base"], m["size"]]
    # mca-switch reg[2] = the clock-mux block clk_set_mca_muxes() writes
    mca = nodes[c["mmio"]["mca_switch"]["adt_path"]]
    while len(mca["reg"]) < 3:
        mca["reg"].append(["0x0", "0x0"])
    mca["reg"][2] = ["0x23b040000", "0x20"]
    for role, irq in c["interrupts"].items():
        nodes[c["mmio"][role]["adt_path"]]["interrupts"].append(irq["aic"])
    nodes[c["mmio"]["nco"]["adt_path"]]["clock_ids"] = [256 + 3]
    for path in a0.POWER_PATHS:
        nodes.setdefault(path, {"present": True, "reg": [["0x1000", "0x1000"]], "interrupts": [],
                                "clock_ids": [], "clock_gates": [{"id": 1, "name": "ps_x"}]})
    gpio = {"/arm-io/gpio": {"present": True, "phandle": AP_PH, "reg": [["0x23c100000", "0x100000"]]},
            "/arm-io/nub-gpio": {"present": True, "phandle": NUB_PH, "reg": [["0x23d1f0000", "0x4000"]]}}
    hp = c["headphone"]
    i2c = {"i2c1": [], "i2c3": []}
    for i, amp in enumerate(c["speakers"]["amps"]):
        # As in the live J313 ADT: only the first (left) amp declares the shared SDZ line.
        fns = {"function-reset": gpio_fn(AP_PH, c["speakers"]["sdz_ap_gpio"])} if i == 0 else {}
        i2c[amp["i2c_bus"]].append({"path": f"/arm-io/{amp['i2c_bus']}/amp{amp['addr']}",
                                    "addr": int(amp["addr"], 16), "functions": fns})
    i2c["i2c3"].append({"path": "/arm-io/i2c3/codec", "addr": int(hp["codec_i2c_addr"], 16),
                        "functions": {"function-reset": gpio_fn(NUB_PH, hp["codec_reset_nub_gpio"]),
                                      "function-irq": gpio_fn(AP_PH, hp["codec_irq_ap_gpio"])}})
    sid = c["dma"]["dart_stream"]
    mappers = {f"{c['dma']['dart']}/mapper-{i}": {"phandle": 140 + i, "reg": [i]} for i in range(3) if i != sid}
    mappers[f"{c['dma']['dart']}/mapper-admac"] = {"phandle": 150, "reg": [sid]}
    parents = {c["mmio"]["admac"]["adt_path"]: [150], "/arm-io/sio": [140]}
    # Rev 6 (P1): the amp bus names its contract SDA/SCL pins on AP, and live their words are in
    # the I2C function (PERIPH [6:5] = 1).
    amp = c["mmio"]["amp_i2c"]
    bus = amp["adt_path"].rsplit("/", 1)[-1]
    buses = {bus: {"path": amp["adt_path"], "size_cells": 3,
                   "gpio_iic": {sig: {"pin": pin, "controller": "AP"} for sig, pin in amp["pins"].items()}}}
    words = {str(pin): a0._pin_word(0x23c100000 + 4 * pin, 0x76a21 if pin in amp["pins"].values() else 0x76a02)
             for pin in a0.AP_GPIO_PINS}
    return {"target_type": "J313", "nodes": nodes, "gpio_controllers": gpio, "i2c_children": i2c,
            "clock_frequencies": [0, 0, 0, c["soc"]["nco_ref_hz"]],
            "dart_mappers": mappers, "iommu_parents": parents, "i2c_buses": buses, "ap_gpio_pins": words}


class FakeNode:
    """The m1n1 adt.py ADTNode surface collect() relies on: root named 'device-tree' (so a live
    _path reads '/device-tree/arm-io/...'), item lookup that strips leading '/' and splits,
    attribute access with '_' -> '-', iteration over children, get_reg(idx)."""

    def __init__(self, name, props=None, children=(), regs=(), parent_path="/", types=None):
        self.__dict__.update(name=name, _properties=dict(props or {}), _regs=list(regs),
                             _parent_path=parent_path, _children=[], _types=dict(types or {}))
        for c in children:
            c.__dict__["_parent_path"] = self._path + "/"
            c._reparent()
            self._children.append(c)

    def _reparent(self):
        for c in self._children:
            c.__dict__["_parent_path"] = self._path + "/"
            c._reparent()

    @property
    def _path(self):
        return self._parent_path + self.name

    def __getitem__(self, item):
        while item.startswith("/"):
            item = item[1:]
        if "/" in item:
            a, b = item.split("/", 1)
            return self[a][b]
        for c in self._children:
            if c.name == item:
                return c
        raise KeyError(item)

    def __iter__(self):
        return iter(self._children)

    def __getattr__(self, attr):
        attr = attr.replace("_", "-").replace("--", "_")
        if attr in self._properties:
            return self._properties[attr]
        raise AttributeError(attr)

    def get_reg(self, idx):
        return self._regs[idx]

    def pmgr_dev_get_id(self, dev):
        return dev.id


class Int64Array:
    """The construct type adt.py falls back to for a 16-byte property with zero top bytes
    (ADT2Tuple = Array(2, Hex(Int64ul))); build() as construct does."""

    def build(self, v):
        return b"".join(int(x).to_bytes(8, "little") for x in v)


def live_i2c_reg(addr):
    """An i2c child reg exactly as the live J313 ADT hands it over through adt.py
    (EXP2622 listing: [0x9c400000031, 0] for 0x31): value and parse type."""
    return {"reg": [(0x9c4 << 32) | addr, 0]}, {"reg": (Int64Array(), False)}


class FakeLazyADT:
    """proxyutils.LazyADT: item and attribute access only (no __iter__)."""

    def __init__(self, root):
        self.__dict__["_adt"] = root

    def __getitem__(self, item):
        return self._adt[item]

    def __getattr__(self, attr):
        return getattr(self._adt, attr)


def fake_adt(c, mapper_admac_reg=None):
    """A live-shaped tree agreeing with the contract, mapper facts as in the live J313 ADT."""
    fixture = json.loads((ROOT / "tests" / "fixtures" / "j313_adt_audio_gpio.json").read_text())
    regs, irqs = {}, {}
    for role, m in a0_roles(c):
        r = regs.setdefault(m["adt_path"], [])
        while len(r) <= m["reg_index"]:
            r.append((0, 0))
        r[m["reg_index"]] = (int(m["base"], 16), int(m["size"], 16))
    mca = regs[c["mmio"]["mca_switch"]["adt_path"]]
    while len(mca) < 3:
        mca.append((0, 0))
    mca[2] = (0x23b040000, 0x20)
    for role, irq in c["interrupts"].items():
        irqs.setdefault(c["mmio"][role]["adt_path"], []).append(irq["aic"])
    gates = {path: [i + 1] for i, path in enumerate(a0.POWER_PATHS)}
    fn = lambda ph, pin, flags: types.SimpleNamespace(phandle=ph, name="GPIO", args=[pin, flags])

    def leaf(path, extra=None, children=()):
        props = {"interrupts": irqs.get(path, []), "clock-gates": gates.get(path, [])}
        props.update(extra or {})
        return FakeNode(path.rsplit("/", 1)[-1], props, children, regs.get(path, [(0x1000, 0x1000)]))

    mappers = []
    for path, m in fixture["dart_mappers"].items():
        reg = m["reg"][0]
        if path.endswith("mapper-admac") and mapper_admac_reg is not None:
            reg = mapper_admac_reg
        mappers.append(FakeNode(path.rsplit("/", 1)[-1], {"AAPL,phandle": m["phandle"], "reg": reg}))
    hp, amps = c["headphone"], c["speakers"]["amps"]
    i2c_kids = {"i2c1": [], "i2c3": []}
    fixture_pins = {c["mmio"]["amp_i2c"]["adt_path"].rsplit("/", 1)[-1]: c["mmio"]["amp_i2c"]["pins"],
                    "i2c3": {"sda": 72, "scl": 73}}
    for i, amp in enumerate(amps):
        props, ptypes = live_i2c_reg(int(amp["addr"], 16))
        if i == 0:
            props["function-reset"] = fn(106, c["speakers"]["sdz_ap_gpio"], 0x10001)
        i2c_kids[amp["i2c_bus"]].append(FakeNode(f"amp-{i}", props, types=ptypes))
    props, ptypes = live_i2c_reg(int(hp["codec_i2c_addr"], 16))
    props["function-reset"] = fn(108, hp["codec_reset_nub_gpio"], 1)
    i2c_kids["i2c3"].append(FakeNode("codec", props, types=ptypes))
    devices = [types.SimpleNamespace(id=i + 1, name=f"ps_{i}", flags=types.SimpleNamespace(no_ps=False),
                                     psreg=0, psidx=i) for i in range(len(a0.POWER_PATHS))]
    pmgr = FakeNode("pmgr", {"devices": devices, "ps-regs": [types.SimpleNamespace(reg=0, offset=0x100)]},
                    regs=[(0x23b700000, 0x14000)])
    kids = [pmgr]
    for path in dict.fromkeys(list(a0.NODES) + list(a0.POWER_PATHS)):
        extra = {}
        if path == c["mmio"]["admac"]["adt_path"]:
            extra["iommu-parent"] = fixture["iommu_parents"][path][0]
        if path == c["mmio"]["nco"]["adt_path"]:
            extra["clock-ids"] = [256 + 3]
        if path == c["dma"]["dart"]:
            extra["AAPL,phandle"] = 142
            kids.append(leaf(path, extra, mappers))
        elif path.rsplit("/", 1)[-1] in i2c_kids:
            extra["#size-cells"] = 3  # live J313 i2c bus nodes: #size-cells 3, no #address-cells
            pins = fixture_pins.get(path.rsplit("/", 1)[-1])
            if pins:  # gpio-iic_* exactly as adt.py hands them over (raw bytes, live J313 layout)
                for sig, pin in pins.items():
                    extra[f"gpio-iic_{sig}"] = pin.to_bytes(4, "little") + bytes([2, 1, 1, 0]) + b"AP\0\0"
            kids.append(leaf(path, extra, i2c_kids[path.rsplit("/", 1)[-1]]))
        else:
            kids.append(leaf(path, extra))
    kids.append(FakeNode("gpio", {"AAPL,phandle": 106}, regs=[(0x23c100000, 0x100000)]))
    kids.append(FakeNode("nub-gpio", {"AAPL,phandle": 108}, regs=[(0x23d1f0000, 0x4000)]))
    kids.append(FakeNode("sio", {"iommu-parent": 143}))
    kids.append(FakeNode("aes", {"iommu-parent": 144}))
    arm_io = FakeNode("arm-io", {"clock-frequencies": [0, 0, 0, c["soc"]["nco_ref_hz"]]}, kids)
    root = FakeNode("device-tree", {"target-type": "J313"}, [arm_io])
    return FakeLazyADT(root)


def _main_checkout():
    out = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                         capture_output=True, text=True)
    return Path(out.stdout.strip()).parent if out.returncode == 0 else ROOT


def _python_with_construct():
    """The bench proxy environment (proxyclient's adt.py needs construct)."""
    for py in (sys.executable, str(_main_checkout() / "proxyenv" / "bin" / "python3")):
        if Path(py).exists() and subprocess.run([py, "-c", "import construct"], capture_output=True).returncode == 0:
            return py
    return None


RECORDED_ADT = ".local/experiments/EXP2417-wbt000c/private/adt-WBT000c-E.bin"  # private, never tracked
PROXYCLIENT = ".local/m1n1-wt-audio-platform/proxyclient"


class AudioA0InventoryTests(unittest.TestCase):
    def setUp(self):
        self.c = json.loads((ROOT / "config" / "j313-audio.json").read_text())
        self.ok = matching_inventory(self.c)

    def bad(self, mutate, needle):
        inv = copy.deepcopy(self.ok)
        mutate(inv)
        problems = a0.compare(inv, self.c)
        self.assertTrue(any(needle in p for p in problems), f"expected '{needle}' in {problems}")

    def test_matching_live_state_has_no_mismatch(self):
        self.assertEqual(a0.compare(self.ok, self.c), [])

    def test_every_mmio_range_m1n1_maps_is_compared(self):
        # A1 maps exactly the contract MMIO roles; each one needs a live comparison row.
        for role, m in a0_roles(self.c):
            def wrong(inv, m=m):
                inv["nodes"][m["adt_path"]]["reg"][m["reg_index"]][0] = "0x200000000"
            self.bad(wrong, role)

            def missing(inv, m=m):
                del inv["nodes"][m["adt_path"]]["reg"][m["reg_index"]:]
            self.bad(missing, role)

    def test_interrupts_missing_or_wrong_are_mismatches(self):
        for role, irq in self.c["interrupts"].items():
            path = self.c["mmio"][role]["adt_path"]

            def none(inv, path=path):
                inv["nodes"][path]["interrupts"] = []
            self.bad(none, f"AIC {irq['aic']}")

            def other(inv, path=path):
                inv["nodes"][path]["interrupts"] = [999]
            self.bad(other, f"AIC {irq['aic']}")

    def test_speaker_sdz_pin_is_proven_from_the_amp_nodes(self):
        hp = self.c["headphone"]

        def wrong_pin(inv):
            inv["i2c_children"]["i2c1"][0]["functions"]["function-reset"]["args"][0] = 180
        self.bad(wrong_pin, "SDZ")

        def no_function(inv):
            inv["i2c_children"]["i2c1"][0]["functions"].pop("function-reset")
        self.bad(no_function, "SDZ")

        def other_controller(inv):
            inv["i2c_children"]["i2c1"][0]["functions"]["function-reset"]["phandle"] = NUB_PH
        self.bad(other_controller, "SDZ")

        def amps_disagree(inv):  # the right amp names another pin
            for n in inv["i2c_children"]["i2c3"]:
                if n["addr"] == 0x34:
                    n["functions"]["function-reset"] = gpio_fn(AP_PH, 170)
        self.bad(amps_disagree, "SDZ")

        def ambiguous(inv):  # a second AP-GPIO function on an amp: no unique SDZ
            inv["i2c_children"]["i2c1"][0]["functions"]["function-x"] = gpio_fn(AP_PH, 182)
        self.bad(ambiguous, "SDZ")

        def amp_missing(inv):
            inv["i2c_children"]["i2c1"] = []
        self.bad(amp_missing, "amp Left")

        def pin_outside(inv):
            inv["gpio_controllers"]["/arm-io/gpio"]["reg"][0][1] = hex(self.c["speakers"]["sdz_ap_gpio"] * 4)
        self.bad(pin_outside, "SDZ")

        def ap_gpio_missing(inv):
            inv["gpio_controllers"]["/arm-io/gpio"] = {"present": False}
        self.bad(ap_gpio_missing, "/arm-io/gpio")

    def test_live_j313_adt_values_pass(self):
        # Values extracted from this machine's ADT (EXP2417 dump; extraction in the fixture's
        # "source"): the SDZ/codec-reset rules must accept the real tree, not only the fixture.
        live = json.loads((ROOT / "tests" / "fixtures" / "j313_adt_audio_gpio.json").read_text())
        inv = copy.deepcopy(self.ok)
        inv["target_type"] = live["target_type"]
        inv["gpio_controllers"] = live["gpio_controllers"]
        inv["i2c_children"] = live["i2c_children"]
        problems = [p for p in a0.compare(inv, self.c) if "SDZ" in p or "codec reset" in p or "amp " in p
                    or "target-type" in p or "gpio" in p]
        self.assertEqual(problems, [])

    def test_codec_reset_pin_is_proven_from_the_codec_node(self):
        def wrong(inv):
            inv["i2c_children"]["i2c3"][-1]["functions"]["function-reset"]["args"][0] = 12
        self.bad(wrong, "codec reset")

        def missing(inv):
            inv["i2c_children"]["i2c3"][-1]["functions"].pop("function-reset")
        self.bad(missing, "codec reset")

        def on_ap(inv):
            inv["i2c_children"]["i2c3"][-1]["functions"]["function-reset"]["phandle"] = AP_PH
        self.bad(on_ap, "codec reset")

        def nub_missing(inv):
            inv["gpio_controllers"]["/arm-io/nub-gpio"] = {"present": False}
        self.bad(nub_missing, "/arm-io/nub-gpio")

    def test_power_gates_of_the_a1_plan_are_required(self):
        for path in a0.POWER_PATHS:
            def no_gates(inv, path=path):
                inv["nodes"][path]["clock_gates"] = []
            self.bad(no_gates, path)

            def unresolved(inv, path=path):
                inv["nodes"][path]["clock_gates"] = [{"id": 99, "name": None}]
            self.bad(unresolved, path)

            def node_missing(inv, path=path):
                inv["nodes"][path] = {"present": False}
            self.bad(node_missing, path)

    def test_mca_mux_block_target_type_and_nco_are_required(self):
        mca = self.c["mmio"]["mca_switch"]["adt_path"]

        def no_mux(inv):
            del inv["nodes"][mca]["reg"][2:]
        self.bad(no_mux, "reg[2]")

        def target(inv):
            inv["target_type"] = "J274"
        self.bad(target, "target-type")

        def no_target(inv):
            inv.pop("target_type")
        self.bad(no_target, "target-type")

        def nco_ids(inv):
            inv["nodes"][self.c["mmio"]["nco"]["adt_path"]]["clock_ids"] = []
        self.bad(nco_ids, "nco")

        def nco_ref(inv):
            inv["clock_frequencies"][3] = 24000000
        self.bad(nco_ref, "nco ref")

    def test_dart_stream_is_proven_from_the_mapper(self):
        # A1 turns DART stream N off and AppleAudio owns it: the ADMAC node's iommu-parent must
        # name exactly one mapper child of the audio DART whose reg is N, used by nobody else
        # (live J313: admac-sio -> mapper-admac reg [2]; sio -> mapper-sio, aes -> mapper-aes).
        admac = self.c["mmio"]["admac"]["adt_path"]

        def no_parent(inv):
            inv["iommu_parents"].pop(admac)
        self.bad(no_parent, "dart sid")

        def wrong_sid(inv):
            inv["dart_mappers"][f"{self.c['dma']['dart']}/mapper-admac"]["reg"] = [1]
        self.bad(wrong_sid, "dart sid")

        def not_a_mapper(inv):
            inv["iommu_parents"][admac] = [999]
        self.bad(not_a_mapper, "dart sid")

        def two_parents(inv):
            inv["iommu_parents"][admac] = [150, 140]
        self.bad(two_parents, "dart sid")

        def ambiguous(inv):
            inv["dart_mappers"]["/arm-io/dart-sio/mapper-x"] = {"phandle": 150, "reg": [2]}
        self.bad(ambiguous, "dart sid")

        def shared(inv):
            inv["iommu_parents"]["/arm-io/dpaudio0"] = [150]
        self.bad(shared, "shared with")

        def no_mappers(inv):
            inv.pop("dart_mappers")
        self.bad(no_mappers, "dart sid")

        live = json.loads((ROOT / "tests" / "fixtures" / "j313_adt_audio_gpio.json").read_text())
        inv = copy.deepcopy(self.ok)
        inv["dart_mappers"], inv["iommu_parents"] = live["dart_mappers"], live["iommu_parents"]
        self.assertEqual([p for p in a0.compare(inv, self.c) if "dart" in p.lower()], [])

    def test_collect_on_a_live_shaped_adt(self):
        # collect() never ran before the bench (rev 2 used dt["/"], a KeyError in adt.py, and
        # compared '/device-tree/...' paths against '/arm-io/...').  Run it on an adt.py-shaped
        # tree behind a LazyADT, with a proxy that can only read.
        reads = []
        # every word reads back with PERIPH [6:5] = 1 (the I2C pins' function on the machine)
        proxy = types.SimpleNamespace(read32=lambda addr: reads.append(addr) or 0x76a21)
        inv = a0.collect(types.SimpleNamespace(adt=fake_adt(self.c)), proxy)
        self.assertEqual(inv["target_type"], "J313")
        self.assertEqual(a0.compare(inv, self.c), [])
        self.assertTrue(all(ch["path"].startswith("/arm-io/") for bus in inv["i2c_children"].values() for ch in bus))
        self.assertIn(self.c["mmio"]["admac"]["adt_path"], inv["iommu_parents"])
        # one PS read per gate and one read per recorded AP GPIO pin word, nothing else
        self.assertEqual(len(reads), len(a0.POWER_PATHS) + len(a0.AP_GPIO_PINS))
        self.assertEqual(sorted(reads[-len(a0.AP_GPIO_PINS):]),
                         sorted(0x23c100000 + 4 * pin for pin in a0.AP_GPIO_PINS))
        self.assertEqual(inv["ap_gpio_pins"]["199"]["periph"], 1)
        self.assertEqual(inv["i2c_buses"]["i2c1"]["gpio_iic"]["sda"], {"raw": "c70000000201010041500000",
                                                                         "pin": 199, "controller": "AP"})
        offline = a0.collect(types.SimpleNamespace(adt=fake_adt(self.c)), None)  # dry run: no read at all
        self.assertEqual(offline["ap_gpio_pins"]["201"]["word"], None)
        self.assertEqual(offline["ap_gpio_pins"]["201"]["addr"], hex(0x23c100000 + 4 * 201))
        bad = a0.collect(types.SimpleNamespace(adt=fake_adt(self.c, mapper_admac_reg=1)), proxy)
        self.assertTrue(any("dart sid" in p for p in a0.compare(bad, self.c)))

    def test_dry_run_through_the_real_adt_py(self):
        # EXP2620: rev 2 died in collect() on the real proxyclient objects although 12 tests were
        # green.  Run the tool's own entry point over the recorded J313 ADT blob through the real
        # m1n1 adt.py and proxyutils.LazyADT (--offline-adt: no machine access).
        blob = _main_checkout() / RECORDED_ADT
        proxyclient = ROOT / PROXYCLIENT
        py = _python_with_construct()
        if not blob.exists() or not proxyclient.exists() or py is None:
            self.skipTest("recorded ADT, proxyclient or a Python with construct not present")
        out = Path("/private/tmp") / f"a0-dry-{abs(hash(str(ROOT)))}.json"
        r = subprocess.run([py, str(ROOT / "tools" / "audio_a0_inventory.py"), "--proxyclient", str(proxyclient),
                            "--machine", "j313", "--out", str(out), "--offline-adt", str(blob)],
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        self.assertIn("A0_MISMATCHES 0\n", r.stdout, r.stdout)
        self.assertIn("audio_a0_inventory rev 6", out.read_text())
        self.assertIn("A0_DONE", r.stdout)
        receipt = json.loads(out.read_text())
        out.unlink()
        self.assertTrue(receipt["offline"])
        self.assertEqual(receipt["target_type"], "J313")
        addrs = {c["addr"] for bus in receipt["i2c_children"].values() for c in bus}
        self.assertTrue({0x31, 0x34, 0x48} <= addrs, addrs)
        for bus in ("i2c1", "i2c3"):  # decoded by cell layout from the real bytes
            for ch in receipt["i2c_children"][bus]:
                self.assertEqual(ch["reg"]["address_cells"], 1, ch)
                self.assertEqual(ch["reg"]["reg_cells"], [hex(ch["addr"]), "0x9c4", "0x0", "0x0"], ch)
        # Rev 6 (P1) on the real tree: i2c1 = the contract block, gate resolved, one child (the
        # left amp at 0x31), SDA/SCL on AP 199/201; the USB-PD bus manager sits on i2c0.
        i2c1 = receipt["nodes"]["/arm-io/i2c1"]
        self.assertEqual(i2c1["reg"][0], ["0x235014000", "0x4000"])
        self.assertTrue(i2c1["clock_gates"] and all(g["name"] for g in i2c1["clock_gates"]))
        self.assertEqual([c["addr"] for c in receipt["i2c_children"]["i2c1"]], [0x31])
        self.assertEqual({k: (v["controller"], v["pin"]) for k, v in receipt["i2c_buses"]["i2c1"]["gpio_iic"].items()},
                         {"sda": ("AP", 199), "scl": ("AP", 201)})
        self.assertTrue(any("hpm" in c["path"] for c in receipt["i2c_children"]["i2c0"]))
        self.assertEqual(sorted(int(k) for k in receipt["ap_gpio_pins"]), [106, 152, 181, 195, 199, 201])
        self.assertTrue(all(w["word"] is None for w in receipt["ap_gpio_pins"].values()))  # offline

    def test_exp2622_receipt_reproduces_the_four_mismatches(self):
        # The bench receipt of A0 rev 3: every child present at its path with the right
        # function-reset, but "addr" = the whole first Int64 word (0x9c4 << 32 | addr).
        rec = json.loads((ROOT / "tests" / "fixtures" / "j313_a0_exp2622_receipt_i2c.json").read_text())
        inv = copy.deepcopy(self.ok)
        inv["i2c_children"] = rec["i2c_children"]
        inv["gpio_controllers"] = rec["gpio_controllers"]
        problems = a0.compare(inv, self.c)
        self.assertEqual([p for p in problems if not p.startswith("amp bus:")], rec["verdict"])
        # Rev 6's amp-bus row catches the same defect on its own (0x9c4 << 32 | 0x31 is no I2C address).
        self.assertEqual([p for p in problems if p.startswith("amp bus:")],
                         ["amp bus: i2c1 children at ['0x9c400000031'] != contract amp(s) ['0x31'] "
                          "(the amp must be the bus's only device)"])
        self.assertEqual(len(rec["verdict"]), 4)
        for kids in rec["i2c_children"].values():
            for k in kids:
                self.assertEqual(k["addr"] >> 32, 0x9c4, k)
        want = {int(a["addr"], 16) for a in self.c["speakers"]["amps"]} | {int(self.c["headphone"]["codec_i2c_addr"], 16)}
        self.assertEqual({k["addr"] & 0xffffffff for kids in rec["i2c_children"].values() for k in kids}, want)

    def test_i2c_reg_is_decoded_by_cell_layout(self):
        props, types = live_i2c_reg(0x31)
        node = FakeNode("amp", props, types=types)
        addr, rec = a0._i2c_reg(node, 3)
        self.assertEqual(addr, 0x31)
        self.assertEqual(rec["reg_raw"], "31000000c40900000000000000000000")
        self.assertEqual(rec["reg_cells"], ["0x31", "0x9c4", "0x0", "0x0"])
        self.assertEqual(rec["address_cells"], 1)
        self.assertIsNone(a0._i2c_reg(node, 2)[0])     # two address cells: not an I2C address
        self.assertIsNone(a0._i2c_reg(node, None)[0])  # bus without #size-cells: no layout
        self.assertIsNone(a0._i2c_reg(FakeNode("amp", props), 3)[0])  # bytes not reconstructible
        self.assertEqual(a0._i2c_reg(FakeNode("x", {"reg": b"\x48\0\0\0"}), 0)[0], 0x48)

    def test_dart_sharing_is_reported(self):
        inv = copy.deepcopy(self.ok)
        inv["dart_phandle"] = 77
        inv["dart_refs"] = {"/arm-io/admac-sio": {"iommu-parent": 77}, "/arm-io/sio": {"iommu-parent": 77}}
        self.assertEqual(a0.compare(inv, self.c), [])
        inv["dart_refs"]["/arm-io/dpaudio0"] = {"iommu-parent": 77}
        self.assertTrue(any("shared with" in p and "dpaudio0" in p for p in a0.compare(inv, self.c)))

    def test_power_paths_equal_the_m1n1_plan(self):
        # The A0 list must be the list hv_apple_audio.c enables (no silent divergence).
        src = (ROOT / ".local" / "m1n1-wt-audio-platform" / "src" / "hv_apple_audio.c")
        if not src.exists():
            self.skipTest("m1n1 audio worktree not present")
        text = src.read_text()
        block = text[text.index("hv_apple_audio_power_paths[] = {"):]
        block = block[:block.index("};")]
        # Entries are string literals or generated-header macros (P1: HV_APPLE_AUDIO_AMP_I2C_ADT_PATH).
        hdr = (src.parent / "hv_apple_audio_j313.generated.h").read_text()
        macros = dict(re.findall(r'#define (HV_APPLE_AUDIO_\w+) "([^"]+)"', hdr))
        # (#ifdef lines dropped: the amp-bus entry exists only in the APPLE_AUDIO_AMP_BUS build, and
        # A0 proves every path any audio build may power)
        body = "\n".join(l for l in block.split("{", 1)[1].splitlines() if not l.lstrip().startswith("#"))
        entries = re.findall(r'"([^"]+)"|\b(HV_APPLE_AUDIO_\w+)\b', body)
        self.assertEqual([s or macros[m] for s, m in entries], list(a0.POWER_PATHS))

    def test_synthetic_guard_page_has_no_adt_row(self):
        # P2's guard page is an m1n1 EL2 page (no ADT node): A0 neither compares nor requires it.
        self.assertNotIn("adt_path", self.c["mmio"]["sdz_guard"])
        self.assertIn("sdz_guard", self.c["mmio"])
        self.assertEqual(a0.compare(self.ok, self.c), [])
        self.assertFalse(any("sdz_guard" in p for p in a0.compare({}, self.c)))

    def test_amp_bus_rev6(self):
        # P1 (SPEAKER_STAGE3.md 5a): the left amp must be the only device on its bus, the bus names
        # the contract SDA/SCL pins on AP, and live those pins are in the I2C function.
        amp = self.c["mmio"]["amp_i2c"]
        self.assertIn(amp["adt_path"], a0.POWER_PATHS)   # its gates are a power row
        self.assertIn(amp["adt_path"], a0.NODES)         # reg, interrupts, gates recorded
        self.assertEqual(amp["pins"], {"sda": 199, "scl": 201})
        for pin in list(amp["pins"].values()) + [181, 195, 106, 152]:
            self.assertIn(pin, a0.AP_GPIO_PINS)

        def other_child(inv):
            inv["i2c_children"]["i2c1"].append({"path": "/arm-io/i2c1/x", "addr": 0x50, "functions": {}})
        self.bad(other_child, "amp bus: i2c1 children")

        def undecodable_child(inv):
            inv["i2c_children"]["i2c1"].append({"path": "/arm-io/i2c1/x", "addr": None, "functions": {}})
        self.bad(undecodable_child, "amp bus: i2c1 children")

        def no_children(inv):
            inv["i2c_children"].pop("i2c1")
        self.bad(no_children, "amp bus: i2c1 children")

        def wrong_pin(inv):
            inv["i2c_buses"]["i2c1"]["gpio_iic"]["sda"]["pin"] = 72
        self.bad(wrong_pin, "amp bus: i2c1 gpio-iic_sda")

        def other_controller(inv):
            inv["i2c_buses"]["i2c1"]["gpio_iic"]["scl"]["controller"] = "AOP"
        self.bad(other_controller, "amp bus: i2c1 gpio-iic_scl")

        def no_bus_record(inv):
            inv.pop("i2c_buses")
        self.bad(no_bus_record, "amp bus: i2c1 gpio-iic_sda")

        def gpio_function(inv):  # pin left in GPIO mode by iBoot: the bus would not work
            inv["ap_gpio_pins"]["201"] = a0._pin_word(0x23c100324, 0x76a02)
        self.bad(gpio_function, "amp bus: AP GPIO 201 (scl)")

        def word_missing(inv):
            inv["ap_gpio_pins"].pop("199")
        self.bad(word_missing, "amp bus: AP GPIO 199 (sda) config word not recorded")

        # Offline (dry run): no word was read, so only the ADT rows apply.
        inv = copy.deepcopy(self.ok)
        inv["offline"] = True
        inv["ap_gpio_pins"] = {k: a0._pin_word(int(v["addr"], 16), None) for k, v in inv["ap_gpio_pins"].items()}
        self.assertEqual(a0.compare(inv, self.c), [])

        # Field decode (Linux pinctrl-apple-gpio.c: DATA 0, MODE [3:1], PERIPH [6:5]).
        w = a0._pin_word(0x23c10031c, 0x76a21)
        self.assertEqual((w["word"], w["data"], w["mode"], w["periph"]), ("0x76a21", 1, 0, 1))
        self.assertEqual(a0._gpio_iic(bytes.fromhex("c90000000201010041500000")),
                         {"raw": "c90000000201010041500000", "pin": 201, "controller": "AP"})
        self.assertEqual(a0._gpio_iic(None)["pin"], None)

    def test_script_is_read_only(self):
        src = (ROOT / "tools" / "audio_a0_inventory.py").read_text()
        # the only MMIO access is one read helper (PMGR PS words, AP GPIO pin words); nothing writes
        self.assertEqual(src.count("p.read32("), 1)
        self.assertEqual(src.count("def _read32(p, addr):"), 1)
        self.assertEqual(src.count("_read32(p, addr)") - 1, 2)  # call sites: PS word, AP GPIO pin word
        for w in ("write32(", "set32(", "clear32(", "mask32(", "write64(", "reset_panic_counter("):
            self.assertNotIn(w, src)

    def test_no_audio_tool_imports_m1n1_setup(self):
        # m1n1.setup runs PMU(u).reset_panic_counter() twice (an SPMI NVMEM write) on import.
        for p in list((ROOT / "tools").glob("*audio*.py")) + list((ROOT / "tools" / "audio").glob("*")):
            if p.suffix in (".py", ".ps1", ".sh"):
                self.assertNotRegex(p.read_text(),
                                    r"(?m)^\s*(from\s+m1n1\.setup\s+import|import\s+m1n1\.setup|"
                                    r"from\s+m1n1\s+import\s+[^\n]*\bsetup\b)", str(p))


if __name__ == "__main__":
    unittest.main()
