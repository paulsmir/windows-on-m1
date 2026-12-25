"""Host test of tools/dx-visible: pattern, verdicts and the case table."""
import importlib.util
import os
import pathlib
import subprocess
import tempfile
import unittest

SOURCE = pathlib.Path(__file__).resolve().parents[1] / "tools" / "dx-visible"


class DxVisible(unittest.TestCase):
    def test_pattern_verdicts_and_cases(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = pathlib.Path(directory) / "dxv_host_test"
            files = ["dxv_host_test.c", "dxv_pattern.c", "dxv_verdict.c", "dxv_cases.c"]
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
                            "-fsanitize=address,undefined", *[str(SOURCE / f) for f in files], "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("DXV_HOST_TEST PASS", run.stdout)

    def test_driver_does_not_know_the_suite(self):
        """The suite must stay a black-box check: no driver source names it."""
        drivers = SOURCE.parents[1] / "drivers"
        for path in drivers.rglob("*"):
            if path.suffix in {".c", ".h", ".cpp", ".inf", ".inx"}:
                text = path.read_text(errors="ignore")
                self.assertNotIn("dx_visible", text, path)
                self.assertNotIn("DxVisible", text, path)

    def test_report(self):
        spec = importlib.util.spec_from_file_location("dx_visible_report", SOURCE / "dx-visible-report.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        text = ("DXV BEGIN set=smoke\n"
                "DXV RESULT x86 d3d9-discard-x8-win INVISIBLE hr=0x00000000 reason=transparent stage=done presents=130\n"
                "DXV RESULT arm64 d3d12-flipdiscard-win PASS hr=0x00000000 reason=counter-advances stage=done presents=99\n"
                "DXV SUMMARY pass=1 invisible=1 refused=0 crash=0 not-provable=0 not-run=0 mode-restored=1 seconds=9 exit=1\n")
        expected = module.expectations("d3d9-discard-x8-win INVISIBLE # known\narm64/d3d12-flipdiscard-win CRASH|REFUSED\n")
        lines, code = module.report(text + "DXV END\n", expected)
        self.assertEqual(code, 1)  # an expected failure is still a failure
        self.assertNotIn("<--", lines[0])
        self.assertIn("<-- expected CRASH|REFUSED", lines[1])
        self.assertIn("different from the expectation 1", lines[-1])
        self.assertEqual(module.report(text, {})[1], 4)  # cut before the end
        self.assertEqual(module.report("DXV BEGIN\nDXV REFUSED_TO_RUN display-off\n", {})[1], 2)
        self.assertEqual(module.report("", {})[1], 4)
        # a run with left-out cases names them and never looks like the whole set
        skipped = text.replace("DXV SUMMARY", "DXV SKIPPED x64 d3d9ex-flipex-x8-win reason=excluded\nDXV SUMMARY")
        lines, code = module.report(skipped + "DXV END\n", {})
        self.assertEqual(code, 1)
        self.assertTrue(any("d3d9ex-flipex-x8-win" in line and "SKIPPED" in line for line in lines))
        self.assertIn("skipped 1: this is not the whole set", lines)
        void = "DXV CONTROL_FAIL wanted PASS\nDXV VOID the controls\nDXV END\n"
        self.assertEqual(module.report(void, {})[1], 2)


if __name__ == "__main__":
    unittest.main()
