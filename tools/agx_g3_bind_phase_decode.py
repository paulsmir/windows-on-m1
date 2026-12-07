#!/usr/bin/env python3
"""agx_g3_bind_phase_decode.py (package 3064): decode the receipt-only Wom1G3BindPhase v1 (160 bytes, little endian).

Layout (gpuva_g3_private.h ADMISSION_G3_BIND_PHASE_RECEIPT):
  ULONG Version, Bytes, Calls, PoolCalls; ULONG MaxEntries, Reserved, RepeatCalls, ParentCalls;
  ULONGLONG Entries, Groups, Published (pool leaf calls only), PrepUs (leaf shadow allocation + copy, all calls);
  ULONGLONG Us[8] = call_total, leaf, parent, mirror, post_receipts, validate, publish, invalidate  (all calls, us)
  ULONGLONG UptWaits, UptWaitUs        UpdatePageTable job waits (R155 loop) that waited, and their time
            UptValidEntries, UptInvalidEntries   DXGK input PTEs of leaf updates: maps vs unmaps
Totals are cumulative; a launch's share is post minus pre (--pre).
release = leaf - prep - validate - publish - invalidate; overhead = call_total - leaf - parent - mirror - post_receipts (it holds the
UpdatePageTable wait, so UptWaitUs is also shown on its own). Rule: overhead and release are each >= -5 % of their parent.
Usage: agx_g3_bind_phase_decode.py POST_HEX_OR_KMD_FILE [--pre PRE_HEX_OR_KMD_FILE]
"""
import argparse
import struct
import sys

NAME = "Wom1G3BindPhase"
SIZE = 240
US = ("call_total", "leaf", "parent", "mirror", "post_receipts", "validate", "publish", "invalidate")
TAIL = ("upt_waits", "upt_wait_us", "upt_valid_entries", "upt_invalid_entries")
AGE = ("age_calls0", "age_calls1", "age_entries0", "age_entries1", "age_valid0", "age_valid1", "age_us0", "age_us1",
       "age_wait_us0", "age_wait_us1")   # bucket 0 = first 20 s after the process's first UpdatePageTable call, 1 = after
COUNTS = ("calls", "pool_calls", "repeat_calls", "parent_calls", "entries", "groups", "published", "prep_us") + TAIL + AGE
FMT = "<8I4Q8Q4Q10Q"
assert struct.calcsize(FMT) == SIZE


def decode(b):
    if len(b) != SIZE:
        raise ValueError(f"{NAME}: {len(b)} bytes, expected {SIZE}")
    v = struct.unpack(FMT, b)
    if v[0] != 1 or v[1] != SIZE:
        raise ValueError(f"{NAME}: version {v[0]} bytes {v[1]}, expected 1 / {SIZE}")
    return dict(calls=v[2], pool_calls=v[3], max_entries=v[4], repeat_calls=v[6], parent_calls=v[7],
                entries=v[8], groups=v[9], published=v[10], prep_us=v[11], us=dict(zip(US, v[12:20])),
                **dict(zip(TAIL, v[20:24])), **dict(zip(AGE, v[24:34])))


def delta(post, pre=None):
    if pre is None:
        return post
    out = dict(post)
    for k in COUNTS:
        out[k] = post[k] - pre[k]
        if out[k] < 0:
            raise ValueError(f"{NAME}: counter {k} went backwards (adapter restart between snapshots?)")
    out["us"] = {k: post["us"][k] - pre["us"][k] for k in US}
    if any(x < 0 for x in out["us"].values()):
        raise ValueError(f"{NAME}: timer went backwards")
    return out


def split(d):
    u = d["us"]
    overhead = u["call_total"] - u["leaf"] - u["parent"] - u["mirror"] - u["post_receipts"]
    release = u["leaf"] - d["prep_us"] - u["validate"] - u["publish"] - u["invalidate"]
    total = u["call_total"]
    ok = total > 0 and overhead >= -0.05 * total and release >= -0.05 * max(u["leaf"], 1)
    return dict(overhead=overhead, release=release, ok=ok)


def sum_rule(d):
    return split(d)["ok"]


def load(arg):
    try:
        text = open(arg, errors="replace").read()
    except OSError:
        return bytes.fromhex(arg)
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 2 and f[0] == NAME:
            return bytes.fromhex(f[-1])
    raise ValueError(f"{NAME}: absent in {arg}")


def report(d):
    u, s = d["us"], split(d)
    c = max(d["calls"], 1)
    lines = [f"BIND calls={d['calls']} pool_calls={d['pool_calls']} parent_calls={d['parent_calls']} repeat={d['repeat_calls']}"
             f" entries/pool_call={d['entries'] / max(d['pool_calls'], 1):.1f} groups/pool_call={d['groups'] / max(d['pool_calls'], 1):.1f}"]
    lines.append(f"BIND call_total_ms={u['call_total'] / 1000:.1f} us/call={u['call_total'] / c:.1f}")
    for k, val in (("overhead(incl. upt wait)", s["overhead"]), ("leaf.prep", d["prep_us"]), ("leaf.validate", u["validate"]),
                   ("leaf.publish", u["publish"]), ("leaf.invalidate", u["invalidate"]), ("leaf.release", s["release"]),
                   ("parent", u["parent"]), ("mirror", u["mirror"]), ("post_receipts", u["post_receipts"])):
        share = 100.0 * val / u["call_total"] if u["call_total"] else 0.0
        lines.append(f"BIND_PART {k} ms={val / 1000:.1f} share={share:.1f}%")
    lines.append("BIND_SUM " + ("OK" if s["ok"] else "FAIL") + " (5 % rule)")
    lines.append(f"UPT_WAITS n={d['upt_waits']} ms={d['upt_wait_us'] / 1000:.1f}")
    lines.append(f"UPT_ENTRIES valid={d['upt_valid_entries']} invalid={d['upt_invalid_entries']}")
    for b, label in ((0, "first20s"), (1, "after20s")):
        n, e, v = d[f"age_calls{b}"], d[f"age_entries{b}"], d[f"age_valid{b}"]
        lines.append(f"UPT_AGE {label} calls={n} entries={e} valid={v} invalid={e - v} ms={d[f'age_us{b}'] / 1000:.1f} "
                     f"wait_ms={d[f'age_wait_us{b}'] / 1000:.1f} entries/call={e / max(n, 1):.0f}")
    return "\n".join(lines)


def steady_rate(d, seconds):
    """Bucket-1 rate per second of steady run time (seconds from the kit)."""
    if seconds <= 0:
        raise ValueError("steady seconds must be positive")
    return dict(calls=d["age_calls1"] / seconds, entries=d["age_entries1"] / seconds, ms=d["age_us1"] / 1000 / seconds)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("post")
    ap.add_argument("--pre")
    ap.add_argument("--steady-seconds", type=float, default=0.0)
    a = ap.parse_args()
    try:
        post = decode(load(a.post))
        pre = decode(load(a.pre)) if a.pre else None
    except ValueError as e:
        print(f"BIND receipt absent or invalid: {e}")
        return 2
    d = delta(post, pre)
    print(report(d))
    if a.steady_seconds > 0:
        r = steady_rate(d, a.steady_seconds)
        print(f"UPT_STEADY per_s calls={r['calls']:.1f} entries={r['entries']:.0f} ms={r['ms']:.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
