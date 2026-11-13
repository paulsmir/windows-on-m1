#!/usr/bin/env python3
"""TBX-S1a (draft in docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): bring up
the first external display pipe's coprocessor (`dcpext`) at the m1n1 proxy and record
which firmware services it announces.  No crossbar, PHY, HPM or display
mode is touched, and no monitor is needed.

Run on the host attached to the machine at "Running proxy", BEFORE any guest:

    PYTHONPATH=m1n1_windows/proxyclient python3 \
        tools/tb_extdisplay/stage1a_dcpext_probe.py -o .local/tbx/TBX-S1a/services.json

Steps: enable the ADT clocks of the pipe's display block and coprocessor, boot
the ASC through m1n1's DCPIBootClient (endpoints 0x20 system, 0x23 iboot,
0x24 dptx, 0x27 avdev, 0x28 avserv, 0x29 video, 0x2a dpport, as in m1n1
proxyclient/experiments/dcpext_iboot.py), let every endpoint announce its
EPIC services for a bounded time, write the list, then stop the ASC and
reset DISPEXT_CPU0.  Exit 2 when the coprocessor never answers.

All paths come from the machine contract (--contract, default
config/j313-tb-extdisplay.json): pipes[0].dcp.path, its DART, and
pipes[0].disp; nothing machine-specific is compiled in.  The PMGR device to
reset is given with --pmgr-reset (MacBook Air M1: DISPEXT_CPU0).
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
import time
from pathlib import Path

ENDPOINTS = (0x20, 0x23, 0x24, 0x27, 0x28, 0x29, 0x2a)
DEFAULT_CONTRACT = Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"


def pipe_paths(contract: dict, index: int = 0) -> dict:
    pipe = contract["pipes"][index]
    dcp = pipe["dcp"]["path"]
    disp = pipe["disp"]["path"]
    dcp_dart = pipe["dcp"]["iommu_parent"].rsplit("/", 1)[0]
    disp_dart = pipe["disp"]["iommu_parents"][0].rsplit("/", 1)[0]
    return {"dcp": dcp, "disp": disp, "dcp_dart": dcp_dart, "disp_dart": disp_dart}


def collect(dcp, seconds: float) -> dict:
    """Pump the ASC for a bounded time and return announced services."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        # The client is an m1n1 proxyclient ASC subclass: work() pumps its
        # mailbox; dcp.asc is the register block (EXP2397 AttributeError).
        dcp.work()
    services = {}
    for epno, ep in sorted(dcp.epmap.items()):
        serv_map = getattr(ep, "serv_map", {}) or {}
        services["0x%02x" % epno] = {
            "endpoint": type(ep).__name__,
            "services": sorted(serv_map.keys()),
        }
    return services


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--seconds", type=float, default=5.0,
                    help="time to wait for service announcements (default 5)")
    ap.add_argument("--contract", default=str(DEFAULT_CONTRACT))
    ap.add_argument("--pipe", type=int, default=0)
    ap.add_argument("--pmgr-reset", default="DISPEXT_CPU0",
                    help="PMGR device reset at the end (from the ADT pmgr list)")
    args = ap.parse_args(argv)
    paths = pipe_paths(json.loads(Path(args.contract).read_text()), args.pipe)

    from m1n1.setup import u, p  # noqa: E402  (connects to the proxy)
    from m1n1.hw.dart import DART  # noqa: E402
    from m1n1.fw.dcp.iboot import DCPIBootClient  # noqa: E402

    result = {
        "utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "dcp_path": paths["dcp"],
        "booted": False,
        "error": None,
    }
    dcp = None
    try:
        p.pmgr_adt_clocks_enable(paths["disp"])
        p.pmgr_adt_clocks_enable(paths["dcp"])
        dart = DART.from_adt(u, paths["dcp_dart"].lstrip("/"))
        disp_dart = DART.from_adt(u, paths["disp_dart"].lstrip("/"))
        base = u.adt[paths["dcp"]].get_reg(0)[0]
        result["asc_base"] = "0x%x" % base
        dcp = DCPIBootClient(u, base, dart, disp_dart)
        dcp.dva_offset = getattr(u.adt[paths["dcp"]][0], "asc_dram_mask", 0)
        dcp.start()
        result["booted"] = True
        for epno in ENDPOINTS:
            dcp.start_ep(epno)
        result["endpoints"] = collect(dcp, args.seconds)
    except Exception as exc:  # recorded, then recovery below
        result["error"] = "%s: %s" % (type(exc).__name__, exc)
    finally:
        if dcp is not None and result["booted"]:
            try:
                dcp.stop(1)
            except Exception as exc:
                result["stop_error"] = str(exc)
        try:
            p.pmgr_reset(0, args.pmgr_reset)
            result["reset"] = args.pmgr_reset
        except Exception as exc:
            result["reset_error"] = str(exc)

    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, "booted", result["booted"], "error", result["error"])
    return 0 if result["booted"] and not result["error"] else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
