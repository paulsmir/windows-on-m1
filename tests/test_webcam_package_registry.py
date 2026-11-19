"""AppleIsp package registry: one version = one source.

drivers/webcam/windows/PACKAGES.json records every built AppleIsp package
(version, commit, source hash of the driver inputs, signed .sys sha256).
The work tree's version range 0.<AISP_MINOR>.* must not already be recorded
with another source; otherwise a new package would carry a version that
names a different binary (the 0.8.1.3 / 0.8.2.5 defect of 2026-11-19)."""
from pathlib import Path
import json
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/webcam"))
import driver_source_hash as dsh  # noqa: E402

REGISTRY = ROOT / "drivers/webcam/windows/PACKAGES.json"
DEFECT = {"historical-duplicate", "withdrawn"}


def tree_minor():
    rc = (ROOT / "drivers/webcam/windows/AppleIsp.rc").read_text()
    return int(re.search(r"#define AISP_MINOR (\d+)", rc).group(1))


def conflicts(packages, minor, source_hash):
    """Recorded packages in 0.<minor>.* whose source differs from the tree's."""
    prefix = f"0.{minor}."
    return [p for p in packages if p["version"].startswith(prefix) and p["source_hash"] != source_hash]


class WebcamPackageRegistry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.doc = json.loads(REGISTRY.read_text())
        cls.packages = cls.doc["packages"]

    def test_rows_complete(self):
        for p in self.packages:
            for k in ("version", "commit", "source_hash", "artifact", "sys_sha256", "status"):
                self.assertTrue(p.get(k), (k, p))
            self.assertRegex(p["version"], r"^0\.\d+\.\d+\.\d+$")
            self.assertRegex(p["commit"], r"^[0-9a-f]{40}$")
            self.assertRegex(p["sys_sha256"], r"^[0-9a-f]{64}$")

    def test_recorded_source_hash_matches_commit(self):
        cache = {}
        for p in self.packages:
            if p["commit"] not in cache:
                cache[p["commit"]] = dsh.commit_hash(p["commit"])
            self.assertEqual(p["source_hash"], cache[p["commit"]], p["version"])

    def test_one_version_one_source_outside_recorded_defects(self):
        seen = {}
        for p in self.packages:
            if p["status"] in DEFECT:
                continue
            self.assertEqual(seen.setdefault(p["version"], p["source_hash"]), p["source_hash"], p["version"])

    def test_tree_version_not_recorded_with_another_source(self):
        bad = conflicts(self.packages, tree_minor(), dsh.worktree_hash())
        self.assertEqual(bad, [], "bump AISP_MINOR (AppleIsp.rc + vcxproj TimeStamp) before packaging")

    def test_start_capable_artifacts_blocked_before_privacy_review(self):
        """Privacy review P4: a stage-2 artifact without AISP_NO_CH_START can
        start the sensor channel; none is for the bench before the S2
        privacy review passes."""
        for p in self.packages:
            leaf = p["artifact"].rstrip("/").split("/")[-1]
            capable = leaf.startswith("stage2") and "nostart" not in leaf
            self.assertEqual(p.get("start_capable"), capable, p["version"])
            if capable:
                self.assertIn(p.get("bench"), ("blocked until the S2 privacy review passes",
                                               "blocked until the third review passes and the architect says go"),
                              p["version"])

    def test_check_catches_the_0_8_defect(self):
        """RED case kept as a regression: the 5cd17f32 tree at minor 8
        conflicts with the recorded c7046e1c / 23528973 packages."""
        h = next(p["source_hash"] for p in self.packages if p["commit"].startswith("5cd17f32"))
        self.assertTrue(conflicts(self.packages, 8, h))


if __name__ == "__main__":
    unittest.main()
