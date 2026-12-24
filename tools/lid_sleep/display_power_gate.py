#!/usr/bin/env python3
"""Verdict of one PWR12 step U2 run from the log of display-cycle.ps1.

usage: display_power_gate.py LOG --step off|observe|cycle|lease
Uses the last run in the log. Exit 0 = PASS, 1 = FAIL, 2 = log not usable.
"""
import argparse
import re
import struct
import sys

# ADMISSION_DISPLAY_POWER_RECEIPT (render_admission.h), version 2.
FIELDS = ("Version Bytes Supported State MonitorOff SourceVisible ChildCalls ChildIgnored VisibilityCalls Blanks Ons "
          "Stored Pending Busy Failed SwapLatches SwapFailures SwapTimeouts ForcedOns Renewals RenewSkips LeasesLost "
          "RenewFailures Transitions Unexpected Events").split()
KINDS = {1: "monitor", 2: "visible", 3: "command", 4: "swap"}
RING, EVENT, SIZE = 32, 24, 872


def decode(blob):
    if len(blob) != SIZE:
        raise ValueError(f"receipt has {len(blob)} bytes, not {SIZE}")
    r = dict(zip(FIELDS, struct.unpack_from(f"<{len(FIELDS)}i", blob)))
    if r["Version"] != 2 or r["Bytes"] != SIZE:
        raise ValueError(f"receipt version {r['Version']} bytes {r['Bytes']}")
    events = [struct.unpack_from("<6I", blob, 4 * len(FIELDS) + i * EVENT) for i in range(RING)]
    r["Ring"] = sorted(e for e in events if e[0])
    return r


def last_run(text):
    start = text.rfind("START off_s=")
    if start < 0:
        raise ValueError("no START line")
    run = text[start:]
    end = re.search(r"END rc=(\d+)", run)
    if not end:
        raise ValueError("the last run has no END line")
    seconds = int(re.match(r"START off_s=(\d+)", run).group(1))
    switch = re.search(r"switch=(\w+)", run)
    receipt = re.search(r"receipt=([0-9A-Fa-f]+)", run)
    return (int(end.group(1)), seconds, switch.group(1) if switch else None,
            decode(bytes.fromhex(receipt.group(1))) if receipt else None)


def judge(step, rc, seconds, switch, r):
    bad = [] if rc == 0 else [f"display-cycle exit {rc}"]
    want = {"off": "absent", "observe": "1", "cycle": "1", "lease": "2"}[step]
    if switch != want:
        bad.append(f"Wom1DisplayPower is {switch}, step needs {want}")
    if step == "off":
        # A receipt from an earlier boot may still be in the registry; it cannot be judged here.
        return bad
    if r is None:
        return bad + ["no receipt"]

    def need(name, low, high=None):
        high = low if high is None else high
        if not low <= r[name] <= high:
            bad.append(f"{name}={r[name]}, expected {low}" + (f"..{high}" if high != low else ""))

    # The monitor must have been sent off (D1..D3) and then on (D0 = 1) again.
    states = [e[2] for e in r["Ring"] if e[1] == 1]
    off = next((i for i, d in enumerate(states) if d > 1), None)
    if off is None:
        bad.append("Windows never sent the monitor off")
    elif states[-1] != 1:
        bad.append("Windows never sent the monitor on again")
    need("ChildIgnored", 0)
    need("State", 0)
    if step == "observe":
        for name in ("Supported", "Blanks", "Ons", "Renewals"):
            need(name, 0)
        return bad
    need("Supported", 1)
    for name in ("Failed", "SwapFailures", "SwapTimeouts", "ForcedOns", "RenewFailures", "Unexpected", "LeasesLost"):
        need(name, 0)
    if r["Blanks"] < 1 or not r["Blanks"] == r["Ons"] == r["SwapLatches"]:
        bad.append(f"Blanks={r['Blanks']} Ons={r['Ons']} SwapLatches={r['SwapLatches']}, expected equal and at least 1")
    if step == "lease":
        need("Renewals", 0)
    elif r["Renewals"] + r["RenewSkips"] < seconds // 5 - 2:
        bad.append(f"Renewals={r['Renewals']} RenewSkips={r['RenewSkips']}, expected about {seconds // 5}")
    return bad


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("log")
    p.add_argument("--step", required=True, choices=("off", "observe", "cycle", "lease"))
    a = p.parse_args(argv)
    try:
        with open(a.log, encoding="ascii", errors="replace") as f:
            rc, seconds, switch, r = last_run(f.read())
    except (OSError, ValueError) as e:
        print(f"DISPLAY_POWER_GATE UNUSABLE {e}")
        return 2
    if r is not None and a.step != "off":
        print(" ".join(f"{n}={r[n]}" for n in FIELDS[2:]))
        for ordinal, kind, arg, detail, states, ms in r["Ring"]:
            print(f"  {ordinal:3} {ms:10} ms {KINDS.get(kind, kind)} arg={arg} detail={detail} "
                  f"state {states & 255}->{states >> 8 & 255}")
    bad = judge(a.step, rc, seconds, switch, r)
    for line in bad:
        print("  " + line)
    print(f"DISPLAY_POWER_GATE {'FAIL' if bad else 'PASS'} step={a.step}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
