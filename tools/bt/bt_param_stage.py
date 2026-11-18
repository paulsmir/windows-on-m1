#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bench helper: carry the J313 Bluetooth per-machine data from the ADT to AppleBcmBt.

Until Mu publishes it through ACPI (docs/drivers/wifi-bt/BT1_DESIGN.md, "Per-machine
data"), the bench stages the service Parameters the driver reads:

  BdAddr     REG_BINARY 6   /chosen mac-address-bluetooth0 (display order; must equal
                            /arm-io/bluetooth local-mac-address when that exists)
  CalBlob    REG_BINARY     /arm-io/bluetooth bluetooth-taurus-calibration
  CalBfBlob  REG_BINARY     /arm-io/bluetooth bluetooth-taurus-calibration-bf
  Board      REG_SZ         /arm-io/wlan module-instance ("shikoku")
  FirmwarePath/PtbPath REG_SZ, FirmwareSha256/PtbSha256 REG_BINARY 32 (manifest)
  DmaWindowBase/DmaWindowLength REG_DWORD (the G3c window, WOM1_WIFI_PCIE_DMA_WINDOW)
  Stage      REG_DWORD      bring-up stage 1..6 (one per run sheet)

Subcommands:
  extract --adt DUMP  read a local ADT dump; store the three secrets in 0600 files under
                      ~/.config/agx-bench (never in the repository); print lengths only.
  stage --stage N     write the Parameters in the guest over the pinned ssh (stdin only).
  check PATH...       redaction gate: exit 1 when a file holds the address (either byte
                      order, any text form) or a calibration slice; names files only.
  clear               remove the secret values from the guest; reset PassiveScanAllowed 0, RadioPolicy 1,
                      StartMode 0 (one-shot) and drop PersistentForVersion.
  persist --version V persistent start (0.0.17.0, BT_PERSISTENT_START.md): StartMode 1 bound to the
                      hardware-validated package version V; never removes BdAddr/CalBlob/CalBfBlob and
                      refuses unless the guest already holds a stage-6 setup with them.  --off: back to
                      one-shot (StartMode 0) without clearing anything.  --skip-next-start /
                      --reset-failures: the bench one-shots.  --clear-at-shutdown 0|1 (default 1:
                      the D0Exit write at system shutdown is lost, EXP2712; the shutdown-notification
                      write is kept, EXP2714).

Output never contains the address, a hash of it, or calibration bytes.  Exit codes:
0 ok (the guest printed the verb's echo line), 1 check found a secret, 2 usage/validation/
transport error or no echo from the guest (nothing confirmed), 3 persist refused.
"""
from __future__ import annotations

import argparse
import base64
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "wifi_bt"))
import adt_raw  # noqa: E402
import wlan_mac_stage as wms  # noqa: E402  (shared bench ssh + redaction helpers)

PRIVATE = Path(os.environ.get("BT_PRIVATE_DIR", str(Path.home() / ".config/agx-bench"))).expanduser()
F_ADDR, F_CAL, F_CALBF, F_BOARD = "bt-bdaddr.bin", "bt-cal.bin", "bt-cal-bf.bin", "bt-board.txt"
PARAM_KEY = r"HKLM:\SYSTEM\CurrentControlSet\Services\AppleBcmBt\Parameters"
FW_DIR = os.environ.get("BT_FW_DIR", r"C:\ProgramData\AppleBcm\firmware\bluetooth")
# The J313's own macOS 15.7.8 set (decision D-1, G4_FIRMWARE_AND_BT.md): USI module.
FW_NAME = os.environ.get("BT_FW_NAME", "BCM4378B1_22.5.539.3932_PCIE_macOS_Shikoku_OS_USI_20241009.bin")
FW_SHA = os.environ.get("BT_FW_SHA256", "dedccf08310d709f27a98311fbe27c1042927ac5186025d96ff333b05d47bc87")
PTB_NAME = os.environ.get("BT_PTB_NAME", "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_USI_K_R_20200902.ptb")
PTB_SHA = os.environ.get("BT_PTB_SHA256", "01f059c62863ab3b2a1a85712451e67b2d921864d0f85529c1de664734c11645")
CAL_MAX = 64 * 1024
# The guest-physical window m1n1 forwards as POSTED writes (WOM1_WIFI_PCIE_BAR_TRAP or
# _BAR_RO).  No default on purpose: set it only for an m1n1 build whose trap/read-only
# window is known to cover fn1's BARs; without it AppleBcmBt issues no BAR write (EXP2579).
POSTED_BAR_WINDOW = os.environ.get("BT_POSTED_BAR_WINDOW", "")


def posted_window(text: str = None) -> tuple[int, int] | None:
    text = POSTED_BAR_WINDOW if text is None else text
    if not text:
        return None
    try:
        base, size = (int(x, 0) for x in text.split(":"))
    except ValueError:
        raise StageError("BT_POSTED_BAR_WINDOW must be base:size")
    if size <= 0 or base < 0 or base + size > 1 << 32:
        raise StageError("BT_POSTED_BAR_WINDOW outside 32-bit space")
    return base, size


class StageError(Exception):
    pass


def extract(nodes: dict[str, dict[str, bytes]]) -> dict[str, bytes]:
    """Per-machine Bluetooth data from parsed ADT nodes; raises StageError."""
    chosen = nodes.get("/chosen", {})
    bt = nodes.get("/arm-io/bluetooth")
    wlan = nodes.get("/arm-io/wlan", {})
    if bt is None:
        raise StageError("no /arm-io/bluetooth node")
    addr = chosen.get("mac-address-bluetooth0")
    if addr is None or not wms.valid_mac(addr):
        raise StageError("mac-address-bluetooth0 missing or not a unicast address")
    local = bt.get("local-mac-address")
    if local is not None and local != addr:
        raise StageError("/chosen and /arm-io/bluetooth addresses differ")
    out = {"bdaddr": bytes(addr)}
    for key, prop in (("cal", "bluetooth-taurus-calibration"), ("cal_bf", "bluetooth-taurus-calibration-bf")):
        v = bt.get(prop)
        if not v or len(v) > CAL_MAX:
            raise StageError(f"{prop} missing or oversized")
        out[key] = bytes(v)
    board = wlan.get("module-instance", b"").split(b"\0")[0]
    if not board or not board.isalnum() or len(board) > 31:
        raise StageError("/arm-io/wlan module-instance missing or malformed")
    out["board"] = board.lower()
    return out


def save(data: dict[str, bytes], where: Path = PRIVATE) -> None:
    wms.write_private(where / F_ADDR, data["bdaddr"])
    wms.write_private(where / F_CAL, data["cal"])
    wms.write_private(where / F_CALBF, data["cal_bf"])
    wms.write_private(where / F_BOARD, data["board"])


def load(where: Path = PRIVATE) -> dict[str, bytes]:
    try:
        d = {"bdaddr": (where / F_ADDR).read_bytes(), "cal": (where / F_CAL).read_bytes(),
             "cal_bf": (where / F_CALBF).read_bytes(), "board": (where / F_BOARD).read_bytes()}
    except OSError:
        raise StageError("private files missing: run extract first")
    if not wms.valid_mac(d["bdaddr"]):
        raise StageError("stored address invalid")
    return d


def _bytes(name: str, data: bytes) -> list[str]:
    return [f"$v=[byte[]](" + ",".join("0x%02x" % c for c in data) + ")",
            f"New-ItemProperty -Path $k -Name {name} -PropertyType Binary -Value $v -Force | Out-Null"]


RADIO_TIERS = {"discovery": 2, "pairing": 3, "host": 4}   # host: 0.0.20.0, discoverable + LE advertising


def stage_script(d: dict[str, bytes], stage: int, window: tuple[int, int],
                 posted: tuple[int, int] | None = None, arm: bool = False,
                 allow_transmit: bool = False, passive_scan: bool = False,
                 radio_tier: str | None = None) -> str:
    """PowerShell for the guest; it travels on ssh stdin only.  The guest prints lengths
    and booleans, never values."""
    if not 1 <= stage <= 6:
        raise StageError("stage must be 1..6")
    for h in (FW_SHA, PTB_SHA):
        if len(h) != 64 or any(c not in "0123456789abcdef" for c in h):
            raise StageError("firmware hash must be 64 lower-case hex digits")
    fw = FW_DIR + "\\" + FW_NAME
    ptb = FW_DIR + "\\" + PTB_NAME
    lines = ["$ErrorActionPreference='Stop'", f"$k='{PARAM_KEY}'",
             "if (-not (Test-Path $k)) { New-Item -Path $k -Force | Out-Null }",
             f"New-ItemProperty -Path $k -Name Stage -PropertyType DWord -Value {stage} -Force | Out-Null",
             f"New-ItemProperty -Path $k -Name DmaWindowBase -PropertyType DWord -Value {window[0]} -Force | Out-Null",
             f"New-ItemProperty -Path $k -Name DmaWindowLength -PropertyType DWord -Value {window[1]} -Force | Out-Null",
             f"New-ItemProperty -Path $k -Name Board -PropertyType String -Value '{d['board'].decode()}' -Force | Out-Null",
             f"New-ItemProperty -Path $k -Name FirmwarePath -PropertyType String -Value '\\??\\{fw}' -Force | Out-Null",
             f"New-ItemProperty -Path $k -Name PtbPath -PropertyType String -Value '\\??\\{ptb}' -Force | Out-Null"]
    lines += _bytes("FirmwareSha256", bytes.fromhex(FW_SHA))
    lines += _bytes("PtbSha256", bytes.fromhex(PTB_SHA))
    if arm and stage < 3:
        raise StageError("--arm applies to stages that write to the chip (3..6)")
    # radio off by default: only an explicit --allow-transmit or --radio-tier (after the
    # user's yes) widens it.  RadioPolicy 1 receive-only, 2 discovery, 3 pairing, 0 open.
    if radio_tier is not None and radio_tier not in RADIO_TIERS:
        raise StageError("radio tier must be one of " + ", ".join(sorted(RADIO_TIERS)))
    if radio_tier is not None and allow_transmit:
        raise StageError("--radio-tier and --allow-transmit are exclusive")
    rp = 0 if allow_transmit else RADIO_TIERS[radio_tier] if radio_tier else 1
    lines.append(f"New-ItemProperty -Path $k -Name RadioPolicy -PropertyType DWord -Value {rp} -Force | Out-Null")
    # B6a: passive LE scan only with the user's yes
    lines.append(f"New-ItemProperty -Path $k -Name PassiveScanAllowed -PropertyType DWord -Value {1 if passive_scan else 0} -Force | Out-Null")
    # experiments run one-shot (0.0.17.0): persistence is only ever set by the persist verb
    lines.append("New-ItemProperty -Path $k -Name StartMode -PropertyType DWord -Value 0 -Force | Out-Null")
    # one-shot: the driver sets Arm to 0 and flushes it before its first chip write
    lines.append(f"New-ItemProperty -Path $k -Name Arm -PropertyType DWord -Value {1 if arm else 0} -Force | Out-Null")
    if posted is not None:
        lines += [f"New-ItemProperty -Path $k -Name PostedBarWindowBase -PropertyType DWord -Value {posted[0]} -Force | Out-Null",
                  f"New-ItemProperty -Path $k -Name PostedBarWindowLength -PropertyType DWord -Value {posted[1]} -Force | Out-Null"]
    else:
        lines += ["foreach ($n in 'PostedBarWindowBase','PostedBarWindowLength') { Remove-ItemProperty -Path $k -Name $n -ErrorAction SilentlyContinue }"]
    if "bdaddr" in d:   # stages <= 4 never read them; --no-secrets omits them
        lines += _bytes("BdAddr", d["bdaddr"])
        lines += _bytes("CalBlob", d["cal"])
        lines += _bytes("CalBfBlob", d["cal_bf"])
    lines += [f"'FILES fw=' + (Test-Path '{fw}') + ' ptb=' + (Test-Path '{ptb}')",
              "$p=Get-ItemProperty -Path $k",
              "'BT_STAGED stage=' + $p.Stage + ' arm=' + $p.Arm + ' posted=' + [bool]$p.PostedBarWindowLength + ' addr=' + $p.BdAddr.Length + ' cal=' + $p.CalBlob.Length"
              " + ' calbf=' + $p.CalBfBlob.Length", ""]
    return "\n".join(lines)


CLEAR_SCRIPT = "\n".join([
    f"$k='{PARAM_KEY}'",
    "foreach ($n in 'BdAddr','CalBlob','CalBfBlob') { Remove-ItemProperty -Path $k -Name $n -ErrorAction SilentlyContinue }",
    # back to the radio-off defaults: no passive scan, receive-only (bench reset it by hand after B6a)
    "if (Test-Path $k) { New-ItemProperty -Path $k -Name PassiveScanAllowed -PropertyType DWord -Value 0 -Force | Out-Null;"
    " New-ItemProperty -Path $k -Name RadioPolicy -PropertyType DWord -Value 1 -Force | Out-Null;"
    # without the address and calibration a persistent start must never run (0.0.17.0)
    " New-ItemProperty -Path $k -Name StartMode -PropertyType DWord -Value 0 -Force | Out-Null;"
    " Remove-ItemProperty -Path $k -Name 'PersistentForVersion' -ErrorAction SilentlyContinue }",
    "$p=Get-ItemProperty -Path $k -ErrorAction SilentlyContinue",
    "'BT_CLEARED addr=' + [bool]$p.BdAddr + ' passive=' + $p.PassiveScanAllowed + ' radio=' + $p.RadioPolicy",
    "",
])


VERSION_RE = re.compile(r"\d{1,5}\.\d{1,5}\.\d{1,5}\.\d{1,5}")


def persist_script(version: str | None, skip_next: bool = False, reset_failures: bool = False,
                   clear_at_shutdown: int | None = None) -> str:
    """Persistent-start staging (0.0.17.0).  version None = back to one-shot.  Nothing is
    removed; the guest prints booleans and lengths only."""
    lines = ["$ErrorActionPreference='Stop'", f"$k='{PARAM_KEY}'",
             "$p=Get-ItemProperty -Path $k -ErrorAction SilentlyContinue"]
    # cross-review B5: no stale one-shot Arm may outlive a switch of mode (it would start
    # an unproven version after an in-place update); written after the refusal check below
    disarm = "New-ItemProperty -Path $k -Name Arm -PropertyType DWord -Value 0 -Force | Out-Null"
    if version is None:
        if skip_next or reset_failures or clear_at_shutdown is not None:
            raise StageError("--skip-next-start/--reset-failures/--clear-at-shutdown need a persistent version")
        lines.append("New-ItemProperty -Path $k -Name StartMode -PropertyType DWord -Value 0 -Force | Out-Null")
        lines.append(disarm)
    else:
        if not isinstance(version, str) or not VERSION_RE.fullmatch(version):
            raise StageError("version must be four dot-separated numbers (the validated package)")
        # a persistent profile needs the full stage-6 setup already staged (never staged here)
        lines += ["if (-not $p -or $p.Stage -ne 6 -or $p.BdAddr.Length -ne 6 -or -not $p.CalBlob -or -not $p.CalBfBlob) {",
                  "  'BT_PERSIST_REFUSED stage=' + $p.Stage + ' addr=' + $p.BdAddr.Length + ' cal=' + $p.CalBlob.Length; exit 3 }",
                  f"New-ItemProperty -Path $k -Name PersistentForVersion -PropertyType String -Value '{version}' -Force | Out-Null",
                  "New-ItemProperty -Path $k -Name StartMode -PropertyType DWord -Value 1 -Force | Out-Null",
                  disarm]
        if skip_next:
            lines.append("New-ItemProperty -Path $k -Name SkipNextStart -PropertyType DWord -Value 1 -Force | Out-Null")
        if reset_failures:
            lines.append("New-ItemProperty -Path $k -Name ResetFailures -PropertyType DWord -Value 1 -Force | Out-Null")
        # ClearAtShutdown (read at device add): default 1 on this platform - P1 measured the
        # D0Exit registry write at system shutdown as lost (EXP2712) and the shutdown-
        # notification write as kept (EXP2714); an explicit 0 is still possible
        source = "explicit"
        if clear_at_shutdown is None:
            clear_at_shutdown, source = 1, "default"
        if clear_at_shutdown not in (0, 1):
            raise StageError("--clear-at-shutdown is 0 or 1")
        lines.append(f"New-ItemProperty -Path $k -Name ClearAtShutdown -PropertyType DWord -Value {clear_at_shutdown} -Force | Out-Null")
        cas_note = (f"clearatshutdown_source={source}" +
                    (" (platform default: D0Exit write at system shutdown lost EXP2712,"
                     " shutdown-notification write kept EXP2714)" if source == "default" else ""))
    if version is None:
        cas_note = "clearatshutdown_source=unchanged"
    lines += ["$p=Get-ItemProperty -Path $k",
              "'BT_PERSIST mode=' + $p.StartMode + ' version=' + $p.PersistentForVersion + ' skip=' + $p.SkipNextStart"
              " + ' reset=' + $p.ResetFailures + ' arm=' + $p.Arm + ' bad=' + $p.BadBoots + ' live=' + $p.StartLive"
              " + ' seq=' + $p.LiveSeq + ' shut=' + $p.ShutdownSeq + ' exit=' + $p.ExitClearSeq"
              " + ' clearatshutdown=' + $p.ClearAtShutdown + ' quarantined=' + $p.QuarantinedSinceGen"
              " + ' radio=' + $p.RadioPolicy + ' addr=' + $p.BdAddr.Length + ' " + cas_note + "'", ""]
    return "\n".join(lines)


# ---------------------------------------------------------------- guest transport
# EXP2710 (bench ledger 14604171b): the scripts went to `powershell -Command -` on stdin;
# that host reads stdin statement by statement and a multi-line if-block swallowed the rest
# of the script, so `persist` printed nothing, changed nothing and exited 0.
# Transport now: a fixed bootstrap, passed as -EncodedCommand (base64: nothing for the
# remote login shell - cmd.exe or PowerShell - to expand or split), reads the whole script
# from stdin into a temporary .ps1, runs it with -File (one parse of the whole file, the
# form the bench validated in EXP2710; `exit N` returns N), and deletes the file in a
# finally block.  -EncodedCommand for the script itself was rejected: the stage-6 script
# with both calibration blobs is ~30 kB, beyond cmd.exe's 8191-character line.
_BOOTSTRAP = (
    "$f = Join-Path $env:TEMP ('bt-stage-' + [guid]::NewGuid().ToString('N') + '.ps1'); $c = 1; "
    "try { [IO.File]::WriteAllText($f, [Console]::In.ReadToEnd(), (New-Object Text.UTF8Encoding($true))); "
    "& powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $f; $c = $LASTEXITCODE } "
    "finally { Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue }; exit $c"
)
# the line each verb's script prints last (lengths and booleans only); without it nothing
# is confirmed and the verb fails
ECHO = {"stage": "BT_STAGED ", "clear": "BT_CLEARED ", "persist": "BT_PERSIST "}


def guest_argv(target: str, key: Path, known_hosts: Path) -> list[str]:
    argv = [os.environ.get("WLAN_MAC_SSH", "ssh"), "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    if key.exists():
        argv += ["-i", str(key)]
    argv += ["-o", f"UserKnownHostsFile={known_hosts}", "-o", "StrictHostKeyChecking=yes"]
    enc = base64.b64encode(_BOOTSTRAP.encode("utf-16-le")).decode("ascii")
    return argv + [target, "powershell -NoProfile -NonInteractive -EncodedCommand " + enc]


def guest_run(script: str, timeout: int) -> tuple[str, int]:
    """Run a script on the pinned guest; (stdout, remote exit code)."""
    target = os.environ.get("AGX_GUEST_SSH")
    if not target:
        raise StageError("AGX_GUEST_SSH not set (source ~/.config/agx-bench.env)")
    if wms.KNOWN_HOSTS is None or not wms.KNOWN_HOSTS.exists():
        raise StageError("no pinned known_hosts (AGX_GUEST_KNOWN_HOSTS / agx-lab.env)")
    try:
        res = subprocess.run(guest_argv(target, wms.SSH_KEY, wms.KNOWN_HOSTS), input=script.encode(),
                             capture_output=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise StageError("ssh failed: %s" % type(e).__name__)
    return res.stdout.decode("utf-8", "replace"), res.returncode


def echo_result(out: str, rc: int, verb: str) -> int:
    """0 = the verb's echo line is there and the remote exit was 0; 3 = persist refused;
    2 = anything else (no echo, another verb's echo, a remote failure)."""
    prefix = ECHO[verb]
    lines = [l.strip() for l in out.splitlines()]
    if any(l.startswith("BT_PERSIST_REFUSED") for l in lines):
        return 3
    if rc != 0 or not any(l.startswith(prefix) for l in lines):
        return 2
    return 0


def run_checked(script: str, verb: str, timeout: int = 60) -> int:
    out, rc = guest_run(script, timeout)
    if out.strip():
        print(out.strip())
    r = echo_result(out, rc, verb)
    if r == 2:
        print(f"BT_STAGE_ERROR {verb}: no confirmed '{ECHO[verb].strip()}' echo from the guest "
              f"(remote exit {rc}); nothing is confirmed staged")
    return r


def secrets_found(paths: list[str], d: dict[str, bytes]) -> list[str]:
    """Files holding the address in display or HCI (reversed) order, or a cal slice."""
    hits = set(wms.scan(paths, d["bdaddr"], d["cal"], bssid_text=False))
    hits |= set(wms.scan(paths, d["bdaddr"][::-1], d["cal_bf"], bssid_text=False))
    return sorted(hits)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("extract")
    e.add_argument("--adt", type=Path, required=True)
    s = sub.add_parser("stage")
    s.add_argument("--stage", type=int, required=True)
    s.add_argument("--no-secrets", action="store_true",
                   help="stage only Stage/DMA window/firmware/board (enough for stages 1-4)")
    s.add_argument("--board", default="shikoku", help="board for --no-secrets (ADT module-instance)")
    s.add_argument("--arm", action="store_true", help="one-shot arm for one chip-writing run (stage >= 3)")
    s.add_argument("--passive-scan", action="store_true",
                   help="PassiveScanAllowed 1: LE passive scan (B6a, only after the user's yes)")
    s.add_argument("--radio-tier", choices=sorted(RADIO_TIERS),
                   help="RadioPolicy 2 discovery / 3 pairing / 4 host (discoverable, LE advertising; "
                        "AppleBcmBt 0.0.20.0+; only after the owner's yes)")
    s.add_argument("--allow-transmit", action="store_true",
                   help="RadioPolicy 0: let the Windows stack transmit (only after the user's yes)")
    c = sub.add_parser("check")
    c.add_argument("paths", nargs="+")
    sub.add_parser("clear")
    pz = sub.add_parser("persist")
    g = pz.add_mutually_exclusive_group(required=True)
    g.add_argument("--version", help="the hardware-validated package version (PersistentForVersion)")
    g.add_argument("--off", action="store_true", help="back to one-shot; nothing is removed")
    pz.add_argument("--skip-next-start", action="store_true")
    pz.add_argument("--reset-failures", action="store_true")
    pz.add_argument("--clear-at-shutdown", type=int, choices=(0, 1),
                    help="default 1 (D0Exit write at system shutdown lost EXP2712, shutdown-notification "
                         "write kept EXP2714): the notification stops the chip and ends the live period; 0 = D0Exit")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "extract":
            d = extract(adt_raw.parse(a.adt.read_bytes()))
            save(d)
            print(f"BT_EXTRACT ok addr=6 cal={len(d['cal'])} calbf={len(d['cal_bf'])} board={d['board'].decode()}")
            return 0
        if a.cmd == "stage" and a.no_secrets:
            if a.stage > 4:
                raise StageError("stages 5-6 need the ADT data: run extract and stage without --no-secrets")
            board = a.board.encode()
            if not board.isalnum():
                raise StageError("board must be alphanumeric")
            return run_checked(stage_script({"board": board.lower()}, a.stage, wms.dma_window(), posted_window(),
                                            a.arm, a.allow_transmit, a.passive_scan, a.radio_tier), "stage")
        if a.cmd == "persist":
            return run_checked(persist_script(None if a.off else a.version, a.skip_next_start, a.reset_failures,
                                              a.clear_at_shutdown), "persist")
        d = load()
        if a.cmd == "check":
            hits = secrets_found(a.paths, d)
            for h in hits:
                print("BT_SECRET_IN", h)
            return 1 if hits else 0
        if a.cmd == "stage":
            return run_checked(stage_script(d, a.stage, wms.dma_window(), posted_window(), a.arm, a.allow_transmit,
                                            a.passive_scan, a.radio_tier), "stage")
        return run_checked(CLEAR_SCRIPT, "clear")
    except (StageError, ValueError, OSError) as ex:
        print("BT_STAGE_ERROR", ex)
        return 2


if __name__ == "__main__":
    sys.exit(main())
