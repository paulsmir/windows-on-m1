#!/usr/bin/env python3
"""TBX-S0 (preregistration draft in docs/drivers/tb-extdisplay/HARDWARE_PLAN.md):
READ-ONLY snapshot of the USB-C port controllers over the m1n1 proxy.

Run on the host attached to the machine sitting at "Running proxy", BEFORE any
guest is launched, with the m1n1 proxyclient on PYTHONPATH:

    PYTHONPATH=m1n1_windows/proxyclient python3 \
        tools/tb_extdisplay/stage0_hpm_readout.py --port 1 --label monitor-plugged \
        -o .local/tbx/TBX-S0/port1-monitor.json

Guarantees: no I2C write is issued (the bus object is wrapped and any write
raises before reaching hardware), no HPM command (no SSPS), no interrupt
clear, no PHY/DCP access.  Every register from the evidence map with a known
length is read once via an SMBus block read; the leading length byte is
checked and stripped.
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tb_extdisplay.hpm_decode import DEFAULT_MAP, load_map  # noqa: E402



def bus_for_port(contract: dict, port: int):
    """The bus that carries this port's HPM (I2C only; SPMI-attached HPMs on
    later SoCs need another transport and return None)."""
    hpm_path = contract["ports"][port]["hpm"]["path"]
    for bus in contract["hpm_buses"]:
        if hpm_path.startswith(bus["manager_path"] + "/") and any(
                c.startswith("i2c,") for c in bus["bus_compatible"]):
            return bus["bus_path"]
    return None


class ReadOnlyBus:
    """Forwards read_reg only; any other access fails before touching I2C."""

    def __init__(self, bus):
        self._bus = bus

    def read_reg(self, addr, reg, nbytes):
        return self._bus.read_reg(addr, reg, nbytes)

    def __getattr__(self, name):
        raise PermissionError("stage0 readout is read-only; refused %s" % name)


def smbus_block_read(bus, addr: int, reg: int, length: int) -> dict:
    raw = bytes(bus.read_reg(addr, reg, length + 1))
    entry = {"length_byte": raw[0] if raw else None, "raw": raw.hex()}
    if not raw or raw[0] < length:
        entry["error"] = "short block (length byte %r < %d)" % (raw[:1].hex(), length)
        return entry
    entry["payload"] = raw[1:1 + length].hex()
    return entry


def snapshot(bus, contract: dict, port: int, regmap: dict) -> dict:
    hpm = contract["ports"][port]["hpm"]
    addr = hpm["i2c_addr"]
    regs = {}
    errors = {}
    for r in regmap["registers"]:
        if r["length"] is None or r["name"] == "DATA1":
            continue  # unknown length, or command mailbox (meaningless at rest)
        entry = smbus_block_read(bus, addr, r["addr"], r["length"])
        if "payload" in entry:
            regs["0x%02x" % r["addr"]] = entry["payload"]
        else:
            errors["0x%02x" % r["addr"]] = entry
    return {"port": port, "i2c_addr": addr, "hpm_path": hpm["path"],
            "registers": regs, "errors": errors}


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=1, help="contract port index")
    ap.add_argument("--label", required=True, help="physical state, e.g. empty, monitor-plugged")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(Path(__file__).resolve().parents[2] / "config/j313-tb-extdisplay.json"))
    args = ap.parse_args(argv)

    from m1n1.setup import u  # noqa: E402  (connects to the proxy)
    from m1n1.hw.i2c import I2C  # noqa: E402

    contract = json.loads(Path(args.contract).read_text())
    regmap = load_map(DEFAULT_MAP)
    if not 0 <= args.port < len(contract["ports"]):
        raise SystemExit("no port %d in the contract" % args.port)
    bus_path = bus_for_port(contract, args.port)
    if bus_path is None:
        raise SystemExit("port %d: its HPM is not on an I2C bus this tool reads" % args.port)
    bus = ReadOnlyBus(I2C(u, bus_path))
    result = snapshot(bus, contract, args.port, regmap)
    result["label"] = args.label
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    result["contract_adt_sha256"] = contract["source"]["adt_sha256"]
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(json.dumps(result, indent=2) + "\n")
    print("wrote", args.output, "registers", len(result["registers"]), "errors", len(result["errors"]))
    return 0 if not result["errors"] else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
