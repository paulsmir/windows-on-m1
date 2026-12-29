"""Host tests of the external display in the GPU driver (E4)."""

import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from tests import wdk_host
from tests.test_dcp_core import model_inputs

ROOT = Path(__file__).resolve().parents[1]
KMD = ROOT / "drivers/apple-agx/render-admission"
CORE = ROOT / "drivers/apple-dcp/core"
HW = ROOT / "drivers/apple-dcp/hw"
DPTX = ROOT / "drivers/apple-extdisplay/common"
STRICT = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wpedantic", "-Wconversion",
          "-Wsign-conversion", "-Wshadow", "-fsanitize=address,undefined",
          "-fno-sanitize-recover=all"]


class DisplayExtTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.dir = Path(cls.temp.name)

    def build_and_run(self, name, *sources, args=()):
        binary = self.dir / name
        subprocess.run([shutil.which("clang") or "cc", *STRICT, "-I", str(KMD / "include"),
                        "-I", str(CORE / "include"), "-I", str(HW), "-I", str(DPTX / "include"),
                        *map(str, sources), "-o", str(binary)], check=True)
        run = subprocess.run([str(binary), *map(str, args)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-3000:])
        self.assertTrue(run.stdout.endswith("OK\n"), run.stdout)
        return run.stdout

    def test_project_builds_the_display_files_as_c11(self):
        """MSVC needs C11 and the kernel's stdint.h for these files, and only for these."""
        lines = re.findall(r'<ClCompile Include="([^"]+)"(.*)', (
            KMD / "AppleAgxRenderAdmission.vcxproj").read_text())
        listed = set()
        for name, rest in lines:
            ours = re.match(r"src\\display_ext_|\.\.\\\.\.\\apple-(dcp|extdisplay)\\", name)
            self.assertEqual(bool(ours), "$(DisplayExtOptions)" in rest, name)
            self.assertEqual(bool(ours), "$(DisplayExtInclude)" in rest, name)
            if ours:
                listed.add(name.rsplit("\\", 1)[1])
        there = [*(KMD / "src").glob("display_ext_*.c"), *(CORE / "src").glob("*.c"),
                 *HW.glob("*.c"), DPTX / "src/axd_dptx.c"]
        self.assertEqual(listed, {path.name for path in there})

    def test_every_receipt_is_deleted_at_the_start(self):
        """The list in display_ext_windows.c names each value that these files write."""
        text = {p.name: p.read_text() for p in (KMD / "src").glob("display_ext_*.c")}
        listed = re.search(r"DexReceipts\[\] = \{(.*?)\};", text["display_ext_windows.c"], re.S)
        self.assertIsNotNone(listed)
        names = re.findall(r'L"(Wom1DisplayExt\w+)"', listed[1])
        # One value for each pipe; their names are written once, in a second list.
        pipes = re.search(r"DexUnitReceipts\[\w+\] = \{(.*?)\};",
                          text["display_ext_windows.c"], re.S)
        self.assertIsNotNone(pipes)
        self.assertEqual(re.findall(r'L"(\w+)"', pipes[1]),
                         ["Wom1DisplayExtPipe%u" % n for n in range(1, 8)])
        used = set()
        for t in text.values():
            t = t.replace(listed[0], "").replace(pipes[0], "")
            used |= set(re.findall(r'L"(Wom1DisplayExt\w+)"', t))
        self.assertEqual(sorted(names), sorted(used))
        for array in ("DexReceipts", "DexUnitReceipts"):
            self.assertRegex(text["display_ext_windows.c"],
                             r"RTL_NUMBER_OF\(%s\); \+\+i\)\s+\(VOID\)RtlDeleteRegistryValue"
                             % array)

    def test_route_rules(self):
        # Paths, sizes, completion of a duplicated picture, the sync clock.
        self.build_and_run("route", ROOT / "tests/display_ext_route_test.c",
                           KMD / "src/display_ext_route.c", CORE / "src/dcp_frame.c")

    def test_life_of_a_pipe(self):
        # The coprocessor model of E2 behind page tables, a panel, and a
        # Windows that writes to a picture as soon as it may.
        out = self.build_and_run(
            "pipe", ROOT / "tests/display_ext_pipe_test.c", KMD / "src/display_ext_pipe.c",
            KMD / "src/display_ext_route.c", *sorted((CORE / "src").glob("*.c")),
            *sorted(HW.glob("*.c")), DPTX / "src/axd_dptx.c", args=model_inputs(self.dir))
        sys.stderr.write("\n" + out)

    def test_the_panel_uses_only_what_its_view_has(self):
        # The other functions of the view's topology are NULL.
        ours = (KMD / "src/display_ext_vidpn_windows.c").read_text()
        there = set(re.findall(r"v->Paths\.(pfn\w+) = ", ours))
        users = [p for p in (KMD / "src").glob("*.c") if not p.name.startswith("display_ext")
                 and "DXGK_VIDPNTOPOLOGY_INTERFACE" in p.read_text(errors="replace")]
        self.assertEqual([p.name for p in users], ["display.c"])
        text = users[0].read_text()
        used = set(re.findall(r"\bpfn\w*Path\w*", text))
        self.assertTrue(used)
        self.assertLessEqual(used, there)
        self.assertNotIn("pfnAssignMultisamplingMethodSet", text)

    @unittest.skipUnless(wdk_host.AVAILABLE, "the Windows headers are not on this machine")
    def test_off_is_the_same(self):
        # Real DriverEntry, registration and panel parser; Windows is a model.
        d = self.dir
        objects = [
            wdk_host.windows_object(KMD / "src/driver.c", d / "driver.o"),
            wdk_host.windows_object(KMD / "src/display_ext_windows.c", d / "ext.o",
                                    "AdmissionDisplayExtRegister=DexRegisterReal"),
            wdk_host.windows_object(ROOT / "tests/display_ext_off_test.c", d / "test.o",
                                    includes=[KMD / "src"]),
            *(wdk_host.plain_object(c, d / (c.stem + ".o"))
              for c in [*(CORE / "src").glob("*.c"), *HW.glob("*.c"), DPTX / "src/axd_dptx.c"]),
        ]
        run = subprocess.run([str(wdk_host.link(objects, d / "off"))], capture_output=True,
                             text=True)
        self.assertEqual((run.returncode, run.stdout), (0, "OK\n"), run.stderr[-3000:])

    @unittest.skipUnless(wdk_host.AVAILABLE, "the Windows headers are not on this machine")
    def test_on(self):
        # All of the driver's display code, Windows and two monitors as models.
        d = self.dir
        names = ["driver", "display", "mpo_windows", "display_ext_windows",
                 "display_ext_vidpn_windows", "display_ext_flip_windows",
                 "display_ext_pipe_windows", "display_ext_port_windows"]
        portable = [KMD / "src/display_ext_route.c", KMD / "src/display_ext_pipe.c",
                    KMD / "src/mpo_contract.c", KMD / "src/render_allocation.c",
                    *(CORE / "src").glob("*.c"), *HW.glob("*.c"), DPTX / "src/axd_dptx.c"]
        objects = [
            *(wdk_host.windows_object(KMD / "src" / (n + ".c"), d / (n + "_on.o"))
              for n in names),
            wdk_host.windows_object(ROOT / "tests/display_ext_on_test.c", d / "on_test.o",
                                    includes=[ROOT / "tests"]),
            *(wdk_host.plain_object(c, d / (c.stem + "_on.o")) for c in portable),
            *(wdk_host.plain_object(ROOT / "tests/display_ext_machine.c", d / ("machine%u.o" % n),
                                    "-DTHIS_MACHINE=Machine%u" % n,
                                    "-DBOOT_BASE=0x9%x0000000ull" % (14 + n),
                                    "-DREG_BASE=0x%x70000000ull" % (2 + n))
              for n in (0, 1)),
        ]
        run = subprocess.run([str(wdk_host.link(objects, d / "on")), *map(str, model_inputs(d))],
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, (run.stdout + run.stderr)[-3000:])
        self.assertTrue(run.stdout.endswith("OK\n"), run.stdout)
        sys.stderr.write("\n" + run.stdout)


if __name__ == "__main__":
    unittest.main()
