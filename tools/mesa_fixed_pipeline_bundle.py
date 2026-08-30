#!/usr/bin/env python3
"""Package and verify provenance-only fixed Mesa/Asahi pipeline bundles."""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CONTRACT_PATH = ROOT / "config" / "mesa-g13g-fixed-pipelines.json"
HEX64 = re.compile(r"[0-9a-f]{64}\Z")
PIPELINE_NAME = re.compile(r"[a-z][a-z0-9_]{0,63}\Z")


class PipelineBundleError(RuntimeError):
    """The requested bundle is incomplete, mismatched, or corrupted."""


def _sha256_bytes(payload: bytes) -> str:
    return hashlib.sha256(payload).hexdigest()


def _sha256(path: Path) -> str:
    return _sha256_bytes(path.read_bytes())


def _read_json(path: Path, label: str) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PipelineBundleError(f"cannot read {label}: {path}: {error}") from error
    if not isinstance(value, dict):
        raise PipelineBundleError(f"{label} must be a JSON object")
    return value


def _require_keys(value: dict, expected: set[str], label: str) -> None:
    actual = set(value)
    if actual != expected:
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        details = []
        if missing:
            details.append("missing " + ", ".join(missing))
        if extra:
            details.append("unknown " + ", ".join(extra))
        raise PipelineBundleError(f"invalid {label} fields: {'; '.join(details)}")


def _load_contract() -> tuple[dict, str]:
    contract_bytes = CONTRACT_PATH.read_bytes()
    contract = _read_json(CONTRACT_PATH, "pipeline contract")
    _require_keys(
        contract,
        {"schema_version", "compiler_component", "mesa_source", "target", "abi"},
        "contract",
    )
    if contract["schema_version"] != 1:
        raise PipelineBundleError("unsupported pipeline contract schema")
    return contract, _sha256_bytes(contract_bytes)


def _checked_source(receipt_root: Path, relative: object, expected_hash: object, label: str) -> tuple[Path, bytes]:
    if not isinstance(relative, str) or not relative:
        raise PipelineBundleError(f"{label} path is unavailable")
    if not isinstance(expected_hash, str) or HEX64.fullmatch(expected_hash) is None:
        raise PipelineBundleError(f"{label} SHA-256 metadata is unavailable")
    relative_path = Path(relative)
    if relative_path.is_absolute() or ".." in relative_path.parts:
        raise PipelineBundleError(f"{label} escapes the receipt directory")
    candidate = receipt_root
    for part in relative_path.parts:
        candidate /= part
        if candidate.is_symlink():
            raise PipelineBundleError(f"{label} path contains a symlink")
    if not candidate.is_file():
        raise PipelineBundleError(f"{label} is unavailable: {candidate}")
    payload = candidate.read_bytes()
    if not payload:
        raise PipelineBundleError(f"{label} is empty")
    if _sha256_bytes(payload) != expected_hash:
        raise PipelineBundleError(f"{label} hash mismatch")
    return candidate, payload


