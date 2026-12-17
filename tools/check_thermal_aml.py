#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pre-bench gate for the PWR11 thermal zones: evaluate the BUILT AML and check the type and
value of every zone object against the Microsoft contract and config/<machine>-thermal.json.

  check_thermal_aml.py config/j313-thermal.json --profile t0-unreachable DSDT.aml [SSDT.aml ...]

Evaluation uses ACPICA acpiexec (offline, no hardware). acpiexec is not the Windows AML
interpreter: it proves what each object evaluates to, not that acpi.sys accepts it. The checked
types come from the Microsoft pages (quotes in docs/drivers/power/PWR11_THERMAL_ZONE.md):

  _DSM 14d399cd-... fn 0  Buffer bitmask of supported functions ("Return (Buffer() {0x5})")
  _DSM fn 1               Integer, minimum throttle limit in percent ("Return (50)")
  _DSM fn 2               String, the sensor device path ('Return ("\\_SB.TSEN")'); a bare Device
                          name failed every zone with STATUS_ACPI_INVALID_OBJTYPE (EXP2947)
  _DEP                    Package of references, contains the fn 2 device
  _PSV _TC1 _TC2 _TSP     Integer (samples "Return (3530)", "Name(_TC1, 1)"); _TSP > 0
  _PSL                    Package of references to processor devices (_HID ACPI0007), exactly the
                          per-machine processor group the zone's (profile) row names
  _CRT                    absent unless the profile row sets crt_c; _HOT absent
  passive false (profile) _PSV _TC1 _TC2 _TSP _PSL all absent on that zone (t1p)
  _TMP _TZP _TZD          presence reported only (absence of _TMP stays UNVERIFIED, not a gate)
Exit 0 = every check passed; 1 = a check failed; 2 = tool or input error.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_thermal_contract as gen  # noqa: E402

ZONE_SCOPE = "\\_SB"  # the fragment is included at the end of Scope(\_SB)


def uuid_buffer(u):
    h = u.replace("-", "")
    b = bytes.fromhex(h)
    le = b[3::-1] + b[5:3:-1] + b[7:5:-1] + b[8:]   # ToUUID byte order
    return "(" + " ".join(f"{x:02x}" for x in le) + ")"


def run_acpiexec(amls, cmds):
    exe = shutil.which("acpiexec")
    if not exe:
        raise RuntimeError("acpiexec not found")
    # interactive mode on stdin: -b is limited to a 1023-character command line
    r = subprocess.run([exe] + [str(a) for a in amls], input="\n".join(cmds + ["quit"]) + "\n",
                       capture_output=True, text=True, errors="replace", timeout=120)
    return r.stdout + r.stderr


def parse(out):
    """{path(+tag): (type, value-text)} in command order; type None when not found."""
    res, cur = [], None
    lines = out.splitlines()
    i = 0
    while i < len(lines):
        ln = lines[i]
        m = re.match(r"Evaluating (\S+)", ln)
        if m:
            cur = [m.group(1), None, ""]
            res.append(cur)
        elif cur is not None and cur[1] is None:
            f = re.search(r"failed with status (AE_\w+)", ln)
            if f:
                cur[1] = "NotFound" if f.group(1) == "AE_NOT_FOUND" else f.group(1)
            t = re.match(r"\s+\[(\w[\w ]*)\]\s*(.*)", ln)
            if t and "returned object" not in ln:
                cur[1], cur[2] = t.group(1), t.group(2)
                j = i + 1
                while j < len(lines) and lines[j].startswith("    "):
                    cur[2] += "\n" + lines[j].strip()
                    j += 1
        i += 1
    return res


