#!/usr/bin/env python3
"""Extract the external-display / Type-C / ACIO contract of an Apple SoC
machine from its raw ADT (any machine; output named config/<machine>-tb-extdisplay.json).

Usage:
    python3 tools/tb_extdisplay/extract_contract.py <adt.bin> [-o out.json]

Only topology, addresses, interrupt numbers, I2C addresses and phandle links
of the nodes below are exported.  No serial numbers, MAC addresses, nonces or
other device-unique values are copied: the output is safe to commit.  The
source blob is identified by its SHA-256 only.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tb_extdisplay.adt import AdtNode, find, load_adt, walk  # noqa: E402

FORMAT_VERSION = 2


_RANGES: List[tuple] = []


def _load_ranges(root: AdtNode) -> None:
    """/arm-io ranges: (u64 child, u64 parent, u64 size) triples (2+2+2 cells)."""
    _RANGES.clear()
    arm_io = find(root, "/arm-io")
    raw = arm_io.props.get("ranges", b"") if arm_io else b""
    for off in range(0, len(raw) - len(raw) % 24, 24):
        _RANGES.append(struct.unpack_from("<QQQ", raw, off))


def translate(addr: int) -> int:
    """Translate an arm-io child address to a CPU physical address."""
    for child, parent, size in _RANGES:
        if child <= addr < child + size:
            return parent + (addr - child)
    raise ValueError("address 0x%x outside /arm-io ranges" % addr)


def _reg_pairs(node: AdtNode) -> List[Dict[str, str]]:
    """ADT reg on t8103 arm-io children: (u64 address, u64 size) pairs,
    translated through /arm-io ranges to CPU physical addresses."""
    raw = node.props.get("reg", b"")
    out = []
    for off in range(0, len(raw) - len(raw) % 16, 16):
        addr, size = struct.unpack_from("<QQ", raw, off)
        out.append({"addr": "0x%x" % translate(addr), "size": "0x%x" % size})
    return out


def _u32_list(node: AdtNode, prop: str) -> Optional[List[int]]:
    if prop not in node.props:
        return None
    return node.u32s(prop)


def _u32(node: AdtNode, prop: str) -> Optional[int]:
    if prop not in node.props or len(node.props[prop]) < 4:
        return None
    return node.u32(prop)


def _phandle_index(root: AdtNode) -> Dict[int, str]:
    index = {}
    for path, node in walk(root):
        ph = _u32(node, "AAPL,phandle")
        if ph is not None:
            index[ph] = path
    return index


def _ref(index: Dict[int, str], value: Optional[int]) -> Optional[str]:
    if value is None:
        return None
    return index.get(value, "phandle:0x%x" % value)


def _need(root: AdtNode, path: str) -> AdtNode:
    node = find(root, path)
    if node is None:
        raise SystemExit("ADT has no %s" % path)
    return node


def _by_compat(root: AdtNode, prefix: str):
    for path, node in walk(root):
        if "compatible" in node.props and any(c.startswith(prefix) for c in node.strings("compatible")):
            yield path, node


def _parent_path(path: str) -> str:
    return path.rsplit("/", 1)[0]


def _dpin(ph, path, dpin):
    return {
        "path": path,
        "reg": _reg_pairs(dpin),
        "aic_irqs": _u32_list(dpin, "interrupts"),
        "transport_tunneled": _u32(dpin, "transport-tunneled"),
        "transport_index": _u32(dpin, "transport-index"),
        "dp_switch_dfp_port": _u32(dpin, "dp-switch-dfp-port"),
        "acio_parent": _ref(ph, _u32(dpin, "acio-parent")),
    }


def extract(blob: bytes) -> dict:
    """Discover every Type-C port, display crossbar and external display pipe
    from the ADT; nothing machine-specific is assumed (paths, counts and
    indices all come from compatibles and phandle links)."""
    root = load_adt(blob)
    _load_ranges(root)
    ph = _phandle_index(root)
    target = root.string("target-type") if "target-type" in root.props else None
    soc = root.strings("compatible") if "compatible" in root.props else []

    contract: dict = {
        "format_version": FORMAT_VERSION,
        "source": {
            "adt_sha256": hashlib.sha256(blob).hexdigest(),
            "adt_size": len(blob),
            "target_type": target,
            "compatible": soc,
            "extractor": "tools/tb_extdisplay/extract_contract.py",
        },
        "crossbars": [],
        "pipes": [],
        "hpm_buses": [],
        "ports": [],
    }

    for path, xbar in _by_compat(root, "display-crossbar,"):
        contract["crossbars"].append({
            "path": path,
            "compatible": xbar.string("compatible"),
            "ufp_endpoints": xbar.strings("ufp-endpoints"),
            "ufp_count_property": _u32(xbar, "ufp-count"),
            "dfp_endpoints": xbar.strings("dfp-endpoints"),
        })
        for ufp_index, ufp in enumerate(xbar.strings("ufp-endpoints")):
            disp_path = _parent_path(path) + "/" + ufp
            disp = find(root, disp_path)
            dcp_path, dcp = None, None
            for p2, n2 in walk(root):
                if (_ref(ph, _u32(n2, "dp-switch-parent")) == path and "role" in n2.props
                        and _u32(n2, "dp-switch-ufp-endpoint") == ufp_index):
                    dcp_path, dcp = p2, n2
            pipe = {"name": ufp, "crossbar": path, "ufp_index": ufp_index}
            if dcp is not None:
                pipe["dcp"] = {
                    "path": dcp_path,
                    "compatible": dcp.string("compatible"),
                    "role": dcp.string("role"),
                    "reg": _reg_pairs(dcp),
                    "aic_irqs": _u32_list(dcp, "interrupts"),
                    "dp_switch_ufp_port": _u32(dcp, "dp-switch-ufp-port"),
                    "iommu_parent": _ref(ph, _u32(dcp, "iommu-parent")),
                    "has_rtkit_nub": any(c.name.startswith("iop-") for c in dcp.children),
                }
            if disp is not None:
                iommu = _u32_list(disp, "iommu-parent") or []
                pipe["disp"] = {
                    "path": disp_path,
                    "compatible": disp.string("compatible"),
                    "device_type": disp.string("device_type"),
                    "external": _u32(disp, "external"),
                    "reg": _reg_pairs(disp),
                    "aic_irqs": _u32_list(disp, "interrupts"),
                    "iommu_parents": [_ref(ph, v) for v in iommu],
                }
            contract["pipes"].append(pipe)

    hpms = []
    for mgr_path, mgr in _by_compat(root, "usbc,manager"):
        bus_path = _parent_path(mgr_path)
        bus = find(root, bus_path)
        irq = _u32_list(mgr, "interrupts") or []
        parent = _ref(ph, _u32(mgr, "interrupt-parent"))
        contract["hpm_buses"].append({
            "bus_path": bus_path,
            "bus_compatible": bus.strings("compatible") if bus is not None and "compatible" in bus.props else [],
            "bus_reg": _reg_pairs(bus) if bus is not None else [],
            "bus_aic_irqs": _u32_list(bus, "interrupts") if bus is not None else None,
            "manager_path": mgr_path,
            "manager_interrupt_parent": parent,
            "gpio_reg": _reg_pairs(find(root, parent))[:1] if parent and parent.startswith("/") else [],
            "manager_gpio_pin": irq[0] if irq else None,
            "manager_gpio_flags": irq[1] if len(irq) > 1 else None,
        })
        for child in mgr.children:
            hpms.append((mgr_path + "/" + child.name, child))

    atcs = {_u32(n, "AAPL,phandle"): (p, n) for p, n in _by_compat(root, "atc-phy,")}
    dpphys = list(_by_compat(root, "atc-dpphy,"))
    dpxbars = {_u32(n, "AAPL,phandle"): (p, n) for p, n in _by_compat(root, "atc-dpxbar,")}
    dpins = list(_by_compat(root, "atc-dpin,"))
    apciecs = list(_by_compat(root, "apciec,"))

    for hpm_path, hpm in hpms:
        acio_path = _ref(ph, _u32(hpm, "acio-parent"))
        acio = find(root, acio_path) if acio_path and acio_path.startswith("/") else None
        atc_ph = _u32(acio, "atc-phy-parent") if acio is not None else None
        if atc_ph not in atcs:
            raise SystemExit("%s: no ATC PHY through acio-parent" % hpm_path)
        atc_path, atc = atcs[atc_ph]
        instance = _u32(atc, "instance")
        native = [(p, n) for p, n in dpphys if _u32(n, "atc-phy") == atc_ph]
        if len(native) != 1:
            raise SystemExit("%s: expected one native DP adapter" % atc_path)
        dpphy_path, dpphy = native[0]
        xbar_path, xbar = dpxbars.get(_u32(dpphy, "dpxbar-parent"), (None, None))
        drd_path = "/arm-io/usb-drd%d" % instance
        drd = find(root, drd_path)
        apciec = [(p, n) for p, n in apciecs if _ref(ph, _u32(n, "acio-parent")) == acio_path]
        dock = _ref(ph, _u32(hpm, "dock"))
        dock_node = find(root, dock) if dock and dock.startswith("/") else None
        contract["ports"].append({
            "index": None,
            "port_number": _u32(hpm, "port-number"),
            "location": hpm.string("port-location") if "port-location" in hpm.props else None,
            "dock_component": dock,
            "dock_transports_supported": _u32_list(dock_node, "transports-supported") if dock_node else None,
            "hpm": {
                "path": hpm_path,
                "compatible": hpm.string("compatible"),
                "i2c_addr": _u32(hpm, "hpm-iic-addr"),
                "hpm_class_type": _u32(hpm, "hpm-class-type"),
                "rid": _u32(hpm, "rid"),
                "fw_personality": hpm.string("usbc-fw-personality") if "usbc-fw-personality" in hpm.props else None,
                "acio_parent": acio_path,
                "transports_supported": _u32_list(hpm, "transports-supported"),
            },
            "atc_phy": {
                "path": atc_path,
                "compatible": atc.string("compatible"),
                "instance": instance,
                "reg": _reg_pairs(atc),
                "tunables": sorted(k for k in atc.props if k.startswith("tunable")),
            },
            "usb_drd": {"path": drd_path, "reg": _reg_pairs(drd)[:1]} if drd is not None else None,
            "dpxbar": {
                "path": xbar_path,
                "compatible": xbar.string("compatible"),
                "reg": _reg_pairs(xbar),
            } if xbar is not None else None,
            "dpphy_native": {
                "path": dpphy_path,
                "transport_tunneled": _u32(dpphy, "transport-tunneled"),
                "transport_type": _u32(dpphy, "transport-type"),
                "dp_switch_dfp_port": _u32(dpphy, "dp-switch-dfp-port"),
                "dp_switch_dfp_endpoint": _u32(dpphy, "dp-switch-dfp-endpoint"),
                "dp_switch_parent": _ref(ph, _u32(dpphy, "dp-switch-parent")),
                "atc_phy": atc_path,
                "dpxbar_parent": xbar_path,
            },
            "dpin_tunneled": sorted((_dpin(ph, p, n) for p, n in dpins if _u32(n, "atc-phy") == atc_ph),
                                    key=lambda d: d["dp_switch_dfp_port"]),
            "acio": {
                "path": acio_path,
                "compatible": acio.string("compatible"),
                "reg": _reg_pairs(acio),
                "aic_irqs": _u32_list(acio, "interrupts"),
                "atc_phy_parent": atc_path,
                "acio_cpu": _ref(ph, _u32(acio, "acio-cpu")),
                "vid_did": "0x%08x" % _u32(acio, "vid-did") if _u32(acio, "vid-did") is not None else None,
                "spec_version": _u32(acio, "spec-version"),
            },
            "apciec": {
                "path": apciec[0][0],
                "compatible": apciec[0][1].string("compatible"),
                "device_type": apciec[0][1].string("device_type"),
                "acio_parent": acio_path,
            } if apciec else None,
        })
    contract["ports"].sort(key=lambda p: p["atc_phy"]["instance"])
    for i, port in enumerate(contract["ports"]):
        port["index"] = i
    return contract


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("adt")
    ap.add_argument("-o", "--output")
    args = ap.parse_args(argv)
    contract = extract(Path(args.adt).read_bytes())
    text = json.dumps(contract, indent=2, sort_keys=False) + "\n"
    if args.output:
        Path(args.output).write_text(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