def _validate_receipt(path: Path, contract: dict) -> tuple[dict, list[tuple[dict, bytes, bytes]]]:
    receipt = _read_json(path, "compiler receipt")
    _require_keys(
        receipt,
        {"schema_version", "mesa_revision", "target", "compiler", "pipelines"},
        "compiler receipt",
    )
    if receipt["schema_version"] != 1:
        raise PipelineBundleError("unsupported compiler receipt schema")
    if receipt["mesa_revision"] != contract["mesa_source"]["revision"]:
        raise PipelineBundleError("Mesa revision mismatch")
    if receipt["target"] != contract["target"]:
        raise PipelineBundleError("pipeline target tuple mismatch")

    compiler = receipt["compiler"]
    if not isinstance(compiler, dict):
        raise PipelineBundleError("compiler metadata is unavailable")
    _require_keys(
        compiler,
        {"name", "version", "executable_sha256", "build_id_sha256"},
        "compiler metadata",
    )
    if not all(isinstance(compiler[key], str) and compiler[key].strip() for key in ("name", "version")):
        raise PipelineBundleError("compiler identity is unavailable")
    if compiler["name"] != contract["compiler_component"]:
        raise PipelineBundleError("compiler name mismatch")
    for key in ("executable_sha256", "build_id_sha256"):
        if not isinstance(compiler[key], str) or HEX64.fullmatch(compiler[key]) is None:
            raise PipelineBundleError(f"compiler {key} is unavailable")

    pipelines = receipt["pipelines"]
    if not isinstance(pipelines, list) or not pipelines:
        raise PipelineBundleError("pipeline metadata is unavailable")
    checked = []
    names = set()
    for index, pipeline in enumerate(pipelines):
        label = f"pipeline[{index}]"
        if not isinstance(pipeline, dict):
            raise PipelineBundleError(f"{label} metadata is unavailable")
        _require_keys(
            pipeline,
            {
                "name",
                "binary",
                "binary_sha256",
                "descriptor_metadata",
                "descriptor_metadata_sha256",
            },
            label,
        )
        name = pipeline["name"]
        if not isinstance(name, str) or PIPELINE_NAME.fullmatch(name) is None:
            raise PipelineBundleError(f"invalid pipeline name: {name!r}")
        if name in names:
            raise PipelineBundleError(f"duplicate pipeline name: {name}")
        names.add(name)
        _, binary = _checked_source(
            path.parent, pipeline["binary"], pipeline["binary_sha256"], f"{name} binary"
        )
        _, descriptor = _checked_source(
            path.parent,
            pipeline["descriptor_metadata"],
            pipeline["descriptor_metadata_sha256"],
            f"{name} descriptor metadata",
        )
        checked.append((pipeline, binary, descriptor))
    return receipt, sorted(checked, key=lambda item: item[0]["name"])


