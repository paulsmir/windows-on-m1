#!/usr/bin/env python3
"""agx_pool_start_hold_decode.py (start-bound hold D1-D6, Wom1PoolStartHold): decode Wom1PoolStartHold v1 (96 bytes, little endian) and check the
invariants that prove a hold never outlives its process.

Layout (pool_start_hold.h ADMISSION_POOL_START_HOLD_RECEIPT): u32 Version, Bytes, Holds, ActiveNow, EndTimeout, EndMemory, EndExit,
EndGone, EndStop, LastPid, LastEndReason, MaxTargetSlabs, MaxHeldEmpty, SlabsDroppedAtEnd, DroppedLast, Pad; u64 MaxHoldMs, LastHoldMs,
HoldBytesLast, ExitToDropUsMax.
Invariants (HOLD_CHECK PASS / FAIL):
  I1 Holds == EndTimeout + EndMemory + EndExit + EndGone + EndStop + ActiveNow  (every hold has exactly one end or is the active one)
  I2 MaxHoldMs <= 15000 + tick_ms (default 500: one periodic worker period)
  I3 MaxTargetSlabs <= 256 (the 512 MiB hard cap)
  I4 EndGone == 0 (no owner vanished without its DxgkDdiDestroyProcess) -- reported as WARN, not FAIL, with the count
  I5 with --after-exit (the launch's process has exited): ActiveNow == 0 and LastEndReason != 0
Usage: agx_pool_start_hold_decode.py <kmd-receipts file | hex> [--after-exit] [--tick-ms N]"""
import argparse
import struct
import sys

NAME = "Wom1PoolStartHold"
SIZE = 96
FMT = "<16I4Q"
assert struct.calcsize(FMT) == SIZE
U32 = ("version", "bytes", "holds", "active_now", "end_timeout", "end_memory", "end_exit", "end_gone", "end_stop", "last_pid",
       "last_end_reason", "max_target_slabs", "max_held_empty", "slabs_dropped_at_end", "dropped_last", "pad")
U64 = ("max_hold_ms", "last_hold_ms", "hold_bytes_last", "exit_to_drop_us_max")
REASONS = {0: "none", 1: "timeout", 2: "memory", 3: "exit", 4: "gone", 5: "stop"}
HOLD_MS, CAP = 15000, 256


def decode(b):
    if len(b) != SIZE:
        raise ValueError(f"{NAME}: {len(b)} bytes, expected {SIZE}")
    v = struct.unpack(FMT, b)
    d = dict(zip(U32 + U64, v))
    if d["version"] != 1 or d["bytes"] != SIZE:
        raise ValueError(f"{NAME}: version {d['version']} bytes {d['bytes']}, expected 1 / {SIZE}")
    return d


def check(d, after_exit=False, tick_ms=500):
    """Returns (ok, warnings, failures)."""
    fails, warns = [], []
    ends = d["end_timeout"] + d["end_memory"] + d["end_exit"] + d["end_gone"] + d["end_stop"]
    if d["holds"] != ends + d["active_now"]:
        fails.append(f"I1 holds {d['holds']} != ends {ends} + active {d['active_now']}")
    if d["active_now"] not in (0, 1):
        fails.append(f"I1 active_now {d['active_now']} not 0/1")
    if d["max_hold_ms"] > HOLD_MS + tick_ms:
        fails.append(f"I2 max_hold_ms {d['max_hold_ms']} > {HOLD_MS + tick_ms}")
    if d["max_target_slabs"] > CAP:
        fails.append(f"I3 max_target_slabs {d['max_target_slabs']} > {CAP}")
    if d["end_gone"]:
        warns.append(f"I4 end_gone {d['end_gone']} (owner vanished without its exit callback)")
    if after_exit and (d["active_now"] != 0 or d["last_end_reason"] == 0):
        fails.append(f"I5 after exit: active_now {d['active_now']} last_end_reason {d['last_end_reason']}")
    if d["last_end_reason"] not in REASONS:
        fails.append(f"last_end_reason {d['last_end_reason']} unknown")
    return (not fails), warns, fails


def load(arg):
    try:
        text = open(arg, errors="replace").read()
    except OSError:
        return bytes.fromhex(arg)
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 2 and f[0] == NAME:
            return bytes.fromhex(f[-1])
    return None


def report(d, ok, warns, fails):
    lines = [f"START_HOLD holds={d['holds']} active={d['active_now']} ends=[timeout={d['end_timeout']} memory={d['end_memory']} "
             f"exit={d['end_exit']} gone={d['end_gone']} stop={d['end_stop']}] last_pid={d['last_pid']} "
             f"last_end={REASONS.get(d['last_end_reason'], '?')}",
             f"START_HOLD max_target_slabs={d['max_target_slabs']} max_held_empty={d['max_held_empty']} dropped_total="
             f"{d['slabs_dropped_at_end']} dropped_last={d['dropped_last']} max_hold_ms={d['max_hold_ms']} last_hold_ms="
             f"{d['last_hold_ms']} hold_mib_last={d['hold_bytes_last'] / 1048576:.0f} exit_to_drop_us_max={d['exit_to_drop_us_max']}"]
    lines += [f"HOLD_WARN {w}" for w in warns]
    lines += [f"HOLD_FAIL {x}" for x in fails]
    lines.append("HOLD_CHECK " + ("PASS" if ok else "FAIL"))
    return "\n".join(lines)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("--after-exit", action="store_true")
    ap.add_argument("--tick-ms", type=int, default=500)
    a = ap.parse_args(argv)
    b = load(a.src)
    if b is None:
        print("START_HOLD absent")
        return 0
    try:
        d = decode(b)
    except ValueError as e:
        print(f"START_HOLD INVALID {e}")
        return 2
    ok, warns, fails = check(d, a.after_exit, a.tick_ms)
    print(report(d, ok, warns, fails))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
