#!/usr/bin/env python3
"""TBX-S1a (draft in docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): bring up
the J313 external display coprocessor `dcpext` at the m1n1 proxy and record
which firmware services it announces.  No crossbar, PHY, HPM or display
mode is touched, and no monitor is needed.

Run on the host attached to a J313 at "Running proxy", BEFORE any guest:

    PYTHONPATH=m1n1_windows/proxyclient python3 \
        tools/tb_extdisplay/stage1a_dcpext_probe.py -o .local/tbx/TBX-S1a/services.json

Steps: enable the ADT clocks of /arm-io/dispext0 and /arm-io/dcpext, boot
the ASC through m1n1's DCPIBootClient (endpoints 0x20 system, 0x23 iboot,
0x24 dptx, 0x27 avdev, 0x28 avserv, 0x29 video, 0x2a dpport, as in m1n1
proxyclient/experiments/dcpext_iboot.py), let every endpoint announce its
EPIC services for a bounded time, write the list, then stop the ASC and
reset DISPEXT_CPU0.  Exit 2 when the coprocessor never answers.

Paths are the J313 ones (config/j313-tb-extdisplay.json: /arm-io/dcpext,
dart-dcpext, dart-dispext0); M2 machines name them dcpext0.
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
import time
from pathlib import Path

ENDPOINTS = (0x20, 0x23, 0x24, 0x27, 0x28, 0x29, 0x2a)
DCP_PATH = "/arm-io/dcpext"
DCP_DART = "/arm-io/dart-dcpext"
DISP_DART = "/arm-io/dart-dispext0"
PMGR_RESET = "DISPEXT_CPU0"


def collect(dcp, seconds: float) -> dict:
    """Pump the ASC for a bounded time and return announced services."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        dcp.asc.work()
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
    args = ap.parse_args(argv)

    from m1n1.setup import u, p  # noqa: E402  (connects to the proxy)
    from m1n1.hw.dart import DART  # noqa: E402
    from m1n1.fw.dcp.iboot import DCPIBootClient  # noqa: E402

    result = {
        "utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "dcp_path": DCP_PATH,
        "booted": False,
        "error": None,
    }
    dcp = None
    try:
        p.pmgr_adt_clocks_enable("/arm-io/dispext0")
        p.pmgr_adt_clocks_enable(DCP_PATH)
        dart = DART.from_adt(u, DCP_DART.lstrip("/"))
        disp_dart = DART.from_adt(u, DISP_DART.lstrip("/"))
        base = u.adt[DCP_PATH].get_reg(0)[0]
        result["asc_base"] = "0x%x" % base
        dcp = DCPIBootClient(u, base, dart, disp_dart)
        dcp.dva_offset = getattr(u.adt[DCP_PATH][0], "asc_dram_mask", 0)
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
            p.pmgr_reset(0, PMGR_RESET)
            result["reset"] = PMGR_RESET
        except Exception as exc:
            result["reset_error"] = str(exc)

    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, "booted", result["booted"], "error", result["error"])
    return 0 if result["booted"] and not result["error"] else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
