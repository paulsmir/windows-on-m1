#!/usr/bin/env python3
"""Generate the Apple ISP camera ACPI device for every machine table.

Input: config/<machine>-isp.json (one per machine; the only place that names a
machine).  Outputs per machine, committed and checked by
tests/test_apple_isp_contract.py:

  drivers/webcam/acpi/<MACHINE>AppleIsp.asl.inc        ACPI device for Mu
  drivers/webcam/protocol/tests/<machine>_isp_machine.generated.h
                                                       test fixture only
  drivers/webcam/m1n1/hv_camera_isp_<machine>.generated.h
                                                       m1n1 route/ADT check values

The driver compiles in no machine values.  It reads:
  _CRS  memory windows in role order: coproc, dart x N, power-states, then
        any further register pages; two interrupts (ISP, DART);
  ICFG  one versioned contract buffer (layout in apple_isp.h, struct
        aisp_machine): SoC id, platform id, temporal filter, guest DMA view,
        and the boot-time values (iBoot firmware segments, OS firmware) as
        "IPAT" sentinels that Mu replaces before installing the DSDT
        (reference algorithm: patch_aml);
  IDAP  the ISP DART address filter (DAPF): header from the machine table, the
        entries copied by Mu from the ADT DART node at boot (layout in
        apple_isp.h, "ISP DART address filter"); the "dapf" _CRS window
        holds the registers;
  PSTA  the parent power-domain word, checked before any MMIO.
"""

import argparse
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONFIG_GLOB = "*-isp.json"
ASL_DIR = ROOT / "drivers" / "webcam" / "acpi"
HDR_DIR = ROOT / "drivers" / "webcam" / "protocol" / "tests"
M1N1_DIR = ROOT / "drivers" / "webcam" / "m1n1"
MAGIC = 0x3147464350534941  # "AISPCFG1"
LAYOUT_VERSION = 1
SENTINEL_TAG = 0x49504154  # "IPAT"
ROLE_ORDER = ("coproc", "dart", "power-states", "registers")
# Boot-patched fields of the ICFG buffer, in layout order from offset 0x50.
IDAP_MAGIC = 0x3150414450534941  # "AISPDAP1"
IDAP_VERSION = 1
IDAP_CAPACITY = 32
IDAP_SENTINEL_ID = 0x10
DAPF_FORMATS = {"t8020": (1, 24)}  # format id, entry size (m1n1 dapf.c)
BOOT_FIELDS = ("fw-text-phys", "fw-text-iova", "fw-text-size",
               "fw-data-phys", "fw-data-iova", "fw-data-size", "os-firmware")


def machines():
    return sorted((ROOT / "config").glob(CONFIG_GLOB))


def load(path):
    c = json.loads(Path(path).read_text())
    h = lambda v: int(v, 16)
    windows = [(w["role"], w["name"], h(w["base"]), h(w["size"])) for w in c["mmio_windows"]]
    roles = [w[0] for w in windows]
    if roles[0] != "coproc" or roles.count("coproc") != 1 or roles.count("power-states") != 1:
        raise ValueError("need exactly one coproc window first and one power-states window")
    if [ROLE_ORDER.index(r) for r in roles] != sorted(ROLE_ORDER.index(r) for r in roles):
        raise ValueError("windows must be in role order coproc, dart..., power-states, registers...")
    for role, name, base, size in windows:
        if base % 0x4000 or size % 0x4000 or size == 0:
            raise ValueError(f"window {name} is not 16 KiB aligned")
    ordered = sorted(windows, key=lambda w: w[2])
    for a, b in zip(ordered, ordered[1:]):
        if a[2] + a[3] > b[2]:
            raise ValueError(f"windows {a[1]} and {b[1]} overlap")
    if len(c["interrupts"]) != 2:
        raise ValueError("two interrupts (ISP, DART) expected")
    for irq in c["interrupts"]:
        if not 32 <= irq["guest_vintid"] <= 1019:
            raise ValueError("guest vINTID must be a GIC SPI")
    if c["temporal_filter"] not in (0, 1):
        raise ValueError("temporal_filter is 0 or 1")
    d = c["dapf"]
    if d["format"] not in DAPF_FORMATS:
        raise ValueError(f"unknown DAPF format {d['format']}")
    dw = [w for w in windows if w[1] == d["window"]]
    if len(dw) != 1 or dw[0][0] != "registers":
        raise ValueError("the dapf window must be exactly one registers window")
    coproc = windows[0]
    if dw[0][2] <= coproc[2]:
        raise ValueError("the dapf window must lie above the coproc base (coproc-relative offset)")
    c["_dapf_offset"] = dw[0][2] - coproc[2]
    c["_windows"] = windows
    c["_dart_count"] = roles.count("dart")
    c["_sentinels"] = {name: (SENTINEL_TAG << 32) | (i + 1) for i, name in enumerate(BOOT_FIELDS)}
    return c


