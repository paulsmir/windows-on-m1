#!/usr/bin/env python3
"""C2PE per-frame join: one arm's UMD log + its tracerpt CSV (DxgKrnl + DXGI + Dwm-Core) -> the C2P outputs of
investigation/analysis/C2P-PRESENT-RECONCILIATION.md ("ETW pair to queue").

Join keys (read on EXP2996-dx, the same guest and build; GM pid 9808 = 0x2650):
  UMD  measure-d3d12-present w[4]            == DxgKrnl 184 Present field 6: the back-buffer identity (EXP2996: 3 values
                                              0x40000A00 / A80 / B00 in rotation, not a present id); each UMD present
                                              takes the nearest kernel Present with that value within +-5 ms
  DxgKrnl 184 Present (app pid)            -> the app's next 215 PresentHistoryDetailed Start (field 1 = history token)
  DxgKrnl 173 PresentHistory Stop (field 1 = token, DWM pid) = the token was consumed by DWM composition
  DxgKrnl 17 VSyncDPC                       = the refresh edges; a consumed token is shown at the first edge after its
                                              DWM flip (386 MMIOFlipMultiPlaneOverlay3 after the 173), else the first
                                              edge after the 173
  A token with no 173 before the next token's 173 (or before the window end - 50 ms) is SUPERSEDED.
DXGI (CA11C036-...): Present_Start / Present_Stop by task name from the manifests file; WAS_STILL_DRAWING = any user field
equal to 0x887A000A in a Present_Stop of the app pid; DO_NOT_WAIT = Start flags (field 1) & 0x8. Positional, from the
DXGI template order (pIDXGISwapChain, Flags, SyncInterval); re-checked on the first C2PE data (the tool prints the raw
first fields of one Start/Stop).
C2 wake: UMD measure-d3d12-c2-defer / c2-replay qpcs (paired in order); per replay the last fence signal in ETW before it
(294 SignalSynchronizationObjectFromGpu, 552 VidSchiCompleteSignalCommmand, 462 SignalSynchronizationObjectImmediate,
551 VidSchSignalSyncObjectsFromGpuImmediate) within --signal-window-us, by event and signalling pid.

Clock: tracerpt Clock-Time is QPC when the session used -ct perf (C2PE), FILETIME (100 ns) otherwise (EXP2996); a
FILETIME trace is mapped to QPC with the session's ANCHOR line (qpc / freq / filetime) and then corrected by the median
of (VSyncDPC field 5, a QPC stamp) - (mapped time): EXP2996 -2.88 ms without it.
Usage: agx_c2p_etw_join.py margin <off1> <off2> <on1> <on2>   (the preregistered C2 default rule on four arms' join outputs)
       agx_c2p_etw_join.py --umd ARM-umd.log --csv pres-ARM.csv [--manifest pres-ARM-manifests.xml] [--anchor pres-ARM-anchor.txt]
Prints C2PE_JOIN lines (one per output) and C2PE_JOIN_DONE, or C2PE_JOIN_FAIL <reason>."""
import argparse
import bisect
import collections
import csv
import re
import sys

SIGNAL_IDS = {"294": "gpu-signal", "552": "gpu-signal-complete", "462": "cpu-signal", "551": "gpu-immediate-signal"}
DXGKRNL = "Microsoft-Windows-DxgKrnl"
DXGI = "Microsoft-Windows-DXGI"
STILL_DRAWING = 0x887A000A


def pct(v, q):
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))] if v else None


def read_anchor(path):
    t = open(path, errors="replace").read()
    m = re.search(r"ANCHOR qpc=(\d+) freq=(\d+) filetime=(\d+)", t)
    if not m:
        raise SystemExit("C2PE_JOIN_FAIL anchor line missing in " + path)
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def dxgi_tasks(manifest):
    """(event id -> 'Present_Start' / 'Present_Stop') for the DXGI provider from the wevtutil manifests file."""
    if not manifest:
        return {}
    raw = open(manifest, "rb").read()
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode("utf-8", "replace")
    out = {}
    for prov in re.finditer(r'<provider name="([^"]+)".*?</provider>', text, re.S):
        if prov.group(1) != DXGI:
            continue
        body = prov.group(0)
        tasks = {m.group(2): m.group(1) for m in re.finditer(r'<task name="([^"]+)" value="(\d+)"', body)}
        for m in re.finditer(r'<event value="(\d+)" version="\d+" opcode="(\d+)"[^>]*task="(\d+)"', body):
            name = tasks.get(m.group(3), "")
            if name == "Present":
                out[m.group(1)] = {"1": "Present_Start", "2": "Present_Stop"}.get(m.group(2), "Present_Info")
    return out


