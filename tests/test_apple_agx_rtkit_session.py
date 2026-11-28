import os
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxRtkitSessionTests(unittest.TestCase):
    def test_session_suite(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "apple_agx_rtkit_session_test"
            command = [
                os.environ.get("CC", "clang"),
                "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined",
                "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_rtkit_session_test.c"),
                str(SHARED / "src" / "apple_agx_rtkit_session.c"),
                str(SHARED / "src" / "apple_agx_rtkit_boot.c"),
                str(SHARED / "src" / "apple_agx_rtkit.c"),
                str(SHARED / "src" / "apple_agx_asc_transport.c"),
                str(SHARED / "src" / "apple_agx_gfx_handoff.c"),
                "-o", str(binary),
            ]
            subprocess.run(command, cwd=ROOT, check=True)
            subprocess.run([str(binary)], cwd=ROOT, check=True)


if __name__ == "__main__":
    unittest.main()


class RuntimeSystemMessageWiring(unittest.TestCase):
    """Robustness row (2026-11-28): one endpoint table for boot, stop wait and runtime drain; every KMD runtime drain is
    followed by the counts publisher (Wom1RtkitRuntimeMessages)."""

    def test_one_table_no_literals(self):
        boot = (SHARED / "src" / "apple_agx_rtkit_boot.c").read_text()
        session = (SHARED / "src" / "apple_agx_rtkit_session.c").read_text()
        self.assertIn("APPLE_AGX_RTKIT_SYSTEM_ENDPOINTS_STARTED", boot)
        self.assertNotIn("0x51eu", boot)
        self.assertIn("AppleAgxRtkitSystemClassify(", session)
        self.assertNotIn("Endpoint == 2u && type == 5u", session)

    def test_every_kmd_drain_publishes_the_counts(self):
        import re
        k = (ROOT / "drivers" / "apple-agx" / "render-admission" / "src" / "backend_platform_windows.c").read_text()
        drains = re.findall(r"AppleAgxRtkitSessionDrainRuntime\(&runtime->Rtkit, &runtime->AscIo,\n\s*"
                            r"APPLE_AGX_RTKIT_RUNTIME_DRAIN_LIMIT, &notifications\);\n\s*AdmissionRtkitRuntimePublish\(runtime\);", k)
        self.assertEqual(len(drains), k.count("AppleAgxRtkitSessionDrainRuntime("))
        self.assertGreaterEqual(len(drains), 3)
