"""Release INF, installer and STANDING.json carry the same GPU start policy and switches; bench INFs carry none."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.agx_release_inf import (ReleaseInfError, check, check_bench, check_installer, make,  # noqa: E402
                                   standing_values)

INF = ROOT / "drivers/apple-agx/render-admission/AppleAgxRenderAdmission.inf"
VALUES = {"Wom1CrossProcessPairs": 1, "Wom1SubmitRequeue": 1, "Wom1MpoTwoPlanes": 1, "Wom1StartPolicy": 1}
INSTALLER = "Set-Params $key ([ordered]@{ Wom1StartPolicy = 1; Wom1CrossProcessPairs = 1; " \
            "Wom1SubmitRequeue = 1; Wom1MpoTwoPlanes = 1 })"


def main_checkout():
    common = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                            capture_output=True, text=True, check=False).stdout.strip()
    return Path(common).parent


class AgxReleaseInfTests(unittest.TestCase):
    def setUp(self):
        self.bench = INF.read_bytes().decode("ascii")

    def test_bench_inf_has_no_device_defaults(self):
        check_bench(self.bench)
        with self.assertRaises(ReleaseInfError):
            check(self.bench, VALUES)

    def test_release_inf_only_adds_the_two_sections(self):
        for text in (self.bench.replace("\r\n", "\n"), self.bench.replace("\r\n", "\n").replace("\n", "\r\n")):
            release = make(text, VALUES)
            check(release, VALUES)
            start = release.index("; Release package only")
            end = release.index("[Admission_Install.Services]")
            self.assertEqual(release[:start] + release[end:], text)
            self.assertEqual("\r\n" in text, "\n" not in release.replace("\r\n", ""))
            for again in (lambda: make(release, VALUES), lambda: check_bench(release)):
                with self.assertRaises(ReleaseInfError):
                    again()

    def test_any_difference_is_refused(self):
        release = make(self.bench, VALUES)
        broken = {
            "overwrites": release.replace("0x00010003", "0x00010001"),
            "other value": release.replace("Wom1StartPolicy,0x00010003,1", "Wom1StartPolicy,0x00010003,0"),
            "switch missing": release.replace("HKR,,Wom1SubmitRequeue,0x00010003,1", ""),
            "driver key instead": release.replace("[Admission_Install.HW]", "[Admission_Install.XX]"),
            "second writer": release.replace("[Admission.SoftwareSettings]",
                                             "[Admission.SoftwareSettings]\nHKR,,Wom1Other,0x00010001,1"),
        }
        for name, text in broken.items():
            with self.subTest(name), self.assertRaises(ReleaseInfError):
                self.assertNotEqual(text, release)
                check(text, VALUES)

    def test_installer_table_must_match(self):
        check_installer(INSTALLER, VALUES)
        for text in (INSTALLER.replace("Policy = 1", "Policy = 0"), INSTALLER.replace("; Wom1MpoTwoPlanes = 1", ""), ""):
            with self.assertRaises(ReleaseInfError):
                check_installer(text, VALUES)

    def test_policy_other_than_1_is_not_a_release_source(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "s.json"
            path.write_text('{"accepted_gpu_package": {"switches": {"Wom1StartPolicy": 0}}}')
            with self.assertRaises(ReleaseInfError):
                standing_values(path)

    def test_real_standing_file_and_installer(self):
        standing = Path(os.environ.get("AGX_STANDING_JSON") or main_checkout() / ".local/experiments/STANDING.json")
        if not standing.is_file():
            self.skipTest("STANDING.json not on this machine (set AGX_STANDING_JSON)")
        values = standing_values(standing)
        check(make(self.bench, values), values)
        installer = Path(os.environ.get("J313_WORKING_PROFILE_PS1") or
                         ROOT / "tools/installer/firstboot/working-profile.ps1")
        if not installer.is_file():
            self.skipTest("INF checked; installer not on this branch (set J313_WORKING_PROFILE_PS1)")
        check_installer(installer.read_text(encoding="utf-8-sig"), values)


if __name__ == "__main__":
    unittest.main()
