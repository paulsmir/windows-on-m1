#!/usr/bin/env python3
"""C4 read-back decoder: Wom1TaCoreMaskSent from a kmd-receipts dump ("Name hex" lines).
Value (backend_platform_windows.c, C4): u32 {version 1, receipt, refusal, packed0, packed1, sent0, sent1, jobs};
receipt = ADMISSION_GPU_PERF_TACM_APPLIED 0x02000000 / _IGNORED 0x04000000; refusal 0 ok, 1 topology, 2 object,
3 layout (apple_agx_ta_core_mask.h). Prints TACM_SENT and TACM_VERDICT APPLIED (sent == packed == --expect, jobs > 0) /
MISMATCH / REFUSED / ABSENT.
usage: agx_tacm_decode.py kmd-receipts.txt [--expect 0xfe]"""
import argparse
import struct
import sys

REFUSAL = {0: "ok", 1: "topology", 2: "object", 3: "layout"}


def decode(path, expect=0xfe, out=sys.stdout):
    blob = None
    for line in open(path, encoding="utf-8", errors="replace"):
        f = line.split()
        if len(f) == 2 and f[0] == "Wom1TaCoreMaskSent":
            blob = bytes.fromhex(f[1])
    if blob is None or len(blob) < 32:
        print("TACM_VERDICT ABSENT (no Wom1TaCoreMaskSent)", file=out)
        return "ABSENT"
    ver, rec, ref, p0, p1, s0, s1, jobs = struct.unpack_from("<8I", blob)
    print(f"TACM_SENT version {ver} receipt {rec:#010x} refusal {REFUSAL.get(ref, ref)} packed {p0:#x} {p1:#x} "
          f"sent {s0:#x} {s1:#x} jobs {jobs}", file=out)
    if ref or rec & 0x04000000:
        v = "REFUSED"
    elif rec & 0x02000000 and jobs and (s0, s1) == (p0, p1) and p0 == expect and p1 == 0:
        v = "APPLIED"
    else:
        v = "MISMATCH"
    print(f"TACM_VERDICT {v} (expect {expect:#x})", file=out)
    return v


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("receipts")
    ap.add_argument("--expect", type=lambda x: int(x, 0), default=0xfe)
    a = ap.parse_args(argv)
    return 0 if decode(a.receipts, a.expect) == "APPLIED" else 1


if __name__ == "__main__":
    sys.exit(main())
