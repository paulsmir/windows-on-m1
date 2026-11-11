#!/usr/bin/env python3
"""Install Windows on a J313 (MacBook Air M1) from macOS, with this project's drivers.

Every command is a dry run unless --execute is given.  A destructive command also
needs --confirm with the exact token it prints (for example PARTITION-disk0).
Every artifact is SHA-256 verified against tools/installer/artifacts.json before
use.  Commands that touch the internal disk refuse to run on anything but a J313.

Phases (docs/installer/DESIGN.md):
  plan        print the manifest, the verification result and every phase (read-only)
  bundle      copy the verified payload into a new directory (dev Mac, no disk writes)
  preflight   J313 identity + internal GPT layout after the Asahi UEFI-only install
  stage-esp   replace <Asahi ESP>/m1n1/boot.bin (backup kept) via scripts/install-esp.sh
  partition   create WINESP (FAT32) + WINDOWS (ExFAT placeholder) in the free extent
  media       erase a USB stick, copy the Windows ARM64 ISO + payload + autounattend
  uninstall   print the rollback commands (never executes)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import shlex
import shutil
import struct
import subprocess
import sys
import time
import uuid
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import windows_media as wm  # noqa: E402
REPO = HERE.parent.parent
MANIFEST_PATH = HERE / "artifacts.json"

GIB = 1024 ** 3
MIB = 1024 ** 2
WINESP_BYTES = 512 * MIB
MIN_WINDOWS_GIB = 64
GPT_TAIL_RESERVE = 1 * MIB
USB_LABEL = "J313WININST"
TARGET_LABEL = "WINDOWS"
ESP_LABEL = "WINESP"
MARKER_NAME = "J313-TARGET.txt"
STATE_DIR = Path.home() / "Library" / "Application Support" / "j313-windows-installer"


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
        if group["status"] not in ("available", "missing"):
            raise InstallerError(f"group {name}: bad status {group['status']}")
        if group["status"] == "missing" and (group["files"] or not group.get("blocker")):
            raise InstallerError(f"group {name}: a missing group lists no files and names its blocker")
        for item in group["files"]:
            if not re.fullmatch(r"[0-9a-f]{64}", item["sha256"]):
                raise InstallerError(f"group {name}: bad sha256 for {item['path']}")
            if item["root"] not in ("artifacts", "repo"):
                raise InstallerError(f"group {name}: bad root for {item['path']}")
    return data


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


def resolve(item: dict, artifact_root: Path) -> Path:
    base = artifact_root if item["root"] == "artifacts" else REPO
    return base / item["path"]


def verify_groups(manifest: dict, artifact_root: Path, groups: list[str]) -> list[FileCheck]:
    checks = []
    for name in groups:
        for item in manifest["groups"][name]["files"]:
            path = resolve(item, artifact_root)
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


def require_confirmation(args: argparse.Namespace, token: str, ex: Executor) -> None:
    if not args.execute:
        ex.say(f"  (dry run: nothing written; to perform this step add: --execute --confirm {token})")
        return
    if args.confirm != token:
        raise InstallerError(f"refusing to write: this step needs --confirm {token}")


# --------------------------------------------------------------------------- host facts

def host_identity(ex: Executor) -> tuple[str, str]:
    model = ex.query(["sysctl", "-n", "hw.model"]).strip()
    ioreg = ex.query(["ioreg", "-d2", "-c", "IOPlatformExpertDevice"])
    match = re.search(r'"target-type"\s*=\s*<"([^"]+)">', ioreg)
    return model, match.group(1) if match else ""


def require_j313(manifest: dict, ex: Executor) -> None:
    model, target = host_identity(ex)
    want = manifest["platform"]
    if model != want["hw_model"] or target != want["target_type"]:
        raise InstallerError(
            f"this Mac is {model} / {target or 'unknown target'}; this step runs only on a "
            f"{want['hw_model']} / {want['target_type']} (MacBook Air M1, 2020)")
    ex.say(f"  host: {model} / {target} (J313 confirmed)")


@dataclass
class Partition:
    ident: str
    content: str
    name: str
    offset: int
    size: int


@dataclass
class Layout:
    disk: str
    size: int
    block: int
    partitions: list[Partition]

    def free_extents(self, minimum: int = GIB) -> list[tuple[int, int, str]]:
        """(offset, size, identifier of the partition just before) for each gap."""
        gaps = []
        ordered = sorted(self.partitions, key=lambda p: p.offset)
        cursor, before = 0, ""
        for part in ordered:
            if part.offset - cursor >= minimum and before:
                gaps.append((cursor, part.offset - cursor, before))
            cursor, before = max(cursor, part.offset + part.size), part.ident
        tail = self.size - GPT_TAIL_RESERVE - cursor
        if tail >= minimum and before:
            gaps.append((cursor, tail, before))
        return gaps


def plist_query(ex: Executor, argv: list[str]) -> dict:
    return plistlib.loads(ex.query_bytes(argv))


def read_layout(ex: Executor, disk: str) -> Layout:
    top = plist_query(ex, ["diskutil", "info", "-plist", disk])
    listing = plist_query(ex, ["diskutil", "list", "-plist", disk])
    entry = listing["AllDisksAndPartitions"][0]
    parts = []
    for item in entry.get("Partitions", []):
        info = plist_query(ex, ["diskutil", "info", "-plist", item["DeviceIdentifier"]])
        parts.append(Partition(item["DeviceIdentifier"], info.get("Content", ""),
                               info.get("VolumeName", ""),
                               int(info["PartitionMapPartitionOffset"]), int(info["Size"])))
    return Layout(disk, int(top["Size"]), int(top.get("DeviceBlockSize", 4096)), parts)


@dataclass
class Plan:
    asahi_esp: Partition
    stub: Partition
    free_offset: int
    free_size: int


def analyse_layout(layout: Layout) -> Plan:
    """Find the Asahi UEFI-only stub + ESP and the free extent right after the ESP."""
    ordered = sorted(layout.partitions, key=lambda p: p.offset)
    labels = {p.name.upper() for p in ordered}
    if TARGET_LABEL in labels or ESP_LABEL in labels:
        raise InstallerError("a WINDOWS or WINESP volume already exists; refusing to partition twice "
                             "(re-deploy via the WinPE media instead)")
    esps = [p for p in ordered if p.content == "EFI" and p.name.upper().startswith("EFI - ")]
    if len(esps) != 1:
        raise InstallerError(f"expected exactly one Asahi ESP named 'EFI - <name>', found {len(esps)}; "
                             "run the official Asahi installer (UEFI environment only) and finish it in 1TR first")
    esp = esps[0]
    index = ordered.index(esp)
    if index == 0 or ordered[index - 1].content != "Apple_APFS":
        raise InstallerError("the Asahi ESP is not preceded by its APFS stub container")
    stub = ordered[index - 1]
    containers = [p for p in ordered if p.content == "Apple_APFS"]
    if stub is max(containers, key=lambda p: p.size):
        raise InstallerError("the APFS partition before the ESP is the largest container (macOS); layout not understood")
    gaps = [g for g in layout.free_extents() if g[2] == esp.ident]
    if not gaps:
        raise InstallerError("no free extent directly after the Asahi ESP; leave Windows space unpartitioned "
                             "in the Asahi installer (do not resize APFS with Disk Utility)")
    offset, size, _ = gaps[0]
    return Plan(esp, stub, offset, size)


# --------------------------------------------------------------------------- WIM metadata

WIM_MAGIC = b"MSWIM\x00\x00\x00"


def wim_editions(path: Path) -> list[tuple[int, str]]:
    """(index, name) of each image in a WIM/ESD, read from its uncompressed XML resource."""
    with path.open("rb") as stream:
        header = stream.read(208)
        if len(header) < 208 or header[:8] != WIM_MAGIC:
            raise InstallerError(f"{path} is not a WIM/ESD file")
        # header: ... +0x48 XML resource header (size7|flags1, offset8, original8)
        packed, xml_offset, xml_size = struct.unpack_from("<QQQ", header, 0x48)
        stored = packed & 0x00FFFFFFFFFFFFFF
        if not stored or stored > 64 * MIB:
            raise InstallerError(f"{path}: implausible XML resource size {stored}")
        stream.seek(xml_offset)
        raw = stream.read(stored)
    text = raw.decode("utf-16-le", errors="replace").lstrip("﻿")
    result = []
    for match in re.finditer(r'<IMAGE INDEX="(\d+)">(.*?)</IMAGE>', text, re.S):
        name = re.search(r"<NAME>(.*?)</NAME>", match.group(2), re.S)
        result.append((int(match.group(1)), name.group(1).strip() if name else ""))
    if not result:
        raise InstallerError(f"{path}: no IMAGE entries in the XML resource")
    return result


# --------------------------------------------------------------------------- commands

PHASES = [
    ("A", "dev Mac", "bundle", "verify every artifact and copy the payload into a new directory"),
    ("B", "J313 macOS, user", "manual", "official Asahi installer: resize macOS APFS, 'UEFI environment only', "
                                         "leave the Windows extent unpartitioned (documentation/INSTALL.md section 1)"),
    ("C", "J313 1TR, user", "manual", "Finish Installation in paired 1TR: boot policy + m1n1 stage 1 (Apple security, cannot be scripted)"),
    ("D", "J313 macOS", "preflight", "J313 identity, Asahi stub + ESP, free extent after the ESP"),
    ("E", "J313 macOS", "stage-esp --profile install-vehicle", "back up and replace <ESP>/m1n1/boot.bin"),
    ("F", "J313 macOS", "partition", "create WINESP (FAT32 512 MiB) + WINDOWS (ExFAT placeholder) in the free extent"),
    ("G", "any Mac", "media", "erase USB, copy ISO + payload + autounattend.xml + deploy.cfg"),
    ("H", "J313 WinPE, unattended", "deploy.cmd", "format WINDOWS->NTFS, WINESP->FAT32 by marker; DISM apply; "
                                                    "bcdboot; BOOTAA64 fallback; testsigning; SetupComplete; shutdown"),
    ("I", "J313 Windows first boot", "SetupComplete", "certs; AppleInput; AppleAns (install-appleans.ps1); AppleAgx staged"),
    ("J", "J313 (blocked)", "stage-esp --profile working + arm-gpu-once.ps1",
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


BUNDLE_GROUPS = ["boot_install_vehicle", "driver_appleans", "driver_appleagx", "driver_appleinput"]
BUNDLE_LAYOUT = {
    "boot_install_vehicle": "boot/install-vehicle",
    "driver_appleans": "drivers/AppleAns",
    "driver_appleagx": "drivers/AppleAgx",
    "driver_appleinput": "drivers/AppleInput",
}
PAYLOAD_SCRIPTS = [
    (HERE / "winpe" / "deploy.cmd", "deploy.cmd"),
    (HERE / "firstboot" / "SetupComplete.cmd", "firstboot/SetupComplete.cmd"),
    (HERE / "firstboot" / "firstboot.ps1", "firstboot/firstboot.ps1"),
    (HERE / "firstboot" / "arm-gpu-once.ps1", "firstboot/arm-gpu-once.ps1"),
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
    checks = require_groups(manifest, args.artifact_root, BUNDLE_GROUPS)
    ex.say(f"  verified {len(checks)} artifact files")
    out = args.out.resolve()
    if out.exists() and any(out.iterdir()):
        raise InstallerError(f"bundle directory {out} exists and is not empty")
    payload = {"schema": 1, "files": {}}
    for check in checks:
        rel = f"{BUNDLE_LAYOUT[check.group]}/{check.path.name}"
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
    sums = "".join(f"{h}  {p}\n" for p, h in sorted(payload["files"].items())).encode()
    ex.write_file(out / "SHA256SUMS", sums, "shasum -a 256 -c compatible list")
    return 0


def git_head() -> str:
    try:
        return subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"], check=True,
                              capture_output=True, text=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def cmd_preflight(args, manifest, ex: Executor) -> Plan:
    ex.say("Phase D: preflight (read-only)")
    require_j313(manifest, ex)
    layout = read_layout(ex, args.disk)
    for part in sorted(layout.partitions, key=lambda p: p.offset):
        ex.say(f"  {part.ident:10} {part.content:22} {part.size / GIB:8.2f} GiB @ {part.offset / GIB:8.2f} GiB  {part.name}")
    plan = analyse_layout(layout)
    ex.say(f"  Asahi stub {plan.stub.ident}, Asahi ESP {plan.asahi_esp.ident} ('{plan.asahi_esp.name}')")
    ex.say(f"  free extent after the ESP: {plan.free_size / GIB:.2f} GiB")
    if plan.free_size < WINESP_BYTES + MIN_WINDOWS_GIB * GIB:
        raise InstallerError(f"free extent {plan.free_size / GIB:.1f} GiB is below WINESP + {MIN_WINDOWS_GIB} GiB")
    ex.say("  preflight PASS")
    return plan


def cmd_stage_esp(args, manifest, ex: Executor) -> int:
    ex.say(f"Phase E/J: stage-esp --profile {args.profile}")
    if args.profile == "working":
        group = manifest["groups"]["boot_working_profile"]
        raise InstallerError("the working-profile boot.bin does not exist: " + group["blocker"])
    if args.bundle:
        image = args.bundle / BUNDLE_LAYOUT["boot_install_vehicle"] / "boot.bin"
        for item in manifest["groups"]["boot_install_vehicle"]["files"]:
            local = image.parent / Path(item["path"]).name
            if not local.is_file() or sha256_file(local) != item["sha256"]:
                raise InstallerError(f"bundle file {local} is missing or does not match its pin")
    else:
        checks = require_groups(manifest, args.artifact_root, ["boot_install_vehicle"])
        image = next(c.path for c in checks if c.path.name == "boot.bin")
    require_j313(manifest, ex)
    if not re.fullmatch(r"disk\d+s\d+", args.esp):
        raise InstallerError("--esp must look like diskXsY")
    verdict = ex.query([sys.executable, str(REPO / "tools" / "artifact_manifest.py"), "verify",
                        str(image.parent / "MANIFEST.json"), "--profile", "release"]).strip()
    ex.say(f"  artifact_manifest.py: {verdict}")
    token = f"WRITE-ESP-{args.esp}"
    require_confirmation(args, token, ex)
    ex.action(["sudo", str(REPO / "scripts" / "install-esp.sh"), "inspect", "--disk", args.esp],
              "must show the stock Asahi m1n1/boot.bin before anything is replaced")
    ex.action(["sudo", str(REPO / "scripts" / "install-esp.sh"), "install", "--disk", args.esp,
               "--image", str(image)],
              "backup once to /var/backups/m1n1-windows, atomic replace, SHA-256 verify")
    ex.say(f"  rollback: sudo scripts/install-esp.sh restore --disk {args.esp}")
    return 0


def cmd_partition(args, manifest, ex: Executor) -> int:
    plan = cmd_preflight(args, manifest, ex)
    ex.say("Phase F: partition (only inside the free extent after the Asahi ESP)")
    available = plan.free_size - WINESP_BYTES
    windows = args.windows_gib * GIB if args.windows_gib else available
    if windows < MIN_WINDOWS_GIB * GIB or windows > available:
        raise InstallerError(f"Windows size {windows / GIB:.1f} GiB outside {MIN_WINDOWS_GIB}..{available / GIB:.1f} GiB")
    install_id = args.install_id or uuid.uuid4().hex[:12].upper()
    token = f"PARTITION-{args.disk}"
    require_confirmation(args, token, ex)
    ex.action(["diskutil", "addPartition", plan.asahi_esp.ident, "MS-DOS FAT32", ESP_LABEL, f"{WINESP_BYTES // MIB}M"],
              "Windows ESP placeholder; deploy.cmd reformats it FAT32 and runs bcdboot")
    anchor = "<identifier of the new WINESP partition, re-read from diskutil>"
    if args.execute:
        anchor = next(p.ident for p in read_layout(ex, args.disk).partitions if p.name.upper() == ESP_LABEL)
    ex.action(["diskutil", "addPartition", anchor, "ExFAT", TARGET_LABEL, f"{windows // MIB}M"],
              "Windows target placeholder; deploy.cmd reformats it NTFS")
    marker = f"J313 Windows target\r\nINSTALL_ID={install_id}\r\n".encode()
    for label in (ESP_LABEL, TARGET_LABEL):
        ex.write_file(Path("/Volumes") / label / MARKER_NAME, marker,
                      "deploy.cmd formats a volume only when this marker matches deploy.cfg")
    receipt = {"install_id": install_id, "disk": args.disk, "asahi_esp": plan.asahi_esp.ident,
               "windows_bytes": windows, "winesp_bytes": WINESP_BYTES}
    ex.write_file(STATE_DIR / "receipt.json", json.dumps(receipt, indent=1).encode(), "install receipt for media/uninstall")
    ex.say(f"  INSTALL_ID={install_id} (pass to: media --install-id {install_id})")
    args.install_id = install_id
    return 0


def disk_is_safe_usb(info: dict) -> bool:
    return (not info.get("Internal", True)) and (info.get("Removable") or info.get("Ejectable")
                                                 or info.get("RemovableMedia")) and info.get("WholeDisk", True)


def cmd_media(args, manifest, ex: Executor) -> int:
    ex.say("Phase G: media (erases one external USB disk; the internal disk is never touched)")
    checks_ok = args.bundle is not None
    if not checks_ok:
        raise InstallerError("--bundle <dir from the bundle phase> is required")
    sums = args.bundle / "SHA256SUMS"
    if not sums.is_file():
        raise InstallerError(f"{sums} not found; run the bundle phase first")
    for line in sums.read_text().splitlines():
        digest, rel = line.split("  ", 1)
        if sha256_file(args.bundle / rel) != digest:
            raise InstallerError(f"bundle file changed since bundling: {rel}")
    ex.say(f"  bundle verified ({len(sums.read_text().splitlines())} files)")
    if not re.fullmatch(r"disk\d+", args.usb):
        raise InstallerError("--usb must be a whole disk identifier like disk4")
    info = plist_query(ex, ["diskutil", "info", "-plist", args.usb])
    if not disk_is_safe_usb(info):
        raise InstallerError(f"{args.usb} is internal or not removable; refusing to erase it")
    if info.get("Size", 0) > 512 * GIB:
        raise InstallerError(f"{args.usb} is larger than 512 GiB; refusing (not a typical installer stick)")
    ex.say(f"  target USB {args.usb}: {info.get('MediaName', '?')} {info.get('Size', 0) / GIB:.1f} GiB, external/removable")
    if not re.fullmatch(r"[0-9A-F]{12}", args.install_id or ""):
        raise InstallerError("--install-id (12 hex digits printed by the partition phase) is required")
    index = args.edition_index
    if args.wim:
        editions = wim_editions(args.wim)
        for number, name in editions:
            ex.say(f"    image {number}: {name}")
        if args.edition:
            found = [n for n, name in editions if name == args.edition]
            if len(found) != 1:
                raise InstallerError(f"edition '{args.edition}' not found exactly once")
            index = found[0]
    if not index and not args.edition:
        raise InstallerError("choose the edition: --edition NAME, or --edition-index N")
    token = f"ERASE-USB-{args.usb}"
    require_confirmation(args, token, ex)
    ex.action(["hdiutil", "attach", "-readonly", "-nobrowse", "-mountpoint", "/Volumes/J313ISO", str(args.iso)],
              "mount the verified Windows 11 ARM64 ISO read-only")
    if not index:
        if args.execute:
            wim = Path("/Volumes/J313ISO/sources/install.wim")
            wim = wim if wim.exists() else wim.with_suffix(".esd")
            found = [n for n, name in wim_editions(wim) if name == args.edition]
            if len(found) != 1:
                ex.action(["hdiutil", "detach", "/Volumes/J313ISO"], "unmount ISO")
                raise InstallerError(f"edition '{args.edition}' not found exactly once in {wim}")
            index = found[0]
        else:
            ex.say(f"  [dry-run] resolve '{args.edition}' to its image index from the ISO's install.wim XML")
            index = "<index of " + args.edition + ">"
    ex.action(["diskutil", "eraseDisk", "ExFAT", USB_LABEL, "GPT", args.usb], "installer USB (exFAT: install.wim > 4 GiB)")
    ex.action(["ditto", "/Volumes/J313ISO/", f"/Volumes/{USB_LABEL}/"], "copy every ISO file (EFI/BOOT/BOOTAA64.EFI, sources/)")
    ex.action(["ditto", str(args.bundle), f"/Volumes/{USB_LABEL}/j313/"], "payload: boot images, drivers, scripts")
    cfg = (f"set INSTALL_ID={args.install_id}\r\nset IMAGE_INDEX={index}\r\n"
           f"set TARGET_LABEL={TARGET_LABEL}\r\nset ESP_LABEL={ESP_LABEL}\r\n").encode()
    ex.write_file(Path(f"/Volumes/{USB_LABEL}/j313/deploy.cfg"), cfg, "parameters for deploy.cmd")
    ex.copy_file(HERE / "winpe" / "autounattend.xml", Path(f"/Volumes/{USB_LABEL}/autounattend.xml"),
                 sha256_file(HERE / "winpe" / "autounattend.xml"), "windowsPE pass runs j313\\deploy.cmd")
    ex.action(["shasum", "-a", "256", "-c", "SHA256SUMS"], "read back the payload on the USB (run in /Volumes/J313WININST/j313)")
    ex.action(["hdiutil", "detach", "/Volumes/J313ISO"], "unmount ISO")
    ex.action(["diskutil", "eject", args.usb], "flush and eject")
    return 0


def cmd_uninstall(args, manifest, ex: Executor) -> int:
    ex.say("Rollback / uninstall plan (printed only; this command never executes anything)")
    steps = [
        "1. Boot macOS (hold power -> Startup Options -> Macintosh HD).",
        "2. Restore the original Asahi stage 2: sudo scripts/install-esp.sh restore --disk <Asahi ESP>",
        "3. Remove Windows: diskutil eraseVolume free none <WINDOWS id>; diskutil eraseVolume free none <WINESP id>",
        "   (identifiers from 'diskutil list'; labels WINDOWS/Windows and WINESP; receipt in "
        f"{STATE_DIR / 'receipt.json'})",
        "4. Remove the Asahi stub and ESP and give the space back to macOS: follow the Asahi uninstall "
        "documentation (diskutil apfs deleteContainer <stub>; diskutil eraseVolume free none <ESP>; "
        "diskutil apfs resizeContainer <macOS container> 0).",
        "5. The boot policy entry disappears with the stub volume; macOS and its Recovery are never modified by this installer.",
    ]
    for line in steps:
        ex.say("  " + line)
    return 0


UA = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Safari/605.1.15"


def fetch(ex: Executor, url: str, referer: str | None = None) -> str:
    argv = ["curl", "-fsS", "--proto", "=https", "--max-time", "120", "-A", UA]
    if referer:
        argv += ["-e", referer]
    return ex.query(argv + [url])


def api_link(ex: Executor, label: str) -> tuple[str, str, str]:
    """(signed ISO link, expiry, product) from the official page's own requests; no download."""
    page_en = wm.PAGE.format(locale="en-us")
    cfg = wm.discover(fetch(ex, page_en))
    cfg.update(wm.discover_script(fetch(ex, cfg["script"], page_en)))
    session = str(uuid.uuid4())
    fetch(ex, wm.fingerprint_url(cfg, session), page_en)
    sku, product = wm.sku_for(json.loads(fetch(ex, wm.sku_url(cfg, session), page_en)), label)
    ex.say(f"  Microsoft SKU {sku}: {product} ({label})")
    uri, expires = wm.download_option(json.loads(fetch(ex, wm.links_url(cfg, session, sku), page_en)))
    return uri, expires, product


