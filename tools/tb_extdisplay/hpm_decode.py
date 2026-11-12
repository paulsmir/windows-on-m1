#!/usr/bin/env python3
"""Decode a raw CD3217 (HPM) register snapshot against the evidence-labelled
register map in config/j313-hpm-cd3217-candidates.json.

Input: JSON {"port": 1, "registers": {"0x5f": "hex payload", ...}} as written
by tools/tb_extdisplay/stage0_hpm_readout.py (payload without the SMBus
length byte, little-endian as read).

By default only fields whose evidence is verified-* are decoded; unverified
fields are listed as REFUSED.  --show-hypothesis prints them too, marked, for
the purpose of resolving DESIGN.md U1; policy code must never use that mode.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Dict, List

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MAP = ROOT / "config" / "j313-hpm-cd3217-candidates.json"
VERIFIED = {"verified-source", "verified-hardware"}


class Decoded(dict):
    pass


def load_map(path: Path = DEFAULT_MAP) -> dict:
    data = json.loads(Path(path).read_text())
    regs = {r["name"]: r for r in data["registers"]}
    for f in data["fields"]:
        if f["register"] not in regs:
            raise ValueError("field %s references unknown register %s" % (f["name"], f["register"]))
        if f["evidence"] in VERIFIED and (f["bit"] is None or f["width"] is None):
            raise ValueError("verified field %s lacks a bit position" % f["name"])
    return data


def decode(snapshot: dict, regmap: dict, show_hypothesis: bool = False) -> Dict[str, List[dict]]:
    regs = {r["name"]: r for r in regmap["registers"]}
    raw: Dict[int, bytes] = {int(k, 0): bytes.fromhex(v) for k, v in snapshot["registers"].items()}
    out: Dict[str, List[dict]] = {"decoded": [], "refused": [], "missing": []}
    for f in regmap["fields"]:
        reg = regs[f["register"]]
        verified = f["evidence"] in VERIFIED and reg["evidence"] in VERIFIED
        entry = {"field": f["name"], "register": reg["name"], "evidence": f["evidence"]}
        if not verified and not show_hypothesis:
            out["refused"].append(entry)
            continue
        if f["bit"] is None:
            out["refused"].append(entry)
            continue
        payload = raw.get(reg["addr"])
        if payload is None:
            out["missing"].append(entry)
            continue
        value = int.from_bytes(payload, "little")
        entry["value"] = (value >> f["bit"]) & ((1 << f["width"]) - 1)
        entry["verified"] = verified
        out["decoded"].append(entry)
    return out


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("snapshot")
    ap.add_argument("--map", default=str(DEFAULT_MAP))
    ap.add_argument("--show-hypothesis", action="store_true")
    args = ap.parse_args(argv)
    result = decode(json.loads(Path(args.snapshot).read_text()), load_map(Path(args.map)),
                    args.show_hypothesis)
    json.dump(result, sys.stdout, indent=2)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
