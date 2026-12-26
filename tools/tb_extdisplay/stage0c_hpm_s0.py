#!/usr/bin/env python3
"""WITHDRAWN 2026-11-13 - do not run: the USB session runs TBX-S0c with
tools/usb/pc_ssps_s0c.py (m1n1-equivalent I2C handling; proxyclient
hw/i2c.py leaves the controller disabled and changes its clock divider).

TBX-S0c (draft in docs/drivers/tb-extdisplay/HARDWARE_PLAN.md): at the
m1n1 proxy, put ONE USB-C port controller into system power state S0 and
record the port before and after.

    PYTHONPATH=m1n1_windows/proxyclient python3 \
        tools/tb_extdisplay/stage0c_hpm_s0.py --port 1 -o .local/tbx/TBX-S0c/port1.json

Exactly one write sequence can reach the bus: the 4CC command "SSPS" with
data byte 0 (what m1n1's tps6598x_powerup and Asahi's
cd321x_switch_power_state send), and only when SYSTEM_POWER_STATE (0x20)
reads non-zero.  The bus wrapper refuses every other write before it
reaches I2C.  The CMD1 poll is bounded and recognises "!CMD" as the
little-endian value 0x444d4321 (the m1n1 tps6598x defect cannot hang it).
SMBus framing: a write sends a length byte before the payload; a read
returns a length byte first (as stage0_hpm_readout.py).
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tb_extdisplay.hpm_decode import DEFAULT_MAP, decode, load_map  # noqa: E402
from tb_extdisplay.stage0_hpm_readout import bus_for_port, snapshot  # noqa: E402

REG_CMD1 = 0x08
REG_DATA1 = 0x09
REG_POWER_STATE = 0x20
INVALID_CMD_LE = 0x444D4321  # "!CMD" read little-endian (Asahi tipd)
SSPS = b"SSPS"


class SspsOnlyBus:
    """Reads pass through; the only writes allowed are DATA1 = [0] and
    CMD1 = "SSPS" (each with its SMBus length byte), at most once each."""

    def __init__(self, bus):
        self._bus = bus
        self.writes = []

    def read_reg(self, addr, reg, nbytes):
        return self._bus.read_reg(addr, reg, nbytes)

    def write_reg(self, addr, reg, data):
        data = bytes(data)
        allowed = {(REG_DATA1, bytes([1, 0])), (REG_CMD1, bytes([4]) + SSPS)}
        if (reg, data) not in allowed or (reg, data) in [(r, d) for _, r, d in self.writes]:
            raise PermissionError("TBX-S0c may only send SSPS 0 once; refused reg 0x%02x %s"
                                  % (reg, data.hex()))
        self.writes.append((addr, reg, data))
        return self._bus.write_reg(addr, reg, data)

    def __getattr__(self, name):
        raise PermissionError("TBX-S0c bus: %s refused" % name)


def read_block(bus, addr, reg, length):
    raw = bytes(bus.read_reg(addr, reg, length + 1))
    if not raw or raw[0] < length:
        raise IOError("short block from 0x%02x reg 0x%02x" % (addr, reg))
    return raw[1:1 + length]


def ssps_s0(bus, addr, max_polls=200, delay=0.001, sleep=time.sleep):
    """Run SSPS(0); returns (outcome, last CMD1 value)."""
    bus.write_reg(addr, REG_DATA1, bytes([1, 0]))
    bus.write_reg(addr, REG_CMD1, bytes([4]) + SSPS)
    last = None
    for _ in range(max_polls):
        last = int.from_bytes(read_block(bus, addr, REG_CMD1, 4), "little")
        if last == 0:
            return "done", last
        if last == INVALID_CMD_LE or last == int.from_bytes(b"DMC!", "little"):
            return "invalid", last
        if last != int.from_bytes(SSPS, "little"):
            return "unexpected", last
        sleep(delay)
    return "timeout", last


def run(bus, contract, port, regmap, settle=1.0, sleep=time.sleep):
    addr = contract["ports"][port]["hpm"]["i2c_addr"]
    result = {"port": port, "i2c_addr": addr}
    result["before"] = snapshot(bus, contract, port, regmap)
    state = read_block(bus, addr, REG_POWER_STATE, 1)[0]
    result["power_state_before"] = state
    if state == 0:
        result["command"] = "not sent: already S0"
    else:
        outcome, last = ssps_s0(bus, addr, sleep=sleep)
        result["command"] = outcome
        result["cmd1_last"] = None if last is None else "0x%08x" % last
        sleep(settle)
    result["power_state_after"] = read_block(bus, addr, REG_POWER_STATE, 1)[0]
    result["after"] = snapshot(bus, contract, port, regmap)
    result["decoded_after"] = decode(result["after"], regmap)["decoded"]
    return result


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1, help="contract port index")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)

    from m1n1.setup import u  # noqa: E402
    from m1n1.hw.i2c import I2C  # noqa: E402

    contract = json.loads(Path(args.contract).read_text())
    bus_path = bus_for_port(contract, args.port)
    if bus_path is None:
        raise SystemExit("port %d: HPM not on an I2C bus" % args.port)
    bus = SspsOnlyBus(I2C(u, bus_path))
    result = run(bus, contract, args.port, load_map(DEFAULT_MAP))
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    result["writes"] = [[a, r, d.hex()] for a, r, d in bus.writes]
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, "command", result["command"],
          "power_state", result["power_state_before"], "->", result["power_state_after"])
    return 0 if result["command"] in ("done", "not sent: already S0") else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