def load_csv(path, to_qpc, dxgi_ids):
    """rows: (qpc, provider, id, pid, fields) for the events this tool reads, time-sorted."""
    want = {"184", "215", "173", "17", "386"} | set(SIGNAL_IDS)
    rows = []
    with open(path, errors="replace") as fh:
        r = csv.reader(fh, skipinitialspace=True)
        next(r, None)
        for row in r:
            if len(row) < 20:
                continue
            prov, eid = row[0].strip(), row[2].strip()
            if not ((prov == DXGKRNL and eid in want) or (prov == DXGI and eid in dxgi_ids)):
                continue
            try:
                t, pid = to_qpc(int(row[16])), int(row[9], 16)
            except ValueError:
                continue
            rows.append((t, prov, eid, pid, [x.strip() for x in row[19:]]))
    rows.sort(key=lambda x: x[0])
    return rows


def load_umd(path):
    pres, defer, replay, exe, pid = [], [], [], [], None
    with open(path, errors="replace") as fh:
        for l in fh:
            if not l.startswith(("measure-d3d12-present ", "measure-d3d12-c2-defer ", "measure-d3d12-c2-replay ",
                                 "measure-d3d12-execute ")):
                continue
            p = l.split()
            q = next((int(f[4:]) for f in p if f.startswith("qpc=")), None)
            if q is None:
                continue
            if p[0] == "measure-d3d12-present":
                try:
                    pres.append((q, int(p[10], 16)))
                except (IndexError, ValueError):
                    continue
                pid = pid or int(p[2][4:])
            elif p[0] == "measure-d3d12-execute":
                exe.append(q)
            elif p[0] == "measure-d3d12-c2-defer":
                defer.append(q)
            else:
                replay.append(q)
    return pid, pres, defer, replay, sorted(exe)


