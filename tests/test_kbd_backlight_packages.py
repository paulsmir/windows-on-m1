"""Registry of built keyboard-backlight line packages (docs/drivers/kbd-backlight/PACKAGES.csv).

Contract: one DriverVer of one driver names exactly one source tree, every row names a
commit and the tree of the driver directory at that commit, and the recorded file hashes
match the handoff copy when that copy is present on this machine.
"""

import csv
import hashlib
import re
import subprocess
import unittest
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REGISTRY = ROOT / "docs/drivers/kbd-backlight/PACKAGES.csv"
FIELDS = [
    "package", "driver", "driver_ver", "source_commit", "source_path", "source_tree",
    "handoff_path", "sys_sha256", "inf_sha256", "cat_sha256", "catalog_signer", "status",
    "hardware_evidence", "notes",
]
DRIVERS = {
    "AppleKbdBacklight": "drivers/apple-kbd-backlight",
    "AppleInput": "drivers/apple-input",
    "AppleInputCapture": "drivers/apple-input",
}
STATUSES = {"superseded", "installed", "candidate"}
HEX40 = re.compile(r"^[0-9a-f]{40}$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
DRIVER_VER = re.compile(r"^\d{2}/\d{2}/\d{4},\d+\.\d+\.\d+\.\d+$")
EVIDENCE = re.compile(r"^(EXP\d{4}[a-z]?)(;EXP\d{4}[a-z]?)*$")


def rows():
    with REGISTRY.open(newline="") as f:
        reader = csv.DictReader(f)
        return reader.fieldnames, list(reader)


def git(*args):
    return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True)


class PackageRegistryTests(unittest.TestCase):
    def test_schema(self):
        fields, data = rows()
        self.assertEqual(fields, FIELDS)
        self.assertTrue(data)
        names = [r["package"] for r in data]
        self.assertEqual(len(names), len(set(names)), "package names must be unique")
        for r in data:
            with self.subTest(package=r["package"]):
                self.assertIn(r["driver"], DRIVERS)
                self.assertEqual(r["source_path"], DRIVERS[r["driver"]])
                self.assertRegex(r["driver_ver"], DRIVER_VER)
                self.assertRegex(r["source_commit"], HEX40)
                self.assertRegex(r["source_tree"], HEX40)
                for k in ("sys_sha256", "inf_sha256", "cat_sha256"):
                    self.assertRegex(r[k], HEX64)
                self.assertIn(r["status"], STATUSES)
                if r["hardware_evidence"]:
                    self.assertRegex(r["hardware_evidence"], EVIDENCE)
                self.assertTrue(r["handoff_path"].startswith(".local/handoff/"))
                for v in r.values():
                    self.assertNotIn("\n", v)

    def test_one_version_one_source(self):
        _, data = rows()
        trees = defaultdict(set)
        for r in data:
            trees[(r["driver"], r["driver_ver"])].add(r["source_tree"])
        for key, found in trees.items():
            self.assertEqual(len(found), 1, f"{key} names more than one source tree: {found}")

    def test_at_most_one_installed_and_one_candidate_per_driver(self):
        _, data = rows()
        for status in ("installed", "candidate"):
            per = defaultdict(list)
            for r in data:
                if r["status"] == status:
                    per[r["driver"]].append(r["package"])
            for driver, names in per.items():
                self.assertLessEqual(len(names), 1, f"{driver}: several {status} rows {names}")

    def test_source_tree_matches_commit(self):
        if git("rev-parse", "--git-dir").returncode != 0:
            self.skipTest("not a git checkout")
        _, data = rows()
        for r in data:
            with self.subTest(package=r["package"]):
                got = git("rev-parse", f"{r['source_commit']}:{r['source_path']}")
                if got.returncode != 0:
                    self.skipTest(f"commit {r['source_commit']} not in this clone")
                self.assertEqual(got.stdout.strip(), r["source_tree"])

    def test_handoff_files_match_when_present(self):
        _, data = rows()
        base = ROOT
        # The handoff directory lives in the main checkout; worktrees see it two levels up.
        for candidate in [ROOT, *ROOT.parents]:
            if (candidate / ".local/handoff/kbd-backlight").is_dir():
                base = candidate
                break
        else:
            self.skipTest("handoff directory not present")
        checked = 0
        for r in data:
            d = base / r["handoff_path"]
            if not d.is_dir():
                continue
            for ext, key in ((".sys", "sys_sha256"), (".inf", "inf_sha256"), (".cat", "cat_sha256")):
                files = sorted(d.glob(f"*{ext}"))
                self.assertEqual(len(files), 1, f"{d}: expected one {ext}")
                digest = hashlib.sha256(files[0].read_bytes()).hexdigest()
                self.assertEqual(digest, r[key], f"{r['package']} {ext}")
                checked += 1
        if not checked:
            self.skipTest("no handoff package present")


if __name__ == "__main__":
    unittest.main()
