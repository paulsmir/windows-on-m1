#!/usr/bin/env python3
"""TBX-S1c (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): at the m1n1 proxy,
after TBX-S1b put a port's ATC PHY into DP mode, boot the external pipe's
coprocessor, CONNECT its DPTX port 0 to that ATC PHY, REQUEST the display,
raise HPD, let the firmware make its PHY AP calls for a bounded time, and
record what came back.

Prerequisites in the same proxy session, in this order:
  1. the TBX m1n1 build (tbx/bench-atc a2bb4c7b or later) is chainloaded,
     so proxy ops 0x1400 and 0x1402 exist;
  2. TBX-S0c attached the port and TBX-S1b returned PASS on it.

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1c_dcpext_connect.py \\
        --port 1 -o .local/tbx/TBX-S1c/port1.json

Writes: only through the one m1n1 request P_TBX_DCPEXT_CONNECT (0x1402),
which powers and boots the pipe's coprocessor, maps any firmware segment
iBoot left unmapped into the pipe's own DART, and talks to the firmware
(CONNECT, REQUEST_DISPLAY, SET_HPD; AP calls answered by the ATC DPTX
backend, which only sets the link rate).  The panel's DCP, its DARTs and
dcp.c state are not touched.  One call per boot (a second returns -1100).
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
from pathlib import Path

P_TBX_DCPEXT_CONNECT = 0x1402
RESULT_VERSION = 2

# struct tbx_dcpext_result (m1n1 src/tbx_dcpext.h), 27 little-endian words.
FIELDS = (
    ("version", "I"), ("stage", "I"), ("error", "i"), ("pipe", "I"),
    ("atc_instance", "I"), ("dcp_output", "I"), ("max_lanes", "I"),
    ("connect_ret", "i"), ("request_ret", "i"), ("hpd_ret", "i"),
    ("ib_hpd", "i"), ("ib_timing_modes", "i"), ("ib_color_modes", "i"),
    ("pump_ms", "I"), ("fw_mappings_created", "I"),
    # struct dptx_phy_trace
    ("activate_calls", "I"), ("activate_ret", "i"), ("lane_calls", "I"),
    ("last_lanes", "I"), ("lane_ret", "i"), ("rate_calls", "I"),
    ("last_rate_mbps", "I"), ("rate_ret", "i"),
    ("connect_sent_target", "I"), ("connect_resp_target", "I"), ("connect_resp_unk", "I"),
    ("deadline_hit", "I"),
)
RESULT_FMT = "<" + "".join(f for _, f in FIELDS)
RESULT_SIZE = struct.calcsize(RESULT_FMT)

STAGES = ("NONE", "CONFIG", "POWER", "DART", "FW_MAP", "RTKIT", "AFK", "PHY",
          "ENDPOINTS", "CONNECT", "HPD", "PUMP", "DONE")
STAGE_DONE = STAGES.index("DONE")


def decode(raw: bytes) -> dict:
    vals = struct.unpack(RESULT_FMT, raw[:RESULT_SIZE])
    out = {name: v for (name, _), v in zip(FIELDS, vals)}
    out["stage_name"] = STAGES[out["stage"]] if out["stage"] < len(STAGES) else "?"
    return out


def remote_port_word(core: int, atc: int, die: int) -> int:
    """m1n1 C encoding (dptx_port_ep.h): core[3:0] | dfp[7:4] | die[11:8] | bit 15."""
    return (core & 0xF) | ((atc & 0xF) << 4) | ((die & 0xF) << 8) | (1 << 15)


def verdict(r: dict, expected_lanes: int) -> tuple[str, list[str], dict, str]:
    """Checkpoint = coprocessor up within the deadline, ATC backend bound
    with the alt-mode lanes, CONNECT echoed (reply target == sent target,
    the Asahi dptxep.c rule; the reply's unk is recorded, m1n1 C wants
    0x100, Asahi sends 0 and accepts any), REQUEST_DISPLAY and SET_HPD
    accepted.  Without the display-crossbar route (U16) the sink's AUX may
    be unreachable, so "CONNECT without AUX" (no link-rate call, no modes)
    is an accepted, informative outcome, not a failure."""
    problems = []
    if r["version"] != RESULT_VERSION:
        problems.append("result version %d" % r["version"])
    if r["deadline_hit"]:
        problems.append("RTKit deadline expired at %s" % r["stage_name"])
    if r["stage"] != STAGE_DONE:
        problems.append("stopped at %s (error %d)" % (r["stage_name"], r["error"]))
    if r["max_lanes"] != expected_lanes:
        problems.append("ATC backend lanes %d != alt-mode %d" % (r["max_lanes"], expected_lanes))
    if r["dcp_output"] != r["atc_instance"]:
        problems.append("DFP field %d != ATC instance %d" % (r["dcp_output"], r["atc_instance"]))
    if r["stage"] >= STAGES.index("HPD"):
        if r["connect_resp_target"] != r["connect_sent_target"] or not r["connect_sent_target"]:
            problems.append("CONNECT not echoed (sent 0x%x, reply 0x%x): U5, next try the "
                            "proxyclient encoding" % (r["connect_sent_target"], r["connect_resp_target"]))
        if r["request_ret"] != 0:
            problems.append("REQUEST_DISPLAY ret %d" % r["request_ret"])
        if r["hpd_ret"] != 0:
            problems.append("SET_HPD ret %d" % r["hpd_ret"])
    observed = {
        "connect_unk": "0x%x" % r["connect_resp_unk"],
        "m1n1_connect_rule_ok": r["connect_ret"] == 0,
        "ap_activate": r["activate_calls"] > 0,
        "ap_link_rate": r["rate_calls"] > 0 and r["rate_ret"] == 0,
        "iboot_hpd_with_modes": r["ib_hpd"] == 1 and r["ib_timing_modes"] > 0,
    }
    if problems:
        outcome = "FAIL"
    elif observed["iboot_hpd_with_modes"]:
        outcome = "CONNECT_AUX_MODES"
    elif observed["ap_link_rate"] or observed["ap_activate"]:
        outcome = "CONNECT_AP_CALLS"
    else:
        outcome = "CONNECT_NO_AUX"
    return ("PASS" if not problems else "FAIL"), problems, observed, outcome


def run(request, readmem, alloc, contract: dict, port: int, s1b: dict, pump_ms: int,
        pipe: int = 0) -> dict:
    atc = contract["ports"][port]["atc_phy"]["instance"]
    if s1b.get("verdict") != "PASS" or s1b.get("atc_instance") != atc:
        raise SystemExit("TBX-S1b did not PASS on ATC %d in this session" % atc)
    expected_lanes = 2 if s1b["mode"] == 3 else 4  # USB3_DP pin D : DP pin C/E
    die = contract["ports"][port].get("die", 0)
    buf = alloc(0x100)
    ret = request(P_TBX_DCPEXT_CONNECT, pipe, atc, pump_ms, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    r = decode(readmem(buf, RESULT_SIZE))
    v, problems, observed, outcome = verdict(r, expected_lanes)
    return {"port": port, "pipe": pipe, "atc_instance": atc, "request_ret": ret,
            "remote_port_word": "0x%04x" % remote_port_word(0, atc, die),
            "expected_lanes": expected_lanes, "result": r, "observed": observed,
            "problems": problems, "verdict": v, "outcome": outcome}


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1)
    ap.add_argument("--s1b-json", default=None, help="default .local/tbx/TBX-S1b/port<N>.json")
    ap.add_argument("--pump-ms", type=int, default=3000)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)

    from m1n1.setup import p, u  # noqa: E402  (connects to the proxy)

    contract = json.loads(Path(args.contract).read_text())
    s1b_path = Path(args.s1b_json or ".local/tbx/TBX-S1b/port%d.json" % args.port)
    s1b = json.loads(s1b_path.read_text())
    result = run(p.request, p.iface.readmem, u.malloc, contract, args.port, s1b, args.pump_ms)
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["outcome"], result["problems"],
          result["observed"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
