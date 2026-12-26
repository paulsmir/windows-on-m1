#!/usr/bin/env python3
"""TBX-S1c (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): at the m1n1 proxy,
after TBX-S1b put a port's ATC PHY into DP mode, boot the external pipe's
coprocessor, CONNECT its DPTX port 0 to that ATC PHY, REQUEST the display,
raise HPD, let the firmware make its PHY AP calls for a bounded time, and
record what came back.

Prerequisites in the same proxy session, in this order:
  1. the TBX m1n1 build (tbx/bench-atc 5327f103 or later) is chainloaded,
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

Read-only panel guard: the external pipe's display node lists register
regions that the panel's display node lists too (J313: 0x23b3d0000,
0x23b738000, 0x23bc3c000).  They are found in the live ADT (u.adt), read
twice before the request (32-bit reads, m1n1 memcpy32 into a RAM buffer)
to mark words that change on their own, and once after.  A stable word
that changed is a stop: verdict FAIL, "shared region changed".
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
import time
from pathlib import Path

P_TBX_DCPEXT_CONNECT = 0x1402
RESULT_VERSION = 5
ACCEPTED_VERSIONS = (3, 4, 5)  # v3 709b939f (S1c2), v4 9f5876e8, v5 e849f8d2+ (call log)
F_SERVE_CALLS_IN_WAIT = 1
F_HPD_AFTER_LINKCFG = 2  # image 5d2c5b64+: SET_HPD after link configuration (Asahi order)

# struct tbx_dcpext_result (m1n1 src/tbx_dcpext.h), 63 little-endian words (v5).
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
    ("activate_first_lo", "I"), ("activate_first_hi", "I"),
    ("rate_first_lo", "I"), ("rate_first_hi", "I"),
    ("connect_sent_target", "I"), ("connect_resp_target", "I"), ("connect_resp_unk", "I"),
    ("deadline_hit", "I"),
    ("t_connect_us", "I"), ("t_request_done_us", "I"), ("t_hpd_done_us", "I"),
    ("t_activate_us", "I"), ("t_rate_us", "I"),
    ("flags", "I"), ("calls_served_in_wait", "I"),
    ("call_count", "I"),
) + tuple(("call_log_%d" % i, "I") for i in range(24))
CALL_LOG_LEN = 24
# m1n1 src/dcp/dptx_port_ep.h enum dptx_apcall
AP_CALL_NAMES = (
    "ACTIVATE", "DEACTIVATE", "GET_MAX_DRIVE_SETTINGS", "SET_DRIVE_SETTINGS",
    "GET_DRIVE_SETTINGS", "WILL_CHANGE_LINK_CONFIG", "DID_CHANGE_LINK_CONFIG",
    "GET_MAX_LINK_RATE", "GET_LINK_RATE", "SET_LINK_RATE", "GET_MAX_LANE_COUNT",
    "GET_ACTIVE_LANE_COUNT", "SET_ACTIVE_LANE_COUNT", "GET_SUPPORTS_DOWN_SPREAD",
    "GET_DOWN_SPREAD", "SET_DOWN_SPREAD", "GET_SUPPORTS_LANE_MAPPING", "SET_LANE_MAP",
    "GET_SUPPORTS_HPD", "FORCE_HOTPLUG_DETECT", "INACTIVE_SINK_DETECTED",
    "SET_TILED_DISPLAY_HINTS", "DEVICE_NOT_RESPONDING", "DEVICE_BUSY_TIMEOUT",
    "DEVICE_NOT_STARTED")
LINK_CONFIG_CALLS = {"WILL_CHANGE_LINK_CONFIG", "DID_CHANGE_LINK_CONFIG", "SET_LINK_RATE",
                     "SET_ACTIVE_LANE_COUNT"}
LINK_CONFIG_WINDOW_US = 2_000_000  # Asahi dcp.c DPTX_CONNECT_TIMEOUT (2 s after REQUEST_DISPLAY)
NO_TIME = 0xFFFFFFFF
BOOT_BUDGET_S = 5      # m1n1 TBX_DCPEXT_BOOT_BUDGET_MS
DEADLINE_SLACK_S = 2   # m1n1 op deadline = boot budget + pump + 2 s
HOST_MARGIN_S = 15
RESULT_FMT = "<" + "".join(f for _, f in FIELDS)
RESULT_SIZE = struct.calcsize(RESULT_FMT)
WORDS_BY_VERSION = {3: 36, 4: 38, 5: 63}

STAGES = ("NONE", "CONFIG", "POWER", "DART", "FW_MAP", "RTKIT", "AFK", "PHY",
          "ENDPOINTS", "CONNECT", "HPD", "PUMP", "DONE")
STAGE_DONE = STAGES.index("DONE")


def decode(raw: bytes) -> dict:
    raw = bytes(raw[:RESULT_SIZE]).ljust(RESULT_SIZE, b"\0")
    words = WORDS_BY_VERSION.get(struct.unpack_from("<I", raw)[0], len(FIELDS))
    raw = raw[:4 * words] + bytes(RESULT_SIZE - 4 * words)  # older blocks: missing words = 0
    vals = struct.unpack(RESULT_FMT, raw)
    out = {name: v for (name, _), v in zip(FIELDS, vals)}
    calls = []
    for i in range(min(out["call_count"], CALL_LOG_LEN)):
        w = out.pop("call_log_%d" % i)
        idx = w >> 24
        calls.append({"call": AP_CALL_NAMES[idx] if idx < len(AP_CALL_NAMES) else "IDX_%d" % idx,
                      "t_us": (w & 0xFFFFFF) * 10})
    for i in range(CALL_LOG_LEN):
        out.pop("call_log_%d" % i, None)
    out["calls"] = calls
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
    if r["version"] not in ACCEPTED_VERSIONS:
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
        # -110 = m1n1's 500 ms AFK command timeout.  Not a failure by itself:
        # Asahi (dcp.c dcp_dptx_connect) and m1n1's own M2 path ignore the
        # REQUEST_DISPLAY result, and m1n1 parks AP calls that arrive during
        # the wait (EXP2418).  Other errors are failures.
        if r["request_ret"] not in (0, -110):
            problems.append("REQUEST_DISPLAY ret %d" % r["request_ret"])
        if r["hpd_ret"] != 0:
            problems.append("SET_HPD ret %d" % r["hpd_ret"])
    t = lambda k: None if r[k] == NO_TIME else r[k]  # noqa: E731
    observed = {
        "t_connect_us": t("t_connect_us"), "t_request_done_us": t("t_request_done_us"),
        "t_hpd_done_us": t("t_hpd_done_us"), "t_activate_us": t("t_activate_us"),
        "t_rate_us": t("t_rate_us"),
        # ACTIVATE answered only after REQUEST_DISPLAY gave up: the AP call was
        # parked during the command wait (m1n1 afk.c deferred slot)
        "activate_after_request_timeout": (r["request_ret"] == -110 and t("t_activate_us") is not None
                                           and t("t_request_done_us") is not None
                                           and r["t_activate_us"] >= r["t_request_done_us"]),
        "serve_calls_in_wait": bool(r["flags"] & F_SERVE_CALLS_IN_WAIT),
        "hpd_after_linkcfg": bool(r["flags"] & F_HPD_AFTER_LINKCFG),
        "calls_served_in_wait": r["calls_served_in_wait"],
        "connect_unk": "0x%x" % r["connect_resp_unk"],
        "m1n1_connect_rule_ok": r["connect_ret"] == 0,
        "ap_activate": r["activate_calls"] > 0,
        "ap_link_rate": r["rate_calls"] > 0 and r["rate_ret"] == 0,
        "iboot_hpd_with_modes": r["ib_hpd"] == 1 and r["ib_timing_modes"] > 0,
    }
    names = [c["call"] for c in r["calls"]]
    has_log = r["version"] >= 5
    any_calls = bool(names) if has_log else (r["activate_calls"] or r["lane_calls"] or r["rate_calls"])
    link_cfg = (bool(LINK_CONFIG_CALLS & set(names)) if has_log
                else bool(r["lane_calls"] or r["rate_calls"]))
    if problems:
        outcome = "FAIL"
    elif observed["iboot_hpd_with_modes"]:
        outcome = "CONNECT_AUX_MODES"
    elif link_cfg:
        outcome = "CONNECT_LINK_CONFIG"
    elif any_calls:
        outcome = "CONNECT_ACTIVATE_ONLY"  # EXP2418/EXP2427: ACTIVATE (after the wait), nothing more
    else:
        outcome = "CONNECT_NO_AUX"
    observed["calls"] = r["calls"]
    # verdict = op/protocol checkpoint; the hypothesis is judged by outcome
    return ("PASS" if not problems else "FAIL"), problems, observed, outcome


def s1c3_checks(r: dict) -> dict:
    """S1c3 expectations (HARDWARE_PLAN TBX-S1c3): with AP calls answered
    inside the wait, REQUEST_DISPLAY returns 0; at least one call was served
    inside a wait; link configuration completes - first SET_ACTIVE_LANE_COUNT
    with lanes > 0, Asahi's linkcfg_completion (dptxep.c:334) - within 2 s of
    REQUEST_DISPLAY's return (Asahi dcp.c:358/387); then iBoot HPD with modes."""
    lane_t = next((c["t_us"] for c in r["calls"] if c["call"] == "SET_ACTIVE_LANE_COUNT"), None)
    req_t = None if r["t_request_done_us"] == NO_TIME else r["t_request_done_us"]
    within = (lane_t is not None and req_t is not None and r["last_lanes"] > 0
              and lane_t - req_t <= LINK_CONFIG_WINDOW_US)
    checks = {
        "request_display_ok": r["request_ret"] == 0,
        "served_inside_wait": r["calls_served_in_wait"] >= 1,
        "link_config_within_2s": within,
        "modes": r["ib_hpd"] == 1 and r["ib_timing_modes"] > 0,
        "order": [c["call"] for c in r["calls"]],
    }
    if not checks["served_inside_wait"] and not checks["request_display_ok"]:
        checks["verdict"] = "REJECTED: no AP call arrived inside the wait"
    elif checks["request_display_ok"] and not checks["link_config_within_2s"]:
        checks["verdict"] = "REJECTED: REQUEST_DISPLAY completes but no link configuration within 2 s"
    elif checks["request_display_ok"] and checks["link_config_within_2s"]:
        checks["verdict"] = "CONFIRMED" + (" (modes)" if checks["modes"] else " (no modes yet)")
    else:
        checks["verdict"] = "INCONCLUSIVE: calls served but REQUEST_DISPLAY still failed"
    return checks


