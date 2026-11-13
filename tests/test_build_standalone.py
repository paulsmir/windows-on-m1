from pathlib import Path
import os
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/build-standalone.sh"
G2_WORKFLOW = ROOT / ".github" / "workflows" / "j313-agx-g2-acpi.yml"


class BuildStandaloneTests(unittest.TestCase):
    def test_no_argument_build_is_the_release_physical_off_profile(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        result = subprocess.run(
            [str(SCRIPT)],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("dist/j313/release/boot.bin", result.stdout)
        self.assertIn("--display physical --debug off", result.stdout)

    def test_release_gpu_visible_recovery_is_a_distinct_inert_profile(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        result = subprocess.run(
            [str(SCRIPT), "--release", "--agx-g2-profile"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("dist/j313/release-agx-g2/boot.bin", result.stdout)
        self.assertIn("BLD_*_J313_AGX_G2_PROFILE=TRUE", result.stdout)
        self.assertIn("--display physical --debug off", result.stdout)
        self.assertIn("--capability agx-g2", result.stdout)
        self.assertNotIn("RUNTIME_DIAG_VERBOSE=1", result.stdout)

    def test_official_ci_publishes_the_complete_release_gpu_visible_recovery(self):
        workflow = G2_WORKFLOW.read_text()
        self.assertIn("build-release-gpu-visible-recovery:", workflow)
        self.assertIn("docker build -t windows-on-m1-build:ci", workflow)
        for source in (workflow, SCRIPT.read_text()):
            self.assertIn("GIT_CONFIG_COUNT=1", source)
            self.assertIn("GIT_CONFIG_KEY_0=safe.directory", source)
            self.assertIn("GIT_CONFIG_VALUE_0=*", source)
        self.assertIn(
            "scripts/build-standalone.sh --release --agx-g2-profile",
            workflow,
        )
        self.assertIn("tools/artifact_manifest.py verify " + "\\", workflow)
        self.assertIn("dist/j313/release-agx-g2/MANIFEST.json", workflow)
        self.assertNotIn("--manifest dist/j313/release-agx-g2", workflow)
        self.assertIn("name: J313-Release-AGX-G2-Recovery", workflow)
        for artifact in (
            "boot.bin",
            "J313_EFI.fd",
            "m1n1.macho",
            "MANIFEST.json",
            "SHA256SUMS",
        ):
            self.assertIn(f"dist/j313/release-agx-g2/{artifact}", workflow)

    def test_dry_run_has_the_complete_location_independent_pipeline(self):
        environment = dict(os.environ, BUILD_STANDALONE_DRY_RUN="1")
        result = subprocess.run(
            [str(SCRIPT), "--release"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        output = result.stdout
        expected_in_order = (
            "git submodule update --init --recursive",
            "stuart_build",
            "BLD_*_AIC_BUILD=FALSE",
            "temporary sibling for dist/j313/release",
            "-DM1N1_STAGE0",
            "dist/j313/release/m1n1-stage0.bin",
            "-DM1N1_STAGE1",
            "dist/j313/release/m1n1-stage1.bin",
            "tools/generate_guest_layout.py --check",
            "tools/pack_boot.py",
            "--stage0-m1n1 dist/j313/release/m1n1-stage0.bin",
            "--stage1-m1n1 dist/j313/release/m1n1-stage1.bin",
            "dist/j313/release/boot.bin",
            "--source-commit <m1n1-source-commit>",
            "--compiler <compiler-identity>",
            "parse_bootstrap",
            "parse_image",
            "SHA256SUMS",
            "MANIFEST.json",
            "publish complete profile atomically to dist/j313/release",
        )
        cursor = 0
        for item in expected_in_order:
            found = output.find(item, cursor)
            self.assertGreaterEqual(found, 0, f"missing or out-of-order command: {item}")
            cursor = found + len(item)
        self.assertNotIn("/Users/pavel", output)

    def test_check_python_rejects_an_incompatible_explicit_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            fake_python = Path(directory) / "python-incompatible"
            fake_python.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
            fake_python.chmod(0o755)
            environment = dict(os.environ, MU_PYTHON=str(fake_python))

            result = subprocess.run(
                [str(SCRIPT), "--check-python"],
                cwd="/tmp",
                env=environment,
                text=True,
                capture_output=True,
                check=False,
            )

        self.assertEqual(result.returncode, 2)
        self.assertIn("requires Python >=3.10 and <3.13", result.stderr)

    def test_check_python_accepts_a_compatible_explicit_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            fake_python = Path(directory) / "python-compatible"
            fake_python.write_text("#!/bin/sh\nprintf '3.12.9\\n'\n", encoding="utf-8")
            fake_python.chmod(0o755)
            environment = dict(os.environ, MU_PYTHON=str(fake_python))

            result = subprocess.run(
                [str(SCRIPT), "--check-python"],
                cwd="/tmp",
                env=environment,
                text=True,
                capture_output=True,
                check=False,
            )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(str(fake_python), result.stdout)
        self.assertIn("3.12.9", result.stdout)

    def test_forced_container_dry_run_precedes_the_inner_pipeline(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="always",
        )
        result = subprocess.run(
            [str(SCRIPT), "--release"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        output = result.stdout
        expected_in_order = (
            "docker build",
            "Dockerfile.build",
            "docker run",
            "STANDALONE_IN_CONTAINER=1",
            "-v <git-worktree-root>:/work",
            "-w <container-repository-root>",
            "git submodule update --init --recursive",
            "stuart_build",
            "tools/pack_boot.py",
        )
        cursor = 0
        for item in expected_in_order:
            found = output.find(item, cursor)
            self.assertGreaterEqual(found, 0, f"missing or out-of-order command: {item}")
            cursor = found + len(item)

    def test_invalid_container_mode_is_rejected(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="sometimes",
        )
        result = subprocess.run(
            [str(SCRIPT)],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 2)
        self.assertIn("STANDALONE_BUILD_CONTAINER must be auto, always, or never", result.stderr)

    def test_dry_run_forwards_standalone_display_and_debug_profile_to_packer(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        result = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "both", "--debug", "full"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--display both --debug full", result.stdout)

    def test_debug_build_can_preserve_explicit_top_level_component_revisions(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
            STANDALONE_PRESERVE_COMPONENTS="1",
        )
        result = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "both", "--debug", "full"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("git -C mu submodule update --init --recursive", result.stdout)
        self.assertIn("git -C m1n1_windows submodule update --init --recursive", result.stdout)
        self.assertNotIn("\ngit submodule update --init --recursive\n", result.stdout)

    def test_release_rejects_preserving_unpinned_component_revisions(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
            STANDALONE_PRESERVE_COMPONENTS="1",
        )
        result = subprocess.run(
            [str(SCRIPT), "--release"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 2)
        self.assertIn("requires --debug-build", result.stderr)

    def test_dry_run_accepts_and_forwards_monitor_profile(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        result = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "monitor"],
            cwd="/tmp",
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--display physical --debug monitor", result.stdout)
        self.assertIn("dist/j313/debug-monitor", result.stdout)
        self.assertNotIn("--m1n1 m1n1_windows/build/m1n1.bin", result.stdout)

    def test_each_debug_wire_mode_has_a_distinct_artifact_directory(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        expected = {
            "off": "debug-off",
            "uart": "debug-uart",
            "full": "debug-forensic",
            "monitor": "debug-monitor",
        }
        outputs = {}
        for mode, directory in expected.items():
            result = subprocess.run(
                [str(SCRIPT), "--debug-build", "--display", "physical",
                 "--debug", mode],
                env=environment, text=True, capture_output=True, check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f"dist/j313/{directory}", result.stdout)
            outputs[mode] = result.stdout
        self.assertEqual(len(set(outputs.values())), 4)

    def test_dirty_provenance_is_enabled_only_for_debug_builds(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        debug = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "full"],
            env=environment, text=True, capture_output=True, check=False,
        )
        release = subprocess.run(
            [str(SCRIPT), "--release"],
            env=environment, text=True, capture_output=True, check=False,
        )
        self.assertEqual(debug.returncode, 0, debug.stderr)
        self.assertEqual(release.returncode, 0, release.stderr)
        self.assertIn("artifact_manifest.py create --allow-dirty", debug.stdout)
        self.assertNotIn("--allow-dirty", release.stdout)

    def test_wfx_policy_is_not_an_optional_debug_build_flag(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        full = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "full"],
            env=environment, text=True, capture_output=True, check=False,
        )
        release = subprocess.run(
            [str(SCRIPT), "--release"],
            env=environment, text=True, capture_output=True, check=False,
        )
        self.assertEqual(full.returncode, 0, full.stderr)
        self.assertNotIn("DIAG_TRAP_WFX=1", full.stdout)
        self.assertEqual(full.stdout.count("RUNTIME_DIAG_VERBOSE=1"), 3)
        self.assertNotIn("DIAG_TRAP_WFX=1", release.stdout)
        self.assertNotIn("RUNTIME_DIAG_VERBOSE=1", release.stdout)

    def test_debug_build_can_disable_apple_input_passthrough_for_ab_testing(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        disabled = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "monitor",
             "--apple-input", "off"],
            env=environment, text=True, capture_output=True, check=False,
        )
        enabled = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "monitor"],
            env=environment, text=True, capture_output=True, check=False,
        )

        self.assertEqual(disabled.returncode, 0, disabled.stderr)
        self.assertEqual(disabled.stdout.count("APPLE_INPUT=0"), 3)
        self.assertEqual(enabled.returncode, 0, enabled.stderr)
        self.assertNotIn("APPLE_INPUT=0", enabled.stdout)

    def test_pipeline_builds_a_distinct_plain_chainload_image_after_stages(self):
        environment = dict(
            os.environ,
            BUILD_STANDALONE_DRY_RUN="1",
            STANDALONE_BUILD_CONTAINER="never",
        )
        result = subprocess.run(
            [str(SCRIPT), "--debug-build", "--display", "physical", "--debug", "full"],
            env=environment, text=True, capture_output=True, check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        output = result.stdout
        stage1 = output.index("EXTRA_CFLAGS=-DM1N1_STAGE1")
        plain = output.index("build plain chainload m1n1.macho", stage1)
        copied = output.index("copy plain m1n1.macho", plain)
        self.assertLess(stage1, plain)
        self.assertLess(plain, copied)


class BuildStandaloneM1n1SourceTests(unittest.TestCase):
    """F1 step 1: boot.bin from a given m1n1 commit with the bench flags."""

    def run_script(self, *arguments):
        environment = dict(os.environ, BUILD_STANDALONE_DRY_RUN="1",
                           STANDALONE_BUILD_CONTAINER="never")
        return subprocess.run([str(SCRIPT), *arguments], cwd="/tmp", env=environment,
                              text=True, capture_output=True, check=False)

    def test_bench_line_production_plan(self):
        result = self.run_script("--m1n1-source", "/src/m1n1", "--m1n1-commit", "63c13618",
                                 "--bench-m1n1-flags", "--mu-profile", "gpu-direct",
                                 "--platform", "production")
        self.assertEqual(result.returncode, 0, result.stderr)
        out = result.stdout
        flags = ("AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1 "
                 "AGX_SCANOUT_TWO_LAYERS=1")
        # Every m1n1 build (stage 0, stage 1, plain Mach-O) carries the four flags.
        self.assertEqual(out.count(flags), 3)
        for define in ("BLD_*_J313_AGX_ABI_ADMISSION_PROFILE=TRUE",
                       "BLD_*_J313_AGX_RESERVE_V2_PROFILE=TRUE",
                       "BLD_*_J313_ANS_NATIVE_PROFILE=TRUE",
                       "BLD_*_J313_ANS_INSTALLED_BOOT=TRUE", "BLD_*_J313_ANS_DIRECT=TRUE",
                       "BLD_*_J313_AGX_G2_PROFILE=FALSE"):
            self.assertIn(define, out)
        self.assertIn("dist/j313/release-gpu-direct-production/boot.bin", out)
        self.assertIn("--platform production", out)
        self.assertIn("boot-safe.bin", out)
        self.assertIn("m1n1-build-info.json", out)
        self.assertNotIn("git submodule update --init --recursive\n", out)

    def test_prebuilt_firmware_skips_mu(self):
        result = self.run_script("--debug-build", "--m1n1-source", "/src/m1n1", "--m1n1-commit",
                                 "abc", "--firmware", "/fw.fd", "--firmware-sha256", "0" * 64,
                                 "--m1n1-version-tag", "unknown", "--bench-m1n1-flags")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("use prebuilt Mu firmware", result.stdout)
        self.assertNotIn("stuart_build", result.stdout)
        self.assertIn("dist/j313/debug-off-prebuilt-fd/boot.bin", result.stdout)

    def test_default_plan_is_unchanged_without_source(self):
        result = self.run_script()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("AGX_LOCAL_RESERVE_V2", result.stdout)
        self.assertNotIn("--platform", result.stdout)
        self.assertIn("make -C m1n1_windows", result.stdout)

    def test_refusals(self):
        cases = (
            (("--m1n1-source", "/src"), "required together"),
            (("--bench-m1n1-flags",), "require --m1n1-source"),
            (("--platform", "production"), "--platform production needs"),
            (("--m1n1-source", "/s", "--m1n1-commit", "a", "--platform", "production"),
             "--platform production needs"),
            (("--m1n1-source", "/s", "--m1n1-commit", "a", "--firmware", "/f"),
             "required together"),
            (("--firmware", "/f", "--firmware-sha256", "0"), "requires --m1n1-source"),
            (("--m1n1-source", "/s", "--m1n1-commit", "a", "--m1n1-version-tag", "unknown"),
             "requires --debug-build"),
            (("--mu-profile", "gpu-direct", "--agx-g2-profile"), "excludes --agx-g2-profile"),
            (("--mu-profile", "other"), "usage"),
        )
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                result = self.run_script(*arguments)
                self.assertEqual(result.returncode, 2)
                self.assertIn(message, result.stderr)


class StandaloneBuildInfoTests(unittest.TestCase):
    def test_compare_against_a_bench_record(self):
        import sys
        sys.path.insert(0, str(ROOT))
        from tools.standalone_build_info import BENCH_MAKE_FLAGS, compare_records
        bench = {"m1n1_commit": "63c1361893789a7a2c57018e2ae1a439866ba538",
                 "make_flags": {name: 1 for name in BENCH_MAKE_FLAGS},
                 "compiler": "/opt/homebrew/Cellar/llvm/22.1.8/bin/ (Homebrew clang version 22.1.8)",
                 "macho_sha256": "b" * 64}
        produced = dict(bench, compiler="Homebrew clang version 22.1.8")
        self.assertEqual(compare_records(produced, bench, True), [])
        self.assertEqual(len(compare_records(dict(produced, macho_sha256="c" * 64), bench, False)), 1)
        flags = dict(produced, make_flags={"AGX_LOCAL_RESERVE_V2": 1})
        self.assertEqual(len(compare_records(flags, bench, False)), 1)
        self.assertEqual(len(compare_records(dict(produced, m1n1_commit="0" * 40), bench, False)), 1)
        self.assertEqual(len(compare_records(dict(produced, compiler="Homebrew clang version 23.1.0"),
                                             bench, False)), 1)


if __name__ == "__main__":
    unittest.main()
