"""Minimal read-only Apple Device Tree (ADT) parser, no third-party modules.

Layout (m1n1 src/adt.h): node = {u32 property_count, u32 child_count}, then
properties {char name[32]; u32 size (bit 31 = template flag); u8 value[size] padded to
4 bytes}, then the children.  Paths use the node "name" property, root = "".
"""
from __future__ import annotations

import struct


def parse(blob: bytes) -> dict[str, dict[str, bytes]]:
    nodes: dict[str, dict[str, bytes]] = {}

    def node(off: int, parent: str | None) -> int:
        if off + 8 > len(blob):
            raise ValueError("truncated ADT node header")
        nprops, nchildren = struct.unpack_from("<II", blob, off)
        off += 8
        props: dict[str, bytes] = {}
        for _ in range(nprops):
            if off + 36 > len(blob):
                raise ValueError("truncated ADT property")
            name = blob[off:off + 32].split(b"\0")[0].decode("ascii", "replace")
            size = struct.unpack_from("<I", blob, off + 32)[0] & 0x7FFFFFFF
            if off + 36 + size > len(blob):
                raise ValueError(f"property {name} overruns the ADT")
            props[name] = blob[off + 36:off + 36 + size]
            off += 36 + ((size + 3) & ~3)
        nm = props.get("name", b"?").split(b"\0")[0].decode("ascii", "replace")
        path = "" if parent is None else f"{parent}/{nm}"
        nodes[path] = props
        for _ in range(nchildren):
            off = node(off, path)
        return off

    end = node(0, None)
    if end != len(blob):
        raise ValueError("trailing bytes after the ADT root")
    return nodes


def phandles(nodes: dict[str, dict[str, bytes]]) -> dict[int, str]:
    out = {}
    for path, props in nodes.items():
        if "AAPL,phandle" in props and len(props["AAPL,phandle"]) >= 4:
            out[struct.unpack_from("<I", props["AAPL,phandle"])[0]] = path
    return out


def function(nodes, path: str, prop: str) -> dict | None:
    """ADT function reference: {u32 phandle, char op[4] (stored reversed), u32 args...}."""
    v = nodes.get(path, {}).get(prop)
    if v is None or len(v) < 8:
        return None
    n = (len(v) - 8) // 4
    return {"provider": phandles(nodes).get(struct.unpack_from("<I", v)[0]),
            "op": v[4:8][::-1].decode("ascii", "replace"),
            "args": list(struct.unpack_from(f"<{n}I", v, 8))}


def key_u32(key: str) -> int:
    """SMC key name -> the u32 as stored in ADT function args ("gP0d" -> 0x67503064)."""
    return int.from_bytes(key.encode("ascii"), "big")


def references(nodes, value: int) -> list[tuple[str, str]]:
    """(path, property) of every function-* property whose args contain value."""
    out = []
    for path, props in nodes.items():
        for name in props:
            if name.startswith("function-"):
                f = function(nodes, path, name)
                if f and value in f["args"]:
                    out.append((path, name))
    return out


def translate(nodes, parent: str, addr: int) -> int:
    """Child address -> parent address through `parent`'s ranges (u64 child, u64
    parent, u64 size entries; the /arm-io layout)."""
    rng = nodes[parent].get("ranges", b"")
    for off in range(0, len(rng) - 23, 24):
        child, par, size = struct.unpack_from("<QQQ", rng, off)
        if child <= addr < child + size:
            return par + (addr - child)
    raise ValueError(f"{addr:#x} outside {parent} ranges")


def regs(nodes, path: str) -> list[tuple[int, int]]:
    """(address, size) pairs of a node's reg (u64, u64 entries)."""
    reg = nodes[path]["reg"]
    return [struct.unpack_from("<QQ", reg, off) for off in range(0, len(reg) - 15, 16)]


def reg0_absolute(nodes, path: str) -> int:
    """First reg address of a node directly under /arm-io, translated to a CPU address."""
    parent = path.rsplit("/", 1)[0]
    if parent != "/arm-io":
        raise ValueError("only /arm-io children are supported")
    return translate(nodes, parent, regs(nodes, path)[0][0])


# APCIE reg layout (m1n1 src/pcie.c reg_info: shared_reg_count, then per-port blocks
# whose first entry is the port config).  Keyed by ADT compatible.
APCIE_SHARED_REGS = {"apcie,t8103": 6, "apcie,t6000": 6, "apcie,t8112": 6,
                     "apcie,t6020": 8, "apcie-ge,t6020": 8}


def apcie_bases(nodes, controller: str, port: int) -> dict:
    """ECAM, RC and port-config bases of one APCIE port from the live ADT."""
    node = nodes[controller]
    compat = node.get("compatible", b"").split(b"\0")[0].decode()
    if compat not in APCIE_SHARED_REGS:
        raise ValueError(f"unsupported APCIE compatible {compat!r}")
    shared = APCIE_SHARED_REGS[compat]
    nports = struct.unpack_from("<I", node["#ports"])[0]
    r = regs(nodes, controller)
    per_port, rest = divmod(len(r) - shared, nports)
    if rest or not 0 <= port < nports:
        raise ValueError(f"{controller}: {len(r)} regs do not split into {nports} ports")
    parent = controller.rsplit("/", 1)[0]
    first = shared + port * per_port
    # m1n1 pcie.c port block: +0 config, +1 LTSSM debug, +2 PHY, +3 PHY IP (+4 intr2axi)
    return {"compatible": compat,
            "ecam_base": translate(nodes, parent, r[0][0]),
            "rc_base": translate(nodes, parent, r[1][0]),
            "phy_base": translate(nodes, parent, r[2][0]),
            "port_base": translate(nodes, parent, r[first][0]),
            "port_phy_base": translate(nodes, parent, r[first + 2][0])}