def check(c, profile, amls):
    gen.validate(c)
    sensors = {s["name"]: s for s in c["sensors"]}
    u = uuid_buffer(gen.TZ_DSM_UUID)
    cmds, plan = [], []

    def ev(path, tag, args=None):
        cmds.append(f"execute {path} {args}" if args else f"evaluate {path}")
        plan.append(tag)

    for z in c["zones"]:
        zp = f"{ZONE_SCOPE}.{z['name']}"
        for fn in (0, 1, 2):
            ev(f"{zp}._DSM", (z["name"], f"_DSM fn{fn}"), f"{u} 0 {fn} [0]")
        for o in ("_DEP", "_PSV", "_TC1", "_TC2", "_TSP", "_PSL", "_CRT", "_HOT", "_TMP", "_TZP", "_TZD"):
            ev(f"{zp}.{o}", (z["name"], o))
        ev(f"{ZONE_SCOPE}.{z['sensor']}._HID", (z["name"], "sensor _HID"))
    for p in gen.all_processors(c):
        ev(f"{p}._HID", ("PSL", p))
    out = run_acpiexec(amls, cmds)
    got = parse(out)
    if len(got) != len(plan):
        raise RuntimeError(f"acpiexec answered {len(got)} of {len(plan)} evaluations:\n{out[-3000:]}")
    r = {tag: (g[1], g[2]) for tag, g in zip(plan, got)}
    fails, notes = [], []

    def want(ok, tag, msg):
        line = f"{'OK  ' if ok else 'FAIL'} {tag[0]} {tag[1]}: {msg}"
        print(line)
        if not ok:
            fails.append(line)

    def integer(tag):
        t, v = r[tag]
        m = re.match(r"=\s*([0-9A-Fa-f]+)", v)
        return int(m.group(1), 16) if t == "Integer" and m else None

    for z0 in c["zones"]:
        z = gen.effective_zone(c, z0, profile)
        n = z["name"]
        psv_dk, crt_dk = gen.zone_numbers(c, z0, profile)
        sensor_path = f"{ZONE_SCOPE}.{z['sensor']}"
        t, v = r[(n, "_DSM fn0")]
        mask = re.search(r"0000:\s*([0-9A-Fa-f]{2})", v)
        want(t == "Buffer" and mask and int(mask.group(1), 16) & 0x7 == 0x7, (n, "_DSM fn0"),
             f"{t} {v.splitlines()[0] if v else ''} (Buffer, bits 0-2)")
        want(integer((n, "_DSM fn1")) == z["mtl_pct"], (n, "_DSM fn1"),
             f"{r[(n, '_DSM fn1')][0]} (Integer {z['mtl_pct']})")
        t, v = r[(n, "_DSM fn2")]
        s = re.search(r'"(.*)"', v)
        sval = s.group(1).replace("\\\\", "\\") if s else None
        want(t == "String" and sval == sensor_path, (n, "_DSM fn2"), f"{t} {sval!r} (String {sensor_path!r})")
        t, v = r[(n, "sensor _HID")]
        want(t == "String" and f'"{c["sensor_hid"]}"' in v, (n, "sensor _HID"),
             f"{t} {v} (String {c['sensor_hid']})")
        t, v = r[(n, "_DEP")]
        want(t == "Package" and re.search(rf"Object Reference.*Name {z['sensor']} Device", v) is not None,
             (n, "_DEP"), f"{t} (Package of references with {z['sensor']})")
        if not gen.is_passive(z):
            # profile without a passive trip for this zone (t1p): every passive object must be absent
            for o in ("_PSV", "_TC1", "_TC2", "_TSP", "_PSL"):
                want(r[(n, o)][0] == "NotFound", (n, o), f"{r[(n, o)][0]} (absent: no passive trip in this profile)")
        else:
            want(integer((n, "_PSV")) == psv_dk, (n, "_PSV"), f"{r[(n, '_PSV')][0]} (Integer {psv_dk})")
            want(integer((n, "_TC1")) == z["tc1"], (n, "_TC1"), f"{r[(n, '_TC1')][0]} (Integer {z['tc1']})")
            want(integer((n, "_TC2")) == z["tc2"], (n, "_TC2"), f"{r[(n, '_TC2')][0]} (Integer {z['tc2']})")
            tsp = integer((n, "_TSP"))
            want(tsp == z["tsp_ds"] and tsp > 0, (n, "_TSP"), f"{r[(n, '_TSP')][0]} (Integer {z['tsp_ds']} > 0)")
            t, v = r[(n, "_PSL")]
            refs = re.findall(r"Object Reference.*Name (\w+) Device", v)
            expect = [p.split(".")[-1] for p in gen.zone_processors(c, z)]
            want(t == "Package" and refs == expect, (n, "_PSL"),
                 f"{t} {refs} (Package of processor references = group {z['psl']} {expect})")
        if crt_dk:
            want(integer((n, "_CRT")) == crt_dk, (n, "_CRT"), f"{r[(n, '_CRT')][0]} (Integer {crt_dk})")
        else:
            want(r[(n, "_CRT")][0] == "NotFound", (n, "_CRT"), f"{r[(n, '_CRT')][0]} (absent in this profile)")
        want(r[(n, "_HOT")][0] == "NotFound", (n, "_HOT"), f"{r[(n, '_HOT')][0]} (absent)")
        for o in ("_TMP", "_TZP", "_TZD"):
            notes.append(f"INFO {n} {o}: {'absent' if r[(n, o)][0] == 'NotFound' else r[(n, o)][0]}")
    for p in gen.all_processors(c):
        t, v = r[("PSL", p)]
        want(t == "String" and '"ACPI0007"' in v, ("PSL", p), f"_HID {t} {v} (ACPI0007)")
    for n in notes:
        print(n)
    print("UNVERIFIED before hardware: acpi.sys acceptance of a zone without _TMP; _PSL versus _TZD; "
          "acpi.sys type rules beyond the published samples (acpiexec is ACPICA, not Windows)")
    print(f"THERMAL_AML {'PASS' if not fails else 'FAIL'} {len(fails)} failure(s)")
    return 0 if not fails else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("config")
    ap.add_argument("--profile", required=True)
    ap.add_argument("aml", nargs="+")
    a = ap.parse_args()
    try:
        c = json.loads(Path(a.config).read_text())
        return check(c, a.profile, a.aml)
    except (RuntimeError, ValueError, KeyError, OSError) as e:
        print(f"THERMAL_AML ERROR {e}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
