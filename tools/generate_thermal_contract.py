#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render the PWR11 thermal zones and their AppleSmc sensor devices from config/<machine>-thermal.json.

Windows contract (Microsoft thermal design guide): the zone's _DSM (UUID 14d399cd-...) function 2
returns the temperature-sensor device and the zone carries _DEP on it; the sensor driver answers
IOCTL_THERMAL_READ_TEMPERATURE in tenths of a kelvin. The zone and its sensor are one unit, so
the ASL fragment and the AppleSmc version that serves APPL0009 move together.

Every machine value (keys, margins, thresholds, cooled processors) lives in the JSON; the
generator and the driver hold none.
  generate_thermal_contract.py config/j313-thermal.json --profile t1 [--out FILE] [--dsdt DSDT.asl] [--check]
"""
import argparse
import json
import re
import sys
from pathlib import Path

DSD_UUID = "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"   # ACPI _DSD device properties
TZ_DSM_UUID = "14d399cd-7a27-4b18-8fb4-7cb7b9f4e500"  # Microsoft thermal extensions _DSM
SENSOR_MAX_C = 150.0  # the driver's validity range (smc_thermal.h)
CRT_DEBOUNCE = 3      # valid readings at or above _CRT before the sensor reports them
CRT_CLEARANCE_C = 10.0
FAILSAFE_ABOVE_PSV_DK = 20  # fail-safe = _PSV + 2 K


def dk(c):
    """degC -> tenths of a kelvin, rounded to nearest."""
    return int((c * 1000 + 273150 + 50) // 100)


def validate(c):
    if c.get("schema") != "apple-smc-thermal/1":
        raise ValueError("schema")
    if not re.fullmatch(r"[A-Z]{4}\d{4}", c.get("sensor_hid", "")):
        raise ValueError("sensor_hid")
    sensors = {s["name"]: s for s in c["sensors"]}
    if len(sensors) != len(c["sensors"]):
        raise ValueError("duplicate sensor name")
    uids = [s["uid"] for s in c["sensors"]]
    if len(set(uids)) != len(uids):
        raise ValueError("duplicate sensor _UID")
    for s in c["sensors"]:
        if not re.fullmatch(r"[A-Z0-9_]{4}", s["name"]):
            raise ValueError(f"sensor name {s['name']}")
        if not re.fullmatch(r"[\x21-\x7e]{4}", s["key"]):
            raise ValueError(f"key {s['key']}")
        if len(s["type"]) != 4:
            raise ValueError(f"type {s['type']!r} must be a 4-character FourCC")
        if s["size"] not in (1, 2, 4):
            raise ValueError("size: live mode reads 1..4 bytes")
        if not 0 <= s["margin_mc"] <= 50000:
            raise ValueError("margin_mc must be 0..50000")
        if not 100 <= s["poll_ms"] <= 60000:
            raise ValueError("poll_ms")
        if not 1 <= s["failsafe_after"] <= 60:
            raise ValueError("failsafe_after")
    groups = c.get("processor_groups") or {}
    if not groups:
        raise ValueError("processor_groups must name at least one group")
    seen_cpu = set()
    for gname, cpus in groups.items():
        if not re.fullmatch(r"[a-z0-9_]+", gname) or not cpus:
            raise ValueError(f"processor group {gname!r} must be named and list processors")
        for cpu in cpus:
            if not re.fullmatch(r"\\_SB(\.[A-Z0-9_]{1,4})+", cpu):
                raise ValueError(f"processor path {cpu!r}")
            if cpu in seen_cpu:
                raise ValueError(f"{cpu} is in two processor groups")
            seen_cpu.add(cpu)
    leaves = [cpu.split(".")[-1] for cpu in seen_cpu]
    if len(set(leaves)) != len(leaves):
        raise ValueError("processor device names must be unique across groups (the AML gate matches _PSL by name)")
    used = set()
    profiles = c.get("profiles", {})
    for name, p in profiles.items():
        for zn, ov in p.get("zones", {}).items():
            if zn not in {z["name"] for z in c["zones"]}:
                raise ValueError(f"profile {name}: unknown zone {zn}")
            bad = set(ov) - ZONE_OVERRIDES
            if bad:
                raise ValueError(f"profile {name} zone {zn}: not overridable {sorted(bad)}")
            if "passive" in ov:
                if ov["passive"] is not False:
                    raise ValueError(f"profile {name} zone {zn}: passive may only be false (no passive trip)")
                if set(ov) - {"passive", "why"}:
                    raise ValueError(f"profile {name} zone {zn}: passive false carries no passive constants")
    for z in c["zones"]:
        if not re.fullmatch(r"[A-Z0-9_]{4}", z["name"]):
            raise ValueError(f"zone name {z['name']}")
        if z["sensor"] not in sensors:
            raise ValueError(f"zone {z['name']}: unknown sensor")
        if z["sensor"] in used:
            raise ValueError("one sensor serves one zone (its fail-safe follows that zone's _PSV)")
        used.add(z["sensor"])
        if "hot_c" in z:
            raise ValueError("_HOT requests S4, which this platform does not support")
        for ez in [effective_zone(c, z, pn) for pn in profiles] or [z]:
            check_zone_numbers(ez)
        for ez in [effective_zone(c, z, pn) for pn in profiles] or [z]:
            if is_passive(ez) and ez.get("psl") not in groups:
                raise ValueError(f"zone {z['name']}: psl must name a processor group")
        crt = z.get("crt_c")
        if crt is not None:
            key = sensors[z["sensor"]]["key"]
            seen = c.get("observed_max_c", {}).get(key)
            if seen is None or crt < seen + CRT_CLEARANCE_C:
                raise ValueError(f"_CRT must clear the observed maximum by {CRT_CLEARANCE_C} C")
            if crt > SENSOR_MAX_C or crt <= z["psv_c"]:
                raise ValueError("_CRT range")
            if not z.get("crt_why"):
                raise ValueError("_CRT needs its own evidence line (crt_why)")
    for name in c.get("profiles", {}):
        if not re.fullmatch(r"[a-z0-9-]+", name):
            raise ValueError("profile name")


# Per-profile zone constants (a profile row may change these, nothing else). Ranges: _TSP "in
# tenths of a second ... Must be greater than zero"; the minimum throttle limit is "a percentage";
# _TC1/_TC2 have no documented range (Microsoft thermal design guide), so non-negative integers.
# A profile may also move a zone's _PSL to another per-machine processor group (psl).
# "passive": false removes the zone's passive trip (_PSV/_TC1/_TC2/_TSP/_PSL); the zone keeps _DEP/_DSM so
# Windows still reads its temperature (architect go 2026-11-27, profile t1p).
ZONE_OVERRIDES = {"psv_c", "tc1", "tc2", "tsp_ds", "mtl_pct", "psl", "why", "passive"}


def is_passive(z):
    return z.get("passive", True) is not False


def zone_processors(c, z):
    """The processors in a (effective) zone's _PSL: the per-machine group it names."""
    return list(c["processor_groups"][z["psl"]])


