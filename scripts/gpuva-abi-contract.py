#!/usr/bin/env python3
"""Derive and validate the GPUVA broker ABI before staging an AGX package."""

import json
import re
import sys
from pathlib import Path


def definition(path: Path, name: str) -> int:
    match = re.search(rf"^#define\s+{name}\s+(0x[0-9a-fA-F]+|[0-9]+)u\s*$",
                      path.read_text(), re.MULTILINE)
    if not match:
        raise ValueError(f"missing {name} in {path}")
    return int(match.group(1), 0)


def source_abi(root: Path) -> dict[str, int]:
    guest = definition(root / "drivers/apple-agx/shared/include/apple_agx_gpuva_broker_v5.h",
                       "AGX_GPUVA_V5_VERSION")
    host = definition(root / "m1n1_windows/src/hv_agx_gpuva_v5.h",
                      "HV_AGX_GPUVA_V5_VERSION")
    if guest != host:
        raise ValueError(f"GPUVA client/broker source mismatch: {guest}/{host}")
    hvc = definition(root / "m1n1_windows/src/hv_guest_ipa_pa.h",
                     "HV_GPUVA_ARM_CONSUMED_HVC_IMMEDIATE")
    return {"gpuva_v5_version": guest, "arm_consumed_hvc": hvc}


def check(package_path: Path, image_path: Path) -> None:
    package = json.loads(package_path.read_text(encoding="utf-8-sig"))
    image = json.loads(image_path.read_text(encoding="utf-8-sig"))
    required = package.get("requires_m1n1_abi")
    provided = image.get("provides_abi")
    if not isinstance(required, dict) or not isinstance(provided, dict):
        raise ValueError("requires_m1n1_abi/provides_abi missing")
    for name in ("gpuva_v5_version", "arm_consumed_hvc"):
        if not isinstance(required.get(name), int) or not isinstance(provided.get(name), int):
            raise ValueError(f"missing ABI field: {name}")
        if required[name] != provided[name]:
            raise ValueError(f"m1n1 ABI mismatch {name}: requires {required[name]}, provides {provided[name]}")


def require(root: Path, package_path: Path) -> dict[str, int]:
    needed = source_abi(root)
    package = json.loads(package_path.read_text(encoding="utf-8-sig"))
    existing = package.get("requires_m1n1_abi")
    if existing is not None and existing != needed:
        raise ValueError("existing package ABI requirement differs from source")
    package["requires_m1n1_abi"] = needed
    package_path.write_text(json.dumps(package, sort_keys=True, indent=2) + "\n")
    return needed


def main(argv: list[str]) -> int:
    try:
        if len(argv) == 3 and argv[1] == "source":
            print(json.dumps(source_abi(Path(argv[2])), sort_keys=True))
            return 0
        if len(argv) == 4 and argv[1] == "check":
            check(Path(argv[2]), Path(argv[3]))
            print("GPUVA ABI matched")
            return 0
        if len(argv) == 4 and argv[1] == "require":
            print(json.dumps(require(Path(argv[2]), Path(argv[3])), sort_keys=True))
            return 0
        print("usage: gpuva-abi-contract.py source ROOT | require ROOT PACKAGE_MANIFEST | check PACKAGE_MANIFEST M1N1_BUILD_INFO",
              file=sys.stderr)
        return 2
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(str(exc), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
