#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bench helper: carry the J313 Wi-Fi MAC from the ADT to the guest probe without echoing it.

EXP2513 V6: firmware 18.90.5.0.7.8.177 boots only with "macaddr=" in its NVRAM.  Until Mu
publishes the address to Windows (docs/drivers/wifi-bt/MAC_ADDRESS_PATH.md), the bench:

  1. read   - at "Running proxy", BEFORE run_uefi: reads /chosen mac-address-wifi0 (the
              Asahi m1n1 source; must equal /arm-io/wlan local-mac-address, which EXP2513
              V6 used) through the proxy and stores the 6 bytes in a 0600 host file outside the
              repository (default ~/.config/agx-bench/wlan-mac.bin, env WLAN_MAC_FILE).
  2. stage  - after guest SSH is up: writes Services\\AppleBcmProbe\\Parameters\\MacAddress
              (REG_BINARY, 6 bytes) in the guest.  The address travels only on ssh stdin,
              never in a command line; the guest echoes only "ok/len".
  3. check  - redaction gate: scans files/directories (evidence, receipts, logs, ledger
              text) for the address as raw bytes or text (":"/"-"/no separator, any case,
              ASCII and UTF-16LE); exit 1 names the files, never the match.
  4. clear  - rollback: removes the guest value.

Output never contains the address, a hash of it (a 48-bit space with a known OUI is
brute-forceable), or a partial form.  Exit codes: 0 ok, 1 check found the address,
2 usage/validation/transport error.
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

DEFAULT_FILE = Path.home() / ".config/agx-bench/wlan-mac.bin"
REPO_ROOTS = (Path("/Volumes/pwdev/public_windows"), Path(__file__).resolve().parents[2])
# Service whose Parameters the driver reads: AppleBcmProbe (probe) or AppleBcmWlan (WiFiCx W1+).
PARAM_SERVICE = os.environ.get("WLAN_PARAM_SERVICE", "AppleBcmProbe")
if PARAM_SERVICE not in ("AppleBcmProbe", "AppleBcmWlan"):
    raise SystemExit("WLAN_MAC_ERROR WLAN_PARAM_SERVICE must be AppleBcmProbe or AppleBcmWlan")
PARAM_KEY = r"HKLM:\SYSTEM\CurrentControlSet\Services\%s\Parameters" % PARAM_SERVICE
# The boot-end package removal deletes the service key, so every boot re-stages these
# with the address (EXP2514 bench note).  Paths are not sensitive.
FW_FILE = os.environ.get("WLAN_FW_FILE", r"C:\ProgramData\AppleBcm\firmware\shikoku.trx")
NV_FILE = os.environ.get("WLAN_NV_FILE", r"C:\ProgramData\AppleBcm\firmware\nvram-u.txt")
CLM_FILE = os.environ.get("WLAN_CLM_FILE", r"C:\ProgramData\AppleBcm\firmware\shikoku-X3.clmb")
TXCAP_FILE = os.environ.get("WLAN_TXCAP_FILE", r"C:\ProgramData\AppleBcm\firmware\shikoku-X3.txcb")
DEFAULT_CAL_FILE = Path.home() / ".config/agx-bench/wlan-cal.bin"
# The G3c window the HV installs (proxyclient hv/__init__.py, same env and default); the
# probe refuses the msgbuf stage unless its common buffer lies inside it (rev 16).
DMA_WINDOW = os.environ.get("WOM1_WIFI_PCIE_DMA_WINDOW", "0x100000:0x3ff00000")
# Bench ssh contract: the air key (scripts/supervise-assisted.sh) and the same pinned
# known_hosts airssh uses, AGX_GUEST_KNOWN_HOSTS from .local/agx-lab.env (EXP2514: the
# default and a private copy were both stale).
SSH_KEY = Path(os.environ.get("WLAN_MAC_SSH_KEY", str(Path.home() / ".ssh/air"))).expanduser()
AGX_LAB_ENV = Path("/Volumes/pwdev/public_windows/.local/agx-lab.env")