def all_processors(c):
    return [p for g in c["processor_groups"].values() for p in g]


def effective_zone(c, z, profile):
    ov = c["profiles"][profile].get("zones", {}).get(z["name"], {})
    return {**z, **ov}


def check_zone_numbers(z):
    if not isinstance(z["tsp_ds"], int) or not 0 < z["tsp_ds"] <= 600:
        raise ValueError("_TSP must be an integer > 0 (tenths of a second)")
    if not isinstance(z["mtl_pct"], int) or not 0 <= z["mtl_pct"] <= 100:
        raise ValueError("mtl_pct")
    for k in ("tc1", "tc2"):
        if not isinstance(z[k], int) or z[k] < 0:
            raise ValueError("_TC1/_TC2 must be non-negative integers")
    if not 0 < z["psv_c"] < SENSOR_MAX_C:
        raise ValueError("_PSV must lie inside the sensor's valid range")


def zone_numbers(c, z, profile):
    """(_PSV dK or 0 when the zone has no passive trip, _CRT dK or 0)."""
    p = c["profiles"][profile]
    z = effective_zone(c, z, profile)
    psv = p.get("psv_override_c", z["psv_c"])
    crt = z.get("crt_c")
    return (dk(psv) if is_passive(z) else 0), (dk(crt) if crt is not None else 0)


def failsafe_dk(c, z, profile):
    """Sensor fail-safe = the zone's _PSV + 2 K. A zone without a passive trip keeps its machine row's value
    (_PSV of the row + 2 K): the reading then drives no trip, and the sensor block stays byte-identical."""
    p = c["profiles"][profile]
    ez = effective_zone(c, z, profile)
    psv = p.get("psv_override_c", ez["psv_c"]) if is_passive(ez) else z["psv_c"]
    return dk(psv) + FAILSAFE_ABOVE_PSV_DK


