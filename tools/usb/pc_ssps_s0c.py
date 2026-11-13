#!/usr/bin/env python3
"""TBX-S0c: put ONE USB-C port controller (tipd family) into system power state S0 at
the m1n1 proxy, with read-only snapshots before and after.  Owner: USB session.

Run on the host attached to the machine at "Running proxy", no guest:

    PYTHONPATH=<m1n1_windows/proxyclient> python3 tools/usb/pc_ssps_s0c.py \
        --port 1 -o .local/usb/S0c/port1.json            # dry run: reads only
    ... add --execute to send the single SSPS command.

What it does (exact bytes, SMBus block protocol of the TPS6598x family as used by
m1n1 src/tps6598x.c and src/i2c.c):
  1. snapshot: CMD1 0x08 (4), DATA1 0x09 (4), INT_MASK1 0x16 (9), STATUS 0x1a (4),
     SYSTEM_POWER_STATE 0x20 (1), POWER_STATUS 0x3f (2), DATA_STATUS 0x5f (4),
     RX_IDENTITY_SOP 0x48 (25, partner VID/PID when attached).
  2. only with --execute, only if SYSTEM_POWER_STATE != 0 and CMD1 == 0 (idle):
       write 0x09: 01 00              (length 1, target state S0)
       write 0x08: 04 53 53 50 53     (length 4, "SSPS")
       poll  0x08 (4 bytes, little-endian, as m1n1 i2c_smbus_read32) every 1 ms:
         0x00000000 -> done; 0x444d4321 ("!CMD") -> rejected; still busy after
         1000 ms -> timeout.  Same classification and bound as m1n1
         tps6598x_cmd_poll_classify() (src/tps6598x_cmd.h, tested against it).
       After done: read DATA1 byte 0 (task result, 0 = success).
  3. snapshots of 0x20/0x1a/0x3f/0x5f every 100 ms for 3 s, then the full snapshot.
No other write is ever issued: the bus wrapper refuses any write except the two
above; the tool refuses a port whose controller reports a partner with this machine
as USB device (the debug-host / m1n1 proxy link); bus base and address come only from
the machine contract generated from the ADT (tools/usb/usb_contract.py).

The I2C sequences mirror m1n1 src/i2c.c (clear FIFOs, clear status, TX queue, RX
drain) instead of proxyclient m1n1/hw/i2c.py, which rewrites the controller clock
divider and leaves it disabled (EXP2400 note).
"""
from __future__ import annotations

import argparse
import json
import sys
import time

# m1n1 src/tps6598x_cmd.h (checked by tests/test_usb_pc_ssps.py)
CMD_INVALID = 0x444D4321
CMD_TIMEOUT_US = 1_000_000
CMD_POLL_US = 1_000  # host-side poll period; each proxy round trip is itself ~ms

REG_CMD1, REG_DATA1, REG_INT_MASK1 = 0x08, 0x09, 0x16
REG_STATUS, REG_POWER_STATE, REG_POWER_STATUS = 0x1A, 0x20, 0x3F
REG_DATA_STATUS, REG_RX_IDENTITY_SOP = 0x5F, 0x48
SNAPSHOT = [(REG_CMD1, 4), (REG_DATA1, 4), (REG_INT_MASK1, 9), (REG_STATUS, 4),
            (REG_POWER_STATE, 1), (REG_POWER_STATUS, 2), (REG_DATA_STATUS, 4),
            (REG_RX_IDENTITY_SOP, 25)]
WATCH = [(REG_POWER_STATE, 1), (REG_STATUS, 4), (REG_POWER_STATUS, 2), (REG_DATA_STATUS, 4)]

# m1n1 src/i2c.c PASEMI_* (controller registers)
FIFO_TX, FIFO_RX, I2C_STATUS, I2C_CONTROL = 0x00, 0x04, 0x14, 0x1C
TX_READ, TX_STOP, TX_START, RX_EMPTY = 1 << 10, 1 << 9, 1 << 8, 1 << 8
STATUS_BUSY, CONTROL_CLEAR = 1 << 28, (1 << 10) | (1 << 9)

SSPS_DATA = bytes([0x00])
SSPS_CMD = b"SSPS"


def classify_cmd1(value: int, elapsed_us: int) -> str:
    """Mirror of m1n1 tps6598x_cmd_poll_classify()."""
    if value == 0:
        return "done"
    if value == CMD_INVALID:
        return "invalid"
    if elapsed_us >= CMD_TIMEOUT_US:
        return "timeout"
    return "busy"


def le32(b: bytes) -> int:
    return int.from_bytes(bytes(b[:4]).ljust(4, b"\0"), "little")


