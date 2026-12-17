#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode the AppleBcmBt capability receipts (0.0.8.0, BthMini 18 lead).

Input: the text of `reg query <device key>` (stdin or a file) holding the REG_BINARY
values CapsLocalCommands (0x1002 return, 64 octets), CapsLocalFeatures (0x1003, 8),
CapsExtFeatures<n> (0x1004 page n, 8) and CapsLeFeatures (0x2003, 8), or the same values
given as hex with --commands/--features/--ext N=HEX/--le.

Names come ONLY from Apple's IOBluetooth SDK header Bluetooth.h (BluetoothFeatureBits by
the header's own "Byte N" comments, BluetoothLEFeatureBits for LE byte 0).  The header
has no octet/bit map for Read Local Supported Commands (only `uint8_t data[64]`), so the
commands bitmap is printed as set/clear (octet, bit) positions; with --command-map
CSV (octet,bit,name - to be filled from the Core specification, Vol 4 Part E, Read Local
Supported Commands, once downloaded) the script names them and lists every unsupported
command whose name contains "LinkKey" (stored/link-key commands).  Without a map it says
so and names nothing: no guessed bit positions.
"""
from __future__ import annotations

import argparse
import csv
import re
import sys
from pathlib import Path

SDK_HEADER = Path("/Library/Developer/CommandLineTools/SDKs/MacOSX15.5.sdk/System/Library/Frameworks/"
                  "IOBluetooth.framework/Versions/A/Headers/Bluetooth.h")


class DecodeError(Exception):
    pass


def sdk_feature_bits(text: str) -> tuple[dict[tuple[int, int, int], list[str]], dict[int, list[str]]]:
    """(page, byte, bit) -> names from enum BluetoothFeatureBits, bit -> names from
    BluetoothLEFeatureBits (byte 0).  Only entries with a literal (1 << n) value."""
    feat: dict[tuple[int, int, int], list[str]] = {}
    i = text.index("enum BluetoothFeatureBits")
    body = text[i:text.index("};", i)]
    page, byte = 0, None
    for line in body.splitlines():
        m = re.search(r"//\s*Byte (\d+) of (?:the )?support(?:ed)? features data structure(.*)", line)
        if m:
            n = int(m.group(1))
            pm = re.search(r"page (\d+)", m.group(2))
            page = int(pm.group(1)) if pm else 0
            byte = n % 8 if pm else n
            continue
        m = re.match(r"\s*(k\w+)\s*=\s*\(1 << (\d)L?\)", line)
        if m and byte is not None:
            feat.setdefault((page, byte, int(m.group(2))), []).append(m.group(1))
    le: dict[int, list[str]] = {}
    i = text.index("enum BluetoothLEFeatureBits")
    for line in text[i:text.index("};", i)].splitlines():
        m = re.match(r"\s*(k\w+)\s*=\s*\(1 << (\d)L?\)", line)
        if m:
            le.setdefault(int(m.group(2)), []).append(m.group(1))
    return feat, le


def parse_reg(text: str) -> dict[str, bytes]:
    out = {}
    for m in re.finditer(r"^\s*(Caps\w+)\s+REG_BINARY\s+([0-9A-Fa-f]*)\s*$", text, re.M):
        out[m.group(1)] = bytes.fromhex(m.group(2))
    return out


def hexbytes(s: str, n: int, what: str) -> bytes:
    b = bytes.fromhex(s.replace(" ", ""))
    if len(b) != n:
        raise DecodeError(f"{what}: {len(b)} octets, expected {n}")
    return b


def load_map(path: Path) -> dict[tuple[int, int], str]:
    m = {}
    with path.open(newline="") as f:
        for row in csv.reader(f):
            if not row or row[0].startswith("#"):
                continue
            o, b, name = int(row[0]), int(row[1]), row[2].strip()
            if not (0 <= o < 64 and 0 <= b < 8 and name):
                raise DecodeError(f"bad map row {row}")
            m[(o, b)] = name
    return m


def decode(vals: dict[str, bytes], header_text: str, cmap: dict[tuple[int, int], str] | None) -> list[str]:
    feat, le = sdk_feature_bits(header_text)
    out = []
    pages = {}
    if "CapsLocalFeatures" in vals:
        pages[0] = hexbytes(vals["CapsLocalFeatures"].hex(), 8, "CapsLocalFeatures")
    for k, v in vals.items():
        m = re.fullmatch(r"CapsExtFeatures(\d)", k)
        if m:
            pages[int(m.group(1))] = hexbytes(v.hex(), 8, k)
    for page in sorted(pages):
        data = pages[page]
        out.append(f"LMP features page {page}: {data.hex()}")
        for byte in range(8):
            for bit in range(8):
                names = feat.get((page, byte, bit))
                if not names:
                    continue
                on = (data[byte] >> bit) & 1
                out.append(f"  {'yes' if on else 'NO '} p{page} byte{byte} bit{bit} {'/'.join(names)}")
    if "CapsLeFeatures" in vals:
        data = hexbytes(vals["CapsLeFeatures"].hex(), 8, "CapsLeFeatures")
        out.append(f"LE features: {data.hex()}")
        for bit in range(8):
            if bit in le:
                out.append(f"  {'yes' if (data[0] >> bit) & 1 else 'NO '} byte0 bit{bit} {'/'.join(le[bit])}")
    if "CapsLocalCommands" in vals:
        data = hexbytes(vals["CapsLocalCommands"].hex(), 64, "CapsLocalCommands")
        set_bits = [(o, b) for o in range(64) for b in range(8) if (data[o] >> b) & 1]
        out.append(f"Supported commands: {data.hex()} ({len(set_bits)} bits set)")
        if not cmap:
            out.append("  NO COMMAND MAP: the SDK header has no octet/bit names for this bitmap; "
                       "pass --command-map from the Core specification (DOWNLOADS WANTED). "
                       "Unsupported link-key commands: NOT DECODED")
            out.append("  set: " + " ".join(f"{o}.{b}" for o, b in set_bits))
        else:
            unsupported = sorted((o, b, n) for (o, b), n in cmap.items() if not (data[o] >> b) & 1)
            for o, b, n in unsupported:
                out.append(f"  NO  octet{o} bit{b} {n}")
            lk = [n for o, b, n in unsupported if "linkkey" in n.lower().replace(" ", "").replace("_", "")]
            out.append("Unsupported link-key commands: " + (", ".join(lk) if lk else "none"))
    if not vals:
        raise DecodeError("no Caps* values found")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("regfile", nargs="?", type=Path, help="reg query output (default: stdin unless hex options)")
    ap.add_argument("--commands")
    ap.add_argument("--features")
    ap.add_argument("--ext", action="append", default=[], metavar="N=HEX")
    ap.add_argument("--le")
    ap.add_argument("--command-map", type=Path)
    ap.add_argument("--sdk-header", type=Path, default=SDK_HEADER)
    a = ap.parse_args(argv)
    try:
        vals: dict[str, bytes] = {}
        if a.commands:
            vals["CapsLocalCommands"] = hexbytes(a.commands, 64, "--commands")
        if a.features:
            vals["CapsLocalFeatures"] = hexbytes(a.features, 8, "--features")
        if a.le:
            vals["CapsLeFeatures"] = hexbytes(a.le, 8, "--le")
        for e in a.ext:
            n, _, h = e.partition("=")
            if not n.isdigit() or int(n) > 3:
                raise DecodeError(f"--ext {e}: page 0..3")
            vals[f"CapsExtFeatures{n}"] = hexbytes(h, 8, "--ext")
        if not vals:
            vals = parse_reg(a.regfile.read_text() if a.regfile else sys.stdin.read())
        cmap = load_map(a.command_map) if a.command_map else None
        for line in decode(vals, a.sdk_header.read_text(errors="replace"), cmap):
            print(line)
        return 0
    except (DecodeError, ValueError, OSError) as ex:
        print("BT_CAPS_ERROR", ex)
        return 2


if __name__ == "__main__":
    sys.exit(main())