DISPLAY_TYPES = ("display-subsystem", "ext-display-subsystem")
MAX_REPORTED_CHANGES = 32


def shared_regions(ext_path: str, displays: dict) -> list:
    """displays: {node path: [(addr, size), ...]} of every display node.
    Returns [(addr, size, [other paths])] for each region of ext_path that
    another display node lists at the same address."""
    out = []
    for addr, size in displays.get(ext_path, []):
        others = sorted(pth for pth, regs in displays.items()
                        if pth != ext_path and any(a == addr for a, _ in regs))
        if others:
            out.append((addr, size, others))
    return out


def live_displays(adt) -> dict:
    """{path: [(addr, size)]} for every /arm-io display node of the live ADT."""
    out = {}
    for node in adt["/arm-io"]:
        # proxyclient __getattr__ maps "_" to "-": read the property dict.
        dtype = node._properties.get("device_type")
        if isinstance(dtype, bytes):
            dtype = dtype.split(b"\0", 1)[0].decode()
        if dtype in DISPLAY_TYPES and "reg" in node._properties:
            out["/arm-io/" + node.name] = [node.get_reg(i) for i in range(len(node.reg))]
    return out


def compare_snapshots(regions, before1: dict, before2: dict, after: dict) -> dict:
    """Snapshots map region address -> bytes.  Words that differ between the
    two before-reads are volatile and ignored; any other word that differs
    after the request is reported."""
    volatile, changed = 0, []
    for addr, size, _ in regions:
        b1, b2, a = before1[addr], before2[addr], after[addr]
        for off in range(0, size, 4):
            w1, w2, wa = (struct.unpack_from("<I", x, off)[0] for x in (b1, b2, a))
            if w1 != w2:
                volatile += 1
            elif wa != w1:
                changed.append({"addr": "0x%x" % (addr + off), "before": "0x%08x" % w1,
                                "after": "0x%08x" % wa})
    return {"regions": [{"addr": "0x%x" % a, "size": "0x%x" % sz, "shared_with": o}
                        for a, sz, o in regions],
            "volatile_words": volatile, "changed_count": len(changed),
            "changed": changed[:MAX_REPORTED_CHANGES]}


