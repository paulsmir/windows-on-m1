#!/usr/bin/env python3
"""Verdict of one PWR12 step U2 run from the log of display-cycle.ps1.

usage: display_power_gate.py LOG --step off|observe|cycle|lease [--black on|off]
--black off: the run was made with Wom1BlackOnHide 0.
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


# ADMISSION_HIDDEN_SOURCE_RECEIPT, version 2.
HIDDEN = ("Version Bytes Enabled Ready BlackSwaps BlackLatches BlackFailures BlackTimeouts HiddenFlips HiddenBusy "
          "HeldShown HeldFailures HeldDropped ShowDelayMs ShowCalls ForcedShows LateShowCalls LastShowWaitMs").split()


def hidden_receipt(run, name):
    m = re.search(rf"\b{name}=([0-9A-Fa-f]+)", run)
    blob = bytes.fromhex(m.group(1)) if m and len(m.group(1)) % 2 == 0 else b""
    if len(blob) != 4 * len(HIDDEN):
        return None
    h = dict(zip(HIDDEN, struct.unpack(f"<{len(HIDDEN)}i", blob)))
    return h if h["Version"] == 2 and h["Bytes"] == len(blob) else None


def judge_wake(run, black=True):
    """A GPU reset during the wake (EXP3273) and the fix for it, for every step."""
    bad = []
    if not re.search(r"display=0\b.*display=1\b", run, re.S):
        bad.append("the display was not seen off and then on")
    for name, what in (("gpu_reset", "the GPU was reset"), ("dwm", "dwm.exe was restarted")):
        m = re.search(rf"\b{name} before=(\S*) after=(\S*)", run)
        if not m or not m.group(1) or not m.group(2):
            bad.append(f"no {name} line, or a value is missing")
        elif m.group(1) != m.group(2):
            bad.append(f"{what}: {m.group(1)} -> {m.group(2)}")
    start, h = hidden_receipt(run, "hidden0"), hidden_receipt(run, "hidden")
    if start is None or h is None:
        return bad + ["no Wom1HiddenSourceReceipt version 2 before and after: this GPU package has no complete hidden-source fix"]
    print("  hidden " + " ".join(f"{n}={h[n]}" for n in HIDDEN[2:]))
    for name in ("Enabled", "Ready"):
        if h[name] != black:
            bad.append(f"{name}={h[name]}, expected {int(black)}")
    for name in ("BlackFailures", "BlackTimeouts", "HeldFailures"):
        if h[name]:
            bad.append(f"{name}={h[name]}, expected 0")
    # Counters run since the driver's start; only what this run added counts.
    new = {name: h[name] - start[name] for name in HIDDEN}
    if h["BlackSwaps"] != h["BlackLatches"] or (new["BlackSwaps"] < 1 if black else h["BlackSwaps"]):
        bad.append(f"BlackSwaps={h['BlackSwaps']} BlackLatches={h['BlackLatches']}, expected equal and "
                   + ("at least 1 in this run" if black else "0"))
    if new["ForcedShows"] > 0:
        print(f"  shown by the driver, {h['LastShowWaitMs']} ms after the flip: Windows sent no visibility call by then"
              f" ({new['LateShowCalls']} came later)")
    if new["ShowCalls"] > 0:
        print(f"  shown by Windows' visibility call ({new['ShowCalls']} times, last {h['LastShowWaitMs']} ms after the flip)")
    if new["ForcedShows"] < 1 and new["ShowCalls"] < 1:
        bad.append("nobody made the source visible after a flip")
    if new["HiddenFlips"] < 1:
        bad.append("HiddenFlips=0: the order that failed in EXP3273 did not occur, nothing is proven")
    return bad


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
    receipt = re.search(r"\breceipt=([0-9A-Fa-f]+)", run)
    return (run, int(end.group(1)), seconds, switch.group(1) if switch else None,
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
    p.add_argument("--black", choices=("on", "off"), default="on")
    a = p.parse_args(argv)
    try:
        with open(a.log, encoding="ascii", errors="replace") as f:
            run, rc, seconds, switch, r = last_run(f.read())
    except (OSError, ValueError) as e:
        print(f"DISPLAY_POWER_GATE UNUSABLE {e}")
        return 2
    if r is not None and a.step != "off":
        print(" ".join(f"{n}={r[n]}" for n in FIELDS[2:]))
        for ordinal, kind, arg, detail, states, ms in r["Ring"]:
            print(f"  {ordinal:3} {ms:10} ms {KINDS.get(kind, kind)} arg={arg} detail={detail} "
                  f"state {states & 255}->{states >> 8 & 255}")
    bad = judge(a.step, rc, seconds, switch, r) + judge_wake(run, a.black == "on")
    for line in bad:
        print("  " + line)
    print(f"DISPLAY_POWER_GATE {'FAIL' if bad else 'PASS'} step={a.step}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