def generate_bundle(receipt_path: Path, output: Path) -> Path:
    contract, contract_sha256 = _load_contract()
    receipt, pipelines = _validate_receipt(receipt_path.resolve(), contract)
    output = output.resolve()
    if output.exists():
        raise PipelineBundleError(f"output already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = Path(tempfile.mkdtemp(prefix=f".{output.name}.", dir=output.parent))
    try:
        artifacts = temporary / "pipelines"
        artifacts.mkdir()
        records = {}
        for pipeline, binary, descriptor in pipelines:
            name = pipeline["name"]
            binary_path = artifacts / f"{name}.bin"
            descriptor_path = artifacts / f"{name}.descriptor"
            binary_path.write_bytes(binary)
            descriptor_path.write_bytes(descriptor)
            records[name] = {
                "binary": {
                    "path": f"pipelines/{name}.bin",
                    "sha256": _sha256_bytes(binary),
                    "size": len(binary),
                },
                "descriptor_metadata": {
                    "path": f"pipelines/{name}.descriptor",
                    "sha256": _sha256_bytes(descriptor),
                    "size": len(descriptor),
                },
            }
        manifest = {
            "schema_version": 1,
            "kind": "mesa-asahi-fixed-compute-pipeline-bundle",
            "contract_sha256": contract_sha256,
            "mesa_source": contract["mesa_source"],
            "target": contract["target"],
            "abi": contract["abi"],
            "compiler": receipt["compiler"],
            "provenance_scope": "identity-and-hash-only",
            "executable_gpu_semantics_verified": False,
            "support_kernel_mode_command_buffer": False,
            "pipelines": records,
        }
        manifest_path = temporary / "MANIFEST.json"
        manifest_path.write_text(
            json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
        temporary.replace(output)
    except BaseException:
        shutil.rmtree(temporary, ignore_errors=True)
        raise
    return output / "MANIFEST.json"


def verify_bundle(bundle: Path) -> Path:
    contract, contract_sha256 = _load_contract()
    if bundle.is_symlink() or not bundle.is_dir():
        raise PipelineBundleError("unexpected or unsafe bundle entry")
    bundle = bundle.resolve()
    manifest_path = bundle / "MANIFEST.json"
    if manifest_path.is_symlink():
        raise PipelineBundleError("unexpected or unsafe bundle entry")
    manifest = _read_json(manifest_path, "bundle manifest")
    _require_keys(
        manifest,
        {
            "schema_version",
            "kind",
            "contract_sha256",
            "mesa_source",
            "target",
            "abi",
            "compiler",
            "provenance_scope",
            "executable_gpu_semantics_verified",
            "support_kernel_mode_command_buffer",
            "pipelines",
        },
        "bundle manifest",
    )
    expected_identity = {
        "schema_version": 1,
        "kind": "mesa-asahi-fixed-compute-pipeline-bundle",
        "contract_sha256": contract_sha256,
        "mesa_source": contract["mesa_source"],
        "target": contract["target"],
        "abi": contract["abi"],
        "provenance_scope": "identity-and-hash-only",
        "executable_gpu_semantics_verified": False,
        "support_kernel_mode_command_buffer": False,
    }
    for key, expected in expected_identity.items():
        if manifest[key] != expected:
            raise PipelineBundleError(f"bundle {key} mismatch")
    compiler = manifest["compiler"]
    if not isinstance(compiler, dict):
        raise PipelineBundleError("bundle compiler metadata is unavailable")
    _require_keys(
        compiler,
        {"name", "version", "executable_sha256", "build_id_sha256"},
        "bundle compiler metadata",
    )
    if not all(isinstance(compiler.get(key), str) and compiler[key].strip() for key in ("name", "version")):
        raise PipelineBundleError("bundle compiler identity is unavailable")
    if compiler["name"] != contract["compiler_component"]:
        raise PipelineBundleError("bundle compiler name mismatch")
    if any(HEX64.fullmatch(compiler.get(key, "")) is None for key in ("executable_sha256", "build_id_sha256")):
        raise PipelineBundleError("bundle compiler hashes are unavailable")
    pipelines = manifest["pipelines"]
    if not isinstance(pipelines, dict) or not pipelines:
        raise PipelineBundleError("bundle pipeline metadata is unavailable")
    expected_files = {Path("MANIFEST.json")}
    for name, record in pipelines.items():
        if PIPELINE_NAME.fullmatch(name) is None or not isinstance(record, dict):
            raise PipelineBundleError(f"invalid bundled pipeline: {name!r}")
        _require_keys(record, {"binary", "descriptor_metadata"}, f"{name} artifacts")
        for artifact_name in ("binary", "descriptor_metadata"):
            artifact = record[artifact_name]
            if not isinstance(artifact, dict):
                raise PipelineBundleError(f"invalid {name} {artifact_name} record")
            _require_keys(artifact, {"path", "sha256", "size"}, f"{name} {artifact_name}")
            expected_path = (
                f"pipelines/{name}.bin"
                if artifact_name == "binary"
                else f"pipelines/{name}.descriptor"
            )
            if artifact["path"] != expected_path:
                raise PipelineBundleError(f"{name} {artifact_name} path mismatch")
            if type(artifact["size"]) is not int or artifact["size"] < 0:
                raise PipelineBundleError(f"{name} {artifact_name} size is invalid")
            if artifact["size"] == 0:
                raise PipelineBundleError(f"{name} {artifact_name} artifact is empty")
            if not isinstance(artifact["sha256"], str) or HEX64.fullmatch(artifact["sha256"]) is None:
                raise PipelineBundleError(f"{name} {artifact_name} SHA-256 is invalid")
            path = bundle / expected_path
            if path.is_symlink() or not path.is_file():
                raise PipelineBundleError(f"missing bundle artifact: {expected_path}")
            if path.stat().st_size != artifact["size"] or _sha256(path) != artifact["sha256"]:
                raise PipelineBundleError(f"bundle artifact hash mismatch: {expected_path}")
            expected_files.add(Path(expected_path))
    expected_entries = expected_files | {Path("pipelines")}
    actual_entries = set()
    for path in bundle.rglob("*"):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise PipelineBundleError("unexpected or unsafe bundle entry")
        actual_entries.add(path.relative_to(bundle))
    if actual_entries != expected_entries:
        raise PipelineBundleError("unexpected or unsafe bundle entry")
    return manifest_path


def main() -> int:
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="command", required=True)
    generate = commands.add_parser("generate")
    generate.add_argument("--receipt", type=Path, required=True)
    generate.add_argument("--output", type=Path, required=True)
    verify = commands.add_parser("verify")
    verify.add_argument("--bundle", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.command == "generate":
            manifest = generate_bundle(args.receipt, args.output)
            result = "generated"
        else:
            manifest = verify_bundle(args.bundle)
            result = "verified"
    except (PipelineBundleError, OSError, UnicodeError) as error:
        parser.exit(1, f"MESA_PIPELINE_RESULT=rejected reason={error}\n")
    print(
        f"MESA_PIPELINE_RESULT={result} manifest={manifest} "
        f"sha256={_sha256(manifest)}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