def op_deadline_s(pump_ms: int) -> float:
    # + 2 s for the optional link-configuration wait (flags bit 1)
    return BOOT_BUDGET_S + pump_ms / 1000.0 + DEADLINE_SLACK_S + 2


def prepare(contract: dict, port: int, s1b: dict, pump_ms: int, pipe: int, regions, snapshot,
            settle=time.sleep, flags: int = 0) -> dict:
    """Checks and the guard's two before-reads; returns the pending record
    (everything --recover needs to finish without the first session)."""
    atc = contract["ports"][port]["atc_phy"]["instance"]
    if s1b.get("verdict") != "PASS" or s1b.get("atc_instance") != atc:
        raise SystemExit("TBX-S1b did not PASS on ATC %d in this session" % atc)
    if not regions or snapshot is None:
        raise SystemExit("panel guard: shared regions and a snapshot reader are required")
    before1 = snapshot(regions)
    settle(0.1)
    before2 = snapshot(regions)
    return {"port": port, "pipe": pipe, "atc_instance": atc, "pump_ms": pump_ms, "flags": flags,
            "expected_lanes": 2 if s1b["mode"] == 3 else 4,  # USB3_DP pin D : DP pin C/E
            "die": contract["ports"][port].get("die", 0),
            "regions": [[a, sz, o] for a, sz, o in regions],
            "before1": {"0x%x" % a: v.hex() for a, v in before1.items()},
            "before2": {"0x%x" % a: v.hex() for a, v in before2.items()}}


