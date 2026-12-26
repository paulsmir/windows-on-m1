#!/usr/bin/env python3
"""TBX-S1e (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): after TBX-S1c3
CONFIRMED in the same proxy session (op 0x1402 succeeded), ask the external
pipe's iBoot service for HPD and modes, set power and a mode, and scan out
one solid-colour frame (proxy op 0x1404; v2 = m1n1 c5233f1d: SET_MODE waits
up to --mode-timeout-ms, Asahi 8500, answering the DPTX AP calls meanwhile).

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1e_frame.py \\
        --max-width 1920 --colour 0x00ff8000 --mode-timeout-ms 8500 -o .local/tbx/TBX-S1e2/frame.json

Panel guard as in stage1c: the regions the external display node shares
with the panel are read twice before and once after the op; a changed
stable word is a stop.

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
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tb_extdisplay.stage1c_dcpext_connect import (  # noqa: E402
    AP_CALL_NAMES, compare_snapshots, live_displays, shared_regions)

P_TBX_DCPEXT_FRAME = 0x1404
RESULT_VERSION = 2
ACCEPTED_VERSIONS = (1, 2)
HEAD = ("version", "stage", "error", "hpd", "timing_cnt", "color_cnt", "width", "height", "fps",
        "bpp", "colorimetry", "encoding", "eotf", "power_ret", "set_mode_ret", "surface_ret",
        "fb_pa_lo", "fb_pa_hi", "fb_iova", "fb_size", "colour")
SIGNED = {"error", "hpd", "timing_cnt", "color_cnt", "power_ret", "set_mode_ret", "surface_ret"}
MODES = 8
TAIL = ("mode_timeout_ms", "set_mode_us", "calls_served_mode", "call_first", "call_count",
        "deadline_hit")
CALL_WINDOW = 32
WORDS = len(HEAD) + 3 * MODES + len(TAIL) + CALL_WINDOW
WORDS_BY_VERSION = {1: len(HEAD) + 3 * MODES, 2: WORDS}
RESULT_SIZE = 4 * WORDS
STAGES = ("NONE", "CHECK", "HPD", "MODES", "POWER", "SET_MODE", "FB", "SWAP", "DONE")
HOST_MARGIN_S = 20  # op: <= 2 s HPD poll + commands + SET_MODE wait + 250 ms; op deadline 4 s + mode wait


def decode(raw: bytes) -> dict:
    raw = bytes(raw[:RESULT_SIZE]).ljust(RESULT_SIZE, b"\0")
    n = WORDS_BY_VERSION.get(struct.unpack_from("<I", raw)[0], WORDS)
    w = struct.unpack("<%dI" % WORDS, raw[:4 * n] + bytes(RESULT_SIZE - 4 * n))
    r = {}
    for i, k in enumerate(HEAD):
        r[k] = struct.unpack("<i", struct.pack("<I", w[i]))[0] if k in SIGNED else w[i]
    m = w[len(HEAD):len(HEAD) + 3 * MODES]
    r["modes"] = [{"width": m[3 * i], "height": m[3 * i + 1], "fps_16_16": m[3 * i + 2]}
                  for i in range(min(MODES, max(r["timing_cnt"], 0)))]
    t = w[len(HEAD) + 3 * MODES:]
    for i, k in enumerate(TAIL):
        r[k] = t[i]
    calls = []
    for i in range(min(max(r["call_count"] - r["call_first"], 0), CALL_WINDOW)):
        x = t[len(TAIL) + i]
        idx = x >> 24
        calls.append({"call": AP_CALL_NAMES[idx] if idx < len(AP_CALL_NAMES) else "IDX_%d" % idx,
                      "t_us": (x & 0xFFFFFF) * 10})
    r["calls"] = calls
    r["stage_name"] = STAGES[r["stage"]] if r["stage"] < len(STAGES) else "?"
    r["fps_hz"] = round(r["fps"] / 65536.0, 3)
    return r


def verdict(r: dict) -> tuple[str, list]:
    p = []
    if r["version"] not in ACCEPTED_VERSIONS:
        p.append("result version %d" % r["version"])
    if r["stage"] != STAGES.index("DONE"):
        p.append("stopped at %s (error %d)" % (r["stage_name"], r["error"]))
    if r.get("deadline_hit"):
        p.append("frame op RTKit deadline expired")
    return ("PASS" if not p else "FAIL"), p


def observe(r: dict) -> dict:
    """What the SET_MODE wait looked like (EXP2443: -110 after 500 ms)."""
    link = [c for c in r["calls"] if c["call"] in ("WILL_CHANGE_LINK_CONFIG", "SET_LINK_RATE",
                                                   "SET_ACTIVE_LANE_COUNT", "DID_CHANGE_LINK_CONFIG")]
    return {"set_mode_ms": round(r["set_mode_us"] / 1000.0, 3),
            "mode_timeout_ms": r["mode_timeout_ms"],
            "calls_served_during_set_mode": r["calls_served_mode"],
            "link_retrain_calls": [c["call"] for c in link],
            "set_mode_outcome": ("OK" if r["set_mode_ret"] == 0 else
                                 "TIMEOUT" if r["set_mode_ret"] == -110 else
                                 "ERROR %d" % r["set_mode_ret"])}


def pack_limits(max_width: int, max_height: int = 0) -> int:
    """op 0x1404 argument 0: width cap in bits 15:0, optional height cap in 31:16."""
    if not 0 < max_width <= 0xFFFF or not 0 <= max_height <= 0xFFFF:
        raise SystemExit("max width/height out of range")
    return max_height << 16 | max_width


def run(request, readmem, alloc, max_width: int, colour: int, mode_timeout_ms: int,
        regions=None, snapshot=None, settle=time.sleep, save_pending=None) -> dict:
    if not regions or snapshot is None:
        raise SystemExit("panel guard: shared regions and a snapshot reader are required")
    before1 = snapshot(regions)
    settle(0.1)
    before2 = snapshot(regions)
    buf = alloc(RESULT_SIZE)
    pending = {"buffer": "0x%x" % buf, "max_width": max_width, "colour": colour,
               "mode_timeout_ms": mode_timeout_ms, "regions": [[a, sz, o] for a, sz, o in regions],
               "before1": {"0x%x" % a: v.hex() for a, v in before1.items()},
               "before2": {"0x%x" % a: v.hex() for a, v in before2.items()}}
    if save_pending:
        save_pending(pending)
    print("guard before-reads done; sending 0x%x (result buffer 0x%x)" % (P_TBX_DCPEXT_FRAME, buf),
          flush=True)
    ret = request(P_TBX_DCPEXT_FRAME, max_width, colour, buf, mode_timeout_ms)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    return finish(pending, ret, readmem(buf, RESULT_SIZE), snapshot(regions))


def finish(pending: dict, request_ret, raw: bytes, after: dict) -> dict:
    regions = [tuple(x) for x in pending["regions"]]
    unhex = lambda d: {int(k, 16): bytes.fromhex(v) for k, v in d.items()}  # noqa: E731
    guard = compare_snapshots(regions, unhex(pending["before1"]), unhex(pending["before2"]), after)
    r = decode(raw)
    v, p = verdict(r)
    if guard["changed_count"]:
        p.append("shared region changed: %d stable words (stop)" % guard["changed_count"])
        v = "FAIL"
    return {"request_ret": request_ret, "result": r, "observed": observe(r), "panel_guard": guard,
            "problems": p, "verdict": v,
            "operator_must_record": "what the external monitor shows (colour, mode OSD)"}


def recover(readmem, snapshot, pending: dict) -> dict:
    regions = [tuple(x) for x in pending["regions"]]
    out = finish(pending, None, readmem(int(pending["buffer"], 16), RESULT_SIZE), snapshot(regions))
    out["recovered"] = True
    out["problems"].append("guard after-reads taken in the recovery session")
    return out


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--max-width", type=int, default=1920)
    ap.add_argument("--max-height", type=int, default=0,
                    help="cap the timing height (image 13f1c582+); 0 = no cap")
    ap.add_argument("--colour", type=lambda x: int(x, 0), default=0x00FF8000, help="BGRA word")
    ap.add_argument("--mode-timeout-ms", type=int, default=8500, help="0 = v1 behaviour (500 ms)")
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--recover", action="store_true")
    args = ap.parse_args(argv)
    out = Path(args.output)
    pending_path = out.with_name(out.name + ".pending.json")
    out.parent.mkdir(parents=True, exist_ok=True)

    from m1n1.setup import p, u  # noqa: E402

    def snapshot_with(scratch):
        def snapshot(regs):
            res = {}
            for addr, size, _ in regs:
                p.memcpy32(scratch, addr, size)
                res[addr] = p.iface.readmem(scratch, size)
            return res
        return snapshot

    if args.recover:
        pending = json.loads(pending_path.read_text())
        regs = [tuple(x) for x in pending["regions"]]
        result = recover(p.iface.readmem, snapshot_with(u.malloc(max(s for _, s, _ in regs))), pending)
    else:
        contract = json.loads(Path(args.contract).read_text())
        ext_path = contract["pipes"][0]["disp"]["path"]
        regions = shared_regions(ext_path, live_displays(u.adt))
        if not regions:
            raise SystemExit("panel guard: no shared regions found")
        snapshot = snapshot_with(u.malloc(max(size for _, size, _ in regions)))
        old = p.iface.dev.timeout
        p.iface.dev.timeout = max(old or 0, 4 + args.mode_timeout_ms / 1000.0 + HOST_MARGIN_S)
        try:
            result = run(p.request, p.iface.readmem, u.malloc,
                         pack_limits(args.max_width, args.max_height), args.colour,
                         args.mode_timeout_ms, regions=regions, snapshot=snapshot,
                         save_pending=lambda d: pending_path.write_text(json.dumps(d) + "\n"))
        except Exception as e:  # noqa: BLE001
            print("host side failed after sending (%s); do NOT resend. Next: --recover"
                  % type(e).__name__, flush=True)
            return 3
        finally:
            p.iface.dev.timeout = old
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    out.write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["problems"], result["observed"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
