"""run_uefi.py --profile production: m1n1's P_HV_PLATFORM_PROFILE replaces the Python steps."""
import ast
import contextlib
import hashlib
import io
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import platform_profile  # noqa: E402


class FakeProxy:
    def __init__(self, result=1):
        self.result = result
        self.calls = []

    def request(self, op, *args):
        self.calls.append((op,) + args)
        return self.result


class PlatformProfileHelperTests(unittest.TestCase):
    def test_op_and_step_bits_match_m1n1(self):
        # m1n1 src/proxy.h P_HV_PLATFORM_PROFILE and src/hv_platform_profile.h.
        self.assertEqual(platform_profile.P_HV_PLATFORM_PROFILE, 0xC31)
        self.assertEqual((platform_profile.STEP_PCPU_PSTATE, platform_profile.STEP_DRAMCFG,
                          platform_profile.STEP_ANS_DIRECT, platform_profile.STEP_CPPC),
                         (1, 2, 4, 8))
        self.assertEqual(platform_profile.PRODUCTION_PCPU_PSTATE, 12)

    def test_apply_raises_unless_m1n1_ran_every_step(self):
        proxy = FakeProxy()
        platform_profile.apply(proxy, 3, 12)
        self.assertEqual(proxy.calls, [(0xC31, 3, 12)])
        with self.assertRaisesRegex(RuntimeError, "refused platform profile steps 0x8"):
            platform_profile.apply(FakeProxy(0), platform_profile.STEP_CPPC)

    def test_environment_conflicts(self):
        self.assertEqual(platform_profile.environment_conflicts({}), [])
        # The current bench environment agrees with the profile.
        bench = {"WOM1_CPPC": "1", "WOM1_PCPU_PSTATE": "12", "WOM1_DRAMCFG_FOLLOW_PSTATE": "1",
                 "WOM1_AGX_G2_POWER_BROKER": "1"}
        self.assertEqual(platform_profile.environment_conflicts(bench), [])
        for name, value in (("WOM1_PCPU_PSTATE", "7"), ("WOM1_DRAMCFG_FOLLOW_PSTATE", "0"),
                            ("WOM1_CPPC", "0"), ("WOM1_AGX_G2_POWER_BROKER", "0")):
            conflicts = platform_profile.environment_conflicts({name: value})
            self.assertEqual(len(conflicts), 1)
            self.assertIn(name, conflicts[0])

    def test_ans_contract_must_match_the_c_constants(self):
        contract = platform_profile.load_ans_contract(ROOT / "config/j313-ans.json")
        self.assertEqual(contract["platform"], "J313")
        text = (ROOT / "config/j313-ans.json").read_text().replace('"guest_gsiv": 960',
                                                                  '"guest_gsiv": 961')
        with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as handle:
            handle.write(text)
        self.addCleanup(os.unlink, handle.name)
        with self.assertRaisesRegex(ValueError, "disagrees"):
            platform_profile.load_ans_contract(Path(handle.name))

    def test_reserved_ranges_equal_the_python_broker_path(self):
        # Same override as run_uefi.py (RC30): an experiment proxyclient tree.
        client = Path(os.environ.get("M1N1_PROXYCLIENT") or ROOT / "m1n1_windows/proxyclient")
        hv_path = client / "m1n1/hv/__init__.py"
        if not hv_path.exists():
            self.skipTest(f"no proxyclient at {client}")
        tree = ast.parse(hv_path.read_text())
        node = next(n for c in tree.body if isinstance(c, ast.ClassDef) and c.name == "HV"
                    for n in c.body if isinstance(n, ast.FunctionDef)
                    and n.name == "map_ans_native_broker")
        namespace = {"os": os, "__file__": str(hv_path),
                     "irange": lambda base, size: (base, size),
                     "TraceMode": type("TraceMode", (), {"RESERVED": "reserved"})}
        exec(compile(ast.Module(body=[node], type_ignores=[]), str(hv_path), "exec"), namespace)
        calls = []

        class Proxy:
            def hv_map_ans_broker(self, *a): return True
            def hv_ans_direct(self, *a): return True

        class Node:
            def get_reg(self, index): return (0x1000 * (index + 1), 0x1000)

        class Fake:
            p = Proxy()
            adt = {"/arm-io/ans": Node()}
            def add_tracer(self, zone, name, mode): calls.append((zone[0], zone[1], name))

        env = {"WOM1_STORAGE_MODE": "ANS_NATIVE", "WOM1_ANS_DIRECT": "1",
               "WOM1_ANS_CONTRACT": str(ROOT / "config/j313-ans.json")}
        with patch.dict(os.environ, env, clear=False):
            os.environ.pop("WOM1_ANS_WRITE_WINDOW", None)
            with contextlib.redirect_stdout(io.StringIO()):
                namespace["map_ans_native_broker"](Fake())
        contract = platform_profile.load_ans_contract(ROOT / "config/j313-ans.json")
        self.assertEqual(calls, platform_profile.ans_reserved_ranges(
            contract, (0x1000, 0x1000), (0x4000, 0x1000)))