def bench_known_hosts(env=os.environ, lab_env: Path = AGX_LAB_ENV) -> Path | None:
    """WLAN_MAC_KNOWN_HOSTS, else AGX_GUEST_KNOWN_HOSTS (environment, then agx-lab.env)."""
    for key in ("WLAN_MAC_KNOWN_HOSTS", "AGX_GUEST_KNOWN_HOSTS"):
        if env.get(key):
            return Path(env[key]).expanduser()
    try:
        for line in lab_env.read_text().splitlines():
            if line.startswith("AGX_GUEST_KNOWN_HOSTS="):
                return Path(line.split("=", 1)[1].strip().strip('"')).expanduser()
    except OSError:
        pass
    return None


KNOWN_HOSTS = bench_known_hosts()


def valid_mac(mac: bytes) -> bool:
    """6 bytes, unicast (I/G bit clear), not all-zero, not broadcast: the probe's rule."""
    return len(mac) == 6 and any(mac) and not (mac[0] & 1)


def mac_file() -> Path:
    path = Path(os.environ.get("WLAN_MAC_FILE", str(DEFAULT_FILE))).expanduser().resolve()
    for root in REPO_ROOTS:
        try:
            path.relative_to(root.resolve())
        except ValueError:
            continue
        raise SystemExit("WLAN_MAC_ERROR file inside the repository refused")
    return path


def private_path(env: str, default: Path) -> Path:
    path = Path(os.environ.get(env, str(default))).expanduser().resolve()
    for root in REPO_ROOTS:
        try:
            path.relative_to(root.resolve())
        except ValueError:
            continue
        raise SystemExit("WLAN_MAC_ERROR file inside the repository refused")
    return path


