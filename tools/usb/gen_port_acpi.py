#!/usr/bin/env python3
"""ACPI description of a USB-C port whose hardware Windows owns (APPL0007).

The input is the port's row of the machine table APPT (drivers/apple-typec/hw/atc_table.h),
so that table and _CRS cannot disagree.  Order, a contract with AppleTypeCPort
(atc_owned_resource_goes_to_host):
  [0] QWordMemory  xHCI registers, up to the page with the controller's own registers
  [1] Interrupt    xHCI, level high
  [2] Interrupt    pin of the port controllers, level high, shared by the ports
  [3...] QWordMemory  the remaining blocks of the port in whole 16 KiB pages

Bus and pins are used by several devices, and Windows gives an address to one device only.
They are named in the table and left out here.

The nested HST0/RHUB part is the same as in gen_usb_acpi.py (port owned by m1n1).
"""
from __future__ import annotations

import gen_usb_acpi
import usb_contract

SHARED = ('I2c', 'Pins')
BLOCKS = ('I2c', 'Usb', 'Crossbar', 'Pins', 'Pipe', 'PhyCore', 'PhyAxi', 'PhyUsb2', 'PhyDp',
          'Dart0', 'Dart1')  # ATC_TABLE_BLOCK


def areas(blocks: dict):
    """(xHCI window, the rest as merged pages)."""
    if tuple(sorted(blocks)) != tuple(sorted(BLOCKS)):
        raise ValueError('blocks: %s' % sorted(set(blocks) ^ set(BLOCKS)))
    base, size = blocks['Usb']
    window = usb_contract.page_down(usb_contract.DWC3_GLOBALS_OFFSET)
    if base % usb_contract.STAGE2_PAGE or size <= window:
        raise ValueError('USB controller block')
    spans = [(base + window, usb_contract.page_up(base + size))]
    spans += [(usb_contract.page_down(b), usb_contract.page_up(b + s))
              for name, (b, s) in blocks.items() if name not in SHARED + ('Usb',)]
    merged = []
    for start, end in sorted(spans):
        if start < base + window and end > base:
            raise ValueError('a block lies in the xHCI window')
        if merged and start <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], end)
        else:
            merged.append([start, end])
    return (base, window), [(s, e - s) for s, e in merged]


def shared_interrupt(gsiv: int) -> str:
    return gen_usb_acpi.interrupt(gsiv).replace('Exclusive', 'Shared')


def port_device(number: int, blocks: dict, xhci_gsiv: int, pin_gsiv: int) -> str:
    window, rest = areas(blocks)
    resources = (gen_usb_acpi.qword_memory(*window) + gen_usb_acpi.interrupt(xhci_gsiv) +
                 shared_interrupt(pin_gsiv) +
                 ''.join(gen_usb_acpi.qword_memory(*area) for area in rest))
    return gen_usb_acpi.device(number, resources)
