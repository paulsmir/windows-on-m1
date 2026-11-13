#!/usr/bin/env python3
"""Stage Apple Broadcom Wi-Fi/Bluetooth firmware from the user's own macOS installation.

The firmware is never part of this repository or of the signed driver package.  This
tool copies, from a macOS volume the user owns, only the files that belong to one
board (looked up for a machine in config/wireless-machines.json) into a staging directory outside the repository, and writes
a manifest with SHA-256 for every file.  The Windows drivers read the staged files
at runtime from the firmware directory documented in docs/drivers/wifi-bt/DESIGN.md.

Layout on macOS (observed, see DESIGN.md):
  <root>/wifi/C-<chip>__s-<rev>/<board>[-<ant>].{trx,clmb,txcb}
  <root>/wifi/C-<chip>__s-<rev>/P-<board>[-<ant>]_M-<module>_V-<vendor>__m-<ver>.txt
  <root>/bluetooth/BCM<chip><rev>_<tag>_PCIE_macOS_<Board>_OS_<VENDOR>[_..][_<date>].{bin,ptb}
Many Wi-Fi entries are relative symlinks to another board's file (e.g. shikoku.trx ->
honshu.trx); they are dereferenced and recorded with "alias_of".

The file name grammar mirrors drivers/wireless/common/bcm_fw.c (bcm_fw_parse_name);
tests/test_wifi_bt_firmware.py checks both against the same synthetic names.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

SCHEMA = "apple-bcm-firmware-stage/1"

CHIP_DIR_RE = re.compile(r"^C-(?P<chip>[0-9]{4})__s-(?P<rev>[A-Z][0-9])$")
NVRAM_RE = re.compile(
    r"^P-(?P<board>[a-z0-9]+)(?:-(?P<antenna>[A-Z0-9]+))?"
    r"_M-(?P<module>[A-Za-z0-9]+)_V-(?P<vendor>[a-z]+)__m-(?P<version>[0-9]+(?:\.[0-9]+)*)\.txt$"
)
BLOB_RE = re.compile(r"^(?P<board>[a-z0-9]+)(?:-(?P<antenna>[A-Z0-9]+))?\.(?P<ext>trx|clmb|txcb)$")
BT_HEAD_RE = re.compile(r"^BCM(?P<chip>[0-9]{4})(?P<chiprev>[A-Z][0-9])$")
BT_VENDORS = ("AMKOR", "MUR", "USI", "GEN")
BLOB_KIND = {"trx": "wlan_firmware", "clmb": "wlan_clm", "txcb": "wlan_txcap"}


def parse_bt_name(name: str) -> dict | None:
    """Token grammar of macOS Bluetooth names (mirrors bcm_fw.c parse_bt and
    asahi-installer bluetooth.py parse_fname)."""
    if name.endswith(".bin"):
        kind = "bt_firmware"
    elif name.endswith(".ptb"):
        kind = "bt_patch"
    else:
        return None
    toks = name[:-4].split("_")
    m = BT_HEAD_RE.match(toks[0])
    if not m or len(toks) > 24:
        return None
    if any(t.startswith("DEV") for t in toks[1:]) or "PCIE" not in toks[1:]:
        return None
    pcie = toks.index("PCIE", 1)
    board = pcie + 1
    if board < len(toks) and toks[board] == "macOS":
        board += 1
    if board < len(toks) and toks[board] == "Willamette":
        board += 1
    if board >= len(toks) or not re.fullmatch(r"[A-Za-z0-9]+", toks[board]):
        return None
    b = toks[board]
    if len(b) > 3 and b.endswith("ES2"):
        b = b[:-3]
    vendors = [i for i in range(board + 1, len(toks)) if toks[i] in BT_VENDORS]
    if len(vendors) != 1:
        return None
    last = toks[-1]
    date = last if len(toks) - 1 > vendors[0] and re.fullmatch(r"[0-9]{8}", last) else ""
    return {"kind": kind, "chip": m["chip"], "chiprev": m["chiprev"],
            "version": "_".join(toks[1:pcie]), "board": b.lower(),
            "vendor": toks[vendors[0]], "date": date}


def parse_name(name: str) -> dict | None:
    """Parse one macOS firmware file name; None when it follows no known grammar."""
    m = NVRAM_RE.match(name)
    if m:
        d = m.groupdict()
        d["antenna"] = d["antenna"] or ""
        d["kind"] = "wlan_nvram"
        return d
    if name.startswith("BCM"):
        return parse_bt_name(name)
    m = BLOB_RE.match(name)
    if m:
        d = m.groupdict()
        d["antenna"] = d["antenna"] or ""
        d["kind"] = BLOB_KIND[d.pop("ext")]
        return d
    return None


class StageError(Exception):
    pass


@dataclass
class StagedFile:
    kind: str
    relpath: str
    sha256: str
    size: int
    alias_of: str | None
    fields: dict = field(default_factory=dict)


def _resolve_inside(path: Path, allowed_dir: Path) -> tuple[Path, str | None]:
    """Dereference a symlink chain that must stay inside allowed_dir."""
    alias = None
    seen = 0
    cur = path
    while cur.is_symlink():
        seen += 1
        if seen > 8:
            raise StageError(f"symlink loop at {path}")
        target = os.readlink(cur)
        if os.path.isabs(target):
            raise StageError(f"absolute symlink refused: {path} -> {target}")
        nxt = (cur.parent / target)
        if nxt.resolve().parent != allowed_dir.resolve():
            raise StageError(f"symlink escapes {allowed_dir}: {path} -> {target}")
        alias = nxt.name
        cur = nxt
    if not cur.is_file():
        raise StageError(f"not a regular file: {cur}")
    return cur, alias


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _repo_root() -> Path | None:
    here = Path(__file__).resolve().parent
    try:
        out = subprocess.run(["git", "-C", str(here), "rev-parse", "--show-toplevel"],
                             capture_output=True, text=True, check=True).stdout.strip()
        return Path(out).resolve() if out else None
    except (OSError, subprocess.CalledProcessError):
        return None


def os_version(volume: Path | None) -> str | None:
    if volume is None:
        return None
    plist = volume / "System/Library/CoreServices/SystemVersion.plist"
    try:
        with plist.open("rb") as f:
            data = plistlib.load(f)
    except (OSError, plistlib.InvalidFileException):
        return None
    return f"{data.get('ProductVersion', '?')} ({data.get('ProductBuildVersion', '?')})"


def collect(firmware_root: Path, board: str, chip: str) -> list[tuple[Path, str, str | None, dict]]:
    """Return (source_file, staged_relpath, alias_of, fields) for one board and chip."""
    out: list[tuple[Path, str, str | None, dict]] = []
    wifi = firmware_root / "wifi"
    bt = firmware_root / "bluetooth"
    if not wifi.is_dir():
        raise StageError(f"no wifi firmware directory at {wifi}")
    chip_dirs = sorted(d for d in wifi.iterdir()
                       if d.is_dir() and (m := CHIP_DIR_RE.match(d.name)) and m["chip"] == chip)
    if not chip_dirs:
        raise StageError(f"no C-{chip}__s-* directory under {wifi}")
    for d in chip_dirs:
        rev = CHIP_DIR_RE.match(d.name)["rev"]
        for entry in sorted(d.iterdir(), key=lambda p: p.name):
            fields = parse_name(entry.name)
            if not fields or fields["kind"].startswith("bt_") or fields["board"] != board:
                continue
            src, alias = _resolve_inside(entry, d)
            fields = dict(fields, chip=chip, chiprev=rev)
            out.append((src, f"wifi/{d.name}/{entry.name}", alias, fields))
    if bt.is_dir():
        for entry in sorted(bt.iterdir(), key=lambda p: p.name):
            fields = parse_name(entry.name)
            if not fields or not fields["kind"].startswith("bt_"):
                continue
            if fields["board"] != board or fields["chip"] != chip:
                continue
            src, alias = _resolve_inside(entry, bt)
            out.append((src, f"bluetooth/{entry.name}", alias, fields))
    return out


def stage(firmware_root: Path, board: str, chip: str, out_dir: Path | None,
          volume: Path | None = None, repo_root: Path | None = None) -> dict:
    files = collect(firmware_root, board, chip)
    if not any(f[3]["kind"] == "wlan_firmware" for f in files):
        raise StageError(f"no Wi-Fi firmware for board {board!r} chip {chip}")
    if out_dir is not None:
        out_dir = out_dir.resolve()
        repo = repo_root if repo_root is not None else _repo_root()
        repo = repo.resolve() if repo is not None else None
        if repo is not None and (out_dir == repo or repo in out_dir.parents):
            raise StageError(f"refusing to stage vendor firmware inside the repository {repo}")
        if out_dir.exists() and any(out_dir.iterdir()):
            raise StageError(f"staging directory not empty: {out_dir}")
    staged: list[StagedFile] = []
    for src, rel, alias, fields in files:
        if out_dir is not None:
            dst = out_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
        staged.append(StagedFile(fields["kind"], rel, _sha256(src), src.stat().st_size, alias,
                                 {k: v for k, v in fields.items() if k != "kind"}))
    manifest = {
        "schema": SCHEMA,
        "board": board,
        "chip": chip,
        "source": {"firmware_root": str(firmware_root), "macos": os_version(volume)},
        "files": [f.__dict__ for f in staged],
    }
    if out_dir is not None:
        (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    return manifest


MACHINES = Path(__file__).resolve().parents[2] / "config/wireless-machines.json"


def machine_target(machine: str, table: Path = MACHINES) -> tuple[str, str]:
    """(board, chip) for a machine row; chip as the 4-digit firmware directory number."""
    data = json.loads(table.read_text())
    row = data["machines"].get(machine)
    if row is None:
        raise StageError(f"machine {machine!r} not in {table}")
    if not row.get("validated"):
        raise StageError(f"machine {machine!r} row is not validated against primary sources")
    return row["board"], f"{int(row['chip_id'], 16):04x}"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--volume", type=Path,
                     help="mounted macOS system volume, e.g. '/' on the target Mac itself")
    src.add_argument("--firmware-root", type=Path,
                     help="explicit firmware root (test trees); default <volume>/usr/share/firmware")
    tgt = ap.add_mutually_exclusive_group(required=True)
    tgt.add_argument("--machine", help="row of config/wireless-machines.json, e.g. j313")
    tgt.add_argument("--board", help="explicit board (requires --chip)")
    ap.add_argument("--chip", help="explicit 4-digit chip, with --board")
    ap.add_argument("--out", type=Path, help="staging directory outside the repository")
    ap.add_argument("--dry-run", action="store_true", help="print the manifest, copy nothing")
    a = ap.parse_args(argv)
    root = a.firmware_root if a.firmware_root else a.volume / "usr/share/firmware"
    try:
        if a.machine:
            board, chip = machine_target(a.machine)
        elif a.chip:
            board, chip = a.board, a.chip
        else:
            ap.error("--board needs --chip")
    except StageError as e:
        print(f"STAGE_FAIL: {e}", file=sys.stderr)
        return 2
    if not a.dry_run and a.out is None:
        ap.error("--out is required unless --dry-run")
    try:
        manifest = stage(root, board, chip, None if a.dry_run else a.out, a.volume)
    except StageError as e:
        print(f"STAGE_FAIL: {e}", file=sys.stderr)
        return 2
    json.dump(manifest, sys.stdout, indent=2, sort_keys=True)
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
