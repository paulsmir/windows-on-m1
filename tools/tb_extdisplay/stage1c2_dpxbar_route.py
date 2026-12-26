#!/usr/bin/env python3
"""TBX-S1c2 (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): at the m1n1 proxy,
route the external display pipe to port <N>'s native DP PHY through that
ATC's DisplayPort crossbar, and verify the crossbar registers.

Run only after the TBX-S1c verdict, and only if S1c did not already reach
CONNECT_AUX_MODES without a route.  In the S1c2 session: S0c, the S1b
precondition, this tool (proxy op 0x1403), then the S1c tool as the
measurement (its own panel guard).

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1c2_dpxbar_route.py \\
        --port 1 --s1b-json .local/tbx/TBX-S1c2/s1b-precondition.json \\
        -o .local/tbx/TBX-S1c2/route.json

Writes: only through P_TBX_DPXBAR_ROUTE (0x1403): PMGR targets of the
ATC's usb-drd power set (already on) and the crossbar block of that ATC
(register plan of m1n1 src/tbx_dpxbar_plan.c).  All parameters are
resolved by m1n1 from the ADT; this script only reads the result block.
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
from pathlib import Path

P_TBX_DPXBAR_ROUTE = 0x1403
RESULT_VERSION = 1
CTRL_WORDS = 29    # 0x000..0x070
STATUS_WORDS = 19  # 0x800..0x848
HEAD = ("version", "stage", "error", "atc_instance", "pipe", "dfp", "state", "steps",
        "base_lo", "base_hi")
RESULT_WORDS = len(HEAD) + CTRL_WORDS + 1 + CTRL_WORDS + 1 + STATUS_WORDS
RESULT_SIZE = 4 * RESULT_WORDS
STAGES = ("NONE", "CONFIG", "POWER", "CHECK", "PLAN", "APPLY", "DONE")

# register offsets (S1C_DPTX_BACKEND.md 3.7; m1n1 src/tbx_dpxbar_plan.h)
FIFO_WR_DPTX_CLK, FIFO_WR_NCLK, FIFO_WR_EN = 0x000, 0x004, 0x008
FIFO_RD_PCLK1, FIFO_RD_NCLK, FIFO_RD_EN = 0x020, 0x028, 0x02c
OUT_PCLK1, OUT_NCLK, OUT_EN = 0x040, 0x048, 0x04c
UFP_ENABLE, SELECT, DFP_ENABLE = 0x050, 0x060, 0x070
DFP_BIT = {0: 1 << 8, 1: 1 << 0, 2: 1 << 4}
SELECT_SHIFT = {0: (20, 8), 1: (12, 0), 2: (16, 4)}


def decode(raw: bytes) -> dict:
    w = struct.unpack("<%dI" % RESULT_WORDS, raw[:RESULT_SIZE])
    r = dict(zip(HEAD, w[:len(HEAD)]))
    r["error"] = struct.unpack("<i", struct.pack("<I", r["error"]))[0]
    i = len(HEAD)
    r["ctrl_before"] = list(w[i:i + CTRL_WORDS]); i += CTRL_WORDS
    r["tunable_before"] = w[i]; i += 1
    r["ctrl_after"] = list(w[i:i + CTRL_WORDS]); i += CTRL_WORDS
    r["tunable_after"] = w[i]; i += 1
    r["status_after"] = list(w[i:i + STATUS_WORDS])
    r["stage_name"] = STAGES[r["stage"]] if r["stage"] < len(STAGES) else "?"
    r["base"] = r["base_hi"] << 32 | r["base_lo"]
    return r


def verify(r: dict, expected_base: int, expected_state: int) -> list:
    """Problems with the routed crossbar, judged on the control registers."""
    p = []
    if r["version"] != RESULT_VERSION:
        p.append("result version %d" % r["version"])
    if r["stage"] != STAGES.index("DONE"):
        return p + ["stopped at %s (error %d)" % (r["stage_name"], r["error"])]
    if r["base"] != expected_base:
        p.append("crossbar base 0x%x != contract 0x%x" % (r["base"], expected_base))
    if r["dfp"] != 0:
        p.append("DFP %d is not the native PHY" % r["dfp"])
    if r["state"] != expected_state:
        p.append("UFP state %d != contract %d" % (r["state"], expected_state))
    c = lambda off: r["ctrl_after"][off // 4]  # noqa: E731
    dfp, s = DFP_BIT[r["dfp"]], r["state"]
    sh = SELECT_SHIFT[r["dfp"]]
    sel = (c(SELECT) >> sh[0]) & 0xF, (c(SELECT) >> sh[1]) & 0xF
    checks = [
        ("tunable", r["tunable_after"] == 0),
        ("selector", sel == (s, s)),
        ("DFP enable", c(DFP_ENABLE) & dfp),
        ("UFP enable", c(UFP_ENABLE) & (1 << s)),
        ("output enable", c(OUT_EN) & dfp),
        ("output pclk", c(OUT_PCLK1) & dfp),
        ("output nclk ungated", not c(OUT_NCLK) & dfp),
        ("fifo wr enable", c(FIFO_WR_EN) & (1 << s)),
        ("fifo rd enable", c(FIFO_RD_EN) & (1 << (2 * s))),
        ("fifo wr dptx clk", c(FIFO_WR_DPTX_CLK) & (1 << s)),
        ("fifo rd pclk", c(FIFO_RD_PCLK1) & (1 << s)),
        ("fifo nclks ungated", not (c(FIFO_WR_NCLK) | c(FIFO_RD_NCLK)) & (1 << s)),
    ]
    p += ["%s not as planned" % name for name, ok in checks if not ok]
    return p


def run(request, readmem, alloc, contract: dict, port: int, s1b: dict, pipe: int = 0,
        save_pending=None) -> dict:
    prt = contract["ports"][port]
    atc = prt["atc_phy"]["instance"]
    if s1b.get("verdict") != "PASS" or s1b.get("atc_instance") != atc:
        raise SystemExit("TBX-S1b precondition did not PASS on ATC %d" % atc)
    expected_base = int(prt["dpxbar"]["reg"][0]["addr"], 16)
    dcp = contract["pipes"][pipe]["dcp"]
    # UFP state as m1n1 computes it from the ADT (endpoint << 1 | port)
    expected_state = (contract["pipes"][pipe].get("ufp_index", 0) << 1) | dcp.get("dp_switch_ufp_port", 0)
    buf = alloc(RESULT_SIZE)
    if save_pending:
        save_pending({"port": port, "pipe": pipe, "atc_instance": atc, "buffer": "0x%x" % buf,
                      "expected_base": expected_base, "expected_state": expected_state})
    ret = request(P_TBX_DPXBAR_ROUTE, pipe, atc, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    r = decode(readmem(buf, RESULT_SIZE))
    problems = verify(r, expected_base, expected_state)
    out = {"port": port, "pipe": pipe, "atc_instance": atc, "request_ret": ret,
           "expected_base": "0x%x" % expected_base, "expected_state": expected_state,
           "problems": problems, "verdict": "PASS" if not problems else "FAIL"}
    r = dict(r)
    for k in ("ctrl_before", "ctrl_after", "status_after"):
        r[k] = ["0x%08x" % v for v in r[k]]
    out["result"] = r
    return out


def recover(readmem, pending: dict) -> dict:
    """Read-only second session: decode the result block the op wrote."""
    r = decode(readmem(int(pending["buffer"], 16), RESULT_SIZE))
    problems = verify(r, pending["expected_base"], pending["expected_state"])
    out = {k: pending[k] for k in ("port", "pipe", "atc_instance")}
    out.update({"request_ret": None, "recovered": True, "problems": problems,
                "verdict": "PASS" if not problems else "FAIL"})
    r = dict(r)
    for k in ("ctrl_before", "ctrl_after", "status_after"):
        r[k] = ["0x%08x" % v for v in r[k]]
    out["result"] = r
    return out


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1)
    ap.add_argument("--s1b-json")
    ap.add_argument("--recover", action="store_true",
                    help="read-only: decode the result after a host timeout (<output>.pending.json)")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)

    from m1n1.setup import p, u  # noqa: E402  (connects to the proxy)

    out_path = Path(args.output)
    pending_path = out_path.with_name(out_path.name + ".pending.json")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if args.recover:
        result = recover(p.iface.readmem, json.loads(pending_path.read_text()))
    else:
        if not args.s1b_json:
            raise SystemExit("--s1b-json is required")
        contract = json.loads(Path(args.contract).read_text())
        s1b = json.loads(Path(args.s1b_json).read_text())
        try:
            result = run(p.request, p.iface.readmem, u.malloc, contract, args.port, s1b,
                         save_pending=lambda d: pending_path.write_text(json.dumps(d) + "\n"))
        except Exception as e:  # noqa: BLE001
            print("host side failed after sending (%s); do NOT resend. Next: --recover"
                  % type(e).__name__, flush=True)
            return 3
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["problems"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
