#!/usr/bin/env python3
"""Extract the J313 external-display / Type-C / ACIO contract from a raw ADT.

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

FORMAT_VERSION = 1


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


def extract(blob: bytes) -> dict:
    root = load_adt(blob)
    _load_ranges(root)
    ph = _phandle_index(root)

    target = root.string("target-type") if "target-type" in root.props else None
    if target != "J313":
        raise SystemExit("not a J313 ADT (target-type=%r)" % target)

    xbar = _need(root, "/arm-io/display-crossbar0")
    contract: dict = {
        "format_version": FORMAT_VERSION,
        "source": {
            "adt_sha256": hashlib.sha256(blob).hexdigest(),
            "adt_size": len(blob),
            "target_type": target,
            "extractor": "tools/tb_extdisplay/extract_contract.py",
        },
        "display_crossbar": {
            "path": "/arm-io/display-crossbar0",
            "compatible": xbar.string("compatible"),
            "ufp_endpoints": xbar.strings("ufp-endpoints"),
            "ufp_count_property": _u32(xbar, "ufp-count"),
            "dfp_endpoints": xbar.strings("dfp-endpoints"),
        },
        "dcpext": {},
        "dispext0": {},
        "hpm_bus": {},
        "ports": [],
    }

    dcpext = _need(root, "/arm-io/dcpext")
    contract["dcpext"] = {
        "compatible": dcpext.string("compatible"),
        "role": dcpext.string("role"),
        "reg": _reg_pairs(dcpext),
        "aic_irqs": _u32_list(dcpext, "interrupts"),
        "dp_switch_parent": _ref(ph, _u32(dcpext, "dp-switch-parent")),
        "dp_switch_ufp_port": _u32(dcpext, "dp-switch-ufp-port"),
        "dp_switch_ufp_endpoint": _u32(dcpext, "dp-switch-ufp-endpoint"),
        "iommu_parent": _ref(ph, _u32(dcpext, "iommu-parent")),
        "has_rtkit_nub": dcpext.child("iop-dcpext-nub") is not None,
    }
    dispext = _need(root, "/arm-io/dispext0")
    iommu = _u32_list(dispext, "iommu-parent") or []
    contract["dispext0"] = {
        "compatible": dispext.string("compatible"),
        "device_type": dispext.string("device_type"),
        "external": _u32(dispext, "external"),
        "reg": _reg_pairs(dispext),
        "aic_irqs": _u32_list(dispext, "interrupts"),
        "iommu_parents": [_ref(ph, v) for v in iommu],
        "framebuffer_width": _u32(dispext, "framebuffer-width"),
        "framebuffer_height": _u32(dispext, "framebuffer-height"),
    }

    i2c = _need(root, "/arm-io/i2c0")
    mgr = _need(root, "/arm-io/i2c0/hpmBusManager")
    mgr_irq = _u32_list(mgr, "interrupts") or []
    contract["hpm_bus"] = {
        "i2c_path": "/arm-io/i2c0",
        "i2c_compatible": i2c.strings("compatible"),
        "i2c_reg": _reg_pairs(i2c),
        "i2c_aic_irqs": _u32_list(i2c, "interrupts"),
        "manager_compatible": mgr.string("compatible"),
        "manager_interrupt_parent": _ref(ph, _u32(mgr, "interrupt-parent")),
        "gpio_reg": _reg_pairs(find(root, _ref(ph, _u32(mgr, "interrupt-parent"))))[:1],
        "manager_gpio_pin": mgr_irq[0] if mgr_irq else None,
        "manager_gpio_flags": mgr_irq[1] if len(mgr_irq) > 1 else None,
    }

    for idx in (0, 1):
        hpm = _need(root, "/arm-io/i2c0/hpmBusManager/hpm%d" % idx)
        atc = _need(root, "/arm-io/atc-phy%d" % idx)
        acio = _need(root, "/arm-io/acio%d" % idx)
        dpphy = _need(root, "/arm-io/atc%d-dpphy" % idx)
        dpxbar = _need(root, "/arm-io/atc%d-dpxbar" % idx)
        drd = _need(root, "/arm-io/usb-drd%d" % idx)
        apciec = _need(root, "/arm-io/apciec%d" % idx)
        dpins = []
        for j in (0, 1):
            dpin = _need(root, "/arm-io/atc%d-dpin%d" % (idx, j))
            dpins.append({
                "path": "/arm-io/atc%d-dpin%d" % (idx, j),
                "reg": _reg_pairs(dpin),
                "aic_irqs": _u32_list(dpin, "interrupts"),
                "transport_tunneled": _u32(dpin, "transport-tunneled"),
                "transport_index": _u32(dpin, "transport-index"),
                "dp_switch_dfp_port": _u32(dpin, "dp-switch-dfp-port"),
                "acio_parent": _ref(ph, _u32(dpin, "acio-parent")),
            })
        dock = _ref(ph, _u32(hpm, "dock"))
        dock_node = find(root, dock) if dock and dock.startswith("/") else None
        contract["ports"].append({
            "index": idx,
            "port_number": _u32(hpm, "port-number"),
            "location": hpm.string("port-location"),
            "dock_component": dock,
            "dock_transports_supported": _u32_list(dock_node, "transports-supported") if dock_node else None,
            "hpm": {
                "path": "/arm-io/i2c0/hpmBusManager/hpm%d" % idx,
                "compatible": hpm.string("compatible"),
                "i2c_addr": _u32(hpm, "hpm-iic-addr"),
                "hpm_class_type": _u32(hpm, "hpm-class-type"),
                "rid": _u32(hpm, "rid"),
                "fw_personality": hpm.string("usbc-fw-personality") if "usbc-fw-personality" in hpm.props else None,
                "acio_parent": _ref(ph, _u32(hpm, "acio-parent")),
                "transports_supported": _u32_list(hpm, "transports-supported"),
            },
            "atc_phy": {
                "path": "/arm-io/atc-phy%d" % idx,
                "compatible": atc.string("compatible"),
                "instance": _u32(atc, "instance"),
                "reg": _reg_pairs(atc),
                "tunables": sorted(k for k in atc.props if k.startswith("tunable")),
            },
            "usb_drd": {"path": "/arm-io/usb-drd%d" % idx, "reg": _reg_pairs(drd)[:1]},
            "dpxbar": {
                "path": "/arm-io/atc%d-dpxbar" % idx,
                "compatible": dpxbar.string("compatible"),
                "reg": _reg_pairs(dpxbar),
            },
            "dpphy_native": {
                "path": "/arm-io/atc%d-dpphy" % idx,
                "transport_tunneled": _u32(dpphy, "transport-tunneled"),
                "transport_type": _u32(dpphy, "transport-type"),
                "dp_switch_dfp_port": _u32(dpphy, "dp-switch-dfp-port"),
                "dp_switch_dfp_endpoint": _u32(dpphy, "dp-switch-dfp-endpoint"),
                "dp_switch_parent": _ref(ph, _u32(dpphy, "dp-switch-parent")),
                "atc_phy": _ref(ph, _u32(dpphy, "atc-phy")),
                "dpxbar_parent": _ref(ph, _u32(dpphy, "dpxbar-parent")),
            },
            "dpin_tunneled": dpins,
            "acio": {
                "path": "/arm-io/acio%d" % idx,
                "compatible": acio.string("compatible"),
                "reg": _reg_pairs(acio),
                "aic_irqs": _u32_list(acio, "interrupts"),
                "atc_phy_parent": _ref(ph, _u32(acio, "atc-phy-parent")),
                "acio_cpu": _ref(ph, _u32(acio, "acio-cpu")),
                "vid_did": "0x%08x" % _u32(acio, "vid-did") if _u32(acio, "vid-did") is not None else None,
                "spec_version": _u32(acio, "spec-version"),
            },
            "apciec": {
                "path": "/arm-io/apciec%d" % idx,
                "compatible": apciec.string("compatible"),
                "device_type": apciec.string("device_type"),
                "acio_parent": _ref(ph, _u32(apciec, "acio-parent")),
            },
        })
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
