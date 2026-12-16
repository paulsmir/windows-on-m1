"""The tracked bench tools in tools/bench/ (MANAGED in sync_bench_tools.py) equal their redacted run copies.

Real drift this catches: a bench tool edited in the untracked run folder (as gshut-v3.sh was during its own
selftest on 2026-12-16) while the tracked copy still shows the old code. Skipped on machines without the
untracked bench config (the tool prints SYNC_SKIPPED)."""
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class BenchToolsSync(unittest.TestCase):
    def test_tracked_copies_equal_redacted_run_copies(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools" / "bench" / "sync_bench_tools.py"), "--check"],
                           capture_output=True, text=True)
        out = r.stdout.strip()
        if out.startswith("SYNC_SKIPPED"):
            self.skipTest(out)
        self.assertEqual(r.returncode, 0, out + r.stderr)
        self.assertTrue(out.startswith("SYNC_OK "), out)

    def test_no_machine_identifier_in_tracked_copies(self):
        for p in (ROOT / "tools" / "bench").glob("*"):
            if p.suffix not in (".sh", ".py", ".ps1"):
                continue
            t = p.read_text(errors="replace")
            self.assertNotRegex(t, r"\b192\.168\.\d+\.\d+\b", p.name)
            # the guest SSH login is the account name (EXP3174 sync left <name>@<GUEST_ADDR> in trace_insert.py)
            self.assertNotRegex(t, r"(?<![<A-Za-z0-9_])[A-Za-z0-9_.-]+@<GUEST_ADDR>", p.name)


if __name__ == "__main__":
    unittest.main()