def icfg_bytes(c):
    v = c["dma_view"]
    h = lambda k: int(v[k], 16)
    fields = [MAGIC, LAYOUT_VERSION, int(c["soc_id"], 16), c["platform_id"], c["temporal_filter"],
              h("low_ipa"), h("low_pa"), h("low_size"), h("ram_base"), h("ram_end")]
    fields += [c["_sentinels"][name] for name in BOOT_FIELDS]
    raw = b"".join(struct.pack("<Q", f) for f in fields)
    assert len(raw) == 0x88
    return raw


def idap_bytes(c):
    fmt, entry = DAPF_FORMATS[c["dapf"]["format"]]
    head = struct.pack("<QIIIIQQ", IDAP_MAGIC, IDAP_VERSION, fmt, entry, IDAP_CAPACITY,
                       (SENTINEL_TAG << 32) | IDAP_SENTINEL_ID, c["_dapf_offset"])
    assert len(head) == 0x28
    return head + bytes(IDAP_CAPACITY * entry)


def render_asl(c):
    out = [f"// Generated by tools/generate_isp_contract.py from config/{c['machine'].lower()}-isp.json; do not edit.",
           f"// {c['status']}",
           f"Device ({c['acpi_device']})", "{",
           f'    Name (_HID, "{c["acpi_hid"]}")',
           "    Name (_UID, Zero)",
           "    Name (_CCA, One)",
           "    Name (_STA, 0x0F)",
           "    Name (_PLD, Package (0x01)",
           "    {",
           "        ToPLD (",
           "            PLD_Revision = 0x2,",
           "            PLD_IgnoreColor = 0x1,",
           f'            PLD_Panel = "{c["panel"]}",',
           '            PLD_VerticalPosition = "UPPER",',
           '            PLD_HorizontalPosition = "CENTER",',
           "            PLD_Rotation = 0x0)",
           "    })",
           "    Name (_CRS, ResourceTemplate ()",
           "    {"]
    for role, name, base, size in c["_windows"]:
        out += [f"        // {role}: {name}",
                "        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,",
                "            NonCacheable, ReadWrite, 0x0,",
                f"            0x{base:016X}, 0x{base + size - 1:016X}, 0x0,",
                f"            0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)"]
    for irq in c["interrupts"]:
        out += [f"        // {irq['name']}: AIC {irq['aic']} -> vINTID {irq['guest_vintid']} (m1n1 route)",
                "        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)",
                f"        {{ {irq['guest_vintid']} }}"]
    out += ["    })"]
    raw = icfg_bytes(c)
    out += ["    // Machine contract, layout version 1 (struct aisp_machine in apple_isp.h).",
            "    // Bytes 0x50..0x87 are IPAT sentinels until Mu patches them from the ADT.",
            f"    Name (ICFG, Buffer (0x{len(raw):02X})", "    {"]
    for i in range(0, len(raw), 8):
        chunk = ", ".join(f"0x{b:02X}" for b in raw[i:i + 8])
        comma = "," if i + 8 < len(raw) else ""
        out.append(f"        {chunk}{comma} // 0x{i:02X}")
    out += ["    })"]
    idap = idap_bytes(c)
    out += ["    // ISP DART address filter, layout version 1 (apple_isp.h).  Mu copies the",
            f"    // ADT {c['dapf']['adt_node']} {c['dapf']['adt_property']} entries in at boot;",
            "    // count (0x18) is an IPAT sentinel until then.",
            f"    Name (IDAP, Buffer (0x{len(idap):02X})", "    {"]
    for i in range(0, 0x28, 8):
        chunk = ", ".join(f"0x{b:02X}" for b in idap[i:i + 8])
        out.append(f"        {chunk}, // 0x{i:02X}")
    rest = len(idap) - 0x28
    for i in range(0x28, len(idap), 16):
        chunk = ", ".join("0x00" for _ in idap[i:i + 16])
        comma = "," if i + 16 < len(idap) else ""
        out.append(f"        {chunk}{comma}" + (f" // 0x{i:02X}: {rest} bytes of entries" if i == 0x28 else ""))
    out += ["    })"]
    pmgr = int(c["pmgr_base"], 16)
    rmx = int(c["pmgr_parent_domains"]["ps_rmx"], 16)
    isp = int(c["pmgr_parent_domains"]["ps_isp_sys"], 16)
    out += ["    // Parent power domain (ps_isp_sys; its parent ps_rmx is shared with the",
            "    // display and never changed here).  TARGET[3:0], ACTUAL[7:4] (m1n1 pmgr.c).",
            f"    OperationRegion (PMGR, SystemMemory, 0x{pmgr:X}, 0x{max(rmx, isp) + 4:X})",
            "    Field (PMGR, DWordAcc, NoLock, Preserve)",
            "    {",
            f"        Offset (0x{rmx:X}),",
            "        PRMX, 32,",
            f"        Offset (0x{isp:X}),",
            "        PISP, 32",
            "    }",
            "    Method (_PS0, 0, Serialized)",
            "    {",
            "        If (((PRMX >> 4) & 0x0F) != 0x0F) { Return () } // fabric off: leave ISP off",
            "        PISP = ((PISP & 0xFFFFFFF0) | 0x0F)",
            "        Local0 = Zero",
            "        While ((((PISP >> 4) & 0x0F) != 0x0F) && (Local0 < 1000)) { Stall (10); Local0++ }",
            "    }",
            "    Method (_PS3, 0, Serialized)",
            "    {",
            "        PISP = (PISP & 0xFFFFFFF0)",
            "        Local0 = Zero",
            "        While ((((PISP >> 4) & 0x0F) != Zero) && (Local0 < 1000)) { Stall (10); Local0++ }",
            "    }",
            "    Method (PSTA, 0, Serialized) { Return (PISP) } // driver gate before any MMIO",
            "}", ""]
    return "\n".join(out)


