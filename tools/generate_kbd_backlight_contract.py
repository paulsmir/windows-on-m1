#!/usr/bin/env python3
"""Render the J313 keyboard backlight ACPI include and driver header.

Usage: generate_kbd_backlight_contract.py [--check]
--check exits 1 when a committed output differs from the rendering.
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
    args = parser.parse_args(argv)

    contract = kc.load()
    kc.check_against_adt(contract)
    outputs = {kc.ASL_OUT: kc.render_asl(contract),
               kc.HEADER_OUT: kc.render_header(contract)}
    stale = []
    for path, text in outputs.items():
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
