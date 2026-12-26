#!/usr/bin/env python3
"""Offline check of J313_AGX_DISPLAY_INSTANCES (TBX-S1p-b), no Mu build.

usage: check_display_instances_aml.py <patched .asl.inc> <unpatched .asl.inc> <new work dir>

Needs clang, iasl and acpiexec (ACPICA).  Flag off: the AML is the standing
one, byte for byte.  Flag on: _SB.AGX0._CRS is evaluated with the broker
registers replaced by constants, with and without the local reserve: the
display range is there only when the scan-out magic is right and the count is
2 or more, and the other descriptors never change.
"""
import re
import subprocess
import sys
from pathlib import Path

new, old, work = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
work.mkdir()
STANDING = ["-DAGX_LOCAL_RESERVE_V2", "-DAGX_MAILBOX_IRQ"]
FLAG = ["-DAGX_DISPLAY_INSTANCES"]
MAGIC, RESERVE = 0x53584741, dict(LMAG=0x4C584741, LVER=3, LVAL=1, LIPL=0xE0000000, LIPH=8,
                                  LHPL=0xE0000000, LHPH=8, LBYL=0x18000000, LBYH=0)


def aml(inc, name, flags, regs=None):
    body = subprocess.run(["clang", "-E", "-P", "-x", "assembler-with-cpp", *flags, str(inc)],
                          capture_output=True, text=True, check=True).stdout
    for region, values in (regs or {}).items():
        body, n = re.subn(r"OperationRegion \(" + region + r",.*?Field \(" + region + r",.*?\{.*?\}",
                          " ".join(f"Name ({k}, 0x{v:X})" for k, v in values.items()), body, flags=re.S)
        assert n == 1, (name, region, n)
    source = work / f"{name}.asl"
    source.write_text('DefinitionBlock ("", "SSDT", 0x02, "Apple", "J313ABI", 0x00000001)\n'
                      "{ Scope (\\_SB) {\n" + body + "} }\n")
    out = subprocess.run(["iasl", "-p", str(work / name), str(source)], capture_output=True, text=True)
    assert out.returncode == 0 and "0 Errors, 0 Warnings" in out.stdout, out.stdout + out.stderr
    return work / f"{name}.aml"


def crs(table):
    text = subprocess.run(["acpiexec", "-b", r"evaluate \_SB.AGX0._CRS", table.name], cwd=work,
                          capture_output=True, text=True).stdout
    size = int(re.search(r"\[Buffer\] Length ([0-9A-F]+) =", text).group(1), 16)
    data = bytes.fromhex("".join(re.findall(r"^\s+[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", text, re.M)))
    assert len(data) == size, (len(data), size)
    return data


def descriptors(data):
    items, i = [], 0
    while data[i] & 0xF8 != 0x78:  # end tag
        assert data[i] & 0x80, hex(data[i])
        size = 3 + int.from_bytes(data[i + 1:i + 3], "little")
        items.append(data[i:i + size])
        i += size
    assert i + 2 == len(data)
    return items


def memory(item):
    if item[0] != 0x8A:
        return None
    low, high, _, length = (int.from_bytes(item[k:k + 8], "little") for k in (14, 22, 30, 38))
    return low, high, length


assert aml(new, "off", STANDING).read_bytes() == aml(old, "standing", STANDING).read_bytes()
print("flag off: AML identical to the standing table")
assert (work / "off.aml").read_bytes() != aml(new, "on", STANDING + FLAG).read_bytes()

RANGE = (0x300030000, 0x30003FFFF, 0x10000)
for reserve, lreg in (("no reserve", {**RESERVE, "LVAL": 0}), ("reserve", RESERVE)):
    today = descriptors(crs(aml(old, "t-" + reserve[:2], STANDING, {"LREG": lreg})))
    assert len(today) == (7 if reserve == "reserve" else 6), len(today)
    for k, (magic, cap, there) in enumerate([
            (MAGIC, 0x000001FF, False), (MAGIC, 0x000101FF, False), (MAGIC, 0x000201FF, True),
            (MAGIC, 0x000401FF, True), (0, 0x000201FF, False), (0xFFFFFFFF, 0xFFFFFFFF, False)]):
        got = descriptors(crs(aml(new, f"n-{reserve[:2]}{k}", STANDING + FLAG, {
            "LREG": lreg, "DREG": dict(DMAG=magic, DVER=2, DCAP=cap)})))
        extra = [d for d in got if memory(d) == RANGE]
        assert got[:len(today)] == today and len(extra) == int(there)
        assert len(got) == len(today) + int(there), (reserve, hex(cap), len(got))
        print(f"flag on, {reserve}, magic {magic:08x}, capabilities {cap:08x}: "
              f"{len(got)} descriptors, display range {'yes' if there else 'no'}")
print("DISPLAY_INSTANCES_AML OK")
