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

from tb_extdisplay.adt import find, load_adt, walk  # noqa: E402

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


def switchable(root, owned):
    """Split the domains that `owned` nodes use into (may_switch, must_stay).

    A domain may be switched off by the owner of `owned` only if nothing else
    can depend on it: no other device tree node uses it, directly or through a
    parent chain, and no domain below it is outside the switchable set.  A
    domain that only looks unused (a child without a device tree node) counts
    as used, because we cannot know who needs it.

    Virtual domains have no register and are left out of may_switch.
    must_stay maps each refused domain name to the reasons.
    """
    table = parse_devices(find(root, "/arm-io/pmgr"))
    owned = set(owned)
    users = {}
    mine = {}
    for path, node in walk(root):
        gates = [g for key in ("clock-gates", "power-gates") if key in node.props
                 for g in node.u32s(key)]
        for gate in gates:
            stack, seen = [gate & 0xFFFF], set()
            while stack:
                dev_id = stack.pop()
                if dev_id in seen or dev_id not in table:
                    continue
                seen.add(dev_id)
                stack.extend(table[dev_id]["parents"])
                (mine if path in owned else users).setdefault((gate >> 28, dev_id), set()).add(path)
    missing = owned - {p for paths in mine.values() for p in paths}
    if missing:
        raise KeyError(f"no power domain: {sorted(missing)}")

    refused = {key: sorted(users[key]) for key in mine if key in users}
    changed = True
    while changed:
        changed = False
        for key in mine:
            if key in refused:
                continue
            die, dev_id = key
            below = sorted(d["name"] for d in table.values() if dev_id in d["parents"]
                           and ((die, d["id"]) not in mine or (die, d["id"]) in refused))
            if below:
                refused[key] = ["domain " + name for name in below]
                changed = True
    name = {key: table[key[1]]["name"] for key in mine}
    return (sorted(name[k] for k in mine if k not in refused
                   and not table[k[1]]["flags"] & FLAG_VIRTUAL),
            {name[k]: v for k, v in sorted(refused.items())})


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("adt")
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--switchable", action="store_true",
                    help="which domains of these nodes may be switched off")
    args = ap.parse_args(argv)
    if args.switchable:
        may, stay = switchable(load_adt(Path(args.adt).read_bytes()), args.paths)
        print(json.dumps({"may_switch": may, "must_stay": stay}, indent=1))
        return 0
    print(json.dumps(report(Path(args.adt).read_bytes(), args.paths), indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
