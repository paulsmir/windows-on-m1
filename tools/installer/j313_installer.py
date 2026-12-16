#!/usr/bin/env python3
"""Developer-side tool of the J313 Windows installer (runs on the development Mac only).

The end-user installer is tools/installer/j313-install.sh (plain sh, no Python needed).
This tool verifies the pinned artifacts and produces the release bundle that the shell
installer runs from.

  plan     print the artifact manifest, the verification result and the phases (read-only)
  bundle   copy the verified payload plus the shell installer into a new directory
           (dry run unless --execute; writes nothing else)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
MANIFEST_PATH = HERE / "artifacts.json"


class InstallerError(RuntimeError):
    """A precondition failed; nothing further is done."""


# --------------------------------------------------------------------------- manifest

@dataclass
class FileCheck:
    group: str
    path: Path
    expected: str
    actual: str | None

    @property
    def ok(self) -> bool:
        return self.actual == self.expected


def load_manifest(path: Path = MANIFEST_PATH) -> dict:
    data = json.loads(path.read_text())
    if data.get("schema") != 1:
        raise InstallerError(f"unsupported manifest schema in {path}")
    for name, group in data["groups"].items():
        v = group.get("validation")
        if not v or v.get("state") not in ("validated", "not_validated") or v.get("default") not in ("on", "off"):
            raise InstallerError(f"group {name}: needs validation.state validated|not_validated and default on|off")
        if v["default"] == "on" and (v["state"] != "validated" or group["status"] != "available"):
            raise InstallerError(f"group {name}: only a validated, available group may be default-on")
        reg = group.get("registry")
        if reg is not None and not (re.fullmatch(r"[0-9a-f]{40}", reg.get("ref", "")) and reg.get("path")
                                    and reg.get("version") == group.get("version")):
            raise InstallerError(f"group {name}: registry needs a 40-hex ref, a path and the group's version")
        if name.startswith("driver_") and not (group.get("component") and group.get("version")):
            raise InstallerError(f"group {name}: a driver group names its component and version")
        if group["status"] not in ("available", "missing"):
            raise InstallerError(f"group {name}: bad status {group['status']}")
        if group["status"] == "missing" and (group["files"] or not group.get("blocker")):
            raise InstallerError(f"group {name}: a missing group lists no files and names its blocker")
        for item in group["files"]:
            if not re.fullmatch(r"[0-9a-f]{64}", item["sha256"]):
                raise InstallerError(f"group {name}: bad sha256 for {item['path']}")
            if item["root"] == "registry" and not group.get("registry"):
                raise InstallerError(f"group {name}: a 'registry' item needs the group's registry block")
            if item["root"] not in ("artifacts", "repo", "git", "registry"):
                raise InstallerError(f"group {name}: bad root for {item['path']}")
            if item["root"] == "git" and not re.fullmatch(r"[0-9a-f]{40}", item.get("ref", "")):
                raise InstallerError(f"group {name}: a git item pins a 40-hex commit ref ({item['path']})")
    check_not_to_be_staged(data)
    return data


def _version(text: str) -> tuple[int, ...] | None:
    return tuple(int(x) for x in text.split(".")) if re.fullmatch(r"\d+(\.\d+)*", text or "") else None


def denied_reason(group: dict, data: dict) -> str | None:
    """Why a manifest group matches the not_to_be_staged list, or None."""
    deny = data.get("not_to_be_staged") or {}
    hashes = {e["sha256"]: e.get("path", "") for e in deny.get("files", [])}
    text = " ".join([group.get("provenance", ""), group.get("purpose", "")] +
                    [f["path"] for f in group.get("files", [])]).lower()
    for item in group.get("files", []):
        if item["sha256"] in hashes:
            return f"{item['path']} is the superseded file {hashes[item['sha256']]}"
    version = _version(group.get("version", ""))
    for rule in deny.get("rules", []):
        reason = rule.get("reason", "")
        if "component" in rule and rule["component"] != group.get("component"):
            continue
        if "max_version" in rule and version is not None and version <= _version(rule["max_version"]):
            return f"{group['component']} {group['version']} <= {rule['max_version']}: {reason}"
        if group.get("version") in rule.get("versions", []):
            return f"{group['component']} {group['version']}: {reason}"
        tags = rule.get("tags", []) + ([rule["tag"]] if "tag" in rule else [])
        for tag in tags:
            if tag.lower() in text:
                return f"tag {tag}: {reason}"
        prefix = rule.get("sha256_prefix")
        if prefix and any(f["sha256"].startswith(prefix) for f in group.get("files", [])):
            return f"sha256 {prefix}...: {reason}"
    return None


def check_not_to_be_staged(data: dict) -> None:
    deny = data.get("not_to_be_staged")
    if not deny or not deny.get("rules"):
        raise InstallerError("manifest has no not_to_be_staged list")
    for entry in deny.get("files", []):
        if not re.fullmatch(r"[0-9a-f]{64}", entry.get("sha256", "")):
            raise InstallerError(f"not_to_be_staged: bad sha256 {entry}")
    for name, group in data["groups"].items():
        reason = denied_reason(group, data)
        if reason:
            raise InstallerError(f"group {name} is on the not_to_be_staged list: {reason}")


def default_artifact_root() -> Path:
    """The main checkout that owns this worktree (where .local/ and dist/ live)."""
    try:
        common = subprocess.run(
            ["git", "-C", str(REPO), "rev-parse", "--path-format=absolute", "--git-common-dir"],
            check=True, capture_output=True, text=True).stdout.strip()
        return Path(common).parent
    except (OSError, subprocess.CalledProcessError):
        return REPO


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


GIT_CACHE = Path(tempfile.gettempdir()) / "j313-installer-git"


def resolve(item: dict, artifact_root: Path) -> Path:
    """Local path of a manifest item; a 'git' item is materialised read-only from <ref>:<path>."""
    if item["root"] == "git":
        dest = GIT_CACHE / item["ref"][:12] / item["path"]
        if not dest.is_file():
            try:
                blob = subprocess.run(["git", "-C", str(REPO), "show", f"{item['ref']}:{item['path']}"],
                                      check=True, capture_output=True).stdout
            except (OSError, subprocess.CalledProcessError):
                return dest
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(blob)
        return dest
    base = artifact_root if item["root"] == "artifacts" else REPO
    return base / item["path"]


# ----------------------------------------------------------------------- line package registries
#
# A driver line records every built package in drivers/<line>/windows/PACKAGES.json (version, commit,
# source_hash, signed .sys SHA-256, artifact directory). Two schemas exist today:
#   audio:  {"packages": {"<version>": {"commit", "source_hash", "sys_sha256", "handoff", ...}}}
#   webcam: {"schema": .., "packages": [{"version", "commit", "source_hash", "sys_sha256", "artifact", "status"}]}
# A manifest group with "registry": {"ref", "path", "version", "checkout"} is resolved through that
# registry, read read-only from the git object <ref>:<path>: the artifact directory comes from the
# record, and the record's sys_sha256 must equal the group's pinned .sys hash.

def normalize_registry(data: dict) -> dict[str, dict]:
    packages = data.get("packages")
    if isinstance(packages, dict):
        return {str(v): dict(r, version=str(v)) for v, r in packages.items()}
    if isinstance(packages, list):
        return {str(r["version"]): dict(r) for r in packages if "version" in r}
    raise InstallerError("registry has no 'packages' dict or list")


def registry_record(group: dict) -> dict:
    reg = group["registry"]
    try:
        blob = subprocess.run(["git", "-C", str(REPO), "show", f"{reg['ref']}:{reg['path']}"],
                              check=True, capture_output=True).stdout
    except (OSError, subprocess.CalledProcessError) as exc:
        raise InstallerError(f"registry {reg['ref'][:12]}:{reg['path']} not readable") from exc
    records = normalize_registry(json.loads(blob))
    record = records.get(reg["version"])
    if record is None:
        raise InstallerError(f"registry {reg['path']} has no version {reg['version']}")
    directory = record.get("handoff") or record.get("artifact")
    if not directory or not re.fullmatch(r"[0-9a-f]{64}", record.get("sys_sha256", "")):
        raise InstallerError(f"registry record {reg['version']} lacks an artifact directory or sys_sha256")
    return dict(record, directory=directory)


def check_registry_group(name: str, group: dict) -> dict:
    record = registry_record(group)
    sys_pins = [f["sha256"] for f in group["files"] if f["path"].lower().endswith(".sys")]
    if sys_pins != [record["sys_sha256"]]:
        raise InstallerError(f"group {name}: pinned .sys {sys_pins} != registry sys_sha256 {record['sys_sha256']}")
    if group["registry"].get("source_hash") and group["registry"]["source_hash"] != record.get("source_hash"):
        raise InstallerError(f"group {name}: source_hash differs from the registry record")
    return record


def check_sha256sums(name: str, group: dict, artifact_root: Path) -> None:
    """A group pinned from its package's own SHA256SUMS: that file must still hash as recorded,
    and every pinned file must carry exactly the hash the SHA256SUMS lists for its name."""
    spec = group["sha256sums"]
    path = artifact_root / spec["path"]
    if not path.is_file() or sha256_file(path) != spec["sha256"]:
        raise InstallerError(f"group {name}: {spec['path']} is missing or no longer hashes as recorded")
    listed = {}
    for line in path.read_text().splitlines():
        if line.strip():
            digest, fname = line.split(None, 1)
            listed[fname.strip().lstrip("*")] = digest.lower()
    for item in group["files"]:
        fname = Path(item["path"]).name
        if Path(item["path"]).parent == Path(spec["path"]).parent and listed.get(fname) != item["sha256"]:
            raise InstallerError(f"group {name}: {fname} pin differs from {spec['path']}")


def verify_groups(manifest: dict, artifact_root: Path, groups: list[str]) -> list[FileCheck]:
    checks = []
    for name in groups:
        group = manifest["groups"][name]
        if group.get("sha256sums"):
            check_sha256sums(name, group, artifact_root)
        base = None
        if group.get("registry"):
            record = check_registry_group(name, group)
            base = artifact_root / group["registry"].get("checkout", "") / record["directory"]
        for item in group["files"]:
            path = base / item["path"] if item["root"] == "registry" else resolve(item, artifact_root)
            actual = sha256_file(path) if path.is_file() else None
            checks.append(FileCheck(name, path, item["sha256"], actual))
    return checks


def require_groups(manifest: dict, artifact_root: Path, groups: list[str]) -> list[FileCheck]:
    for name in groups:
        group = manifest["groups"][name]
        if group["status"] != "available":
            raise InstallerError(f"artifact group '{name}' is missing: {group['blocker']}")
    checks = verify_groups(manifest, artifact_root, groups)
    bad = [c for c in checks if not c.ok]
    if bad:
        lines = [f"  {c.group}: {c.path} expected {c.expected} got {c.actual or 'MISSING FILE'}" for c in bad]
        raise InstallerError("artifact verification failed:\n" + "\n".join(lines))
    return checks


# --------------------------------------------------------------------------- execution

@dataclass
class Executor:
    """Runs read-only queries always; destructive actions only when execute=True."""

    execute: bool = False
    out: list[str] = field(default_factory=list)
    performed: list[list[str]] = field(default_factory=list)

    def say(self, text: str = "") -> None:
        self.out.append(text)
        print(text)

    def query(self, argv: list[str]) -> str:
        return subprocess.run(argv, check=True, capture_output=True, text=True).stdout

    def query_bytes(self, argv: list[str]) -> bytes:
        return subprocess.run(argv, check=True, capture_output=True).stdout

    def action(self, argv: list[str], why: str, shown: str | None = None) -> None:
        text = shown or " ".join(shlex.quote(a) for a in argv)
        if not self.execute:
            self.say(f"  [dry-run] {text}    # {why}")
            return
        self.say(f"  [execute] {text}    # {why}")
        subprocess.run(argv, check=True)
        self.performed.append(argv)

    def write_file(self, path: Path, data: bytes, why: str) -> None:
        if not self.execute:
            self.say(f"  [dry-run] write {path} ({len(data)} bytes)    # {why}")
            return
        self.say(f"  [execute] write {path} ({len(data)} bytes)    # {why}")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        self.performed.append(["write", str(path)])

    def copy_file(self, source: Path, dest: Path, expected: str, why: str) -> None:
        if not self.execute:
            self.say(f"  [dry-run] copy {source} -> {dest} (sha256 {expected[:16]}...)    # {why}")
            return
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
        if sha256_file(dest) != expected:
            raise InstallerError(f"copy verification failed: {dest}")
        self.say(f"  [execute] copied {dest} (sha256 verified)")
        self.performed.append(["copy", str(source), str(dest)])


PHASES = [
    ("A", "dev Mac", "python3 j313_installer.py --execute bundle --out DIR", "verified payload + j313-install.sh"),
    ("0", "J313 macOS", "sh bootstrap.sh --language L --usb diskN", "fetch + verify the bundle, then the phases below"),
    ("B", "J313 macOS, user", "official Asahi installer", "'UEFI environment only'; leave the Windows extent unpartitioned"),
    ("C", "J313 1TR, user", "Finish Installation", "boot policy + m1n1 stage 1 (Apple security, cannot be scripted)"),
    ("D", "J313 macOS", "sh j313-install.sh preflight", "J313 identity, Asahi stub + ESP, free extent after the ESP"),
    ("E", "J313 macOS", "sh j313-install.sh stage-esp", "back up and replace <ESP>/m1n1/boot.bin"),
    ("F", "J313 macOS", "sh j313-install.sh partition", "WINESP (FAT32 512 MiB) + WINDOWS (ExFAT placeholder)"),
    ("W", "J313 macOS", "sh j313-install.sh windows-iso", "Windows 11 Arm64 ISO from Microsoft, hash-checked"),
    ("G", "J313 macOS", "sh j313-install.sh media", "erase USB; ISO + payload + autounattend.xml + deploy.cfg"),
    ("H", "J313 WinPE, unattended", "deploy.cmd", "format marked volumes; DISM apply; bcdboot; testsigning; power off"),
    ("I", "J313 Windows first boot", "SetupComplete", "AppleInput (0/1/1); AppleAns 0.4.8.9 (BounceEnable=1); GPU + backlight copied only"),
    ("J", "J313 (blocked)", "working-profile boot.bin + working-profile.ps1",
     "BLOCKED: no standalone working-profile boot.bin exists (native ANS + GPU)"),
]


def cmd_plan(args, manifest, ex: Executor) -> int:
    ex.say(f"J313 Windows installer -- plan ({'EXECUTE' if args.execute else 'dry run'})")
    ex.say(f"manifest: {MANIFEST_PATH.relative_to(REPO)}  artifact root: {args.artifact_root}")
    ex.say("")
    ex.say("Artifacts:")
    failures = 0
    for name, group in manifest["groups"].items():
        ex.say(f"- {name}: {group['status'].upper()} -- {group['purpose']}")
        ex.say(f"    provenance: {group['provenance']}")
        ex.say(f"    hardware:   {group['hardware_validation']}")
        if group["status"] == "missing":
            ex.say(f"    BLOCKER:    {group['blocker']}")
        for check in verify_groups(manifest, args.artifact_root, [name]):
            state = "OK      " if check.ok else ("MISSING " if check.actual is None else "MISMATCH")
            failures += 0 if check.ok else 1
            ex.say(f"    {state} {check.expected[:16]}  {check.path}")
    ex.say("")
    ex.say("Phases:")
    for key, where, what, detail in PHASES:
        ex.say(f"  {key}. [{where}] {what}: {detail}")
    ex.say("")
    ex.say(f"artifact verification: {'PASS' if not failures else f'{failures} FAILURE(S)'}")
    return 0 if not failures else 1


# Default-on groups; load_manifest guarantees that each is validated (test: test_bundle_groups_are_the_default_on_set)
BUNDLE_GROUPS = ["boot_install_vehicle", "driver_appleans", "driver_appleagx", "driver_appleinput",
                 "driver_applekbdbacklight", "driver_applebcmwlan", "driver_applebcmbt", "driver_applesmc"]
BUNDLE_LAYOUT = {
    "boot_install_vehicle": "boot/install-vehicle",
    "driver_appleans": "drivers/AppleAns",
    "driver_appleagx": "drivers/AppleAgx",
    "driver_appleinput": "drivers/AppleInput",
    "driver_applekbdbacklight": "drivers/AppleKbdBacklight",
    "driver_applebcmwlan": "drivers/AppleBcmWlan",
    "driver_applebcmbt": "drivers/AppleBcmBt",
    "driver_applesmc": "drivers/AppleSmc",
    "boot_working_profile": "boot/working-profile",
}
PAYLOAD_SCRIPTS = [
    (HERE / "winpe" / "deploy.cmd", "deploy.cmd"),
    (HERE / "firstboot" / "SetupComplete.cmd", "firstboot/SetupComplete.cmd"),
    (HERE / "firstboot" / "firstboot.ps1", "firstboot/firstboot.ps1"),
    (HERE / "firstboot" / "working-profile.ps1", "firstboot/working-profile.ps1"),
    (HERE / "winpe" / "autounattend.xml", "autounattend.xml"),
    (HERE / "j313-install.sh", "j313-install.sh"),
    (HERE / "bootstrap.sh", "bootstrap.sh"),
]


def catalog_signer_der(ex: Executor, catalog: Path) -> bytes:
    pem = ex.query(["openssl", "pkcs7", "-inform", "DER", "-in", str(catalog), "-print_certs"])
    blocks = re.findall(r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", pem, re.S)
    if len(blocks) != 1:
        raise InstallerError(f"{catalog}: expected one embedded certificate, found {len(blocks)}")
    proc = subprocess.run(["openssl", "x509", "-outform", "DER"], input=blocks[0].encode(),
                          check=True, capture_output=True)
    return proc.stdout


def cmd_bundle(args, manifest, ex: Executor) -> int:
    ex.say("Phase A: bundle (writes only into a new directory; no disk, partition or boot change)")
    groups = BUNDLE_GROUPS + (["boot_working_profile"]
                              if manifest["groups"]["boot_working_profile"]["status"] == "available" else [])
    ex.say("  working-profile image: " + ("included" if len(groups) > len(BUNDLE_GROUPS)
                                           else "not available (" + manifest["groups"]["boot_working_profile"]["status"] + ")"))
    for name in args.include or []:
        group = manifest["groups"].get(name)
        if group is None or name in groups or not name.startswith("driver_"):
            raise InstallerError(f"--include takes an optional driver group, not '{name}'")
        ex.say(f"  optional (not installed by any script, {group['validation']['state']}): {name}")
        groups.append(name)
    checks = require_groups(manifest, args.artifact_root, groups)
    ex.say(f"  verified {len(checks)} artifact files")
    out = args.out.resolve()
    if out.exists() and any(out.iterdir()):
        raise InstallerError(f"bundle directory {out} exists and is not empty")
    payload = {"schema": 1, "files": {}}
    for check in checks:
        layout = BUNDLE_LAYOUT.get(check.group) or "drivers/optional/" + check.group.removeprefix("driver_")
        rel = f"{layout}/{check.path.name}"
        ex.copy_file(check.path, out / rel, check.expected, f"{check.group}")
        payload["files"][rel] = check.expected
    for source, rel in PAYLOAD_SCRIPTS:
        digest = sha256_file(source)
        ex.copy_file(source, out / rel, digest, "installer payload script")
        payload["files"][rel] = digest
    ans = manifest["groups"]["driver_appleans"]
    cat = next(c.path for c in checks if c.path.name == ans["signer_from_catalog"])
    der = catalog_signer_der(ex, cat)
    thumb = hashlib.sha1(der).hexdigest().upper()
    if thumb != ans["signer_sha1"]:
        raise InstallerError(f"AppleAns catalog signer {thumb} != pinned {ans['signer_sha1']}")
    ex.say(f"  AppleAns signer extracted from {cat.name}: SHA-1 {thumb} (matches pin)")
    ex.write_file(out / "drivers/AppleAns/AppleAnsSigner.cer", der, "public signer certificate for install-appleans.ps1")
    payload["files"]["drivers/AppleAns/AppleAnsSigner.cer"] = hashlib.sha256(der).hexdigest()
    payload["manifest_sha256"] = sha256_file(MANIFEST_PATH)
    payload["source_commit"] = git_head()
    body = json.dumps(payload, indent=1, sort_keys=True).encode() + b"\n"
    ex.write_file(out / "payload-manifest.json", body, "hash list consumed by firstboot.ps1")
    payload["files"]["payload-manifest.json"] = hashlib.sha256(body).hexdigest()
    release = (f"source commit: {payload['source_commit']}\n"
               f"artifacts.json sha256: {payload['manifest_sha256']}\n"
               + "".join(f"{name}: {g['provenance']}\n" for name, g in manifest["groups"].items()
                         if name in BUNDLE_GROUPS)).encode()
    ex.write_file(out / "release.txt", release, "human-readable provenance shown by 'j313-install.sh plan'")
    payload["files"]["release.txt"] = hashlib.sha256(release).hexdigest()
    sums = "".join(f"{h}  {p}\n" for p, h in sorted(payload["files"].items())).encode()
    ex.write_file(out / "SHA256SUMS", sums, "shasum -a 256 -c compatible list")
    return 0


def git_head() -> str:
    try:
        return subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"], check=True,
                              capture_output=True, text=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--artifact-root", type=Path, default=None,
                        help="checkout holding dist/ and .local/ (default: main checkout of this worktree)")
    parser.add_argument("--execute", action="store_true", help="perform the step (default: dry run)")
    sub = parser.add_subparsers(dest="command")
    sub.add_parser("plan")
    bundle = sub.add_parser("bundle")
    bundle.add_argument("--out", type=Path, required=True)
    bundle.add_argument("--include", action="append", metavar="GROUP",
                        help="also carry a default-off driver group under drivers/optional/ (never installed by the scripts)")
    return parser


COMMANDS = {"plan": cmd_plan, "bundle": cmd_bundle}


def main(argv: list[str] | None = None, executor: Executor | None = None) -> int:
    args = build_parser().parse_args(argv)
    args.command = args.command or "plan"
    args.artifact_root = (args.artifact_root or default_artifact_root()).resolve()
    ex = executor or Executor()
    ex.execute = bool(args.execute)
    try:
        manifest = load_manifest()
        return COMMANDS[args.command](args, manifest, ex)
    except InstallerError as exc:
        ex.say(f"REFUSED: {exc}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