def join(umd, rows, hz, out=None):
    out = out or sys.stdout
    pid, pres, defer, replay = umd[:4]
    exe = umd[4] if len(umd) > 4 else []
    if not rows:
        print("C2PE_JOIN_FAIL no ETW rows", file=out)
        return 1
    t0, t1 = rows[0][0], rows[-1][0]
    secs = (t1 - t0) / hz
    w = lambda q: t0 <= q <= t1
    kpres = [(t, int(f[6], 16)) for t, pv, e, p, f in rows if pv == DXGKRNL and e == "184" and p == pid and len(f) > 6]
    hist = [(t, f[1]) for t, pv, e, p, f in rows if pv == DXGKRNL and e == "215" and p == pid and len(f) > 1]
    stops = [(t, f[1], p) for t, pv, e, p, f in rows if pv == DXGKRNL and e == "173" and len(f) > 1]
    vsync = [t for t, pv, e, p, f in rows if pv == DXGKRNL and e == "17"]
    flips = [t for t, pv, e, p, f in rows if pv == DXGKRNL and e == "386"]
    upres = [(q, k) for q, k in pres if w(q)]
    # UMD present -> kernel Present by the present id (field 6)
    # ids wrap: each UMD present takes the first kernel Present with its id at or after it (within 100 ms)
    kids = collections.defaultdict(list)
    for t, k in kpres:
        kids[k].append(t)
    matched = []
    for q, k in upres:
        ts = kids.get(k, [])
        j = bisect.bisect_left(ts, q)
        c = [ts[x] for x in (j - 1, j) if 0 <= x < len(ts)]
        best = min(c, key=lambda t: abs(t - q)) if c else None
        if best is not None and abs(best - q) <= hz // 200:
            matched.append((q, best))
    print(f"C2PE_JOIN window_s {secs:.3f} app_pid {pid} umd_presents {len(upres)} kernel_presents {len(kpres)} "
          f"matched {len(matched)} ({(100.0 * len(matched) / len(upres)) if upres else 0:.1f} %) "
          f"umd_to_kernel_us p50 {pct([(k - q) * 1e6 / hz for q, k in matched], 0.5) or 0:.1f} "
          f"p90 {pct([(k - q) * 1e6 / hz for q, k in matched], 0.9) or 0:.1f}", file=out)
    # history tokens of the app, consumed (173) or superseded
    # history tokens are pool pointers and recur: each token's consumption is its first 173 after its own 215
    stop_ts = collections.defaultdict(list)
    for t, tok, p in stops:
        stop_ts[tok].append((t, p))
    def consumed(t, tok):
        v = stop_ts.get(tok, [])
        j = bisect.bisect_left(v, (t, -1))
        return v[j] if j < len(v) else None
    hs = sorted(hist)
    cons = [consumed(t, tok) for t, tok in hs]
    # a token consumed only after a LATER token was consumed was not shown in its own frame
    dwm_pid = collections.Counter(c[1] for c in cons if c).most_common(1)
    edge = t1 - int(0.05 * hz)
    shown, superseded, pending = [], 0, 0
    for i, (t, tok) in enumerate(hs):
        s = cons[i]
        nxt = next((c[0] for c in cons[i + 1:] if c), None)
        if s and (nxt is None or s[0] <= nxt):
            f = flips[bisect.bisect_left(flips, s[0])] if bisect.bisect_left(flips, s[0]) < len(flips) else None
            a = f if f is not None else s[0]
            j = bisect.bisect_left(vsync, a)
            if j < len(vsync):
                shown.append(vsync[j])
        elif t > edge:
            pending += 1
        else:
            superseded += 1
    iv = [(b - a) * 1e3 / hz for a, b in zip(shown, shown[1:]) if b > a]
    print(f"C2PE_JOIN tokens {len(hs)} consumed_by_pid {dwm_pid[0][0] if dwm_pid else 'none'} displayed {len(shown)} "
          f"superseded {superseded} pending_at_end {pending} displayed_per_s {len(shown) / secs:.2f} "
          f"superseded_per_s {superseded / secs:.2f}", file=out)
    if iv:
        print(f"C2PE_JOIN displayed_interval_ms median {pct(iv, 0.5):.3f} p10 {pct(iv, 0.1):.3f} p90 {pct(iv, 0.9):.3f} "
              f"spread_p90_p10 {pct(iv, 0.9) - pct(iv, 0.1):.3f} vsync_edges {len(vsync)}", file=out)
    else:
        print("C2PE_JOIN displayed_interval_ms none", file=out)
    # DXGI
    nstart = sum(1 for t, pv, e, p, f in rows if pv == DXGI and p == pid and DXGI_KIND.get(e) == "Present_Start")
    nstop = [f for t, pv, e, p, f in rows if pv == DXGI and p == pid and DXGI_KIND.get(e) == "Present_Stop"]
    still = sum(1 for f in nstop if any(_hex(x) == STILL_DRAWING for x in f))
    dnw = sum(1 for t, pv, e, p, f in rows if pv == DXGI and p == pid and DXGI_KIND.get(e) == "Present_Start"
              and len(f) > 1 and (_hex(f[1]) or 0) & 0x8)
    if DXGI_KIND:
        ex_s = next((f[:4] for t, pv, e, p, f in rows if pv == DXGI and DXGI_KIND.get(e) == "Present_Start"), None)
        ex_e = next((f[:4] for t, pv, e, p, f in rows if pv == DXGI and DXGI_KIND.get(e) == "Present_Stop"), None)
        print(f"C2PE_JOIN dxgi present_start {nstart} ({nstart / secs:.2f}/s) present_stop {len(nstop)} "
              f"was_still_drawing {still} ({still / secs:.2f}/s) do_not_wait {dnw} raw_start {ex_s} raw_stop {ex_e}", file=out)
    else:
        print("C2PE_JOIN dxgi none (no DXGI Present events or no manifest)", file=out)
    # Execute -> Present: the last ExecuteCommandLists before each UMD present (the frame's submission)
    e2p = []
    for q, _ in upres:
        j = bisect.bisect_left(exe, q) - 1
        if j >= 0 and q - exe[j] < hz // 10:
            e2p.append((q - exe[j]) * 1e6 / hz)
    nexe = sum(1 for q in exe if t0 <= q <= t1)
    print(f"C2PE_JOIN execute executes {nexe} ({nexe / secs:.2f}/s) last_execute_to_present_us p50 {pct(e2p, 0.5) or 0:.1f} "
          f"p90 {pct(e2p, 0.9) or 0:.1f} (n {len(e2p)})", file=out)
    print(f"C2PE_JOIN rates umd_present_ddi_per_s {len(upres) / secs:.2f} kernel_present_per_s {len(kpres) / secs:.2f}",
          file=out)
    # C2 wake latency and the signalling source
    pairs = [(d, r) for d, r in zip(defer, replay) if r >= d and w(r)]
    sig = [(t, SIGNAL_IDS[e], p) for t, pv, e, p, f in rows if pv == DXGKRNL and e in SIGNAL_IDS]
    st_ = [t for t, _, _ in sig]
    src = collections.Counter()
    for d, r in pairs:
        j = bisect.bisect_right(st_, r) - 1
        if j >= 0 and st_[j] >= d:
            src[f"{sig[j][1]}:pid{sig[j][2]}"] += 1
        else:
            src["no-signal-in-wait"] += 1
    lat = [(r - d) * 1e6 / hz for d, r in pairs]
    if pairs:
        print(f"C2PE_JOIN c2_wake_us n {len(pairs)} p50 {pct(lat, 0.5):.1f} p90 {pct(lat, 0.9):.1f} "
              f"signal_source {dict(src.most_common(6))}", file=out)
    else:
        print(f"C2PE_JOIN c2_wake none (defers {len(defer)} replays {len(replay)} in window)", file=out)
    print("C2PE_JOIN_DONE", file=out)
    return 0


