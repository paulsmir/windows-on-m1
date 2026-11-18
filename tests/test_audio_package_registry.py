"""One AppleAudio version = one source (review audio-p1-01211 F1).

drivers/audio/windows/PACKAGES.json records every built package: version, commit, source hash
(tools/audio/driver_source_hash.py) and the signed .sys SHA-256.  The work tree may carry a recorded
version only with exactly that source; any other source needs a version no package has.
"""
import json
import re
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "audio"))
import driver_source_hash as dsh  # noqa: E402

REG = json.loads((ROOT / "drivers/audio/windows/PACKAGES.json").read_text())["packages"]


def _have(commit):
    return subprocess.run(["git", "-C", str(ROOT), "cat-file", "-e", commit + "^{commit}"],
                          capture_output=True).returncode == 0


class AudioPackageRegistryTests(unittest.TestCase):
    def test_worktree_version_is_unique_to_its_source(self):
        inf = (ROOT / "drivers/audio/windows/AppleAudio.inf").read_text()
        ver = re.search(r"^DriverVer=[0-9/]+,([0-9.]+)", inf, re.M).group(1)
        if ver in REG:
            self.assertEqual(dsh.worktree_hash(), REG[ver]["source_hash"],
                             f"DriverVer {ver} is a recorded package with another source: bump the version")

    def test_recorded_hashes_match_their_commits(self):
        for ver, rec in REG.items():
            if _have(rec["commit"]):
                self.assertEqual(dsh.commit_hash(rec["commit"]), rec["source_hash"], ver)
                inf = subprocess.check_output(["git", "-C", str(ROOT), "show",
                                               rec["commit"] + ":drivers/audio/windows/AppleAudio.inf"]).decode()
                self.assertRegex(inf, rf"(?m)^DriverVer=[0-9/]+,{re.escape(ver)}\s*$")

    def test_versions_and_sys_hashes_are_distinct(self):
        hashes = [r["sys_sha256"] for r in REG.values()]
        self.assertEqual(len(hashes), len(set(hashes)))
        self.assertTrue(all(re.fullmatch(r"[0-9a-f]{64}", h) for h in hashes))

    def test_source_set_excludes_tests_and_scripts(self):
        self.assertTrue(dsh.included("drivers/audio/windows/src/admac.c"))
        self.assertTrue(dsh.included("drivers/audio/windows/AppleAudio.inf"))
        self.assertTrue(dsh.included("drivers/audio/common/include/apple_audio_hw.h"))
        self.assertFalse(dsh.included("drivers/audio/windows/scripts/d0-receipt-decode.ps1"))
        self.assertFalse(dsh.included("drivers/audio/common/tests/apple_audio_core_test.c"))
        self.assertFalse(dsh.included("drivers/audio/windows/PACKAGES.json"))


if __name__ == "__main__":
    unittest.main()
