#!/usr/bin/env python3
"""TBX-S1f-b (docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): read the boot-time
cold-plug record of a TBX_COLDPLUG=1 m1n1 image at the proxy.

Read only: proxy op 0x1406 copies m1n1's record into a buffer; nothing is
sent to the hardware.  Run after `Running proxy` on the cold-plug image:

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1fb_coldplug_result.py \\
        -o .local/tbx/TBX-S1f-b/coldplug.json

Layout: m1n1 src/tbx_coldplug.h struct tbx_coldplug_result (v2: 43 words,
adds hpm_reads/hpm_wait_us, m1n1 ab8e9482; v1: the first 41 words).
"""

from __future__ import annotations

import argparse
import datetime
import json
import struct
import sys
from pathlib import Path

P_TBX_COLDPLUG_RESULT = 0x1406
RESULT_VERSIONS = (1, 2)
RESULT_VERSION = 2
FIELDS_V1 = ("version", "stage", "error", "port", "hpm_status", "hpm_data_status", "plan_reason",
          "phy_mode", "flipped", "pin", "phy_ret", "route_stage", "ext_stage", "ext_error",
          "hpd_ret", "timing_cnt", "color_cnt", "lanes", "rate_mbps", "link_kbps", "timing_index",
          "width", "height", "fps", "colour_bpp", "need_kbps", "power_ret", "set_mode_ret",
          "set_mode_us", "calls_served", "fb_pa_lo", "fb_pa_hi", "fb_iova", "fb_size",
          "surface_ret", "t_phy_us", "t_boot_us", "t_connect_us", "t_hpd_us", "t_mode_us",
          "t_done_us")
FIELDS = FIELDS_V1 + ("hpm_reads", "hpm_wait_us")
SIGNED = {"error", "phy_ret", "ext_error", "hpd_ret", "timing_cnt", "color_cnt", "timing_index",
          "power_ret", "set_mode_ret", "surface_ret"}
RESULT_SIZE = 4 * len(FIELDS)
STAGES = ("NONE", "HPM", "PLAN", "PHY", "ROUTE", "BOOT", "CONNECT", "HPD", "MODES", "POWER",
          "SET_MODE", "FB", "SHOW", "DONE")
REASONS = ("DP", "NOT_ATTACHED", "NO_DP", "PIN", "NOT_HOST")
assert len(FIELDS_V1) == 41 and len(FIELDS) == 43


def decode(raw: bytes) -> dict:
    w = struct.unpack("<%dI" % len(FIELDS), raw[:RESULT_SIZE])
    names = FIELDS_V1 if w[0] == 1 else FIELDS  # a v1 image leaves the last words unset
    r = {}
    for name, v in zip(names, w):
        r[name] = v - (1 << 32) if name in SIGNED and v >= 1 << 31 else v
    r["stage_name"] = STAGES[r["stage"]] if r["stage"] < len(STAGES) else "?"
    r["plan_reason_name"] = REASONS[r["plan_reason"]] if r["plan_reason"] < len(REASONS) else "?"
    r["pin"] = chr(r["pin"]) if 0 < r["pin"] < 128 else "?"
    r["hz"] = round(r["fps"] / 65536, 3)
    r["fb_pa"] = "0x%x" % (r.pop("fb_pa_hi") << 32 | r.pop("fb_pa_lo"))
    for k in ("hpm_status", "hpm_data_status", "fb_iova"):
        r[k] = "0x%08x" % r[k]
    return r


def verdict(r: dict) -> tuple:
    """(outcome, problems).  SKIPPED is not a failure: no DP sink with us as host."""
    if r["version"] not in RESULT_VERSIONS:
        return "FAIL", ["result version %d" % r["version"]]
    if r["stage_name"] == "PLAN":
        return "SKIPPED", ["port plan %s" % r["plan_reason_name"]]
    if r["stage_name"] != "DONE":
        return "FAIL", ["stopped at %s (error %d)" % (r["stage_name"], r["error"])]
    p = []
    if r["need_kbps"] > r["link_kbps"]:
        p.append("chosen timing needs %d > link %d kbps" % (r["need_kbps"], r["link_kbps"]))
    if r["set_mode_ret"] or r["surface_ret"] or r["power_ret"] < 0:
        p.append("mode %d surface %d power %d" % (r["set_mode_ret"], r["surface_ret"], r["power_ret"]))
    return ("PASS" if not p else "FAIL"), p


def run(request, readmem, alloc) -> dict:
    buf = alloc(RESULT_SIZE)
    ret = request(P_TBX_COLDPLUG_RESULT, buf)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    out = {"request_ret": ret}
    if ret != 0:
        out.update(outcome="FAIL", problems=["op 0x1406 returned %d (not a cold-plug image, "
                                             "or the hook did not run)" % ret])
        return out
    r = decode(readmem(buf, RESULT_SIZE))
    out["outcome"], out["problems"] = verdict(r)
    out["result"] = r
    out["operator_must_record"] = "what the external monitor shows (colour, full screen or bars, OSD)"
    return out


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args(argv)
    from m1n1.setup import p, u  # noqa: E402  (connects to the proxy)
    out = run(p.request, p.iface.readmem, u.malloc)
    out["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(out, indent=2) + "\n")
    print("wrote", args.output, out["outcome"], out["problems"])
    return 0 if out["outcome"] in ("PASS", "SKIPPED") else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