DXGI_KIND = {}


def _hex(x):
    try:
        return int(x, 16) if x.lower().startswith("0x") else int(x)
    except ValueError:
        return None


def arm_facts(path):
    """displayed_per_s and the displayed-interval spread (p90 - p10, ms) from one arm's C2PE_JOIN output."""
    t = open(path, errors="replace").read()
    d = re.search(r"displayed_per_s ([0-9.]+)", t)
    sp = re.search(r"spread_p90_p10 ([0-9.]+)", t)
    if not d or not sp or "C2PE_JOIN_DONE" not in t:
        raise ValueError(f"{path}: no complete C2PE_JOIN output")
    return float(d.group(1)), float(sp.group(1))


def margin(off1, off2, on1, on2, out=None):
    """Preregistered C2 default rule (C2P-PRESENT-RECONCILIATION.md): displayed fps on >= off x 0.98 and the displayed-
    interval spread on <= off + max(2 ms, 2 x |off1 - off2|). Arms pooled by mean."""
    out = out or sys.stdout
    try:
        f = [arm_facts(p) for p in (off1, off2, on1, on2)]
    except (OSError, ValueError) as e:
        print(f"C2PE_MARGIN INVALID ({e})", file=out)
        return 2
    (d_o1, s_o1), (d_o2, s_o2), (d_n1, s_n1), (d_n2, s_n2) = f
    d_off, d_on = (d_o1 + d_o2) / 2, (d_n1 + d_n2) / 2
    s_off, s_on = (s_o1 + s_o2) / 2, (s_n1 + s_n2) / 2
    fps_floor = d_off * 0.98
    spread_cap = s_off + max(2.0, 2 * abs(s_o1 - s_o2))
    ok_fps, ok_sp = d_on >= fps_floor, s_on <= spread_cap
    print(f"C2PE_MARGIN displayed_fps off {d_o1:.2f}/{d_o2:.2f} on {d_n1:.2f}/{d_n2:.2f} -> on {d_on:.2f} vs floor {fps_floor:.2f} "
          f"{'OK' if ok_fps else 'BELOW'} | spread_ms off {s_o1:.3f}/{s_o2:.3f} on {s_n1:.3f}/{s_n2:.3f} -> on {s_on:.3f} vs cap "
          f"{spread_cap:.3f} {'OK' if ok_sp else 'ABOVE'}", file=out)
    v = "PASS" if ok_fps and ok_sp else "FAIL"
    print(f"C2PE_MARGIN_VERDICT {v} (C2 may become the default only on PASS; FAIL = show it is the contract's behaviour)", file=out)
    return 0 if v == "PASS" else 1


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv and argv[0] == "margin":
        if len(argv) != 5:
            print("usage: agx_c2p_etw_join.py margin <off1-join.txt> <off2-join.txt> <on1-join.txt> <on2-join.txt>")
            return 2
        return margin(*argv[1:])
    ap = argparse.ArgumentParser()
    ap.add_argument("--umd", required=True)
    ap.add_argument("--csv", required=True)
    ap.add_argument("--manifest")
    ap.add_argument("--anchor")
    ap.add_argument("--freq", type=int, default=24000000)
    a = ap.parse_args(argv)
    DXGI_KIND.clear()
    DXGI_KIND.update(dxgi_tasks(a.manifest))
    freq = a.freq
    to_qpc = lambda t: t
    with open(a.csv, errors="replace") as fh:
        first = next((row for row in csv.reader(fh, skipinitialspace=True) if len(row) > 16 and row[0].strip() == DXGKRNL), None)
    if first is None:
        print("C2PE_JOIN_FAIL no DxgKrnl rows in the CSV")
        return 1
    if int(first[16]) > 10 ** 16:  # FILETIME
        if not a.anchor:
            print("C2PE_JOIN_FAIL FILETIME clock needs --anchor")
            return 1
        aq, freq, aft = read_anchor(a.anchor)
        to_qpc = lambda t, aq=aq, aft=aft, f=freq: aq + (t - aft) * f // 10 ** 7
    elif a.anchor:
        freq = read_anchor(a.anchor)[1]
    rows = load_csv(a.csv, to_qpc, set(DXGI_KIND))
    if int(first[16]) > 10 ** 16:
        d = sorted(int(f[5]) - t for t, pv, e, p, f in rows if pv == DXGKRNL and e == "17" and len(f) > 5 and f[5].isdigit())
        off = d[len(d) // 2] if d else 0
        print(f"C2PE_JOIN clock filetime->qpc vsync_correction_us {off * 1e6 / freq:.1f} (n {len(d)})")
        rows = [(t + off,) + r[1:] for r in rows for t in (r[0],)]
    return join(load_umd(a.umd), rows, freq)


if __name__ == "__main__":
    sys.exit(main())
