#!/usr/bin/env python3
"""Extract and check the USB/Type-C hardware contract of an Apple Silicon machine from its ADT.

The ADT is the primary source for addresses, interrupts and I2C addresses
(AGENTS.md: do not guess register values).  This tool

  * parses a raw ADT blob (as captured by m1n1, e.g. ``adt.bin``),
  * translates every ``reg`` through ``/arm-io`` ``ranges``,
  * emits a compact JSON contract for every Type-C port (usb-drdK, K = 0..7), with
    the port controller found on an I2C "usbc,manager" bus or under nub-spmi, and
  * checks a firmware xHCI description (base, length, interrupt) and the
    stage-2 ownership plan against that contract.

Usage:
  usb_contract.py extract ADT.bin > contract.json
  usb_contract.py check contract.json --port 1 --xhci-base 0x502280000 \
      --xhci-length 0x100000 --irq 857

Register-layout facts that do not come from the ADT are cited where they are
used (DWC3 global register block offset, xHCI/DWC3 split).  Nothing here is
copied from Linux; the ADT format parser is an independent implementation of
the format documented by m1n1 (MIT).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from dataclasses import dataclass, field

# DWC3 global registers start at offset 0xc100 of the controller window
# (Synopsys DWC3 GSBUSCFG0; m1n1 src/usb_dwc3_regs.h and Mu
# AppleUsbTypeCBringupDxe.h use the same split).  The Apple vendor block
# follows at 0xcd00 (Asahi t8103.dtsi "dwc3-apple" reg 0x0228cd00).
DWC3_GLOBALS_OFFSET = 0xC100
APPLE_DWC3_VENDOR_OFFSET = 0xCD00
STAGE2_PAGE = 0x4000  # m1n1 stage-2 and DART page size on T8103 (ADT page-size = 0x4000)


@dataclass
class Node:
    name: str
    props: dict
    children: list = field(default_factory=list)

    def child(self, name):
        for c in self.children:
            if c.name == name:
                return c
        return None

    def u32s(self, prop):
        v = self.props.get(prop)
        if v is None:
            return None
        return list(struct.unpack('<%dI' % (len(v) // 4), v[: len(v) // 4 * 4]))

    def string(self, prop):
        v = self.props.get(prop)
        if v is None:
            return None
        return v.split(b'\0')[0].decode(errors='replace')


def parse_adt(blob: bytes) -> Node:
    def node(off):
        nprops, nchildren = struct.unpack_from('<II', blob, off)
        off += 8
        props = {}
        for _ in range(nprops):
            pname = blob[off:off + 32].split(b'\0')[0].decode()
            size = struct.unpack_from('<I', blob, off + 32)[0] & 0x7FFFFFFF
            props[pname] = blob[off + 36:off + 36 + size]
            off += 36 + ((size + 3) & ~3)
        n = Node(props.get('name', b'').split(b'\0')[0].decode(), props)
        for _ in range(nchildren):
            c, off = node(off)
            n.children.append(c)
        return n, off

    root, _ = node(0)
    return root


def lookup(root: Node, path: str):
    n = root
    for part in path.strip('/').split('/'):
        n = n.child(part) if n else None
    return n


def _cells(words, count):
    return sum(w << (32 * i) for i, w in enumerate(words[:count]))


def arm_io_ranges(root: Node):
    io = lookup(root, 'arm-io')
    ac = io.u32s('#address-cells')[0]
    sc = io.u32s('#size-cells')[0]
    pac = root.u32s('#address-cells')[0]
    w = io.u32s('ranges')
    step = ac + pac + sc
    out = []
    for i in range(0, len(w), step):
        child = _cells(w[i:], ac)
        parent = _cells(w[i + ac:], pac)
        size = _cells(w[i + ac + pac:], sc)
        out.append((child, parent, size))
    return ac, sc, out


def translated_regs(root: Node, node: Node):
    ac, sc, ranges = arm_io_ranges(root)
    w = node.u32s('reg') or []
    regs = []
    for i in range(0, len(w) - (ac + sc) + 1, ac + sc):
        addr = _cells(w[i:], ac)
        size = _cells(w[i + ac:], sc)
        for child, parent, rsize in ranges:
            if child <= addr < child + rsize:
                addr = parent + (addr - child)
                break
        else:
            raise ValueError('reg 0x%x of %s outside /arm-io ranges' % (addr, node.name))
        regs.append([addr, size])
    return regs


USB_NODE_PREFIXES = ('usb-drd', 'dart-usb', 'atc-phy')


def foreign_regions(root: Node, exclude_bus=None):
    """Translated regs of every /arm-io node that is not part of the USB
    complex (the I2C children are addressed on the bus, not in MMIO)."""
    out = []

    def walk(n, path):
        for k in n.children:
            p = path + '/' + k.name
            if not k.name.startswith(USB_NODE_PREFIXES) and k.name != exclude_bus \
                    and not path.startswith('/arm-io/' + str(exclude_bus)) and 'reg' in k.props:
                try:
                    for b, s in translated_regs(root, k):
                        out.append((p, b, s))
                except ValueError:
                    pass
            walk(k, p)

    walk(lookup(root, 'arm-io'), '/arm-io')
    return out


def _annotate(regs, foreign):
    """[base, size, shared_with] -- shared regs (e.g. PMGR windows listed by
    atc-phy) are not exclusively owned by the USB complex."""
    out = []
    for b, s in regs:
        shared = sorted({p for p, fb, fs in foreign if fb < b + s and fb + fs > b})
        out.append([b, s, shared])
    return out


def find_port_controller_bus(root: Node):
    """(bus node, manager node or None, transport): an /arm-io/i2cN whose first child
    is "usbc,manager" (CD321x), else an /arm-io/nub-spmi* node with hpmK children
    (SN201202x).  Mirrors m1n1 src/hv_usb_pc.c discovery."""
    io = lookup(root, 'arm-io')
    for n in io.children:
        if n.name.startswith('i2c') and n.children and \
                (n.children[0].string('compatible') or '').startswith('usbc,manager'):
            return n, n.children[0], 'i2c'
    for n in io.children:
        if n.name.startswith('nub-spmi') and any(c.name.startswith('hpm') for c in n.children):
            return n, None, 'spmi'
    return None, None, None


def extract(blob: bytes) -> dict:
    root = parse_adt(blob)
    pc_bus, _, _ = find_port_controller_bus(root)
    foreign = foreign_regions(root, pc_bus.name if pc_bus else None)
    contract = {
        'format': 'apple-usb-contract/2',
        'adt_sha256': hashlib.sha256(blob).hexdigest(),
        'machine': root.string('compatible') or root.string('target-type'),
        'ports': {},
    }
    bus, mgr, transport = find_port_controller_bus(root)
    contract['pc_transport'] = transport
    gpio = lookup(root, 'arm-io/gpio')
    contract['pc_bus'] = {
        'path': bus.name if bus else None,
        'regs': translated_regs(root, bus) if bus and 'reg' in bus.props else [],
        'aic_irq': (bus.u32s('interrupts') or [None])[0] if bus else None,
        'compatible': bus.string('compatible') if bus else None,
    }
    irq = mgr.u32s('interrupts') if mgr is not None and 'interrupts' in mgr.props else None
    contract['pc_irq'] = {
        # usbc,manager "interrupts" = <gpio-pin flags>; all its port controllers share it.
        'gpio_pin': irq[0] if irq else None,
        'gpio_flags': irq[1] if irq and len(irq) > 1 else None,
        'gpio_controller_regs': translated_regs(root, gpio) if gpio else [],
    }
    for idx in range(8):
        drd = lookup(root, 'arm-io/usb-drd%d' % idx)
        if drd is None:
            continue
        dart = lookup(root, 'arm-io/dart-usb%d' % idx)
        phy = lookup(root, 'arm-io/atc-phy%d' % idx)
        if mgr is not None:
            hpm = mgr.child('hpm%d' % idx)
        else:
            hpm = bus.child('hpm%d' % idx) if bus else None
        mapper = dart.child('mapper-usb%d' % idx) if dart else None
        contract['ports'][str(idx)] = {
            'port_number': drd.u32s('port-number')[0],
            'location': hpm.string('port-location') if hpm else None,
            'drd': {
                'regs': translated_regs(root, drd),
                'aic_irqs': drd.u32s('interrupts'),
                'compatible': drd.string('compatible'),
            },
            'dart': {
                'regs': translated_regs(root, dart),
                'aic_irq': dart.u32s('interrupts')[0],
                'compatible': dart.string('compatible'),
                'page_size': dart.u32s('page-size')[0],
                'sids_mask': dart.u32s('sids')[0],
                'mapper_reg': mapper.u32s('reg')[0] if mapper else None,
                'vm_base': dart.u32s('vm-base')[0],
            },
            'atc_phy': {
                'regs': _annotate(translated_regs(root, phy), foreign),
                'compatible': phy.string('compatible'),
            },
            'hpm': {
                'compatible': hpm.string('compatible') if hpm else None,
                'i2c_addr': hpm.props['hpm-iic-addr'][0] if hpm and 'hpm-iic-addr' in hpm.props else None,
            },
        }
    return contract


def page_down(v):
    return v & ~(STAGE2_PAGE - 1)


def page_up(v):
    return (v + STAGE2_PAGE - 1) & ~(STAGE2_PAGE - 1)


def guest_xhci_window(contract: dict, port: str):
    """xHCI-only window a guest may map: controller base up to the page that
    holds the DWC3 global registers (which own PHY, reset and mode)."""
    base, size = contract['ports'][port]['drd']['regs'][0]
    length = page_down(DWC3_GLOBALS_OFFSET)
    if length > size:
        raise ValueError('ADT xHCI window smaller than the xHCI register block')
    return base, length


def owned_regions(contract: dict, guest_port: str):
    """Regions EL2 must keep away from the guest (deny list before page
    alignment).  The guest port keeps only its xHCI window."""
    out = []
    for idx, p in contract['ports'].items():
        for r in p['dart']['regs']:
            out.append(('dart-usb%s' % idx, r[0], r[1]))
        for r in p['atc_phy']['regs']:
            if not r[2]:  # shared PMGR/APCIE windows stay a platform-wide decision
                out.append(('atc-phy%s' % idx, r[0], r[1]))
        for n, r in enumerate(p['drd']['regs']):
            out.append(('usb-drd%s.reg%d' % (idx, n), r[0], r[1]))
    for r in contract['pc_bus']['regs']:
        out.append((contract['pc_bus']['path'] or 'pc-bus', r[0], r[1]))
    return out


def deny_pages(contract: dict, guest_port: str):
    """Page-aligned, merged EL2-owned ranges minus the guest xHCI window."""
    gbase, glen = guest_xhci_window(contract, guest_port)
    spans = sorted((page_down(b), page_up(b + s)) for _, b, s in owned_regions(contract, guest_port))
    cut = []
    for start, end in spans:
        if start < gbase + glen and end > gbase:
            if start < gbase:
                cut.append((start, gbase))
            if end > gbase + glen:
                cut.append((gbase + glen, end))
        else:
            cut.append((start, end))
    merged = []
    for start, end in sorted(cut):
        if merged and start <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], end)
        else:
            merged.append([start, end])
    return [(s, e - s) for s, e in merged]


def check_firmware_xhci(contract: dict, port: str, base: int, length: int, irq: int):
    """Return a list of findings (empty = consistent and minimal)."""
    findings = []
    p = contract['ports'].get(port)
    if p is None:
        return ['port %s absent from ADT' % port]
    gbase, glen = guest_xhci_window(contract, port)
    if base != gbase:
        findings.append('xHCI base 0x%x != ADT usb-drd%s reg[0] 0x%x' % (base, port, gbase))
    if irq != p['drd']['aic_irqs'][0]:
        findings.append('xHCI interrupt %d != ADT usb-drd%s interrupts[0] %d'
                        % (irq, port, p['drd']['aic_irqs'][0]))
    end = base + length
    if end > gbase + DWC3_GLOBALS_OFFSET:
        findings.append('xHCI window 0x%x+0x%x exposes DWC3 global registers at 0x%x'
                        % (base, length, gbase + DWC3_GLOBALS_OFFSET))
    adt_end = sum(p['drd']['regs'][0])
    if end > adt_end:
        findings.append('xHCI window ends at 0x%x beyond ADT usb-drd%s reg[0] end 0x%x'
                        % (end, port, adt_end))
    for name, rb, rs in owned_regions(contract, port):
        if name.startswith('usb-drd%s.reg0' % port):
            continue
        if rb < end and rb + rs > base:
            findings.append('xHCI window overlaps EL2-owned %s at 0x%x' % (name, rb))
    return findings


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    e = sub.add_parser('extract')
    e.add_argument('adt')
    c = sub.add_parser('check')
    c.add_argument('contract')
    c.add_argument('--port', required=True)
    c.add_argument('--xhci-base', type=lambda s: int(s, 0), required=True)
    c.add_argument('--xhci-length', type=lambda s: int(s, 0), required=True)
    c.add_argument('--irq', type=lambda s: int(s, 0), required=True)
    d = sub.add_parser('deny')
    d.add_argument('contract')
    d.add_argument('--port', required=True)
    args = ap.parse_args(argv)
    if args.cmd == 'extract':
        with open(args.adt, 'rb') as f:
            json.dump(extract(f.read()), sys.stdout, indent=1, sort_keys=True)
        print()
        return 0
    with open(args.contract) as f:
        contract = json.load(f)
    if args.cmd == 'check':
        findings = check_firmware_xhci(contract, args.port, args.xhci_base, args.xhci_length, args.irq)
        for line in findings:
            print('FINDING:', line)
        print('USB_CONTRACT_OK' if not findings else 'USB_CONTRACT_FINDINGS=%d' % len(findings))
        return 0 if not findings else 1
    for base, size in deny_pages(contract, args.port):
        print('0x%x 0x%x' % (base, size))
    return 0


if __name__ == '__main__':
    sys.exit(main())
