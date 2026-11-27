#!/usr/bin/env python3
"""C84: which kernel GPU waits sit on a D3D12 queue, who signals their fences, and what honoring them would cost.

Input: tracerpt CSV of a DxgKrnl session ({802EC45A-1E99-4B83-9920-87C98277BA9D}, keywords all, level 5; see
dxg-sync.ps1). Clock-Time is FILETIME (100 ns). DxgKrnl event ids (manifest of build 26100, dxg-manifest.xml):
  244 QueuePacket Start (wait packet): ctx, seq, type, fence, value, packet, device
  238 UnwaitQueuePacket: packet, ctx
  294 SignalSynchronizationObjectFromGpu: n, ctx, type, n, fence, value, flags
  552 VidSchiCompleteSignalCommmand: n, fence, device, value, ...
  551 VidSchSignalSyncObjectsFromGpuImmediate / 462 SignalSynchronizationObjectImmediate: CPU-side signals
  178 QueuePacket Start (command buffer): ctx, type, qseq, ...;  175 DmaPacket Start: ctx, ?, type, dseq, qseq
The owner context is the context with the most DXGKETW_RENDER_COMMAND_BUFFER packets.

Per (waiting ctx, fence): signalers (GPU ctx / CPU pid), state at wait issue
  SATISFIED   the fence had already completed the value
  QUEUED_GPU  a GPU signal reaching the value was already queued (satisfiable by submitted work, e.g. owner FIFO)
  FUTURE      neither (needs a later signal)
and the unwait latency. For FUTURE waits: EARLY = owner work submitted after the wait issue that the GPU started
before the unwait (what a queue-ordered driver would have held), with the summed early time as an upper bound of the
GPU time honoring the wait could cost (no overlap credit).
"""
import argparse
import collections
import csv
import sys

IDS = {"244", "238", "294", "552", "551", "462", "178", "175"}


def load(path):
    rows = []
    with open(path, errors="replace") as fh:
        r = csv.reader(fh, skipinitialspace=True)
        next(r, None)
        for row in r:
            if len(row) < 20 or row[2].strip() not in IDS:
                continue
            try:
                rows.append((int(row[16]), row[2].strip(), int(row[9], 16), [x.strip() for x in row[19:]]))
            except ValueError:
                continue
    rows.sort(key=lambda x: x[0])
    return rows


def pct(v, qs=(0.0, 0.1, 0.5, 0.9, 1.0)):
    v = sorted(v)
    return [round(v[int(q * (len(v) - 1))]) for q in qs] if v else None


def census(rows, out=sys.stdout):
    renders = collections.Counter(a[0] for t, e, p, a in rows if e == "178" and len(a) > 1
                                  and a[1] == "DXGKETW_RENDER_COMMAND_BUFFER")
    owner = renders.most_common(1)[0][0] if renders else None
    gsig, done, csig = collections.defaultdict(list), collections.defaultdict(list), collections.defaultdict(list)
    waits, unw, subs, start = [], collections.defaultdict(list), [], {}
    for t, e, pid, a in rows:
        if e == "294":
            gsig[a[4]].append((t, a[1], int(a[5])))
        elif e == "552":
            done[a[1]].append((t, int(a[3])))
        elif e == "551":
            csig[a[1]].append((t, int(a[3]), pid))
        elif e == "462":
            csig[a[1]].append((t, int(a[2]), pid))
        elif e == "244":
            waits.append({"t": t, "ctx": a[0], "fence": a[3], "val": int(a[4]), "pkt": a[5]})
        elif e == "238":
            unw[a[0]].append(t)
        elif e == "178" and a[0] == owner:
            subs.append((t, int(a[2])))
        elif e == "175" and a[0] == owner:
            start.setdefault(int(a[4]), t)
    print(f"DXGW owner {owner} waits {len(waits)}", file=out)
    groups = collections.defaultdict(list)
    for w in waits:
        f = w["fence"]
        d = max([v for tt, v in done[f] if tt <= w["t"]] + [v for tt, v, p in csig[f] if tt <= w["t"]] + [0])
        q = max([v for tt, c, v in gsig[f] if tt <= w["t"]] + [0])
        w["state"] = "SATISFIED" if d >= w["val"] else ("QUEUED_GPU" if q >= w["val"] else "FUTURE")
        w["u"] = next((x for x in unw[w["pkt"]] if x >= w["t"]), None)
        groups[(w["ctx"], f)].append(w)
    span = (rows[-1][0] - rows[0][0]) if rows else 0
    result = {}
    for (ctx, f), ws in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        gs = collections.Counter(c for t, c, v in gsig[f])
        cs = collections.Counter(p for t, v, p in csig[f])
        signer = ",".join([f"gpu:{'owner' if c == owner else c}" for c in gs] + [f"cpu:pid{p:#x}" for p in cs]) or "none"
        states = collections.Counter(w["state"] for w in ws)
        lat = [(w["u"] - w["t"]) / 10 for w in ws if w["u"] is not None]
        print(f"DXGW_FENCE ctx {ctx} fence {f} waits {len(ws)} signalers {signer} states {dict(states)} "
              f"unwait_us {pct(lat)}", file=out)
        early = []
        if states.get("FUTURE"):
            for w in ws:
                if w["state"] != "FUTURE" or w["u"] is None:
                    continue
                nxt = next(((t, s) for t, s in subs if t > w["t"]), None)
                if nxt and nxt[1] in start:
                    early.append((start[nxt[1]] - w["u"]) / 10)
            neg = [-x for x in early if x < 0]
            share = sum(neg) / (span / 10) if span else 0.0
            print(f"DXGW_EARLY fence {f} frames {len(early)} early {len(neg)} early_us {pct(neg)} "
                  f"sum_us {round(sum(neg))} trace_us {round(span / 10)} upper_bound_share {share:.4f}", file=out)
        result[f] = {"states": dict(states), "signer": signer, "early": early}
    return result


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("csv")
    census(load(ap.parse_args(argv).csv))
    return 0


if __name__ == "__main__":
    sys.exit(main())
