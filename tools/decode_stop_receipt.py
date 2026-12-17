#!/usr/bin/env python3
"""Decode REG_BINARY Wom1StopReceipt v2 (receipts.c ADMISSION_STOP_RECEIPT, RQ-1).

Accepts a binary file or a kmd-receipts text dump ("Name hex" lines).
One STOP_ENTRY line per ring entry, oldest first: caller, status, the
refused check, whether RemoveDevice/Unload quiesced first, the image pin and
per-component quiesce timeouts (Event.Detail).
"""
import argparse
from pathlib import Path
import struct

NAME = "Wom1StopReceipt"
RING = 4
EVENT_FMT = "<4I" + "4IQ2I" + "4I" + "2I" + "2I"   # header, release info, surface, ownership, Detail
EVENT_SIZE = struct.calcsize(EVENT_FMT)               # 80
ENTRY_FMT = "<IIq"
ENTRY_SIZE = struct.calcsize(ENTRY_FMT) + EVENT_SIZE  # 96
SIZE = 16 + RING * ENTRY_SIZE
CALLERS = {2: "stop", 26: "release", 3: "remove", 0xF: "start-failed", 0x10: "unload"}
REFUSED = {0: "none", 1: "device-count", 2: "g3", 3: "scanout", 4: "paging", 5: "platform",
           6: "scheduler", 7: "backend", 8: "memory", 9: "interrupt", 10: "objects", 11: "b1"}
QUIESCE = ((0x10000, "pool"), (0x20000, "paging"), (0x40000, "platform"), (0x80000, "correlation"))


def decode(data):
    if len(data) != SIZE:
        raise ValueError("Wom1StopReceipt: %d bytes, v2 is %d" % (len(data), SIZE))
    version, size, count, nxt = struct.unpack_from("<4I", data, 0)
    if version != 2 or size != SIZE:
        raise ValueError("unsupported Wom1StopReceipt version %d bytes %d" % (version, size))
    entries = []
    for slot in range(RING):
        off = 16 + slot * ENTRY_SIZE
        seq, _, qpc = struct.unpack_from(ENTRY_FMT, data, off)
        if seq == 0:
            continue
        ev = struct.unpack_from(EVENT_FMT, data, off + 16)
        caller, target_in, mapped, status = ev[0:4]
        detail = ev[17]
        entries.append({
            "sequence": seq, "qpc": qpc, "caller": CALLERS.get(caller, str(caller)),
            "status": status, "detail": detail,
            "refused": REFUSED.get(detail & 0xFF, str(detail & 0xFF)),
            "quiesced": bool(detail & 0x100), "pinned": bool(detail & 0x200),
            "quiesce_timeouts": [n for b, n in QUIESCE if detail & b]})
    entries.sort(key=lambda e: e["sequence"])
    return {"count": count, "next": nxt, "entries": entries}


def read(path):
    raw = Path(path).read_bytes()
    if len(raw) == SIZE:
        return raw
    for line in raw.decode(errors="replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == NAME:
            return bytes.fromhex(parts[1])
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path")
    raw = read(parser.parse_args().path)
    if raw is None:
        print("STOP_RECEIPT absent")
        return
    if len(raw) == 16 + RING * 88:
        print("STOP_RECEIPT v1 (pre-RQ-1 package): no Detail")
        return
    r = decode(raw)
    print("STOP_RECEIPT v2 count %d" % r["count"])
    for e in r["entries"]:
        print("STOP_ENTRY seq %d caller %s status 0x%08x refused %s quiesced %d pinned %d timeouts %s" % (
            e["sequence"], e["caller"], e["status"], e["refused"], e["quiesced"], e["pinned"],
            ",".join(e["quiesce_timeouts"]) or "none"))


if __name__ == "__main__":
    main()