def render_test_header(c):
    m = c["machine"].upper()
    g = f"AISP_TEST_{m}_MACHINE_H"
    raw = icfg_bytes(c)
    out = [f"/* Generated by tools/generate_isp_contract.py from config/{c['machine'].lower()}-isp.json; do not edit.",
           " * Test fixture only: the driver never includes machine values. */",
           f"#ifndef {g}", f"#define {g}", "",
           f"#define TEST_MACHINE_NAME \"{c['machine']}\"",
           f"#define TEST_MACHINE_SOC_ID 0x{int(c['soc_id'], 16):x}u",
           f"#define TEST_MACHINE_DART_COUNT {c['_dart_count']}u",
           f"#define TEST_MACHINE_WINDOW_COUNT {len(c['_windows'])}u",
           f"#define TEST_MACHINE_PS_WINDOW {[w[0] for w in c['_windows']].index('power-states')}u",
           "#define TEST_MACHINE_WINDOWS { \\"]
    for role, name, base, size in c["_windows"]:
        out.append(f"    {{0x{base:x}ULL, 0x{size:x}ULL}}, /* {role}: {name} */ \\")
    out.append("}")
    out.append("#define TEST_MACHINE_ICFG { \\")
    for i in range(0, len(raw), 8):
        out.append("    " + ", ".join(f"0x{b:02x}" for b in raw[i:i + 8]) + ", \\")
    out.append("}")
    idap = idap_bytes(c)
    out.append(f"#define TEST_MACHINE_IDAP_SIZE 0x{len(idap):x}u")
    out.append("#define TEST_MACHINE_IDAP_HEADER { \\")
    for i in range(0, 0x28, 8):
        out.append("    " + ", ".join(f"0x{b:02x}" for b in idap[i:i + 8]) + ", \\")
    out += ["}", "", f"#endif /* {g} */", ""]
    return "\n".join(out)


def render_m1n1_header(c):
    irq = {i["name"]: i for i in c["interrupts"]}
    g = "HV_CAMERA_ISP_GENERATED_H"
    out = [f"/* Generated by tools/generate_isp_contract.py from config/{c['machine'].lower()}-isp.json; do not edit.",
           " * Copy into the m1n1 tree as src/hv_camera_isp.generated.h. */",
           f"#ifndef {g}", f"#define {g}", "",
           '#define HV_CAMERA_ISP_ADT_PATH "/arm-io/isp"',
           '#define HV_CAMERA_ISP_DART_ADT_PATH "/arm-io/dart-isp"',
           "#define HV_CAMERA_ISP_DAPF_REG_INDEX 5u /* dart-isp reg[5], as m1n1 dapf.c */",
           f"#define HV_CAMERA_ISP_AIC {irq['isp']['aic']}u",
           f"#define HV_CAMERA_ISP_VINTID {irq['isp']['guest_vintid']}u",
           f"#define HV_CAMERA_DART_AIC {irq['dart']['aic']}u",
           f"#define HV_CAMERA_DART_VINTID {irq['dart']['guest_vintid']}u",
           "", f"#endif /* {g} */", ""]
    return "\n".join(out)


def outputs(c):
    m = c["machine"]
    return {ASL_DIR / f"{m.upper()}AppleIsp.asl.inc": render_asl(c),
            HDR_DIR / f"{m.lower()}_isp_machine.generated.h": render_test_header(c),
            M1N1_DIR / f"hv_camera_isp_{m.lower()}.generated.h": render_m1n1_header(c)}


def patch_aml(aml: bytes, values: dict, sentinels: dict) -> bytes:
    """Reference for the Mu boot-time patch: every sentinel must occur exactly
    once (8 little-endian bytes inside the ICFG buffer); replace it."""
    out = bytearray(aml)
    for name, sentinel in sentinels.items():
        if name not in values:
            raise KeyError(f"no boot value for {name}")
        needle = sentinel.to_bytes(8, "little")
        pos = out.find(needle)
        if pos < 0 or out.find(needle, pos + 1) >= 0:
            raise ValueError(f"sentinel for {name} must occur exactly once")
        out[pos:pos + 8] = int(values[name]).to_bytes(8, "little")
    return bytes(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="fail if committed outputs differ")
    args = ap.parse_args(argv)
    rendered = {}
    for path in machines():
        rendered.update(outputs(load(path)))
    stale = [p for p, text in rendered.items() if not p.exists() or p.read_text() != text]
    if args.check:
        for p in stale:
            print(f"STALE {p.relative_to(ROOT)}")
        return 1 if stale else 0
    for p, text in rendered.items():
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
