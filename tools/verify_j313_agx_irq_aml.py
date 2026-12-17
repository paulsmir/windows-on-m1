#!/usr/bin/env python3
"""Reject a J313 Mu whose AGX device lost one of its two interrupt lines.

The AGX ABI-admission device (AGX0, APPL0002) must list, in every _CRS
resource template:

- guest INTID 889: the m1n1 scanout broker edge (Edge, ActiveHigh, Exclusive);
- guest INTID 887: the ASC mailbox recv-not-empty line (Level, ActiveHigh,
  Exclusive), which the KMD's default-on Wom1IrqCompletion needs. Without it
  the KMD silently falls back to its spin-poll completion path (GMCPU
  2026-11-26: every standing Mu since MUANSCPPC002 lacked it).

The check works on the compiled SSDT/DSDT AML, or on a whole firmware image
(.fd): the FV's LZMA GUID-defined sections (EFI_LZMA guid ee4e5898-...) are
decompressed (EDK2 LZMA = the .lzma "alone" format) and searched as well. Interrupt resources are ACPI Extended
Interrupt descriptors (ACPI 6.5, 6.4.3.6): 0x89, length 6, flags, count 1,
GSIV (little endian). Flags bit0 consumer, bit1 edge, bit2 active-low,
bit3 shared.
"""

from __future__ import annotations

import argparse
import lzma
import uuid
from pathlib import Path

SCANOUT_GSIV = 889
MAILBOX_GSIV = 887
CONSUMER, EDGE, ACTIVE_LOW, SHARED = 0x01, 0x02, 0x04, 0x08


class AgxIrqContractError(ValueError):
    """The AML does not carry the AGX device's two interrupt lines."""


def descriptor(gsiv: int, flags: int) -> bytes:
    return bytes((0x89, 0x06, 0x00, flags, 0x01)) + gsiv.to_bytes(4, "little")


SCANOUT = descriptor(SCANOUT_GSIV, CONSUMER | EDGE)
MAILBOX = descriptor(MAILBOX_GSIV, CONSUMER)


def any_flags(gsiv: int) -> list[bytes]:
    return [descriptor(gsiv, f) for f in range(0x20) if f != (CONSUMER | EDGE if gsiv == SCANOUT_GSIV else CONSUMER)]


LZMA_SECTION_GUID = uuid.UUID("ee4e5898-3914-4259-9d6e-dc7bd79403cf").bytes_le


def expand_image(data: bytes, depth: int = 0) -> bytes:
    """Return the data plus every decompressible LZMA section in it (recursively)."""
    parts = [data]
    at = data.find(LZMA_SECTION_GUID)
    while at != -1 and depth < 3:
        start = at - 4
        size = int.from_bytes(data[start:start + 3], "little") if start >= 0 else 0
        offset = int.from_bytes(data[at + 16:at + 18], "little")
        if start >= 0 and data[start + 3] == 0x02 and size > offset:
            try:
                out = lzma.LZMADecompressor(lzma.FORMAT_ALONE).decompress(data[start + offset:start + size])
                parts.append(expand_image(out, depth + 1))
            except lzma.LZMAError:
                pass
        at = data.find(LZMA_SECTION_GUID, at + 1)
    return b"".join(parts)


def verify_aml(aml: bytes) -> dict:
    """Return counts; raise unless every 889 template also carries 887."""
    if b"APPL0002" not in aml:
        raise AgxIrqContractError("no APPL0002 (AGX0) device in this AML/image")
    scanout = aml.count(SCANOUT)
    mailbox = aml.count(MAILBOX)
    if scanout == 0:
        raise AgxIrqContractError("AGX scanout line 889 (Edge, ActiveHigh, Exclusive) missing")
    wrong = [d for d in any_flags(MAILBOX_GSIV) if d in aml]
    if wrong:
        raise AgxIrqContractError(
            f"line 887 present with the wrong trigger/polarity/sharing (flags {wrong[0][3]:#04x}); "
            "the validated form is Level, ActiveHigh, Exclusive (EXP2272/2273)")
    if mailbox == 0:
        raise AgxIrqContractError(
            "AGX mailbox line 887 (Level, ActiveHigh, Exclusive) missing: the KMD's "
            "Wom1IrqCompletion stays inert and completion falls back to the spin poll")
    if mailbox != scanout:
        raise AgxIrqContractError(
            f"887 listed {mailbox}x but 889 {scanout}x: every AGX0 resource template must carry both")
    return {"scanout_889": scanout, "mailbox_887": mailbox}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("image", type=Path, help="compiled AML (SSDT/DSDT) or the J313 .fd")
    args = parser.parse_args()
    try:
        counts = verify_aml(expand_image(args.image.read_bytes()))
    except (OSError, AgxIrqContractError) as exc:
        print(f"AGX_IRQ_AML FAIL {args.image}: {exc}")
        return 1
    print(f"AGX_IRQ_AML PASS {args.image}: 889 x{counts['scanout_889']}, 887 x{counts['mailbox_887']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