def finish(pending: dict, request_ret, raw: bytes, after: dict) -> dict:
    regions = [tuple(x) for x in pending["regions"]]
    unhex = lambda d: {int(k, 16): bytes.fromhex(v) for k, v in d.items()}  # noqa: E731
    guard = compare_snapshots(regions, unhex(pending["before1"]), unhex(pending["before2"]), after)
    r = decode(raw)
    v, problems, observed, outcome = verdict(r, pending["expected_lanes"])
    if guard["changed_count"]:
        problems.append("shared region changed: %d stable words (stop; panel check by the "
                        "recovery boot)" % guard["changed_count"])
        v, outcome = "FAIL", "FAIL"
    atc = pending["atc_instance"]
    extra = {"s1c3": s1c3_checks(r)} if r["flags"] & F_SERVE_CALLS_IN_WAIT else {}
    return {**extra, "port": pending["port"], "pipe": pending["pipe"], "atc_instance": atc,
            "request_ret": request_ret, "buffer": pending.get("buffer"),
            "remote_port_word": "0x%04x" % remote_port_word(0, atc, pending["die"]),
            "expected_lanes": pending["expected_lanes"], "result": r, "observed": observed,
            "panel_guard": guard, "problems": problems, "verdict": v, "outcome": outcome}


def run(request, readmem, alloc, contract: dict, port: int, s1b: dict, pump_ms: int,
        pipe: int = 0, regions=None, snapshot=None, settle=time.sleep, save_pending=None,
        flags: int = 0) -> dict:
    pending = prepare(contract, port, s1b, pump_ms, pipe, regions, snapshot, settle, flags)
    buf = alloc(0x100)
    pending["buffer"] = "0x%x" % buf
    if save_pending:
        save_pending(pending)
    print("guard before-reads done; sending 0x%x (result buffer 0x%x)"
          % (P_TBX_DCPEXT_CONNECT, buf), flush=True)
    if flags:
        ret = request(P_TBX_DCPEXT_CONNECT, pending["pipe"], pending["atc_instance"], pump_ms, buf,
                      flags)
    else:  # identical call to the S1c/S1c2 images (no fifth argument)
        ret = request(P_TBX_DCPEXT_CONNECT, pending["pipe"], pending["atc_instance"], pump_ms, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    after = snapshot(regions)
    return finish(pending, ret, readmem(buf, RESULT_SIZE), after)


def recover(readmem, snapshot, pending: dict) -> dict:
    """Second session after a host-side timeout: read only (result buffer and
    the guard's after-reads); the op is never sent again."""
    regions = [tuple(x) for x in pending["regions"]]
    after = snapshot(regions)
    raw = readmem(int(pending["buffer"], 16), RESULT_SIZE)
    out = finish(pending, None, raw, after)
    out["recovered"] = True
    out["problems"].append("guard after-reads taken in the recovery session, not right after the op")
    return out


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1)
    ap.add_argument("--s1b-json", default=None, help="default .local/tbx/TBX-S1b/port<N>.json")
    ap.add_argument("--pump-ms", type=int, default=3000)
    ap.add_argument("--hpd-after-linkcfg", action="store_true",
                    help="flags bit 1: SET_HPD only after link configuration, <= 2 s (image 5d2c5b64+)")
    ap.add_argument("--serve-ap-calls", action="store_true",
                    help="flags bit 0: answer AP calls inside AFK command waits (image e849f8d2+)")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--recover", action="store_true",
                    help="read-only: finish from <output>.pending.json after a host timeout")
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)
    out_path = Path(args.output)
    pending_path = out_path.with_name(out_path.name + ".pending.json")

    from m1n1.setup import p, u  # noqa: E402  (connects to the proxy)

    def snapshot_with(scratch):
        def snapshot(regs):
            out = {}
            for addr, size, _ in regs:
                p.memcpy32(scratch, addr, size)  # 32-bit MMIO reads in m1n1
                out[addr] = p.iface.readmem(scratch, size)
            return out
        return snapshot

    if args.recover:
        pending = json.loads(pending_path.read_text())
        regions = [tuple(x) for x in pending["regions"]]
        result = recover(p.iface.readmem, snapshot_with(u.malloc(max(s for _, s, _ in regions))),
                         pending)
    else:
        contract = json.loads(Path(args.contract).read_text())
        s1b_path = Path(args.s1b_json or ".local/tbx/TBX-S1b/port%d.json" % args.port)
        s1b = json.loads(s1b_path.read_text())
        ext_path = contract["pipes"][0]["disp"]["path"]
        regions = shared_regions(ext_path, live_displays(u.adt))
        if not regions:
            raise SystemExit("panel guard: no region shared between %s and another display" % ext_path)
        snapshot = snapshot_with(u.malloc(max(size for _, size, _ in regions)))
        out_path.parent.mkdir(parents=True, exist_ok=True)
        # the host must outwait the op's own deadline (EXP2418: 3 s default < ~17 s)
        old_timeout = p.iface.dev.timeout
        p.iface.dev.timeout = max(old_timeout or 0, op_deadline_s(args.pump_ms) + HOST_MARGIN_S)
        try:
            result = run(p.request, p.iface.readmem, u.malloc, contract, args.port, s1b,
                         args.pump_ms, regions=regions, snapshot=snapshot,
                         flags=(F_SERVE_CALLS_IN_WAIT if args.serve_ap_calls else 0)
                         | (F_HPD_AFTER_LINKCFG if args.hpd_after_linkcfg else 0),
                         save_pending=lambda d: pending_path.write_text(json.dumps(d, indent=1) + "\n"))
        except Exception as e:  # noqa: BLE001  (UartTimeout and friends)
            print("host side failed after sending (%s); do NOT resend. Next: same command with "
                  "--recover (reads %s)" % (type(e).__name__, pending_path), flush=True)
            return 3
        finally:
            p.iface.dev.timeout = old_timeout
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["outcome"], result["problems"],
          result["observed"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
