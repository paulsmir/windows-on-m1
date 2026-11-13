#!/usr/bin/env python3
"""Record and compare the m1n1 build identity of a standalone boot.bin.

scripts/build-standalone.sh --m1n1-source writes m1n1-build-info.json next to
boot.bin in the same shape the bench m1n1 builds use (.local/experiments/
<image>/m1n1-build-info.json: m1n1_commit, make_flags, compiler, macho_sha256).
`compare` checks a produced record against a bench record offline: same m1n1
commit, same make flags, same compiler identity and, when both carry it, the
same plain Mach-O hash.
"""

import argparse
import hashlib
import json
from pathlib import Path
import sys

# The bench make flags of the s2v3 line (m1n1-ansdirect-closedv5-scaled1-s2v3
# and EXP2392 m1n1-build-info.json "make_flags").
BENCH_MAKE_FLAGS = ("AGX_LOCAL_RESERVE_V2", "IOMFB_FULL_OWNER", "AGX_BROKER_LOCK_SPLIT",
                    "AGX_SCANOUT_TWO_LAYERS")

# Mu MacBookAirMid2020 build defines of the GPU + ANS-direct firmware
# (MUANSCPPC002 build.log); J313_AGX_G2_PROFILE stays FALSE.
MU_GPU_DIRECT_DEFINES = ("J313_AGX_ABI_ADMISSION_PROFILE", "J313_AGX_RESERVE_V2_PROFILE",
                         "J313_ANS_NATIVE_PROFILE", "J313_ANS_INSTALLED_BOOT", "J313_ANS_DIRECT")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def tree_sha256(root: Path) -> str:
    """Order-independent digest of every regular file below root."""
    digest = hashlib.sha256()
    for path in sorted(p for p in root.rglob("*") if p.is_file()):
        digest.update(path.relative_to(root).as_posix().encode() + b"\0")
        digest.update(sha256_file(path).encode() + b"\n")
    return digest.hexdigest()


def write(args) -> int:
    make_flags = {}
    for item in args.make_flag:
        name, _, value = item.partition("=")
        make_flags[name] = int(value) if value.isdigit() else value
    artifacts = {}
    for item in args.artifact:
        name, _, path = item.partition("=")
        artifacts[name] = sha256_file(Path(path))
    record = {
        "schema": 1,
        "m1n1_commit": args.m1n1_commit,
        "m1n1_version_tag": args.m1n1_version_tag,
        "make_flags": make_flags,
        "compiler": args.compiler,
        "linker": args.linker,
        "rust_fatfs_commit": args.fatfs_commit,
        "drivers_shared_sha256": tree_sha256(Path(args.drivers)),
        "launch_flags": args.launch_flags,
        "mu": ({"profile": args.mu_profile, "defines": list(MU_GPU_DIRECT_DEFINES)
                if args.mu_profile == "gpu-direct" else []}
               if args.firmware_sha256 is None else
               {"prebuilt_firmware_sha256": args.firmware_sha256}),
        "artifacts": artifacts,
    }
    if "m1n1.macho" in artifacts:
        record["macho_sha256"] = artifacts["m1n1.macho"]
    Path(args.output).write_text(json.dumps(record, indent=1, sort_keys=True) + "\n")
    return 0


def compare_records(produced: dict, bench: dict, require_macho: bool) -> list[str]:
    problems = []
    if produced.get("m1n1_commit") != bench.get("m1n1_commit"):
        problems.append(f"m1n1_commit {produced.get('m1n1_commit')} != {bench.get('m1n1_commit')}")
    produced_flags = produced.get("make_flags", {})
    bench_flags = bench.get("make_flags", {})
    if produced_flags != bench_flags:
        problems.append(f"make_flags {produced_flags} != {bench_flags}")
    compiler = produced.get("compiler", "")
    if not compiler or compiler not in bench.get("compiler", ""):
        problems.append(f"compiler {compiler!r} not in bench {bench.get('compiler')!r}")
    if require_macho or ("macho_sha256" in produced and "macho_sha256" in bench):
        if produced.get("macho_sha256") != bench.get("macho_sha256"):
            problems.append(f"macho_sha256 {produced.get('macho_sha256')} != "
                            f"{bench.get('macho_sha256')}")
    return problems


def compare(args) -> int:
    produced = json.loads(Path(args.produced).read_text())
    bench = json.loads(Path(args.bench).read_text())
    problems = compare_records(produced, bench, args.require_macho)
    for problem in problems:
        print(f"MISMATCH {problem}")
    print("BUILD_INFO_MATCH" if not problems else "BUILD_INFO_MISMATCH")
    return 1 if problems else 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    w = commands.add_parser("write")
    w.add_argument("--output", required=True)
    w.add_argument("--m1n1-commit", required=True)
    w.add_argument("--m1n1-version-tag", required=True)
    w.add_argument("--make-flag", action="append", default=[], metavar="NAME=VALUE")
    w.add_argument("--compiler", required=True)
    w.add_argument("--linker", required=True)
    w.add_argument("--fatfs-commit", required=True)
    w.add_argument("--drivers", required=True)
    w.add_argument("--launch-flags", required=True)
    w.add_argument("--mu-profile", default="default")
    w.add_argument("--firmware-sha256")
    w.add_argument("--artifact", action="append", default=[], metavar="NAME=PATH")
    c = commands.add_parser("compare")
    c.add_argument("produced")
    c.add_argument("bench")
    c.add_argument("--require-macho", action="store_true")
    args = parser.parse_args(argv)
    return write(args) if args.command == "write" else compare(args)


if __name__ == "__main__":
    sys.exit(main())