def write_private(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(data)
    os.chmod(path, 0o600)


def save_cal(cal: bytes) -> Path | None:
    """ADT wifi-calibration-msf (Asahi: brcm,cal-blob -> calload); device-unique."""
    if not cal:
        return None
    if len(cal) > 8192:
        raise SystemExit("WLAN_MAC_ERROR calibration blob larger than the probe's 8 KiB")
    path = private_path("WLAN_CAL_FILE", DEFAULT_CAL_FILE)
    write_private(path, cal)
    return path


def load_cal() -> bytes:
    try:
        return private_path("WLAN_CAL_FILE", DEFAULT_CAL_FILE).read_bytes()
    except OSError:
        return b""


def dma_window() -> tuple[int, int]:
    base, size = (int(x, 0) for x in DMA_WINDOW.split(":"))
    if not (0 < size and base + size <= 0x7FFFFFFF):
        raise SystemExit("WLAN_MAC_ERROR DMA window outside the REG_DWORD range")
    return base, size


def save(mac: bytes) -> Path:
    if not valid_mac(mac):
        raise SystemExit("WLAN_MAC_ERROR invalid address in the ADT (len/unicast/zero)")
    check_allowlist_excludes(mac)
    path = mac_file()
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(mac)
    os.chmod(path, 0o600)
    return path


def load() -> bytes:
    path = mac_file()
    try:
        mac = path.read_bytes()
    except OSError:
        raise SystemExit("WLAN_MAC_ERROR no host file; run 'read' at Running proxy first")
    if not valid_mac(mac):
        raise SystemExit("WLAN_MAC_ERROR host file is not a valid 6-byte unicast address")
    check_allowlist_excludes(mac)
    return mac


def pick(chosen: bytes, node: bytes) -> int:
    """The Asahi source must exist; when the wlan node also carries an address it must be
    the same one (else the two firmware-visible identities would disagree)."""
    if not valid_mac(chosen):
        raise SystemExit("WLAN_MAC_ERROR /chosen mac-address-wifi0 missing or invalid")
    if node and node != chosen:
        raise SystemExit("WLAN_MAC_ERROR /arm-io/wlan local-mac-address differs from /chosen")
    return 1 if node else 0


def patterns(mac: bytes) -> list[bytes]:
    out = [mac]
    for sep in (":", "-", ""):
        for txt in (sep.join("%02x" % c for c in mac), sep.join("%02X" % c for c in mac)):
            out += [txt.encode(), txt.encode("utf-16-le")]
    return out


# R6 scan results: any MAC-shaped text (":" or "-" separated, either case, ASCII or
# UTF-16LE) other than the redaction placeholder, all-zero or broadcast is treated as a
# possible BSSID; SSIDs come from an optional local list (never committed).
_HEX = rb"[0-9A-Fa-f]{2}"
BSSID_RE = re.compile(rb"(?<![0-9A-Fa-f:-])" + _HEX + rb"([:-])" + _HEX + rb"(?:\1" + _HEX + rb"){4}(?![0-9A-Fa-f:-])")
_BENIGN = {b"000000000000", b"ffffffffffff"}

# Exact address-shaped values known not to be any real device, so the BSSID-text heuristic
# passes them.  Exact flattened values only (no wildcard, no prefix): any other address-shaped
# text still fails, and the real-address check in scan() runs first and is not affected.
# Each value is multicast or locally administered, so it can never be a factory address.
KNOWN_NOT_REAL = {
    b"a55ac33c9669": "Mu MUCPCWIFI002 SSDT template placeholder (XDSD local-mac-address bytes "
                     "A5 5A C3 3C 96 69, multicast); the patcher refuses multicast, so it is never published",
    b"02005e100001": "fixed fake test address (locally administered) planted by tests/test_mu_wlan_mac.py "
                     "and quoted in docs/drivers/wifi-bt/MU_D17_MAC.md",
    b"020001000100": "fixed fake test address (locally administered) quoted in docs/drivers/wifi-bt/MU_D17_MAC.md",
}


def check_allowlist_excludes(mac: bytes) -> None:
    """The allowlist must never cover the real address: save() and load() refuse it."""
    if mac.hex().encode() in KNOWN_NOT_REAL:
        raise SystemExit("WLAN_MAC_ERROR the address is in KNOWN_NOT_REAL (a placeholder or fake value)")


def bssid_like(data: bytes) -> bool:
    texts = [data]
    try:
        texts.append(data.decode("utf-16-le", "ignore").encode("ascii", "ignore"))
    except Exception:
        pass
    for t in texts:
        for m in BSSID_RE.finditer(t):
            flat = re.sub(rb"[:-]", b"", m.group(0)).lower()
            if flat not in _BENIGN and flat not in KNOWN_NOT_REAL:
                return True
    return False


def ssid_patterns(path: Path | None) -> list[bytes]:
    if not path:
        return []
    out = []
    for line in path.read_bytes().splitlines():
        if len(line) >= 4:  # shorter names would match ordinary text
            out += [line, line.decode("utf-8", "ignore").encode("utf-16-le")]
    return out


def cal_slices(cal: bytes) -> list[bytes]:
    """32-byte windows every 256 bytes: any of them in a file means the blob leaked."""
    return [cal[i:i + 32] for i in range(0, max(len(cal) - 31, 0), 256)]


def scan(paths: list[str], mac: bytes, cal: bytes = b"", ssids: list[bytes] = (),
         bssid_text: bool = True) -> list[str]:
    """Files containing the address in any form (case-insensitive text match) or a slice
    of the calibration blob."""
    pats = patterns(mac)
    slices = cal_slices(cal)
    lowered = {p.lower() for p in pats[1:]}
    hits = []
    files = []
    for p in map(Path, paths):
        files += [f for f in p.rglob("*") if f.is_file()] if p.is_dir() else [p]
    for f in files:
        try:
            data = f.read_bytes()
        except OSError:
            continue
        low = data.lower()
        if (mac in data or any(t in low for t in lowered) or any(sl in data for sl in slices)
                or any(x in data for x in ssids) or (bssid_text and bssid_like(data))):
            hits.append(str(f))
    return hits


def stage_script(mac: bytes, cal: bytes = b"") -> str:
    lit = ",".join("0x%02x" % c for c in mac)
    wb, wl = dma_window()
    extra = [
        f"New-ItemProperty -Path $k -Name ClmFile -PropertyType String -Value '\\??\\{CLM_FILE}' -Force | Out-Null",
        f"New-ItemProperty -Path $k -Name TxcapFile -PropertyType String -Value '\\??\\{TXCAP_FILE}' -Force | Out-Null",
        f"New-ItemProperty -Path $k -Name DmaWindowBase -PropertyType DWord -Value {wb} -Force | Out-Null",
        f"New-ItemProperty -Path $k -Name DmaWindowLength -PropertyType DWord -Value {wl} -Force | Out-Null",
        # D16: the bench keeps today's per-second receipts (minute records); production default 0
        "New-ItemProperty -Path $k -Name LiveReceipts -PropertyType DWord -Value 1 -Force | Out-Null",
        f"'BLOBFILES clm=' + (Test-Path '{CLM_FILE}') + ' txcap=' + (Test-Path '{TXCAP_FILE}')",
    ]
    if cal:
        extra += [
            "$c=[byte[]](" + ",".join("0x%02x" % c for c in cal) + ")",
            "New-ItemProperty -Path $k -Name CalBlob -PropertyType Binary -Value $c -Force | Out-Null",
            "'CAL_STAGED len=' + ([byte[]](Get-ItemProperty -Path $k -Name CalBlob).CalBlob).Length",
        ]
    return "\n".join([
        "$ErrorActionPreference='Stop'",
        f"$k='{PARAM_KEY}'",
        "if (-not (Test-Path $k)) { New-Item -Path $k -Force | Out-Null }",
        f"$b=[byte[]]({lit})",
        f"New-ItemProperty -Path $k -Name FirmwareFile -PropertyType String -Value '\\??\\{FW_FILE}' -Force | Out-Null",
        f"New-ItemProperty -Path $k -Name NvramFile -PropertyType String -Value '\\??\\{NV_FILE}' -Force | Out-Null",
        f"'FILES fw=' + (Test-Path '{FW_FILE}') + ' nv=' + (Test-Path '{NV_FILE}')",
        "New-ItemProperty -Path $k -Name MacAddress -PropertyType Binary -Value $b -Force | Out-Null",
        "$r=[byte[]](Get-ItemProperty -Path $k -Name MacAddress).MacAddress",
        "$same=$true; for ($i=0; $i -lt 6; $i++) { if ($r[$i] -ne $b[$i]) { $same=$false } }",
        "'MAC_STAGED ok=' + ($same -and $r.Length -eq 6) + ' len=' + $r.Length",
    ] + extra + [""])


CLEAR_SCRIPT = "\n".join([
    f"$k='{PARAM_KEY}'",
    "Remove-ItemProperty -Path $k -Name MacAddress -ErrorAction SilentlyContinue",
    "Remove-ItemProperty -Path $k -Name CalBlob -ErrorAction SilentlyContinue",
    "'MAC_CLEARED present=' + [bool](Get-ItemProperty -Path $k -Name MacAddress -ErrorAction SilentlyContinue)",
    "",
])


def guest(script: str, timeout: int) -> str:
    target = os.environ.get("AGX_GUEST_SSH")
    if not target:
        raise SystemExit("WLAN_MAC_ERROR AGX_GUEST_SSH not set (source ~/.config/agx-bench.env)")
    ssh = os.environ.get("WLAN_MAC_SSH", "ssh")
    argv = [ssh, "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    if SSH_KEY.exists():
        argv += ["-i", str(SSH_KEY)]
    if KNOWN_HOSTS is None or not KNOWN_HOSTS.exists():
        raise SystemExit("WLAN_MAC_ERROR no pinned known_hosts (AGX_GUEST_KNOWN_HOSTS / agx-lab.env)")
    argv += ["-o", f"UserKnownHostsFile={KNOWN_HOSTS}", "-o", "StrictHostKeyChecking=yes"]
    argv += [target, "powershell -NoProfile -NonInteractive -Command -"]
    try:
        res = subprocess.run(argv, input=script.encode(), capture_output=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise SystemExit("WLAN_MAC_ERROR ssh failed: %s" % type(e).__name__)
    return res.stdout.decode("utf-8", "replace")


def read_adt(path: Path) -> int:
    """Offline twin of 'read' for a booted guest: the MAC and calibration blob from a
    local ADT dump.  If a host MAC file exists it must hold the same address (same
    machine), else the dump is refused."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import adt_raw  # noqa: E402
    nodes = adt_raw.parse(path.read_bytes())
    chosen = nodes.get("/chosen", {}).get("mac-address-wifi0", b"")[:6]
    node = nodes.get("/arm-io/wlan", {}).get("local-mac-address", b"")[:6]
    same = pick(chosen, node)
    try:
        old = mac_file().read_bytes()
    except OSError:
        old = b""
    if old and old != chosen:
        raise SystemExit("WLAN_MAC_ERROR ADT dump is from another machine (MAC differs)")
    save(chosen)
    cal = nodes.get("/arm-io/wlan", {}).get("wifi-calibration-msf", b"")
    save_cal(cal)
    print("WLAN_MAC_READ ok len=6 source=adt-dump wlan_node_equal=%d cal_len=%d" % (same, len(cal)), flush=True)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("read", help="at Running proxy, before run_uefi")
    r2 = sub.add_parser("read-adt", help="same as read, from a local ADT dump of this machine")
    r2.add_argument("adt")
    sub.add_parser("stage", help="after guest SSH is up")
    sub.add_parser("clear", help="rollback: remove the guest value")
    c = sub.add_parser("check", help="redaction gate over files/directories")
    c.add_argument("paths", nargs="+")
    c.add_argument("--ssid-list", type=Path, help="local file, one SSID per line (never committed)")
    c.add_argument("--no-bssid-text", action="store_true", help="skip the generic BSSID-shaped text rule")
    a = ap.parse_args(argv)

    if a.cmd == "read":
        from m1n1.setup import u  # noqa: E402  (bench proxyclient on PYTHONPATH)
        # Asahi m1n1 kboot.c dt_set_mac_addresses: /chosen mac-address-wifi0 -> wifi0
        # local-mac-address.  /arm-io/wlan local-mac-address (used by EXP2513 V6) must agree.
        chosen = bytes(getattr(u.adt["/chosen"], "mac_address_wifi0", b""))[:6]
        node = bytes(getattr(u.adt["/arm-io/wlan"], "local_mac_address", b""))[:6]
        same = pick(chosen, node)
        save(chosen)
        cal = bytes(getattr(u.adt["/arm-io/wlan"], "wifi_calibration_msf", b""))
        save_cal(cal)
        print("WLAN_MAC_READ ok len=6 source=/chosen/mac-address-wifi0 wlan_node_equal=%d cal_len=%d"
              % (same, len(cal)), flush=True)
        return 0
    if a.cmd == "read-adt":
        return read_adt(Path(a.adt))
    if a.cmd == "stage":
        cal = load_cal()
        out = guest(stage_script(load(), cal), 60)
        line = next((l for l in out.splitlines() if l.startswith("MAC_STAGED")), "")
        files = next((l.strip() for l in out.splitlines() if l.startswith("FILES ")), "FILES ?")
        print("WLAN_PARAMS %s (FirmwareFile/NvramFile re-staged)" % files, flush=True)
        blobs = next((l.strip() for l in out.splitlines() if l.startswith("BLOBFILES ")), "BLOBFILES ?")
        calr = next((l.strip() for l in out.splitlines() if l.startswith("CAL_STAGED")), "")
        print("WLAN_PARAMS %s; cal %s" % (blobs, calr or "not staged (no host file)"), flush=True)
        if (line.strip() != "MAC_STAGED ok=True len=6" or files != "FILES fw=True nv=True"
                or blobs != "BLOBFILES clm=True txcap=True"
                or (cal and calr != "CAL_STAGED len=%d" % len(cal))):
            print("WLAN_MAC_STAGE_FAIL guest reply not ok", flush=True)
            return 2
        print("WLAN_MAC_STAGED ok len=6 value=Parameters\\MacAddress", flush=True)
        return 0
    if a.cmd == "clear":
        out = guest(CLEAR_SCRIPT, 60)
        ok = "MAC_CLEARED present=False" in out
        print("WLAN_MAC_CLEARED" if ok else "WLAN_MAC_CLEAR_FAIL", flush=True)
        return 0 if ok else 2
    hits = scan(a.paths, load(), load_cal(), ssid_patterns(a.ssid_list), not a.no_bssid_text)
    for f in hits:
        print("WLAN_MAC_LEAK %s" % f, flush=True)
    print("WLAN_MAC_CHECK %s files_with_address=%d" % ("FAIL" if hits else "OK", len(hits)), flush=True)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