class Bus:
    """PASemi I2C through the m1n1 proxy (p.read32/p.write32/p.set32), byte-exact
    with m1n1 src/i2c.c.  Bounded: every wait raises after its limit."""

    def __init__(self, p, base: int, addr: int):
        self.p, self.base, self.addr = p, base, addr
        self.allowed_writes = {(REG_DATA1, bytes([1]) + SSPS_DATA),
                               (REG_CMD1, bytes([4]) + SSPS_CMD)}
        self.writes = []

    def _start(self):
        self.p.set32(self.base + I2C_CONTROL, CONTROL_CLEAR)
        self.p.write32(self.base + I2C_STATUS, 0xFFFFFFFF)

    def _wait_idle(self, limit=50_000):
        for _ in range(limit):
            if not self.p.read32(self.base + I2C_STATUS) & STATUS_BUSY:
                return
        raise TimeoutError("i2c transfer did not end")

    def read(self, reg: int, length: int) -> bytes:
        self._start()
        self.p.write32(self.base + FIFO_TX, TX_START | (self.addr << 1))
        self.p.write32(self.base + FIFO_TX, reg)
        self.p.write32(self.base + FIFO_TX, TX_START | (self.addr << 1) | 1)
        self.p.write32(self.base + FIFO_TX, TX_READ | TX_STOP | (length + 1))
        out = []
        for _ in range(length + 1):
            for _ in range(5000):
                v = self.p.read32(self.base + FIFO_RX)
                if not v & RX_EMPTY:
                    break
            else:
                raise TimeoutError("i2c read FIFO empty")
            out.append(v & 0xFF)
        self._wait_idle()
        if out[0] < length:
            raise IOError("short block: device sent %d of %d bytes" % (out[0], length))
        return bytes(out[1:])

    def write(self, reg: int, data: bytes) -> None:
        block = bytes([len(data)]) + bytes(data)
        if (reg, block) not in self.allowed_writes:
            raise PermissionError("write 0x%02x %s refused" % (reg, block.hex()))
        self.writes.append((reg, block.hex()))
        self._start()
        self.p.write32(self.base + FIFO_TX, TX_START | (self.addr << 1))
        self.p.write32(self.base + FIFO_TX, reg)
        for i, byte in enumerate(block):
            self.p.write32(self.base + FIFO_TX, byte | (TX_STOP if i == len(block) - 1 else 0))
        self._wait_idle()


def snapshot(bus: Bus, regs=SNAPSHOT) -> dict:
    out = {}
    for reg, length in regs:
        try:
            out["0x%02x" % reg] = bus.read(reg, length).hex()
        except (IOError, TimeoutError) as e:
            out["0x%02x" % reg] = "error: %s" % e
    return out


def ssps_s0(bus: Bus, clock=time.monotonic, sleep=time.sleep) -> dict:
    """The single command, exactly as m1n1 tps6598x_powerup()/tps6598x_command()
    with the corrected poll.  Returns a result record; never retries."""
    state = bus.read(REG_POWER_STATE, 1)[0]
    if state == 0:
        return {"action": "none", "reason": "already S0"}
    cmd1 = le32(bus.read(REG_CMD1, 4))
    if cmd1 != 0:
        return {"action": "none", "reason": "CMD1 busy 0x%08x" % cmd1}
    bus.write(REG_DATA1, SSPS_DATA)
    bus.write(REG_CMD1, SSPS_CMD)
    t0 = clock()
    while True:
        value = le32(bus.read(REG_CMD1, 4))
        verdict = classify_cmd1(value, int((clock() - t0) * 1e6))
        if verdict != "busy":
            break
        sleep(CMD_POLL_US / 1e6)
    result = {"action": "SSPS 0", "verdict": verdict, "cmd1": "0x%08x" % value,
              "poll_ms": round((clock() - t0) * 1000, 1)}
    if verdict == "done":
        result["task_result"] = bus.read(REG_DATA1, 4)[0]
    return result


def resolve(contract: dict, port: int):
    """Bus base and address of port K's controller from the machine contract
    (tools/usb/usb_contract.py extract <ADT>)."""
    p = contract["ports"].get(str(port))
    if p is None or contract.get("pc_transport") != "i2c" or not contract["pc_bus"]["regs"]:
        raise LookupError("port %d has no I2C port controller in the contract" % port)
    return contract["pc_bus"]["regs"][0][0], p["hpm"]["i2c_addr"]


def proxy_link_guard(bus: Bus) -> str | None:
    """Refuse the port that carries the debug-host link: a partner is present and we
    are the USB device (STATUS bit 0 plug present, bit 6 data role = 0 = UFP)."""
    status = le32(bus.read(REG_STATUS, 4))
    if status & 1 and not status & (1 << 6):
        return "partner present and this machine is UFP (STATUS 0x%08x): debug-host link" % status
    return None


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--execute", action="store_true", help="send the single SSPS 0")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--contract", default=str(__import__("pathlib").Path(__file__).resolve()
                                              .parents[2] / "tests/fixtures/j313-usb-contract.json"))
    args = ap.parse_args(argv)
    contract = json.load(open(args.contract))
    base, addr = resolve(contract, args.port)

    from m1n1.setup import p  # noqa: E402  (proxyclient, at "Running proxy")
    bus = Bus(p, base, addr)
    refusal = proxy_link_guard(bus)
    if refusal:
        print("refused: " + refusal, file=sys.stderr)
        return 2
    record = {"tool": "pc_ssps_s0c", "port": args.port, "bus_base": hex(base), "addr": hex(addr),
              "contract_adt_sha256": contract.get("adt_sha256"), "before": snapshot(bus)}
    if args.execute:
        record["command"] = ssps_s0(bus)
        watch = []
        t0 = time.monotonic()
        while time.monotonic() - t0 < 3.0:
            watch.append({"t_ms": round((time.monotonic() - t0) * 1000), **snapshot(bus, WATCH)})
            time.sleep(0.1)
        record["watch"] = watch
    record["after"] = snapshot(bus)
    record["writes"] = bus.writes
    with open(args.output, "w") as f:
        json.dump(record, f, indent=1)
    print(json.dumps({k: record.get(k) for k in ("port", "addr", "command", "writes")}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
