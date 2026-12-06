#!/usr/bin/env python3
"""agx_pool_relaxed_decode.py <kmd-receipts.txt>: decode Wom1PoolRelaxedReceipt (render_pool_relaxed.h ADMISSION_POOL_RELAXED_RECEIPT,
version 1, 80 bytes) from a kit's KMD receipt dump (lines '<name> <hex>' or '<name> = <value>').
Prints one line:
  POOL_RELAXED absent                      (no receipt: an off-boot, or a relaxed boot whose worker has not staged yet)
  POOL_RELAXED version=1 enabled=1 slabs=S fallbacks=F fallback_share=F/(S+F) waste_now=W waste_peak=P
               waste_peak_share=P/(held_slabs*512) alloc_us=U alloc_ms_per_slab=U/S/1000 freed=R held_slabs=H chunked_slabs=C
  POOL_RELAXED INVALID <why>               (wrong version / size / unreadable hex)
Exit 0 for absent or a valid receipt, 1 for INVALID."""
import re
import struct
import sys

FMT = "<IIII8Q"
assert struct.calcsize(FMT) == 80


def decode(text):
    m = re.search(r"^Wom1PoolRelaxedReceipt\s+(\S+)\s*$", text, re.M)
    if not m:
        return "POOL_RELAXED absent", 0
    try:
        raw = bytes.fromhex(m.group(1))
    except ValueError:
        return "POOL_RELAXED INVALID hex", 1
    if len(raw) != 80:
        return f"POOL_RELAXED INVALID bytes={len(raw)} (want 80)", 1
    ver, size, enabled, _res, slabs, fb, wnow, wpeak, us, freed, held, chunked = struct.unpack(FMT, raw)
    if ver != 1 or size != 80:
        return f"POOL_RELAXED INVALID version={ver} bytes={size}", 1
    share = fb / (slabs + fb) if slabs + fb else 0.0
    peak_share = wpeak / (held * 512) if held else 0.0
    per = us / slabs / 1000.0 if slabs else 0.0
    return (f"POOL_RELAXED version={ver} enabled={enabled} slabs={slabs} fallbacks={fb} fallback_share={share:.4f} "
            f"waste_now={wnow} waste_peak={wpeak} waste_peak_share={peak_share:.4f} alloc_us={us} alloc_ms_per_slab={per:.3f} "
            f"freed={freed} held_slabs={held} chunked_slabs={chunked}"), 0


def main(argv):
    if len(argv) != 1:
        print(__doc__)
        return 2
    try:
        text = open(argv[0], errors="replace").read()
    except OSError as e:
        print(f"POOL_RELAXED INVALID unreadable {e.filename}")
        return 1
    line, rc = decode(text)
    print(line)
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
