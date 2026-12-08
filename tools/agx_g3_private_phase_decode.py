#!/usr/bin/env python3
"""agx_g3_private_phase_decode.py: decode Wom1G3PrivatePhase v1 (216 bytes, package 3064; receipt-only scene ACQUIRE phase split).

Layout (little-endian): u32 version, u32 bytes, u32 slow_count, u32 reserved;
  slowest record (96 bytes): u64 qpc_entry, u64 qpc_exit, u32 seq, pid, shape (w | h << 16), result, hit,
    u32 us[9] = wait, tvb_grow, trim, tables, scene_obj, heap_grow, prepare, map_extents, total,
    u32 wait_iters, table_retries, heap_evictions, prepare_evictions, grow_waited, u32 pad;
  first four slow ACQUIREs, 16 bytes each: u32 seq, shape, total_us, top2 ((id << 12 | us/64) << 16 | (id << 12 | us/64));
  u64 sum_us[5] = total, wait, tvb_grow, tables, prepare.
Usage: agx_g3_private_phase_decode.py <kmd-receipts file | hex string> [--umd-row "<measure-scene-escape row>"]
Prints PRIVATE_PHASE lines; the 5 % rule: unattributed = total - sum(8 phases) must be <= 5 % of total (PHASE_SUM PASS / FAIL)."""
import re
import struct
import sys

PHASES = ("wait", "tvb_grow", "trim", "tables", "scene_obj", "heap_grow", "prepare", "map_extents")
SIZE = 216
SIZE_V2 = 256   # v2 (ADMISSION_G3_PHASE_V2 builds): one process per receipt + a 40-byte TvbGrow tail
TAIL = struct.Struct("<2I4Q")
REC = struct.Struct("<QQ5I9I5II")
FIRST = struct.Struct("<4I")


def from_receipts(text):
    m = re.search(r"^Wom1G3PrivatePhase[ =]+([0-9a-fA-F ]+)$", text, re.M)
    if not m:
        return None
    return bytes.fromhex(m.group(1).replace(" ", ""))


def decode(b):
    if len(b) not in (SIZE, SIZE_V2):
        raise ValueError(f"Wom1G3PrivatePhase size {len(b)} not {SIZE} / {SIZE_V2}")
    version, nbytes, slow, _ = struct.unpack_from("<4I", b, 0)
    if (version, nbytes) not in ((1, SIZE), (2, SIZE_V2)) or nbytes != len(b):
        raise ValueError(f"Wom1G3PrivatePhase version {version} bytes {nbytes} (want 1 / {SIZE} or 2 / {SIZE_V2})")
    r = REC.unpack_from(b, 16)
    rec = {"qpc_entry": r[0], "qpc_exit": r[1], "seq": r[2], "pid": r[3], "w": r[4] & 0xFFFF, "h": r[4] >> 16, "result": r[5],
           "hit": r[6], "us": dict(zip(PHASES + ("total",), r[7:16])),
           "wait_iters": r[16], "table_retries": r[17], "heap_evictions": r[18], "prepare_evictions": r[19], "grow_waited": r[20]}
    first = []
    for i in range(4):
        s, shape, tot, top2 = FIRST.unpack_from(b, 112 + 16 * i)
        if s:
            hi, lo = top2 >> 16, top2 & 0xFFFF
            first.append({"seq": s, "w": shape & 0xFFFF, "h": shape >> 16, "total_us": tot,
                          "top": [(PHASES[hi >> 12], (hi & 0xFFF) * 64), (PHASES[lo >> 12], (lo & 0xFFF) * 64)]})
    sums = dict(zip(("total", "wait", "tvb_grow", "tables", "prepare"), struct.unpack_from("<5Q", b, 176)))
    tail = None
    if version == 2:
        t = TAIL.unpack_from(b, SIZE)
        tail = {"current_pid": t[0], "resets": t[1], "tvb_blocks": t[2], "tvb_lease_us": t[3], "tvb_broker_us": t[4]}
    return {"version": version, "slow_count": slow, "slowest": rec, "first": first, "sums": sums, "tail": tail}


def sum_rule(rec):
    tot = rec["us"]["total"]
    att = sum(rec["us"][p] for p in PHASES)
    un = tot - att
    ok = tot > 0 and 0 <= un <= 0.05 * tot
    return ok, att, un


def match_umd(rec, row, qpc_hz=24_000_000):
    """UMD measure-scene-escape row: '... pid=P ... qpc=Q op us w h ...' (us = values[1]); the KMD record matches when the pids are
    equal, the row qpc lies within [qpc_exit, qpc_exit + 1 ms] and the durations agree within 5 %."""
    pid = int(re.search(r"pid=(\d+)", row).group(1))
    qpc = int(re.search(r"qpc=(\d+)", row).group(1))
    vals = row.split("qpc=")[1].split()[1:]
    us = int(vals[1], 16)
    tot = rec["us"]["total"]
    ok = pid == rec["pid"] and rec["qpc_exit"] <= qpc <= rec["qpc_exit"] + qpc_hz // 1000 and abs(us - tot) <= 0.05 * max(us, tot)
    return ok, pid, qpc, us


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    src = argv[0]
    try:
        text = open(src, errors="replace").read()
        b = from_receipts(text)
        if b is None:
            print("PRIVATE_PHASE absent")
            return 0
    except OSError:
        b = bytes.fromhex(src)
    d = decode(b)
    r = d["slowest"]
    ok, att, un = sum_rule(r)
    print(f"PRIVATE_PHASE slow_count={d['slow_count']} slowest seq={r['seq']} pid={r['pid']} {r['w']}x{r['h']} hit={r['hit']} "
          f"result=0x{r['result']:08x} total_us={r['us']['total']} | " + " ".join(f"{p}={r['us'][p]}" for p in PHASES)
          + f" | wait_iters={r['wait_iters']} table_retries={r['table_retries']} heap_evictions={r['heap_evictions']} "
          f"prepare_evictions={r['prepare_evictions']} grow_waited={r['grow_waited']}")
    for f in d["first"]:
        print(f"PRIVATE_PHASE_FIRST seq={f['seq']} {f['w']}x{f['h']} total_us={f['total_us']} top=[{f['top'][0][0]}~{f['top'][0][1]} "
              f"{f['top'][1][0]}~{f['top'][1][1]}]")
    print("PRIVATE_PHASE_SUMS " + " ".join(f"{k}={v}" for k, v in d["sums"].items()))
    if d["tail"] is not None:
        t = d["tail"]
        rest = r["us"]["tvb_grow"] - t["tvb_lease_us"] - t["tvb_broker_us"]
        print(f"PRIVATE_PHASE_V2 pid={t['current_pid']} process_resets={t['resets']} tvb_blocks={t['tvb_blocks']} "
              f"tvb_lease_us={t['tvb_lease_us']} tvb_broker_us={t['tvb_broker_us']} tvb_other_us={rest}"
              + (f" lease_us_per_block={t['tvb_lease_us'] / t['tvb_blocks']:.1f}" if t["tvb_blocks"] else ""))
    print(f"PHASE_SUM {'PASS' if ok else 'FAIL'} attributed={att} unattributed={un} total={r['us']['total']} (rule: <= 5 %)")
    if len(argv) >= 3 and argv[1] == "--umd-row":
        m, pid, qpc, us = match_umd(r, argv[2])
        print(f"PHASE_UMD_MATCH {'PASS' if m else 'FAIL'} umd pid={pid} qpc={qpc} us={us}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
