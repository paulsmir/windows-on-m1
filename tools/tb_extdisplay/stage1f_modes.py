#!/usr/bin/env python3
"""TBX-S1f measurement (read-only): after a successful connect in the same
proxy session (op 0x1402), dump every timing and colour mode the external
pipe's iBoot service reports (op 0x1405, m1n1 tbx/rst2-atc f344e820+).

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1f_modes.py \\
        -o .local/tbx/TBX-S1f/modes.json

Each timing gets an estimated link fit for the trained link (default 2
lanes HBR2 = 8.64 Gbit/s payload): width x height x refresh x 24 bpp x 1.12
(typical reduced-blanking overhead).  The pixel clock is not reported, so
this is an estimate; the converter's own limit (U14) is not included.
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
from pathlib import Path

P_TBX_DCPEXT_MODES = 0x1405
MAX_T, MAX_C = 64, 32
WORDS = 3 + 4 * MAX_T + 5 * MAX_C
SIZE = 4 * WORDS
BLANKING = 1.12


def decode(raw: bytes, link_gbps: float = 8.64) -> dict:
    w = struct.unpack("<%dI" % WORDS, bytes(raw[:SIZE]))
    version, nt, nc = w[0], w[1], w[2]
    timings = []
    for i in range(min(nt, MAX_T)):
        valid, width, height, fps = w[3 + 4 * i:7 + 4 * i]
        hz = fps / 65536.0
        need = width * height * hz * 24 * BLANKING / 1e9
        timings.append({"valid": bool(valid), "width": width, "height": height,
                        "hz": round(hz, 3), "est_gbps_24bpp": round(need, 2),
                        "est_fits": need <= link_gbps})
    cbase = 3 + 4 * MAX_T
    colours = [dict(zip(("valid", "colorimetry", "eotf", "encoding", "bpp"),
                        w[cbase + 5 * i:cbase + 5 * i + 5])) for i in range(min(nc, MAX_C))]
    fitting = [t for t in timings if t["valid"] and t["est_fits"]]
    best = max(fitting, key=lambda t: (t["width"] * t["height"], t["hz"]), default=None)
    return {"version": version, "timing_count": nt, "colour_count": nc, "timings": timings,
            "colours": colours, "link_gbps": link_gbps, "largest_estimated_fit": best,
            "truncated": nt > MAX_T or nc > MAX_C}


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--link-gbps", type=float, default=8.64)
    args = ap.parse_args(argv)

    from m1n1.setup import p, u  # noqa: E402

    buf = u.malloc(SIZE)
    ret = p.request(P_TBX_DCPEXT_MODES, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    out = decode(p.iface.readmem(buf, SIZE), args.link_gbps)
    out["request_ret"] = ret
    out["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(out, indent=2) + "\n")
    print("wrote", args.output, "ret", ret, "timings", out["timing_count"], "colours",
          out["colour_count"], "largest fit", out["largest_estimated_fit"])
    return 0 if ret == 0 else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
