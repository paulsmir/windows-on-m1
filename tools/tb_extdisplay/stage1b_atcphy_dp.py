#!/usr/bin/env python3
"""TBX-S1b (draft in docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): at the
m1n1 proxy, switch one Type-C port's ATC PHY into the DP alternate mode the
port controller negotiated, and verify the PHY registers against the Asahi
atc.c mode table.

Prerequisites in the same proxy session, in this order:
  1. the TBX m1n1 build is running (chainloaded), so proxy op 0x1400 exists;
  2. the port is attached (TBX-S0c with the USB session's tool), and its
     snapshot JSON is given with --s0c-json: pin assignment and orientation
     are taken from it, nothing is read over I2C here.

    PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1b_atcphy_dp.py \
        --port 1 --s0c-json <usb-session>/.local/usb/S0c/port1-ssps.json \
        -o .local/tbx/TBX-S1b/port1.json

Writes: only through the one m1n1 request P_TBX_ATCPHY_SET_MODE (0x1400),
which shuts down that port's USB iodev (refused for the proxy's own port),
holds DWC3 in reset and runs atcphy_set_mode().  This script itself only
reads registers (p.read32) before and after.
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

P_TBX_ATCPHY_SET_MODE = 0x1400
ATCPHY_MODE_USB3_DP = 3
ATCPHY_MODE_DP = 6

# Asahi atc.c (77cb8f2) register facts; the m1n1 region table ("atc-phy,t8103")
# names ADT reg index 3 as the core block.
CORE_REG_INDEX = 3
ACIOPHY_LANE_MODE = 0x48
ACIOPHY_CROSSBAR = 0x4C
ATCPHY_POWER_CTRL = 0x20000
POWER_PHY_RESET_N = 1 << 4
LANE_USB3, LANE_DP = 1, 2


def lane_mode_word(lane0, lane1):
    return lane0 | (lane0 << 3) | (lane1 << 6) | (lane1 << 9)


# (mode, flipped) -> expected crossbar protocol (bits 4:0), DP_BOTH_PMA, lane modes
EXPECTED = {
    (ATCPHY_MODE_USB3_DP, False): (0x10, False, lane_mode_word(LANE_USB3, LANE_DP)),
    (ATCPHY_MODE_USB3_DP, True): (0x11, False, lane_mode_word(LANE_DP, LANE_USB3)),
    (ATCPHY_MODE_DP, False): (0x14, True, lane_mode_word(LANE_DP, LANE_DP)),
    (ATCPHY_MODE_DP, True): (0x14, False, lane_mode_word(LANE_DP, LANE_DP)),
}


def plan_from_s0c(s0c: dict):
    """(mode, flipped, pin) from the port controller snapshot after S0c."""
    regs = s0c.get("after", s0c.get("registers", {}))
    status = int.from_bytes(bytes.fromhex(regs["0x1a"]), "little")
    data = int.from_bytes(bytes.fromhex(regs["0x5f"]), "little")
    if not status & 1:
        raise SystemExit("port not attached in the S0c snapshot")
    if not data & (1 << 8):
        raise SystemExit("no DP alternate mode in the S0c snapshot")
    spec = (((data >> 10) & 3) << 1) | ((data >> 5) & 1)
    pin = "EFCDA?B?"[spec]
    if pin == "D":
        mode = ATCPHY_MODE_USB3_DP
    elif pin in "CE":
        mode = ATCPHY_MODE_DP
    else:
        raise SystemExit("pin assignment %s is not supported" % pin)
    return mode, bool(status & (1 << 4)), pin


def read_phy(read32, core):
    return {
        "crossbar": read32(core + ACIOPHY_CROSSBAR),
        "lane_mode": read32(core + ACIOPHY_LANE_MODE),
        "power_ctrl": read32(core + ATCPHY_POWER_CTRL),
    }


def verify(after, mode, flipped):
    proto, both_pma, lanes = EXPECTED[(mode, flipped)]
    problems = []
    if after["crossbar"] & 0x1F != proto:
        problems.append("crossbar protocol 0x%x != 0x%x" % (after["crossbar"] & 0x1F, proto))
    if bool(after["crossbar"] & (1 << 17)) != both_pma:
        problems.append("DP_BOTH_PMA %d != %d" % (bool(after["crossbar"] & (1 << 17)), both_pma))
    if after["lane_mode"] & 0xFFF != lanes:
        problems.append("lane mode 0x%03x != 0x%03x" % (after["lane_mode"] & 0xFFF, lanes))
    if not after["power_ctrl"] & POWER_PHY_RESET_N:
        problems.append("PHY still in reset")
    return problems


def run(read32, request, contract, port, s0c):
    p = contract["ports"][port]
    core = int(p["atc_phy"]["reg"][CORE_REG_INDEX]["addr"], 16)
    instance = p["atc_phy"]["instance"]
    mode, flipped, pin = plan_from_s0c(s0c)
    result = {"port": port, "atc_instance": instance, "core": "0x%x" % core,
              "pin": pin, "mode": mode, "flipped": flipped}
    result["before"] = read_phy(read32, core)
    ret = request(P_TBX_ATCPHY_SET_MODE, instance, mode, 1 if flipped else 0)
    ret = ret - (1 << 64) if ret >= (1 << 63) else ret
    result["request_ret"] = ret
    result["after"] = read_phy(read32, core)
    result["problems"] = verify(result["after"], mode, flipped) if ret == 0 else ["request failed"]
    result["verdict"] = "PASS" if not result["problems"] else "FAIL"
    return result


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1)
    ap.add_argument("--s0c-json", required=True)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)

    from m1n1.setup import p  # noqa: E402  (connects to the proxy)

    contract = json.loads(Path(args.contract).read_text())
    s0c = json.loads(Path(args.s0c_json).read_text())
    result = run(p.read32, p.request, contract, args.port, s0c)
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    for k in ("before", "after"):
        result[k] = {n: "0x%08x" % v for n, v in result[k].items()}
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, result["verdict"], result["problems"])
    return 0 if result["verdict"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
