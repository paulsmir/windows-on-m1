"""AUDIO-A0 rev 2 verdict logic (the live part needs the proxy).

Every constant the m1n1 M0/A1 plan writes must have a live-ADT comparison, and a missing
property is a mismatch, never a pass (bench review 2026-11-17).
"""
from pathlib import Path
import copy
import json
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import audio_a0_inventory as a0  # noqa: E402

AP_PH, NUB_PH, OTHER_PH = 0x41, 0x42, 0x43


def gpio_fn(phandle, pin):
    return {"phandle": phandle, "name": "GPIO", "args": [pin, 0]}


def matching_inventory(c):
    """A live inventory that agrees with the contract in every compared field."""
    nodes = {}
    for role, m in c["mmio"].items():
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
    return {"target_type": "J313", "nodes": nodes, "gpio_controllers": gpio, "i2c_children": i2c,
            "clock_frequencies": [0, 0, 0, c["soc"]["nco_ref_hz"]]}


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
        for role, m in self.c["mmio"].items():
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
        self.assertEqual(re.findall(r'"([^"]+)"', block), list(a0.POWER_PATHS))

    def test_script_is_read_only(self):
        src = (ROOT / "tools" / "audio_a0_inventory.py").read_text()
        # the only MMIO read is the PMGR PS register read; nothing writes
        self.assertEqual(src.count("p.read32("), 1)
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
