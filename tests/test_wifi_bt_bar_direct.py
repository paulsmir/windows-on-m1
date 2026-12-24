"""WOM1_WIFI_PCIE_BAR_DIRECT (m1n1 branch wifi/bar-direct, launcher Python only): runs the real
map_apcie_ecam() text on a stub proxy and checks what each switch asks EL2 to map."""
import os
import subprocess
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMMON = Path(subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                             capture_output=True, text=True).stdout.strip() or ".")
REF = os.environ.get("WIFI_BAR_DIRECT_REF", "wifi/bar-direct")
SRC = subprocess.run(["git", "--git-dir", str(COMMON / "modules/m1n1_windows"), "show",
                      f"{REF}:proxyclient/m1n1/hv/__init__.py"], capture_output=True, text=True).stdout
BUS, CPU, SIZE = 0xC0000000, 0x6C0000000, 0x1000000



def run(env, map_result=0):
    """Returns (proxy calls, map_hw calls, tracers) of one map_apcie_ecam() with only the BAR part armed."""
    head = SRC[SRC.index("    PTE_VALID  "):SRC.index("    SPTE_TRACE_READ")]
    consts = SRC[SRC.index("    APCIE_GUEST_BAR_SIZE ="):SRC.index("    def map_apcie_ecam(")]
    body = SRC[SRC.index("    def map_apcie_ecam("):SRC.index("    def apcie_ecam_stats(")]
    ns = {"os": types.SimpleNamespace(environ=env), "irange": lambda a, n: (a, n), "print": lambda *a: None,
          "TraceMode": types.SimpleNamespace(RESERVED="RESERVED")}
    exec("class HV:\n" + head + consts + body, ns)
    calls, hw, tracers = [], [], []

    class Proxy:
        def __getattr__(self, name):
            def f(*a):
                calls.append((name, *a))
                return map_result if name == "hv_map" else 1
            return f
    hv = ns["HV"]()
    rng = types.SimpleNamespace(bus_addr=(0x02000000, BUS, 0), parent_addr=CPU, size=0x40000000)
    hv.adt = {"/arm-io/apcie": types.SimpleNamespace(get_reg=lambda i: (0x690000000, 0x1000000), ranges=[rng])}
    hv.p, hv.map_hw = Proxy(), lambda *a: hw.append(a)
    hv.add_tracer = lambda zone, name, mode: tracers.append((zone, name, mode))
    hv.map_apcie_ecam((0x3F0000000, 0x100000))
    return calls, hw, tracers


@unittest.skipUnless(SRC, "m1n1 ref wifi/bar-direct not present")
class BarDirect(unittest.TestCase):
    def test_direct_leaf_is_device_ngnre(self):
        calls, hw, tracers = run({"WOM1_WIFI_PCIE_BAR_DIRECT": "1"})
        maps = [c for c in calls if c[0] == "hv_map"]
        self.assertEqual(len(maps), 1)
        _, ipa, to, size, incr = maps[0]
        self.assertEqual((ipa, size, incr), (BUS, SIZE, 1))
        self.assertEqual(to & ~0x3FFF, CPU)
        self.assertEqual((to >> 2) & 0xF, 0b0001)       # MemAttr Device-nGnRE, FWB = 0
        self.assertEqual((to >> 6) & 3, 3)              # read/write
        self.assertEqual(to & (1 << 10 | 1), 1 << 10 | 1)   # AF, valid
        self.assertFalse(hw)
        self.assertNotIn("hv_apcie_bar_trap", [c[0] for c in calls])
        self.assertIn(((BUS, SIZE), "APCIE-BAR", "RESERVED"), tracers)

    def test_trap_and_default_unchanged(self):
        calls, hw, tracers = run({"WOM1_WIFI_PCIE_BAR_TRAP": "1"})
        self.assertIn(("hv_apcie_bar_trap", BUS, CPU, SIZE), calls)
        self.assertFalse(hw or [c for c in calls if c[0] == "hv_map"])
        calls, hw, tracers = run({})
        self.assertEqual(hw, [(BUS, CPU, SIZE)])
        self.assertFalse([c for c in calls if c[0] in ("hv_map", "hv_apcie_bar_trap")])

    def test_exclusive_and_fail_closed(self):
        with self.assertRaisesRegex(RuntimeError, "exclusive"):
            run({"WOM1_WIFI_PCIE_BAR_TRAP": "1", "WOM1_WIFI_PCIE_BAR_DIRECT": "1"})
        with self.assertRaisesRegex(RuntimeError, "refused"):
            run({"WOM1_WIFI_PCIE_BAR_DIRECT": "1"}, map_result=-1)


if __name__ == "__main__":
    unittest.main()
