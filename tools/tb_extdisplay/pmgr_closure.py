#!/usr/bin/env python3
"""Which PMGR power-state registers m1n1's pmgr_adt_power_enable(path) writes.

Mirrors m1n1 src/pmgr.c: the node's "clock-gates" (die << 28 | id) are
enabled recursively, parents first (pmgr_set_mode_recursive with
target ACTIVE), virtual devices (flags & 0x10) get no register write.
The device table is /arm-io/pmgr "devices" (struct pmgr_device, 0x30
bytes); u8 vs u16 ids are detected as m1n1 does (id1 of the first two
devices differ -> u8 ids).

    python3 tools/tb_extdisplay/pmgr_closure.py <adt.bin> /arm-io/dcpext /arm-io/atc-phy1
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tb_extdisplay.adt import find, load_adt  # noqa: E402

DEV_SIZE = 0x30
FLAG_VIRTUAL = 0x10


def parse_devices(pmgr_node):
    raw = pmgr_node.props["devices"]
    devs = []
    for off in range(0, len(raw) - DEV_SIZE + 1, DEV_SIZE):
        d = raw[off:off + DEV_SIZE]
        flags = d[0]
        id1 = d[3]
        p8 = (d[4], d[5])
        p16 = struct.unpack_from("<HH", d, 4)
        addr_offset, psreg_idx = d[10], d[11]
        id2 = struct.unpack_from("<H", d, 26)[0]
        name = d[32:48].split(b"\0", 1)[0].decode("ascii", "replace")
        devs.append({"flags": flags, "id1": id1, "id2": id2, "p8": p8, "p16": p16,
                     "addr_offset": addr_offset, "psreg_idx": psreg_idx, "name": name})
    u8id = len(devs) >= 2 and devs[0]["id1"] != devs[1]["id1"]
    table = {}
    for d in devs:
        d["id"] = d["id1"] if u8id else d["id2"]
        d["parents"] = [p for p in (d["p8"] if u8id else d["p16"]) if p]
        table[d["id"]] = d
    return table


def closure(root, path, table):
    """Ordered list of (die, device) in m1n1's write order (parents first)."""
    node = find(root, path)
    if node is None or "clock-gates" not in node.props:
        raise KeyError(path)
    order = []

    def visit(die, dev_id):
        d = table[dev_id]
        for p in d["parents"]:
            visit(die, p)
        order.append((die, d))

    for gate in node.u32s("clock-gates"):
        visit(gate >> 28, gate & 0xFFFF)
    return order


def report(adt_blob: bytes, paths):
    root = load_adt(adt_blob)
    table = parse_devices(find(root, "/arm-io/pmgr"))
    out = {}
    for path in paths:
        seen, rows = set(), []
        for die, d in closure(root, path, table):
            key = (die, d["id"])
            if key in seen:
                continue
            seen.add(key)
            rows.append({"die": die, "id": d["id"], "name": d["name"],
                         "writes": not d["flags"] & FLAG_VIRTUAL,
                         "psreg_idx": d["psreg_idx"], "addr_offset": d["addr_offset"]})
        out[path] = rows
    return out


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("adt")
    ap.add_argument("paths", nargs="+")
    args = ap.parse_args(argv)
    print(json.dumps(report(Path(args.adt).read_bytes(), args.paths), indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
