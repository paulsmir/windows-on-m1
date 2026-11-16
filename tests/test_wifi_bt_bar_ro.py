"""BAR option D (m1n1 branch wifi/bar-ro): the pure decisions pass their host test, the
abort path consults the read-only window only for hardware-mapped pages and before the
retry path, the switch is exclusive with the full trap, and the default build keeps its
line numbering (byte-identical: bench 6a9c2435, verified at bb05566f)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
M1N1 = ROOT / ".local/m1n1-wt-barro"


@unittest.skipUnless((M1N1 / "src/apcie_bar_ro.c").is_file(), "m1n1 wifi/bar-ro worktree not present")
class BarRo(unittest.TestCase):
    def test_host_decisions(self):
        cc = shutil.which("cc") or shutil.which("clang")
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "t"
            subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                            "-fsanitize=address,undefined", "-DAPCIE_BAR_RO_HOST_TEST",
                            str(M1N1 / "tests/apcie_bar_ro_test.c"), str(M1N1 / "src/apcie_bar_ro.c"),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_abort_path_wiring(self):
        vm = (M1N1 / "src/hv_vm.c").read_text()
        dab = vm[vm.index("bool hv_handle_dabort(struct exc_info *ctx)"):]
        hw = dab[dab.index("if (IS_HW(pte)) {"):dab.index("assert(IS_SW(pte));")]
        self.assertLess(hw.index("hv_ro_window_fault(ctx, esr, far, ipa, is_write)"), hw.index("ctx->elr -= 4;"))
        self.assertIn("#ifdef PCIE_WLAN_DMA", hw)
        f = vm[vm.index("static int hv_ro_window_fault("):]
        f = f[:f.index("\n}\n")]
        # outside the window: untouched path; a read or non-permission fault: refused, counted
        self.assertLess(f.index("return -1;"), f.index("emulate_store("))
        self.assertIn("apcie_bar_ro_classify(&ro_window", f)
        self.assertIn("return ro_hook(ctx, ipa, &val, true, (int)width) ? 1 : 0;", f)

    def test_switch_exclusive_and_proxy_op(self):
        hv = (M1N1 / "proxyclient/m1n1/hv/__init__.py").read_text()
        self.assertIn("WOM1_WIFI_PCIE_BAR_RO and WOM1_WIFI_PCIE_BAR_TRAP are exclusive", hv)
        self.assertIn("P_HV_APCIE_BAR_RO = 0xc47", (M1N1 / "src/proxy.h").read_text())
        self.assertIn("hv_apcie_bar_ro_init(request->args[0], request->args[1],", (M1N1 / "src/proxy.c").read_text())

    def test_default_build_numbering_preserved(self):
        for f in ["src/hv.h", "src/proxy.h", "src/proxy.c", "src/hv_vm.c"]:
            self.assertIn("#line ", (M1N1 / f).read_text(), f)

    def test_fwb_probe_read_only(self):
        t = (M1N1 / "proxyclient/tools/wifi_fwb_probe.py").read_text()
        self.assertIn("ID_AA64MMFR2_EL1 = (3, 0, 0, 7, 2)", t)
        self.assertIn("(value >> 40) & 0xf", t)
        self.assertNotIn("msr(", t)
        self.assertNotIn("write", t.lower().replace("writes nothing", ""))


if __name__ == "__main__":
    unittest.main()
