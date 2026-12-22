#!/usr/bin/env python3
"""Give the AppleAgx release package its device-key defaults: the start policy and the standing switches.

    python3 tools/agx_release_inf.py make  --inf <built .inf> --standing <STANDING.json> --out <release .inf>
    python3 tools/agx_release_inf.py check --inf <.inf>       --standing <STANDING.json> [--installer working-profile.ps1]
    python3 tools/agx_release_inf.py check-bench --inf <.inf>

The values come only from accepted_gpu_package.switches in STANDING.json.  They are written with "do not overwrite", so a
value that is already on the machine wins.  Windows applies them again whenever it creates the device key anew.
Bench packages must not carry them (check-bench): policy 1 would make every experiment package start by itself.

Packaging: make, then repackage-driver.ps1 -Inf <release .inf> on the builder (catalog, signature, version gate), InfVerif,
then `check` on the INF of the finished package.  The DriverVer stays that of the .sys (dxgkrnl refuses anything else), so a
release package and the bench package of one build share a version: remove one before installing the other.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re

SECTION, SETTINGS = "Admission_Install.HW", "Admission.DeviceSettings"
DWORD_NO_OVERWRITE = 0x00010001 | 0x00000002  # FLG_ADDREG_TYPE_DWORD | FLG_ADDREG_NOCLOBBER
POLICY = "Wom1StartPolicy"


class ReleaseInfError(ValueError):
    """The INF, the installer and STANDING.json do not agree."""


def standing_values(path: Path) -> dict[str, int]:
    values = json.loads(path.read_text())["accepted_gpu_package"]["switches"]
    if values.get(POLICY) != 1 or any(not re.fullmatch(r"Wom1\w+", n) or type(v) is not int or not 0 <= v < 2**32
                                      for n, v in values.items()):
        raise ReleaseInfError(f"unexpected accepted switches: {values}")
    return values


def sections(text: str) -> dict[str, list[str]]:
    """Section name (lower case) -> its lines without comments; repeated sections are joined, as Windows does."""
    out: dict[str, list[str]] = {}
    current: list[str] = []
    for line in text.splitlines():
        line = line.split(";", 1)[0].strip()
        if line.startswith("[") and line.endswith("]"):
            current = out.setdefault(line[1:-1].strip().lower(), [])
        elif line:
            current.append(line)
    return out


def make(text: str, values: dict[str, int]) -> str:
    check_bench(text)
    anchor = re.findall(r"(?m)^\[Admission_Install\.Services\]\r?$", text)
    if len(anchor) != 1:
        raise ReleaseInfError("[Admission_Install.Services] not found exactly once")
    lines = ["; Release package only (tools/agx_release_inf.py): device-key defaults, no overwrite.",
             f"[{SECTION}]", f"AddReg={SETTINGS}", "", f"[{SETTINGS}]"]
    lines += [f"HKR,,{name},0x{DWORD_NO_OVERWRITE:08x},{value}" for name, value in values.items()]
    newline = "\r\n" if "\r\n" in text else "\n"
    at = text.index("[Admission_Install.Services]")
    return text[:at] + newline.join(lines + ["", ""]) + text[at:]


def check(text: str, values: dict[str, int]) -> None:
    found = sections(text)
    if found.get(SECTION.lower()) != [f"AddReg={SETTINGS}"]:
        raise ReleaseInfError(f"[{SECTION}] is not exactly AddReg={SETTINGS}")
    want = sorted(f"HKR,,{name},0x{DWORD_NO_OVERWRITE:08x},{value}" for name, value in values.items())
    if sorted(found.get(SETTINGS.lower(), [])) != want:
        raise ReleaseInfError(f"[{SETTINGS}] differs from STANDING.json: {found.get(SETTINGS.lower())}")
    if sum(line.lower().startswith("hkr,,wom1") for lines in found.values() for line in lines) != len(want):
        raise ReleaseInfError("another section writes Wom1 values")


def check_bench(text: str) -> None:
    if any("wom1" in line.lower() for lines in sections(text).values() for line in lines) or SECTION.lower() in sections(text):
        raise ReleaseInfError("a bench INF must not write device-key defaults")


def check_installer(text: str, values: dict[str, int]) -> None:
    """working-profile.ps1 writes the same names and values explicitly, in one ordered table."""
    tables = re.findall(r"\[ordered\]@\{([^}]*\bWom1StartPolicy\b[^}]*)\}", text)
    if len(tables) != 1:
        raise ReleaseInfError("installer: Wom1StartPolicy table not found exactly once")
    found = {name: int(value, 0) for name, value in re.findall(r"(\w+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", tables[0])}
    if found != values:
        raise ReleaseInfError(f"installer writes {found}, STANDING.json has {values}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("action", choices=("make", "check", "check-bench"))
    parser.add_argument("--inf", type=Path, required=True)
    parser.add_argument("--standing", type=Path)
    parser.add_argument("--installer", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if (args.action != "check-bench" and not args.standing) or (args.action == "make") != bool(args.out):
        parser.error("make needs --standing and --out; check needs --standing")
    try:
        text = args.inf.read_bytes().decode("ascii")
        if args.action == "check-bench":
            check_bench(text)
        else:
            values = standing_values(args.standing)
            if args.installer:
                check_installer(args.installer.read_text(encoding="utf-8-sig"), values)
            if args.action == "make":
                text = make(text, values)
            check(text, values)
            if args.out:
                with args.out.open("xb") as stream:
                    stream.write(text.encode("ascii"))
    except (OSError, UnicodeDecodeError, KeyError, ReleaseInfError) as exc:
        print(f"AGX_RELEASE_INF FAIL {args.inf}: {exc}")
        return 1
    print(f"AGX_RELEASE_INF PASS {args.action} {args.out or args.inf}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
