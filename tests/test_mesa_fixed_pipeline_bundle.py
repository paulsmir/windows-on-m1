import hashlib
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "mesa_fixed_pipeline_bundle.py"
MESA_REVISION = "7a4f24061fa56ef7eff12132dd7b1461d5a890d8"
TARGET = {
    "firmware_version": "V13_5",
    "gpu_generation": "G13",
    "gpu_variant": "G",
    "pipeline_stage": "compute",
    "platform": "J313",
}


def sha256(payload: bytes) -> str:
    return hashlib.sha256(payload).hexdigest()


class MesaFixedPipelineBundleTests(unittest.TestCase):
    def make_receipt(self, root: Path) -> Path:
        binary = b"opaque-mesa-machine-code\x00\x01"
        descriptor = b"opaque-compiler-descriptor\x02\x03"
        (root / "copy.bin").write_bytes(binary)
        (root / "copy.descriptor").write_bytes(descriptor)
        receipt = {
            "schema_version": 1,
            "mesa_revision": MESA_REVISION,
            "target": TARGET,
            "compiler": {
                "name": "mesa-asahi-agx-compiler",
                "version": "fixture-version",
                "executable_sha256": "1" * 64,
                "build_id_sha256": "2" * 64,
            },
            "pipelines": [
                {
                    "name": "copy_u32",
                    "binary": "copy.bin",
                    "binary_sha256": sha256(binary),
                    "descriptor_metadata": "copy.descriptor",
                    "descriptor_metadata_sha256": sha256(descriptor),
                }
            ],
        }
        path = root / "receipt.json"
        path.write_text(json.dumps(receipt), encoding="utf-8")
        return path

    def run_tool(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["python3", str(TOOL), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def test_generate_is_deterministic_and_verify_accepts_exact_bundle(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt = self.make_receipt(root)
            first = root / "first"
            second = root / "second"

            first_result = self.run_tool(
                "generate", "--receipt", str(receipt), "--output", str(first)
            )
            second_result = self.run_tool(
                "generate", "--receipt", str(receipt), "--output", str(second)
            )

            self.assertEqual(first_result.returncode, 0, first_result.stderr)
            self.assertEqual(second_result.returncode, 0, second_result.stderr)
            first_files = {
                path.relative_to(first): path.read_bytes()
                for path in first.rglob("*")
                if path.is_file()
            }
            second_files = {
                path.relative_to(second): path.read_bytes()
                for path in second.rglob("*")
                if path.is_file()
            }
            self.assertEqual(first_files, second_files)

            manifest = json.loads((first / "MANIFEST.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["mesa_source"]["revision"], MESA_REVISION)
            self.assertEqual(manifest["target"], TARGET)
            self.assertEqual(
                manifest["abi"]["name"],
                "j313-g13g-mesa-asahi-fixed-compute-pipeline-bundle",
            )
            self.assertEqual(manifest["abi"]["version"], 1)
            self.assertFalse(manifest["executable_gpu_semantics_verified"])
            self.assertFalse(manifest["support_kernel_mode_command_buffer"])
            self.assertEqual(
                manifest["pipelines"]["copy_u32"]["binary"]["sha256"],
                sha256(b"opaque-mesa-machine-code\x00\x01"),
            )
            self.assertEqual(
                manifest["pipelines"]["copy_u32"]["descriptor_metadata"]["sha256"],
                sha256(b"opaque-compiler-descriptor\x02\x03"),
            )

            verify = self.run_tool("verify", "--bundle", str(first))
            self.assertEqual(verify.returncode, 0, verify.stderr)
            self.assertIn("MESA_PIPELINE_RESULT=verified", verify.stdout)

    def test_generate_rejects_empty_descriptor_metadata_without_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt_path = self.make_receipt(root)
            descriptor_path = root / "copy.descriptor"
            descriptor_path.write_bytes(b"")
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            receipt["pipelines"][0]["descriptor_metadata_sha256"] = sha256(b"")
            receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
            output = root / "bundle"

            result = self.run_tool(
                "generate", "--receipt", str(receipt_path), "--output", str(output)
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("descriptor metadata is empty", result.stderr)
            self.assertFalse(output.exists())

    def test_generate_rejects_unrecognized_compiler_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt_path = self.make_receipt(root)
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            receipt["compiler"]["name"] = "unrelated-compiler"
            receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
            output = root / "bundle"

            result = self.run_tool(
                "generate", "--receipt", str(receipt_path), "--output", str(output)
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("compiler name mismatch", result.stderr)
            self.assertFalse(output.exists())

    def test_generate_rejects_symlink_in_source_path_components(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt_path = self.make_receipt(root)
            actual = root / "actual"
            actual.mkdir()
            (root / "copy.bin").replace(actual / "copy.bin")
            (root / "copy.descriptor").replace(actual / "copy.descriptor")
            (root / "linked").symlink_to(actual, target_is_directory=True)
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            receipt["pipelines"][0]["binary"] = "linked/copy.bin"
            receipt["pipelines"][0]["descriptor_metadata"] = (
                "linked/copy.descriptor"
            )
            receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
            output = root / "bundle"

            result = self.run_tool(
                "generate", "--receipt", str(receipt_path), "--output", str(output)
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("symlink", result.stderr)
            self.assertFalse(output.exists())

    def test_generate_rejects_wrong_target_and_incomplete_compiler_metadata(self):
        mutations = (
            (
                "wrong target",
                lambda receipt: receipt["target"].update(
                    {"firmware_version": "V13_6"}
                ),
                "target tuple mismatch",
            ),
            (
                "missing compiler hash",
                lambda receipt: receipt["compiler"].pop("build_id_sha256"),
                "missing build_id_sha256",
            ),
        )
        for label, mutate, expected_error in mutations:
            with self.subTest(label=label), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                receipt_path = self.make_receipt(root)
                receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
                mutate(receipt)
                receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
                output = root / "bundle"

                result = self.run_tool(
                    "generate", "--receipt", str(receipt_path), "--output", str(output)
                )

                self.assertNotEqual(result.returncode, 0)
                self.assertIn(expected_error, result.stderr)
                self.assertFalse(output.exists())

    def test_verify_rejects_tampering_and_kernel_command_buffer_claim(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt_path = self.make_receipt(root)
            bundle = root / "bundle"
            generated = self.run_tool(
                "generate", "--receipt", str(receipt_path), "--output", str(bundle)
            )
            self.assertEqual(generated.returncode, 0, generated.stderr)

            binary = bundle / "pipelines" / "copy_u32.bin"
            original = binary.read_bytes()
            binary.write_bytes(original + b"tampered")
            tampered = self.run_tool("verify", "--bundle", str(bundle))
            self.assertNotEqual(tampered.returncode, 0)
            self.assertIn("artifact hash mismatch", tampered.stderr)

            binary.write_bytes(original)
            manifest_path = bundle / "MANIFEST.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["support_kernel_mode_command_buffer"] = True
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            capability_claim = self.run_tool("verify", "--bundle", str(bundle))
            self.assertNotEqual(capability_claim.returncode, 0)
            self.assertIn(
                "support_kernel_mode_command_buffer mismatch", capability_claim.stderr
            )

    def test_verify_rejects_internally_rehashed_empty_descriptor(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt_path = self.make_receipt(root)
            bundle = root / "bundle"
            generated = self.run_tool(
                "generate", "--receipt", str(receipt_path), "--output", str(bundle)
            )
            self.assertEqual(generated.returncode, 0, generated.stderr)
            descriptor = bundle / "pipelines" / "copy_u32.descriptor"
            descriptor.write_bytes(b"")
            manifest_path = bundle / "MANIFEST.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            record = manifest["pipelines"]["copy_u32"]["descriptor_metadata"]
            record["size"] = 0
            record["sha256"] = sha256(b"")
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")

            result = self.run_tool("verify", "--bundle", str(bundle))

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("artifact is empty", result.stderr)

    def test_verify_rejects_symlinked_manifest_and_unexpected_empty_directory(self):
        mutations = ("symlinked manifest", "empty directory")
        for mutation in mutations:
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                receipt_path = self.make_receipt(root)
                bundle = root / "bundle"
                generated = self.run_tool(
                    "generate", "--receipt", str(receipt_path), "--output", str(bundle)
                )
                self.assertEqual(generated.returncode, 0, generated.stderr)
                if mutation == "symlinked manifest":
                    manifest = bundle / "MANIFEST.json"
                    external = root / "external-manifest.json"
                    manifest.replace(external)
                    manifest.symlink_to(external)
                else:
                    (bundle / "unexpected-empty-directory").mkdir()

                result = self.run_tool("verify", "--bundle", str(bundle))

                self.assertNotEqual(result.returncode, 0)
                self.assertIn("unexpected or unsafe bundle entry", result.stderr)

    def test_missing_pinned_contract_emits_fail_closed_result_without_traceback(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools = root / "tools"
            tools.mkdir()
            isolated_tool = tools / TOOL.name
            shutil.copyfile(TOOL, isolated_tool)

            result = subprocess.run(
                ["python3", str(isolated_tool), "verify", "--bundle", str(root)],
                text=True,
                capture_output=True,
                check=False,
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("MESA_PIPELINE_RESULT=rejected", result.stderr)
            self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
