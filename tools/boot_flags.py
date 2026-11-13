#!/usr/bin/env python3
"""Show or flip a launch-profile flag of an existing boot.bin.

The safe image (F1 design 4.D) is the same Stage 0, Stage 1 and Mu binaries
with HV_AUTONOMOUS_AGX_OFF set: m1n1 then publishes LADM=0 and Mu's _CRS falls
back to BAS0.  Flipping a bit changes the inner manifest, so the outer
bootstrap payload is recompressed and its CRC32 recomputed; the outer and
inner flags stay equal, as tools/pack_boot.py writes them.  The input file is
never modified; the output is written atomically.

  tools/boot_flags.py show boot.bin
  tools/boot_flags.py set agx-off boot.bin --output boot-safe.bin
  tools/boot_flags.py clear agx-off boot-safe.bin --output boot.bin
"""

import argparse
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from bootstrap_image import (BOOTSTRAP_ALIGNMENT, BOOTSTRAP_MAGIC, pack_bootstrap,  # noqa: E402
                             parse_bootstrap)
from launch_profile import (AGX_OFF_FLAG, PLATFORM_PRODUCTION_FLAG,  # noqa: E402
                            profile_from_manifest_flags)
from standalone_image import ImageError, parse_image  # noqa: E402

FLAGS = {
    "agx-off": AGX_OFF_FLAG,
    "platform-production": PLATFORM_PRODUCTION_FLAG,
}
_FLAGS_OFFSET = 12  # magic[8], format_version u16, header_size u16, flags u32


def _is_two_stage(image: bytes) -> bool:
    # Same aligned scan as parse_bootstrap(); m1n1 itself carries the magic
    # string at unaligned offsets.
    return any(image.startswith(BOOTSTRAP_MAGIC, offset)
               for offset in range(0, len(image) - len(BOOTSTRAP_MAGIC) + 1, BOOTSTRAP_ALIGNMENT))


def _describe(flags: int) -> str:
    profile = profile_from_manifest_flags(flags)
    return (f"flags=0x{flags:x} display={profile.display.value} debug={profile.debug.value} "
            f"platform={profile.platform.value} agx={profile.agx.value}")


def _with_inner_flags(inner: bytes, flags: int) -> bytes:
    manifest, _ = parse_image(inner)
    patched = bytearray(inner)
    struct.pack_into("<I", patched, manifest.manifest_offset + _FLAGS_OFFSET, flags)
    result = bytes(patched)
    decoded, _ = parse_image(result)
    assert decoded.flags == flags
    return result


def flip(image: bytes, bit: int, value: bool) -> tuple[bytes, int, int]:
    """Return (new image, old flags, new flags) for a one-stage or two-stage image."""
    if _is_two_stage(image):
        outer, inner = parse_bootstrap(image)
        inner_manifest, _ = parse_image(inner)
        if inner_manifest.flags != outer.flags:
            raise ImageError(f"outer flags 0x{outer.flags:x} != inner flags "
                             f"0x{inner_manifest.flags:x}; refusing to edit")
        old = outer.flags
        new = (old | bit) if value else (old & ~bit)
        profile_from_manifest_flags(new)
        stage0 = image[:outer.manifest_offset]
        result = pack_bootstrap(stage0, _with_inner_flags(inner, new), flags=new)
        check_outer, check_inner = parse_bootstrap(result)
        assert check_outer.flags == new and parse_image(check_inner)[0].flags == new
        return result, old, new
    manifest, _ = parse_image(image)
    old = manifest.flags
    new = (old | bit) if value else (old & ~bit)
    profile_from_manifest_flags(new)
    return _with_inner_flags(image, new), old, new


def _write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", prefix=f".{path.name}.", dir=path.parent,
                                         delete=False) as handle:
            temporary = Path(handle.name)
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, 0o644)
        os.replace(temporary, path)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=("show", "set", "clear"))
    parser.add_argument("args", nargs="+", metavar="[FLAG] IMAGE")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)

    if args.action == "show":
        if len(args.args) != 1:
            parser.error("show takes one image")
        image = Path(args.args[0]).read_bytes()
        if _is_two_stage(image):
            outer, inner = parse_bootstrap(image)
            print(f"outer: {_describe(outer.flags)} crc32={outer.crc32:08x}")
            print(f"inner: {_describe(parse_image(inner)[0].flags)}")
        else:
            print(f"image: {_describe(parse_image(image)[0].flags)}")
        print(f"SHA-256: {hashlib.sha256(image).hexdigest()}")
        return 0

    if len(args.args) != 2 or args.args[0] not in FLAGS:
        parser.error(f"{args.action} takes a flag ({', '.join(FLAGS)}) and an image")
    if args.output is None:
        parser.error("--output is required; the input image is never edited in place")
    source = Path(args.args[1])
    if args.output.resolve() == source.resolve():
        parser.error("--output must differ from the input image")
    result, old, new = flip(source.read_bytes(), FLAGS[args.args[0]], args.action == "set")
    _write_atomic(args.output, result)
    print(f"input : {_describe(old)}")
    print(f"output: {_describe(new)}")
    print(f"output: {args.output}")
    print(f"SHA-256: {hashlib.sha256(result).hexdigest()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