def render(c, profile):
    validate(c)
    if profile not in c["profiles"]:
        raise ValueError(f"unknown profile {profile}")
    out = [
        f"// Generated by tools/generate_thermal_contract.py from config/{c['machine']}-thermal.json; do not edit.",
        f"// profile: {profile}",
        "// PWR11 thermal zones (docs/drivers/power/PWR11_THERMAL_ZONE.md): AppleSmc serves each zone's",
        "// temperature as a Windows temperature-sensor driver (zone _DSM fn 2 + _DEP). Zone and sensor",
        "// are one unit: this fragment and the AppleSmc version serving its _HID move together.",
    ]
    zone_of = {z["sensor"]: z for z in c["zones"]}
    for s in c["sensors"]:
        z = zone_of.get(s["name"])
        psv_dk, crt_dk = zone_numbers(c, z, profile) if z else (0, 0)
        failsafe = failsafe_dk(c, z, profile) if z else FAILSAFE_ABOVE_PSV_DK
        out += [
            f"// sensor {s['name']} ({s['role']}): {s['why']}",
            f"Device ({s['name']})",
            "{",
            f'    Name (_HID, "{c["sensor_hid"]}")',
            f"    Name (_UID, {s['uid']})",
            "    Name (_STA, 0x0F)",
            # No _DEP on SMC0: the sensor finds the SMC through its device interface and reports
            # the fail-safe value until it does; a _DEP whose provider never signals would keep
            # the sensor from starting.
            "    Name (_DSD, Package ()",
            "    {",
            f'        ToUUID ("{DSD_UUID}"),',
            "        Package ()",
            "        {",
            f'            Package () {{ "apple,sensor-key", "{s["key"]}" }},',
            f'            Package () {{ "apple,sensor-type", "{s["type"]}" }},',
            f'            Package () {{ "apple,sensor-size", {s["size"]} }},',
            f'            Package () {{ "apple,sensor-margin-mc", {s["margin_mc"]} }},',
            f'            Package () {{ "apple,sensor-poll-ms", {s["poll_ms"]} }},',
            f'            Package () {{ "apple,sensor-failsafe-after", {s["failsafe_after"]} }},',
            f'            Package () {{ "apple,sensor-failsafe-dk", {failsafe} }},',
            f'            Package () {{ "apple,sensor-crt-dk", {crt_dk} }},',
            f'            Package () {{ "apple,sensor-crt-debounce", {CRT_DEBOUNCE if crt_dk else 0} }}',
            "        }",
            "    })",
            "}",
        ]
    for z0 in c["zones"]:
        psv_dk, crt_dk = zone_numbers(c, z0, profile)
        z = effective_zone(c, z0, profile)
        sensor = f"\\_SB.{z['sensor']}"
        psl = ",\n                             ".join(zone_processors(c, z))
        out += [
            f"// zone {z['name']}: {z['why']}",
            f"ThermalZone ({z['name']})",
            "{",
            f"    Name (_DEP, Package () {{ {sensor} }})",
            "    Method (_DSM, 4, NotSerialized)",
            "    {",
            f'        If (LEqual (Arg0, ToUUID ("{TZ_DSM_UUID}")))',
            "        {",
            "            If (LEqual (Arg2, Zero)) { Return (Buffer (One) { 0x07 }) }",
            f"            If (LEqual (Arg2, One)) {{ Return ({z['mtl_pct']}) }}",
            # fn 2 = the sensor's path as a String, as in Microsoft's design-guide sample; a bare
            # Device name failed every zone with STATUS_ACPI_INVALID_OBJTYPE (EXP2947).
            f'            If (LEqual (Arg2, 2)) {{ Return ("\\{sensor}") }}',
            "        }",
            "        Return (Buffer (One) { 0x00 })",
            "    }",
        ]
        if is_passive(z):
            out.append(f"    Name (_PSV, {psv_dk})")
        if crt_dk:
            out.append(f"    Name (_CRT, {crt_dk})")
        if is_passive(z):
            out += [
                f"    Name (_TC1, {z['tc1']})",
                f"    Name (_TC2, {z['tc2']})",
                f"    Name (_TSP, {z['tsp_ds']})",
                f"    Name (_PSL, Package () {{ {psl} }})",
            ]
        out.append("}")
    return "\n".join(out) + "\n"


def _asl_paths(text):
    """Absolute paths of every Device/Scope in an ASL source (brace nesting)."""
    paths, stack, pending = set(), [], None
    for m in re.finditer(r"(?:Device|Scope)\s*\(\s*([\\\w.^]+)\s*\)|[{}]", text):
        tok = m.group(0)
        if tok == "{":
            stack.append(pending)
            pending = None
        elif tok == "}":
            if stack:
                stack.pop()
        else:
            name = m.group(1)
            base = [p for p in stack if p]
            if name.startswith("\\"):
                full = name
            else:
                full = (base[-1] if base else "\\") .rstrip(".") + ("." if base and base[-1] != "\\" else "") + name
            pending = full
            paths.add(full)
    return paths


def inline_includes(path, depth=0):
    """ASL source with each Include ("x") replaced by x from the same folder, when present."""
    text = path.read_text()
    if depth > 4:
        return text

    def sub(m):
        f = path.parent / m.group(1)
        return inline_includes(f, depth + 1) if f.exists() else m.group(0)
    return re.sub(r'Include\s*\(\s*"([^"]+)"\s*\)', sub, text)


def check_dsdt(c, text):
    paths = _asl_paths(text)
    for p in all_processors(c) + [c["smc_device"]]:
        if p not in paths:
            raise ValueError(f"{p} is not defined in the DSDT")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("config")
    ap.add_argument("--profile", required=True)
    ap.add_argument("--out")
    ap.add_argument("--dsdt")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    c = json.loads(Path(a.config).read_text())
    text = render(c, a.profile)
    if a.dsdt:
        check_dsdt(c, inline_includes(Path(a.dsdt)))
    if a.check:
        if Path(a.out).read_text() != text:
            print(f"{a.out} is stale", file=sys.stderr)
            return 1
        return 0
    if a.out:
        Path(a.out).write_text(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
