#!/usr/bin/env python3
"""Standing-verify gate: the GPU profile is "standing GPU" only with event-driven completion.

Reads KMD receipt dumps (the bench's kmd-receipts*.txt, "Name hex" lines).
Idle/start check (one dump):  Wom1IrqRx and Wom1JobPoll present; IrqCompletionOn 1, Armed 1,
MailboxVector != 0, DpcWakes > 0.
Load check (--before <dump at load start>): over the window, the share of poll waits ended
early by the mailbox wake (WaitEarly / (WaitEarly + WaitTimeout)) > --min-share (0.50; the
EXP2306 reference is 0.569) and RingDrops, Discarded, Overflow all 0.
Prints STANDING_GPU_IRQ PASS|FAIL <reason>; exit 0/1.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from agx_irq_rx_decode import COUNTERS, NON_COUNTERS, decode  # noqa: E402


def receipt(path, name):
    for line in open(path, "rb").read().decode("ascii", "replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == name:
            return bytes.fromhex(parts[1])
    return None


def check(now_path, before_path=None, min_share=0.50):
    rx = receipt(now_path, "Wom1IrqRx")
    if rx is None:
        return False, "Wom1IrqRx ABSENT (no mailbox line 887 in the Mu, or the KMD lacks the ISR)"
    if receipt(now_path, "Wom1JobPoll") is None:
        return False, "Wom1JobPoll ABSENT"
    now = decode(rx)
    if not now["MailboxVector"] or not now["Armed"]:
        return False, f"mailbox line not armed (MailboxVector {now['MailboxVector']}, Armed {now['Armed']})"
    if now["Version"] >= 2 and not now["IrqCompletionOn"]:
        return False, "IrqCompletionOn 0 (Wom1IrqCompletion=0 set?)"
    if not now["DpcWakes"]:
        return False, "DpcWakes 0: the interrupt never woke the worker"
    if before_path is None:
        return True, f"armed, vector {now['MailboxVector']}, DpcWakes {now['DpcWakes']}"
    old_rx = receipt(before_path, "Wom1IrqRx")
    if old_rx is None:
        return False, "Wom1IrqRx ABSENT in the --before dump"
    old = decode(old_rx)
    for key in COUNTERS:
        if key not in NON_COUNTERS:
            now[key] -= old[key]
    lost = (now["RingDrops"], now["Discarded"], now["Overflow"])
    if any(lost):
        return False, f"lost messages RingDrops/Discarded/Overflow {lost}"
    waits = now["WaitEarly"] + now["WaitTimeout"]
    if not waits:
        return False, "no poll waits in the window (no GPU load?)"
    share = now["WaitEarly"] / waits
    if share <= min_share:
        return False, f"wake share {share:.3f} <= {min_share} over {waits} waits"
    return True, f"wake share {share:.3f} over {waits} waits, DpcWakes {now['DpcWakes']}, lost 0"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump")
    ap.add_argument("--before")
    ap.add_argument("--min-share", type=float, default=0.50)
    a = ap.parse_args()
    ok, why = check(a.dump, a.before, a.min_share)
    print(f"STANDING_GPU_IRQ {'PASS' if ok else 'FAIL'} {why}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
