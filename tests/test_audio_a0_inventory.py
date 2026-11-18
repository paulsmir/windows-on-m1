"""AUDIO-A0 inventory verdict logic (the live part needs the proxy)."""
from pathlib import Path
import copy
import json
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import audio_a0_inventory as a0  # noqa: E402


def matching_inventory(c):
    nodes = {}
    for role, m in c["mmio"].items():
        if "adt_path" not in m:
            continue  # synthetic EL2 page (sdz_guard): no ADT node
        n = nodes.setdefault(m["adt_path"], {"present": True, "reg": [], "interrupts": [], "clock_ids": []})
        while len(n["reg"]) <= m["reg_index"]:
            n["reg"].append(["0x0", "0x0"])
        n["reg"][m["reg_index"]] = [m["base"], m["size"]]
    for role, irq in c["interrupts"].items():
        nodes[c["mmio"][role]["adt_path"]]["interrupts"].append(irq["aic"])
    nodes[c["mmio"]["nco"]["adt_path"]]["clock_ids"] = [256 + 3]
    return {"nodes": nodes, "clock_frequencies": [0, 0, 0, c["soc"]["nco_ref_hz"]]}


class AudioA0InventoryTests(unittest.TestCase):
    def setUp(self):
        self.c = json.loads((ROOT / "config" / "j313-audio.json").read_text())

    def test_matching_live_state_has_no_mismatch(self):
        self.assertEqual(a0.compare(matching_inventory(self.c), self.c), [])

    def test_each_kind_of_deviation_is_reported(self):
        inv = matching_inventory(self.c)
        bad = copy.deepcopy(inv)
        bad["nodes"]["/arm-io/admac-sio"]["reg"][0][0] = "0x238204000"
        self.assertTrue(any("admac" in p for p in a0.compare(bad, self.c)))
        bad = copy.deepcopy(inv)
        bad["nodes"]["/arm-io/admac-sio"]["interrupts"] = [999]
        self.assertTrue(any("AIC 626" in p for p in a0.compare(bad, self.c)))
        bad = copy.deepcopy(inv)
        bad["clock_frequencies"][3] = 24000000
        self.assertTrue(any("nco ref" in p for p in a0.compare(bad, self.c)))
        bad = copy.deepcopy(inv)
        del bad["nodes"]["/arm-io/i2c3"]
        self.assertTrue(any("/arm-io/i2c3: missing" in p for p in a0.compare(bad, self.c)))

    def test_dart_sharing_is_reported(self):
        inv = matching_inventory(self.c)
        inv["dart_phandle"] = 77
        inv["dart_refs"] = {"/arm-io/admac-sio": {"iommu-parent": 77}, "/arm-io/sio": {"iommu-parent": 77}}
        self.assertEqual(a0.compare(inv, self.c), [])
        inv["dart_refs"]["/arm-io/dpaudio0"] = {"iommu-parent": 77}
        self.assertTrue(any("shared with" in p and "dpaudio0" in p for p in a0.compare(inv, self.c)))

    def test_script_never_touches_audio_mmio(self):
        src = (ROOT / "tools" / "audio_a0_inventory.py").read_text()
        # the only read32 is the PMGR PS register read
        self.assertEqual(src.count("p.read32("), 1)
        self.assertNotIn("write32", src)
        self.assertNotIn("set32", src)


if __name__ == "__main__":
    unittest.main()
