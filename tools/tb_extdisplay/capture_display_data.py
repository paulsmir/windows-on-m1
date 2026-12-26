"""Turn what macOS knows about its displays into a test fixture.

macOS publishes the DCP's own property dictionaries ("TimingElements",
"DisplayAttributes") and the raw EDID of a connected monitor in the IO
registry.  This tool reads two files made on the Mac, removes everything that
identifies one particular monitor, and writes JSON:

    ioreg -a -r -c IOMobileFramebuffer -d 1 > fb.plist
    ioreg -l -w0 | grep '"EDID"' > edid.txt
    python3 tools/tb_extdisplay/capture_display_data.py fb.plist edid.txt out.json

The values are the DCP's.  The byte form that a driver receives is not in the
registry; `encode` below rebuilds it from the layout in Asahi's parser.c.
"""

import json
import plistlib
import re
import struct
import sys

MAGIC = 0xD3
PRIVATE = {"AlphanumericSerialNumber", "SerialNumber", "WeekOfManufacture",
           "YearOfManufacture", "PortID"}


def encode(value):
    """Binary OSSerialize form of dict, list, bool, int, str and hex data."""
    out = bytearray(struct.pack("<I", MAGIC))

    def tag(kind, size, last):
        out.extend(b"\0" * (-len(out) % 4))
        out.extend(struct.pack("<I", (0x80000000 if last else 0) | kind << 24 | size))

    def put(item, last):
        if isinstance(item, bool):
            tag(11, int(item), last)
        elif isinstance(item, int):
            tag(4, 64, last)
            out.extend(struct.pack("<Q", item & (1 << 64) - 1))
        elif isinstance(item, str):
            raw = item.encode()
            tag(9, len(raw), last)
            out.extend(raw)
        elif isinstance(item, bytes):
            tag(10, len(item), last)
            out.extend(item)
        elif isinstance(item, dict):
            tag(1, len(item), last)
            for i, (key, sub) in enumerate(item.items()):
                put(key, False)
                put(sub, i == len(item) - 1)
        elif isinstance(item, list):
            tag(2, len(item), last)
            for i, sub in enumerate(item):
                put(sub, i == len(item) - 1)
        else:
            raise TypeError(type(item))

    put(value, True)
    out.extend(b"\0" * (-len(out) % 4))
    return bytes(out)


def redact_edid(raw):
    raw = bytearray(raw)
    raw[12:18] = bytes(6)
    for at in range(54, 126, 18):
        if raw[at:at + 4] == b"\0\0\0\xff":
            raw[at + 5:at + 18] = b"0".ljust(13, b" ").replace(b"0 ", b"0\n", 1)
    raw[127] = -sum(raw[:127]) & 0xFF
    return bytes(raw)


def plain(value):
    if isinstance(value, dict):
        # A product number is 16 bit; longer ones may name a single panel.
        return {k: plain(v) for k, v in value.items() if k not in PRIVATE
                and not (k == "ProductID" and v > 0xFFFF)}
    if isinstance(value, list):
        return [plain(v) for v in value]
    if isinstance(value, bytes):
        return {"$data": value.hex()}
    return value


def restore(value):
    """JSON back to the types `encode` takes."""
    if isinstance(value, dict):
        if set(value) == {"$data"}:
            return bytes.fromhex(value["$data"])
        return {k: restore(v) for k, v in value.items()}
    if isinstance(value, list):
        return [restore(v) for v in value]
    return value


def expand(display):
    """TimingElements with their colour modes filled in again."""
    timings = []
    for element in display["TimingElements"]:
        element = dict(element)
        element["ColorModes"] = [display["ColorTable"][i] for i in element["ColorModes"]]
        timings.append(restore(element))
    return timings


def convert(framebuffers, edid):
    displays = []
    for entry in framebuffers:
        if "TimingElements" not in entry:
            continue
        table, timings = [], []
        for element in plain(entry["TimingElements"]):
            refs = []
            for colour in element["ColorModes"]:
                if colour not in table:
                    table.append(colour)
                refs.append(table.index(colour))
            timings.append(dict(element, ColorModes=refs))
        displays.append({
            "External": bool(entry.get("external")),
            "DisplayAttributes": plain(entry["DisplayAttributes"]),
            "ColorTable": table,
            "TimingElements": timings,
        })
    return {"source": "macOS IO registry, identity removed",
            "edid": redact_edid(edid).hex(), "displays": displays}


def main(argv):
    if len(argv) != 4:
        sys.exit(__doc__)
    with open(argv[1], "rb") as handle:
        framebuffers = plistlib.load(handle)
    with open(argv[2], encoding="utf-8", errors="replace") as handle:
        found = re.findall(r"<(00ffffffffffff00[0-9a-f]+)>", handle.read())
    if len(set(found)) != 1:
        sys.exit(f"expected one EDID, found {len(set(found))}")
    result = convert(framebuffers, bytes.fromhex(found[0]))
    with open(argv[3], "w", encoding="utf-8") as handle:
        json.dump(result, handle, separators=(",", ":"))
        handle.write("\n")


if __name__ == "__main__":
    main(sys.argv)
