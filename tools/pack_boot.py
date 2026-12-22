#!/usr/bin/env python3
"""Build an atomic, self-validating standalone boot.bin."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from guest_layout import load_layout
from dataclasses import replace
from launch_profile import (AGX_OFF_CODE_MARKER, Debug, Display, STANDALONE_M1N1_BUILD_FLAGS, WIFI_PCIE_CODE_MARKER, parse_profile,
                            working_profile)
from bootstrap_image import pack_bootstrap, parse_bootstrap
from standalone_image import IMAGE_ALIGNMENT, ImageError, pack_image, parse_image
from tools.verify_j313_agx_gpuoff_widths import WidthContractError, expand_image, verify as verify_gpuoff_widths


def describe_stages(stage0: bytes, stage1: bytes) -> dict:
    stage0_hash = hashlib.sha256(stage0).hexdigest()
    stage1_hash = hashlib.sha256(stage1).hexdigest()
    if stage0_hash == stage1_hash:
        raise ImageError("stage-0 and stage-1 identities must differ")
    return {
        "stage0": {"role": "bootstrap", "sha256": stage0_hash, "size": len(stage0)},
        "stage1": {"role": "hypervisor", "sha256": stage1_hash, "size": len(stage1)},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    m1n1_group = parser.add_mutually_exclusive_group(required=True)
    m1n1_group.add_argument("--m1n1", type=Path,
                            help="raw m1n1 for the legacy direct standalone image")
    m1n1_group.add_argument("--stage1-m1n1", type=Path,
                            help="raw inner m1n1 for a two-stage image")
    parser.add_argument("--stage0-m1n1", type=Path,
                        help="raw outer m1n1 that validates and chainloads Stage 1")
    parser.add_argument("--firmware", type=Path, required=True)
    parser.add_argument("--layout", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--source-commit")
    parser.add_argument("--compiler")
    parser.add_argument("--display", choices=[value.value for value in Display], default="physical")
    parser.add_argument("--debug", choices=[value.value for value in Debug], default="off")
    parser.add_argument("--working-profile", action="store_true",
                        help="add the bench working-profile knobs (ANS-DIRECT, AGX G2 broker, "
                             "CPPC, expanded RAM, P-cluster P12) to the manifest flags")
    parser.add_argument("--no-wifi-pcie", action="store_true",
                        help="with --working-profile: leave the Wi-Fi/BT APCIE bit 0x200 off (default on)")
    parser.add_argument("--gpu-off", action="store_true",
                        help="with --working-profile: set the GPU-off escape bit 0x400 (Windows boots, AppleAgx "
                             "refuses to start)")
    parser.add_argument("--m1n1-build-flags",
                        help="with --working-profile: the m1n1 make flags of the stage images, space separated; "
                             "must equal launch_profile.STANDALONE_M1N1_BUILD_FLAGS (recorded in BUILD-METADATA)")
    parser.add_argument("--firmware-sha256",
                        help="refuse to pack unless the Mu FD hashes to this pinned value")
    args = parser.parse_args()

    layout = load_layout(args.layout)
    profile = parse_profile(display=args.display, debug=args.debug)
    build_flags = None
    if args.working_profile:
        profile = working_profile(profile)
        if args.no_wifi_pcie:
            profile = replace(profile, wifi_pcie=False)
        if args.gpu_off:
            profile = replace(profile, agx_off=True)
        if args.m1n1_build_flags is None:
            parser.error("--working-profile requires --m1n1-build-flags")
        build_flags = args.m1n1_build_flags.split()
        if sorted(build_flags) != sorted(STANDALONE_M1N1_BUILD_FLAGS) or len(set(build_flags)) != len(build_flags):
            raise ImageError("m1n1 build flags differ from the standalone set: "
                             f"extra {sorted(set(build_flags) - set(STANDALONE_M1N1_BUILD_FLAGS))} missing "
                             f"{sorted(set(STANDALONE_M1N1_BUILD_FLAGS) - set(build_flags))}")
    elif args.no_wifi_pcie or args.gpu_off or args.m1n1_build_flags is not None:
        parser.error("--no-wifi-pcie, --gpu-off and --m1n1-build-flags need --working-profile")
    firmware_bytes = args.firmware.read_bytes()
    firmware_sha256 = hashlib.sha256(firmware_bytes).hexdigest()
    if args.firmware_sha256 is not None and firmware_sha256 != args.firmware_sha256.strip().lower():
        raise ImageError(
            f"firmware hash mismatch: {firmware_sha256} != {args.firmware_sha256}")
    # The FD is placed at layout.firmware_base by both launch paths; it must fit
    # the window the layout reserves (and the FDF Size the Mu build declares).
    if len(firmware_bytes) > layout.firmware_max_size:
        raise ImageError(
            f"firmware is 0x{len(firmware_bytes):x} bytes, larger than the layout window "
            f"0x{layout.firmware_max_size:x}")
    if args.stage0_m1n1 is not None and args.stage1_m1n1 is None:
        parser.error("--stage0-m1n1 requires --stage1-m1n1")
    if args.stage1_m1n1 is not None and args.stage0_m1n1 is None:
        parser.error("--stage1-m1n1 requires --stage0-m1n1")

    m1n1_path = args.stage1_m1n1 or args.m1n1
    m1n1 = m1n1_path.read_bytes()
    if profile.wifi_pcie and WIFI_PCIE_CODE_MARKER not in m1n1:
        raise ImageError("Wi-Fi/BT bit 0x200 requested but the m1n1 image lacks the M2 Wi-Fi code "
                         "(built without STANDALONE_PROFILE=1 or WIFI_PCIE_LINK=1); use --no-wifi-pcie or rebuild")
    if profile.agx_off and AGX_OFF_CODE_MARKER not in m1n1:
        raise ImageError("GPU-off bit 0x400 requested but the m1n1 image lacks the M4 GPU-off code")
    if profile.agx_off:
        try:
            verify_gpuoff_widths(expand_image(firmware_bytes))
        except WidthContractError as exc:
            raise ImageError(f"GPU-off bit 0x400 would not hold with this Mu: {exc}") from exc
    if len(m1n1) % IMAGE_ALIGNMENT:
        raise ImageError(
            "m1n1 input does not end at its 16 KiB-aligned _payload_start; "
            "use the raw m1n1.bin build artifact"
        )
    inner = pack_image(
        m1n1,
        firmware_bytes,
        layout_version=layout.layout_version,
        flags=profile.manifest_flags,
    )
    inner_manifest, firmware = parse_image(inner)
    outer_manifest = None
    stages = None
    if args.stage0_m1n1 is not None:
        stage0 = args.stage0_m1n1.read_bytes()
        if len(stage0) % IMAGE_ALIGNMENT:
            raise ImageError(
                "Stage 0 input does not end at its 16 KiB-aligned _payload_start; "
                "use the raw m1n1.bin build artifact"
            )
        stages = describe_stages(stage0, m1n1)
        image = pack_bootstrap(stage0, inner, flags=profile.manifest_flags)
        outer_manifest, decoded_inner = parse_bootstrap(image)
        decoded_manifest, decoded_firmware = parse_image(decoded_inner)
        assert decoded_manifest == inner_manifest
        assert decoded_firmware == firmware
    else:
        image = inner

    args.output.parent.mkdir(parents=True, exist_ok=True)
    temporary_path = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", prefix=f".{args.output.name}.", dir=args.output.parent, delete=False
        ) as temporary:
            temporary_path = Path(temporary.name)
            temporary.write(image)
            temporary.flush()
            os.fsync(temporary.fileno())
        os.chmod(temporary_path, 0o644)
        os.replace(temporary_path, args.output)
        temporary_path = None
    finally:
        if temporary_path is not None:
            temporary_path.unlink(missing_ok=True)

    digest = hashlib.sha256(image).hexdigest()
    if stages is not None:
        metadata = {
            "format_version": 1,
            "image": {"sha256": digest, "size": len(image)},
            "source_commit": args.source_commit,
            "compiler": args.compiler,
            "manifest_flags": f"0x{profile.manifest_flags:x}",
            "m1n1_build_flags": build_flags,
            "wifi_pcie": profile.wifi_pcie,
            "gpu_off": profile.agx_off,
            "layout_version": layout.layout_version,
            "firmware": {"sha256": firmware_sha256, "size": len(firmware_bytes)},
            **stages,
        }
        (args.output.parent / "BUILD-METADATA.json").write_text(
            json.dumps(metadata, indent=2, sort_keys=True) + "\n"
        )
    print(f"output: {args.output}")
    print(f"size: {len(image)} bytes")
    if outer_manifest is not None:
        print(f"outer manifest offset: 0x{outer_manifest.manifest_offset:x}")
        print(f"outer payload offset: 0x{outer_manifest.payload_offset:x}")
        print(f"outer CRC32: {outer_manifest.crc32:08x}")
        print(f"inner manifest offset: 0x{inner_manifest.manifest_offset:x}")
        print(f"inner payload offset: 0x{inner_manifest.payload_offset:x}")
    else:
        print(f"manifest offset: 0x{inner_manifest.manifest_offset:x}")
        print(f"payload offset: 0x{inner_manifest.payload_offset:x}")
    print(f"firmware CRC32: {inner_manifest.crc32:08x}")
    print(f"profile: display={profile.display.value} debug={profile.debug.value} "
          f"flags=0x{profile.manifest_flags:x}")
    if args.working_profile:
        print(f"working profile: ans_direct={int(profile.ans_direct)} "
              f"agx_g2_broker={int(profile.agx_g2_broker)} cppc={int(profile.cppc)} "
              f"expanded_ram={int(profile.expanded_ram)} pcpu_pstate={profile.pcpu_pstate} "
              f"wifi_pcie={int(profile.wifi_pcie)} gpu_off={int(profile.agx_off)}")
        print(f"m1n1 build flags: {' '.join(build_flags)}")
    print(f"firmware SHA-256: {firmware_sha256}")
    print(f"SHA-256: {digest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
