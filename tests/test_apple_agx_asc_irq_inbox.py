from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxAscIrqInboxTests(unittest.TestCase):
    def test_irq_inbox_is_bounded_ordered_and_sanitized(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "apple_agx_asc_irq_inbox_test"
            subprocess.run(
                [
                    "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(SHARED / "include"),
                    str(SHARED / "tests" / "apple_agx_asc_irq_inbox_test.c"),
                    str(SHARED / "src" / "apple_agx_asc_irq_inbox.c"),
                    str(SHARED / "src" / "apple_agx_asc_transport.c"),
                    "-o", str(binary),
                ],
                check=True,
                cwd=ROOT,
            )
            completed = subprocess.run(
                [str(binary)], check=True, cwd=ROOT,
                capture_output=True, text=True,
            )
            self.assertEqual(
                completed.stdout.strip(), "apple_agx_asc_irq_inbox_test: ok"
            )


if __name__ == "__main__":
    unittest.main()
