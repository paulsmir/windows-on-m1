#!/usr/bin/env python3
"""Check the ACPI read widths the GPU-off flag (manifest bit 0x400) relies on.

m1n1 hides the AGX reserve by answering 0 to 32-bit reads of the guest base at 0x300000D10/D14.  That only holds the
GPU off while _CRS reads the base as two 32-bit halves.  If a Mu change made ACPI read it any other way, m1n1 would
return the real base and the GPU driver would start.  This checks the compiled AML, bare or inside a J313 .fd:

- one region LREG, SystemMemory, exactly 0x300000D00 + 0x28;
- every Field on it has access type DWordAcc;
- LIPL and LIPH are 32-bit fields at byte 0x10 and 0x14;
- no other AML integer points into that window.

The other half of the contract, one 64-bit read by PEI, is checked on the source (tests/test_agx_gpuoff_widths.py).
If that one changed, Mu would refuse the receipt and not boot: visible, and the GPU stays off.
"""

from __future__ import annotations

import argparse
import lzma
from pathlib import Path
import uuid

BASE, LENGTH = 0x300000D00, 0x28
DWORD_ACC = 3
LZMA_GUID = uuid.UUID("ee4e5898-3914-4259-9d6e-dc7bd79403cf").bytes_le


class WidthContractError(ValueError):
    """The AML does not read the AGX reserve base as two 32-bit halves."""


def expand_image(data: bytes, depth: int = 0) -> bytes:
    """The data plus every LZMA section in it, recursively (same method as verify_j313_agx_irq_aml.py)."""
    parts, at = [data], data.find(LZMA_GUID)
    while at != -1 and depth < 3:
        start = at - 4
        size = int.from_bytes(data[max(start, 0):start + 3], "little")
        offset = int.from_bytes(data[at + 16:at + 18], "little")
        if start >= 0 and data[start + 3] == 2 and size > offset:
            try:
                out = lzma.LZMADecompressor(lzma.FORMAT_ALONE).decompress(data[start + offset:start + size])
                parts.append(expand_image(out, depth + 1))
            except lzma.LZMAError:
                pass
        at = data.find(LZMA_GUID, at + 1)
    return b"".join(parts)


def pkg_length(data: bytes, at: int) -> tuple[int, int]:
    """AML PkgLength at `at`: (value, bytes used)."""
    extra = data[at] >> 6
    if extra == 0:
        return data[at] & 0x3F, 1
    value = data[at] & 0x0F
    for i in range(extra):
        value |= data[at + 1 + i] << (4 + 8 * i)
    return value, extra + 1


def fields(aml: bytes, at: int) -> tuple[int, dict[str, tuple[int, int]]]:
    """Decode the Field whose PkgLength starts at `at`: (access type, {name: (bit offset, bits)})."""
    size, used = pkg_length(aml, at)
    end, cursor = at + size, at + used + 4
    access = aml[cursor] & 0x0F
    cursor += 1
    bit, out = 0, {}
    while cursor < end:
        if aml[cursor] == 0x00:  # reserved
            bits, used = pkg_length(aml, cursor + 1)
            cursor += 1 + used
        elif aml[cursor] in (0x01, 0x02, 0x03):
            raise WidthContractError("LREG field list changes its access type or uses a connection")
        else:
            name = aml[cursor:cursor + 4].decode("ascii", "replace")
            bits, used = pkg_length(aml, cursor + 4)
            out[name] = (bit, bits)
            cursor += 4 + used
        bit += bits
    return access, out


def verify(aml: bytes) -> int:
    """Return the number of checked Fields; raise WidthContractError otherwise."""
    region = b"\x5b\x80LREG\x00\x0e" + BASE.to_bytes(8, "little") + b"\x0a" + bytes((LENGTH,))
    regions = aml.count(b"\x5b\x80LREG")
    if regions == 0 or aml.count(region) != regions:
        raise WidthContractError(f"region LREG is not SystemMemory {BASE:#x}+{LENGTH:#x}")
    pointers = sum(aml.count(b"\x0e" + (BASE + i).to_bytes(8, "little")) for i in range(LENGTH))
    if pointers != regions:
        raise WidthContractError("another AML object points into the AGX receipt window")
    checked, at = 0, aml.find(b"\x5b\x81")
    while at != -1:
        _, used = pkg_length(aml, at + 2)
        if aml[at + 2 + used:at + 6 + used] == b"LREG":
            access, names = fields(aml, at + 2)
            if access != DWORD_ACC:
                raise WidthContractError(f"LREG access type {access}, needs DWordAcc ({DWORD_ACC})")
            if names.get("LIPL") != (0x80, 32) or names.get("LIPH") != (0xA0, 32):
                raise WidthContractError(f"base is not two 32-bit halves: LIPL={names.get('LIPL')} LIPH={names.get('LIPH')}")
            checked += 1
        at = aml.find(b"\x5b\x81", at + 1)
    if checked != regions:
        raise WidthContractError(f"{regions} LREG region(s) but {checked} Field(s)")
    # Index/bank fields or a field alias on the region would need the name once more.
    if aml.count(b"LREG") != 2 * regions:
        raise WidthContractError("LREG is used outside its region and Field")
    return checked


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("image", type=Path, help="compiled AML or the J313 .fd")
    args = parser.parse_args()
    try:
        checked = verify(expand_image(args.image.read_bytes()))
    except (OSError, WidthContractError) as exc:
        print(f"GPU_OFF_WIDTHS FAIL {args.image}: {exc}")
        return 1
    print(f"GPU_OFF_WIDTHS PASS {args.image}: {checked} Field(s), base read as 2 x 32 bit")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
