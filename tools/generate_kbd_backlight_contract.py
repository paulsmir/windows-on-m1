#!/usr/bin/env python3
"""Render the keyboard backlight ACPI include for every machine table.

Usage: generate_kbd_backlight_contract.py [--check] [--machine ID ...]
Machines are the config/<id>-kbd-backlight.json files.  --check exits 1
when a committed include differs from the rendering.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import kbd_backlight_contract as kc  # noqa: E402


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--machine", action="append")
    args = parser.parse_args(argv)

    stale = []
    for machine in args.machine or kc.machines():
        contract = kc.load(machine)
        kc.check_against_adt(contract)
        for variant in kc.variants(contract):
            path, text = kc.asl_path(variant), kc.render_asl(variant)
            if args.check:
                if not path.exists() or path.read_text() != text:
                    stale.append(path)
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
    for path in stale:
        print(f"stale: {path.relative_to(kc.ROOT)}", file=sys.stderr)
    return 1 if stale else 0


if __name__ == "__main__":
    raise SystemExit(main())
