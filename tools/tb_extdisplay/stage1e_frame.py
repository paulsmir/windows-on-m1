#!/usr/bin/env python3
"""TBX-S1e (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): after TBX-S1c3
CONFIRMED in the same proxy session (op 0x1402 succeeded), ask the external
pipe's iBoot service for HPD and modes, set power and a mode, and scan out
one solid-colour frame (proxy op 0x1404, m1n1 5d2c5b64 or later).

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1e_frame.py \\
        --max-width 1920 --colour 0x00ff8000 -o .local/tbx/TBX-S1e/frame.json

Writes (inside the op): iBoot SET_POWER / SET_MODE / SET_SURFACE to the
pipe's coprocessor, a framebuffer taken from the top of RAM, and its mapping
in dart-dcpext and dart-dispext0.  Writes <output>.pending.json before
sending; after a host failure run the same command with --recover
(read-only).  The operator looks at the monitor and records what it shows.
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
from pathlib import Path

P_TBX_DCPEXT_FRAME = 0x1404
RESULT_VERSION = 1
HEAD = ("version", "stage", "error", "hpd", "timing_cnt", "color_cnt", "width", "height", "fps",
        "bpp", "colorimetry", "encoding", "eotf", "power_ret", "set_mode_ret", "surface_ret",
        "fb_pa_lo", "fb_pa_hi", "fb_iova", "fb_size", "colour")
SIGNED = {"error", "hpd", "timing_cnt", "color_cnt", "power_ret", "set_mode_ret", "surface_ret"}
MODES = 8
WORDS = len(HEAD) + 3 * MODES
RESULT_SIZE = 4 * WORDS
STAGES = ("NONE", "CHECK", "HPD", "MODES", "POWER", "SET_MODE", "FB", "SWAP", "DONE")
HOST_TIMEOUT_S = 30  # op: <= 2 s HPD poll + power/mode/surface commands (0.5 s each) + 250 ms


def decode(raw: bytes) -> dict:
    w = struct.unpack("<%dI" % WORDS, bytes(raw[:RESULT_SIZE]))
    r = {}
    for i, k in enumerate(HEAD):
        r[k] = struct.unpack("<i", struct.pack("<I", w[i]))[0] if k in SIGNED else w[i]
    m = w[len(HEAD):]
    r["modes"] = [{"width": m[3 * i], "height": m[3 * i + 1], "fps_16_16": m[3 * i + 2]}
                  for i in range(min(MODES, max(r["timing_cnt"], 0)))]
    r["stage_name"] = STAGES[r["stage"]] if r["stage"] < len(STAGES) else "?"
    r["fps_hz"] = round(r["fps"] / 65536.0, 3)
    return r


def verdict(r: dict) -> tuple[str, list]:
    p = []
    if r["version"] != RESULT_VERSION:
        p.append("result version %d" % r["version"])
    if r["stage"] != STAGES.index("DONE"):
        p.append("stopped at %s (error %d)" % (r["stage_name"], r["error"]))
    return ("PASS" if not p else "FAIL"), p


def run(request, readmem, alloc, max_width: int, colour: int, save_pending=None) -> dict:
    buf = alloc(RESULT_SIZE)
    if save_pending:
        save_pending({"buffer": "0x%x" % buf, "max_width": max_width, "colour": colour})
    ret = request(P_TBX_DCPEXT_FRAME, max_width, colour, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    r = decode(readmem(buf, RESULT_SIZE))
    v, p = verdict(r)
    return {"request_ret": ret, "result": r, "problems": p, "verdict": v,
            "operator_must_record": "what the external monitor shows (colour, mode OSD)"}


def recover(readmem, pending: dict) -> dict:
    r = decode(readmem(int(pending["buffer"], 16), RESULT_SIZE))
    v, p = verdict(r)
    return {"request_ret": None, "recovered": True, "result": r, "problems": p, "verdict": v}


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--max-width", type=int, default=1920)
    ap.add_argument("--colour", type=lambda x: int(x, 0), default=0x00FF8000, help="BGRA word")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--recover", action="store_true")
    args = ap.parse_args(argv)
    out = Path(args.output)
    pending_path = out.with_name(out.name + ".pending.json")
    out.parent.mkdir(parents=True, exist_ok=True)

    from m1n1.setup import p, u  # noqa: E402

    if args.recover:
        result = recover(p.iface.readmem, json.loads(pending_path.read_text()))
    else:
        old = p.iface.dev.timeout
        p.iface.dev.timeout = max(old or 0, HOST_TIMEOUT_S)
        try:
            result = run(p.request, p.iface.readmem, u.malloc, args.max_width, args.colour,
                         save_pending=lambda d: pending_path.write_text(json.dumps(d) + "\n"))
        except Exception as e:  # noqa: BLE001
            print("host side failed after sending (%s); do NOT resend. Next: --recover"
                  % type(e).__name__, flush=True)
            return 3
        finally:
            p.iface.dev.timeout = old
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    out.write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["problems"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