def api_download(args, ex: Executor, label: str) -> Path:
    """Scripted path: the official page's own requests, then a resumable curl of the ISO."""
    uri, expires, _ = api_link(ex, label)
    dest = args.downloads / wm.iso_name(uri)
    ex.say(f"  link valid until {expires or 'unknown'} UTC -> {dest}")
    argv = ["curl", "-fL", "--proto", "=https", "--retry", "3", "-C", "-", "-A", UA, "-o", str(dest), uri]
    shown = " ".join(argv[:-1] + [wm.redact(uri)])
    ex.action(argv, "download the Windows 11 Arm64 ISO from Microsoft (several GB, resumable)", shown=shown)
    return dest


def browser_download(args, ex: Executor, url: str) -> Path:
    started = time.time()
    ex.action(["open", url], "official download page in the user's browser")
    deadline = started + args.timeout_min * 60
    while True:
        partial = [p for p in args.downloads.iterdir() if p.suffix in (".download", ".crdownload", ".part")]
        ready = wm.find_downloaded_iso(args.downloads, started)
        if ready and not partial:
            return ready[-1]
        if time.time() > deadline:
            raise InstallerError("no finished Arm64 ISO appeared in the downloads folder in time")
        time.sleep(10)


def links_probe(args, ex: Executor, label: str) -> int:
    """Checkpoint H10: ask Microsoft for the link exactly as a download would, download nothing.

    Read-only network requests (page, script, session registration, SKU list, link); writes no
    file, so it runs with or without --execute.  The terms are accepted explicitly as for a download.
    """
    ex.say("  links-only probe: no ISO is downloaded and nothing is written")
    if not args.accept_microsoft_terms:
        raise InstallerError("the link request is part of Microsoft's download flow: "
                             "pass --accept-microsoft-terms yourself after reading the terms")
    try:
        expected = wm.hash_for(fetch(ex, wm.PAGE.format(locale="en-us")), label)
        uri, expires, product = api_link(ex, label)
    except (wm.MediaError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        ex.say(f"  H10 FAIL: {exc}")
        ex.say("  the installer would fall back to the browser path")
        return 1
    ex.say(f"  product: {product}")
    ex.say(f"  file: {wm.iso_name(uri)}  link: {wm.redact(uri)}")
    ex.say(f"  valid until: {expires or 'unknown'} UTC")
    ex.say(f"  Microsoft-published SHA-256 ({label} 64-bit): {expected}")
    ex.say("  H10 PASS: Microsoft answered the scripted session with one Arm64 ISO link")
    return 0


def cmd_windows_iso(args, manifest, ex: Executor) -> int:
    ex.say("Phase W: Windows 11 ARM64 ISO from Microsoft (language chosen by the user)")
    try:
        label = wm.resolve_language(args.language)
    except wm.MediaError as exc:
        raise InstallerError(str(exc)) from exc
    url = wm.page_url(label)
    ex.say(f"  language: {label}; method: {args.method}; official page: {url}")
    ex.say(f"  Microsoft states the download is governed by its Terms of Use: {wm.TERMS}")
    ex.say("  Windows itself is licensed by the Microsoft Software License Terms shown in Windows Setup/OOBE.")
    if args.links_only:
        return links_probe(args, ex, label)
    if args.execute and not args.accept_microsoft_terms:
        if not sys.stdin.isatty():
            raise InstallerError("read the terms and pass --accept-microsoft-terms yourself (never set by this script)")
        if input("  Type ACCEPT if you have read and accept Microsoft's Terms of Use: ").strip() != "ACCEPT":
            raise InstallerError("Microsoft's terms were not accepted")
    page_en = wm.PAGE.format(locale="en-us")
    if not args.execute:
        ex.say("  [dry-run] would ask the user to read the terms and type ACCEPT")
        ex.say(f"  [dry-run] curl {page_en}    # published SHA-256 for {label} 64-bit")
        if args.iso:
            pass
        elif args.method == "api":
            ex.say("  [dry-run] read edition id (multi-edition ISO for Arm64), endpoint and download script from the page")
            ex.say("  [dry-run] new session id; register it like the page does (ov-df.microsoft.com/mdt.js)")
            ex.say(f"  [dry-run] getskuinformationbyproductedition -> SKU id for {label}")
            ex.say("  [dry-run] GetProductDownloadLinksBySku -> one https Arm64 .iso link (valid 24 h)")
            ex.say(f"  [dry-run] curl -fL -C - -o {args.downloads}/<Win11_..._Arm64.iso> <signed link>")
            ex.say("  [dry-run] on ErrorSettings.SentinelReject or any API change: fall back to the browser path")
        else:
            ex.say(f"  [dry-run] open {url}; wait up to {args.timeout_min} min for a new *Arm64*.iso in {args.downloads}")
        ex.say("  [dry-run] sha256 of the ISO must equal Microsoft's published value; otherwise refuse")
        return 0
    try:
        expected = wm.hash_for(fetch(ex, page_en), label)
    except wm.MediaError as exc:
        raise InstallerError(f"cannot read Microsoft's hash table: {exc}") from exc
    ex.say(f"  Microsoft-published SHA-256 ({label} 64-bit): {expected}")
    iso = args.iso
    if iso is None and args.method == "api":
        try:
            iso = api_download(args, ex, label)
        except (wm.MediaError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
            ex.say(f"  scripted download failed: {exc}")
            ex.say("  falling back to the official page in the browser")
            iso = None
    if iso is None:
        iso = browser_download(args, ex, url)
    actual = sha256_file(iso).upper()
    if actual != expected:
        raise InstallerError(f"{iso} SHA-256 {actual} != Microsoft's {expected}; refusing to use it")
    ex.say(f"  verified {iso}")
    args.iso = iso
    ex.write_file(STATE_DIR / "windows-iso.json",
                  json.dumps({"iso": str(iso), "language": label, "sha256": expected, "page": url}, indent=1).encode(),
                  "verified ISO for the media phase")
    return 0


def ask_token(args, token: str, ex: Executor) -> None:
    """Guided mode: the person types each destructive step's token; nothing is pre-filled."""
    if not args.execute:
        args.confirm = ""
        return
    if not sys.stdin.isatty():
        raise InstallerError("guided --execute needs an interactive terminal to type each confirmation token")
    ex.say(f"  This step writes to disk. Type {token} to continue, anything else stops:")
    args.confirm = input("  > ").strip()
    if args.confirm != token:
        raise InstallerError("not confirmed; stopped before writing")


def cmd_guided(args, manifest, ex: Executor) -> int:
    """preflight -> stage-esp -> partition -> windows-iso -> media, one confirmation per write."""
    ex.say("Guided install (J313 macOS). Stops at the first refusal; after a partial run continue with the single phase commands.")
    plan = cmd_preflight(args, manifest, ex)
    args.esp, args.profile = plan.asahi_esp.ident, "install-vehicle"
    ask_token(args, f"WRITE-ESP-{args.esp}", ex)
    cmd_stage_esp(args, manifest, ex)
    args.windows_gib = args.windows_gib or 0
    ask_token(args, f"PARTITION-{args.disk}", ex)
    cmd_partition(args, manifest, ex)
    args.iso = args.iso or None
    cmd_windows_iso(args, manifest, ex)
    if not args.execute:
        args.iso = args.iso or Path("<verified ISO from the windows-iso phase>")
        args.install_id = args.install_id or "000000000000"
    ask_token(args, f"ERASE-USB-{args.usb}", ex)
    cmd_media(args, manifest, ex)
    ex.say("")
    ex.say("Next, by hand: shut down, insert the USB stick, hold power -> Startup Options -> the Asahi entry.")
    ex.say("WinPE deploys unattended and powers off; remove the stick, power on, create the account in OOBE.")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--artifact-root", type=Path, default=None,
                        help="checkout holding dist/ and .local/ (default: main checkout of this worktree)")
    parser.add_argument("--execute", action="store_true", help="perform the step (default: dry run)")
    parser.add_argument("--confirm", default="", help="exact token printed by the dry run")
    sub = parser.add_subparsers(dest="command")
    sub.add_parser("plan")
    bundle = sub.add_parser("bundle")
    bundle.add_argument("--out", type=Path, required=True)
    pre = sub.add_parser("preflight")
    pre.add_argument("--disk", default="disk0")
    esp = sub.add_parser("stage-esp")
    esp.add_argument("--esp", required=True, help="Asahi ESP identifier, e.g. disk0s4")
    esp.add_argument("--profile", choices=("install-vehicle", "working"), default="install-vehicle")
    esp.add_argument("--bundle", type=Path, help="bundle directory (on the J313) instead of --artifact-root")
    part = sub.add_parser("partition")
    part.add_argument("--disk", default="disk0")
    part.add_argument("--windows-gib", type=int, default=0, help="default: the whole free extent minus WINESP")
    part.add_argument("--install-id", default="")
    media = sub.add_parser("media")
    media.add_argument("--usb", required=True)
    media.add_argument("--iso", type=Path, required=True)
    media.add_argument("--bundle", type=Path)
    media.add_argument("--install-id", default="")
    media.add_argument("--wim", type=Path, help="sources/install.wim of the mounted ISO (to list editions)")
    media.add_argument("--edition", default="")
    media.add_argument("--edition-index", type=int, default=0)
    sub.add_parser("uninstall")
    win = sub.add_parser("windows-iso")
    win.add_argument("--language", required=True, help="page label or code, e.g. Russian / ru / en-gb")
    win.add_argument("--accept-microsoft-terms", action="store_true",
                     help="only the person running the installer may pass this")
    win.add_argument("--iso", type=Path, help="an already downloaded ISO to verify instead of waiting")
    win.add_argument("--downloads", type=Path, default=Path.home() / "Downloads")
    win.add_argument("--timeout-min", type=int, default=120)
    win.add_argument("--links-only", action="store_true",
                     help="H10 probe: request the download link only, download nothing")
    win.add_argument("--method", choices=("api", "browser"), default="api",
                     help="api: the page's own requests via curl (falls back to browser); browser: you click")
    guided = sub.add_parser("guided")
    guided.add_argument("--disk", default="disk0")
    guided.add_argument("--bundle", type=Path, required=True)
    guided.add_argument("--language", required=True)
    guided.add_argument("--edition", default="Windows 11 Pro")
    guided.add_argument("--usb", required=True)
    guided.add_argument("--windows-gib", type=int, default=0)
    guided.add_argument("--accept-microsoft-terms", action="store_true")
    guided.add_argument("--iso", type=Path)
    guided.add_argument("--downloads", type=Path, default=Path.home() / "Downloads")
    guided.add_argument("--timeout-min", type=int, default=120)
    guided.add_argument("--method", choices=("api", "browser"), default="api")
    guided.set_defaults(links_only=False)
    guided.set_defaults(install_id="", edition_index=0, wim=None)
    return parser


COMMANDS = {
    "plan": cmd_plan, "bundle": cmd_bundle, "preflight": lambda a, m, e: (cmd_preflight(a, m, e), 0)[1],
    "stage-esp": cmd_stage_esp, "partition": cmd_partition, "media": cmd_media, "uninstall": cmd_uninstall,
    "windows-iso": cmd_windows_iso, "guided": cmd_guided,
}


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