class RunUefiProductionProfileTests(unittest.TestCase):
    def _fw(self):
        handle = tempfile.NamedTemporaryFile(delete=False, suffix=".fd")
        handle.write(b"J313-test-firmware")
        handle.close()
        self.addCleanup(os.unlink, handle.name)
        return handle.name, hashlib.sha256(b"J313-test-firmware").hexdigest()

    def _run(self, extra, env=None):
        return subprocess.run([sys.executable, str(ROOT / "run_uefi.py")] + extra + ["--dry-run"],
                              cwd=ROOT, capture_output=True, text=True,
                              env={**os.environ, **(env or {})})

    def test_production_requires_the_ans_production_launch(self):
        result = self._run(["--profile", "production"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--profile production requires the ANS production launch", result.stderr)

    def test_production_refuses_contradicting_switches(self):
        fw, sha = self._fw()
        result = self._run([fw, "--storage-mode", "ANS_NATIVE", "--ans-direct",
                            "--ans-production-fd-sha256", sha, "--profile", "production"],
                           {"WOM1_PCPU_PSTATE": "7"})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("conflicts with WOM1_PCPU_PSTATE", result.stderr)

    def test_production_dry_run_keeps_direct_and_agx_broker(self):
        fw, sha = self._fw()
        argv = ["run_uefi.py", fw, "--storage-mode", "ANS_NATIVE", "--ans-direct",
                "--ans-production-fd-sha256", sha, "--profile", "production", "--dry-run"]
        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop("WOM1_AGX_G2_POWER_BROKER", None)
            with patch.object(sys, "argv", argv):
                with contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaises(SystemExit) as stop:
                        runpy.run_path(str(ROOT / "run_uefi.py"), run_name="__main__")
            self.assertEqual(stop.exception.code, 0)
            self.assertEqual(os.environ.get("WOM1_ANS_DIRECT"), "1")
            self.assertEqual(os.environ.get("WOM1_AGX_G2_POWER_BROKER"), "1")

    def test_default_path_never_reaches_the_profile(self):
        source = (ROOT / "run_uefi.py").read_text()
        # Every op call sits behind the explicit production switch.
        self.assertEqual(source.count("platform_profile.apply("), 3)
        for marker in ("if platform_production:\n    # Same point",
                       "    if platform_production:\n        platform_profile.apply(p, platform_profile.STEP_CPPC)",
                       "if platform_production:\n    # hv.init() arms"):
            self.assertIn(marker, source)
        self.assertIn('if not platform_production and os.environ.get("WOM1_DRAMCFG_FOLLOW_PSTATE", "1") != "0":',
                      source)


if __name__ == "__main__":
    unittest.main()
