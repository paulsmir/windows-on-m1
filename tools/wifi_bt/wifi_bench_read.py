#!/usr/bin/env python3
"""Result readers for the Wi-Fi bench sheets L1 and T1 (WIFI-BENCH-L1-T1.md), so that the
morning data is judged by the sheet's own rules the same day.  Counts and rates only.

Inputs
  receipts snapshot : JSON {"Name": value, ...}  or the text of `reg query <key>`
                      (lines "    Name    REG_DWORD    0x1f").
  T1 client files   : one file per tput_client invocation (JSON lines).  A file with only an
                      echo line is the idle run; a file with a bulk line is a loaded run.
  T1 server file    : tput-server.jsonl from tput_server.py.
  L1 drops CSV      : drop_utc,connected_utc        (ISO-8601 or epoch seconds; empty = none)
  L1 boots CSV      : logon_utc,connected_utc
  L1 quality CSV    : utc,signal_pct,rx_mbps,tx_mbps,linkq_last,linkq_samples,linkq_indications
                      (netsh values next to the receipts read at the same minute)

  wifi_bench_read.py t1 --client run*.jsonl --server tput-server.jsonl [--phy-tx M --phy-rx M --rssi D]
                        [--before r0.json --after r1.json]
  wifi_bench_read.py l1 --before r0.json --after r1.json [--drops d.csv] [--boots b.csv] [--quality q.csv]

Prints a verdict table and, with --json, one JSON object.  Exit 0 = every judged item PASS,
1 = a FAIL, 2 = input error.
"""
import argparse
import csv
import datetime as dt
import json
import re
import statistics
import sys

PASS, FAIL, INFO, NA = "PASS", "FAIL", "INFO", "n/a"
GATE = ("ScbAuthoLost", "ScbFallback", "ScbRepairs")


# ---- inputs -------------------------------------------------------------------------------

def load_receipts(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    s = text.lstrip()
    if s.startswith("{"):
        return {k: int(v) if isinstance(v, (int, float, str)) and str(v).lstrip("-").isdigit() else v
                for k, v in json.loads(s).items()}
    out = {}
    for line in text.splitlines():
        m = re.match(r"\s+(\S+)\s+REG_(DWORD|QWORD)\s+(0x[0-9a-fA-F]+|\d+)\s*$", line)
        if m:
            out[m.group(1)] = int(m.group(3), 0)
    return out


def load_jsonl(path):
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
    for line in lines:
        line = line.strip()
        if line.startswith("{"):
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return rows


def parse_time(v):
    v = (v or "").strip()
    if not v:
        return None
    try:
        return float(v)
    except ValueError:
        return dt.datetime.fromisoformat(v.replace("Z", "+00:00")).timestamp()


def load_csv(path):
    with open(path, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def delta(before, after, name):
    if name not in before or name not in after:
        return None
    return after[name] - before[name]


# ---- T1 -----------------------------------------------------------------------------------

def read_t1(client_files, server_rows, phy_tx=None, phy_rx=None, rssi=None, before=None, after=None):
    items = []
    idle, loaded, bulk = [], [], {"up": [], "down": []}
    for path in client_files:
        rows = [r for r in load_jsonl(path) if r.get("side") == "client" and "mode" in r]
        b = [r for r in rows if r["mode"] in ("up", "down")]
        e = [r for r in rows if r["mode"] == "echo"]
        if b:
            for r in b:
                bulk[r["mode"]].append(r)
            loaded.extend(e)
        else:
            idle.extend(e)
    # throughput vs PHY rate
    for mode, phy in (("up", phy_tx), ("down", phy_rx)):
        rs = bulk[mode]
        if not rs:
            items.append((f"T1 {mode} median", NA, "no runs"))
            continue
        med = statistics.median(r.get("mbit_s", 0.0) for r in rs)
        if phy and rssi is not None and rssi >= -65:
            ratio = med / phy
            items.append((f"T1 {mode} median", PASS if ratio >= 0.5 else FAIL,
                          f"{med:.1f} Mbit/s = {ratio:.0%} of PHY {phy:g} (n={len(rs)})"))
        else:
            items.append((f"T1 {mode} median", INFO,
                          f"{med:.1f} Mbit/s (n={len(rs)}; no PHY rate or RSSI < -65 dBm: not judged)"))
    # stalls inside bulk runs
    zs = [r.get("zero_seconds", 0) for m in bulk.values() for r in m]
    errs = [r.get("error") for m in bulk.values() for r in m if r.get("error")]
    if zs:
        items.append(("T1 zero_seconds", PASS if max(zs) == 0 and not errs else FAIL,
                      f"max {max(zs)} per run; errors {errs or 'none'}"))
    # latency under load
    if idle and loaded:
        ip50 = statistics.median(r["rtt_ms_p50"] for r in idle if r.get("rtt_ms_p50", -1) >= 0)
        bad = []
        for r in loaded:
            if r.get("error") or r.get("rtt_ms_p50", -1) < 0:
                bad.append(f"error {r.get('error', 'no answers')}")
                continue
            if r["rtt_ms_p50"] > ip50 + 30:
                bad.append(f"p50 {r['rtt_ms_p50']:.0f} > idle {ip50:.0f} + 30")
            if r["rtt_ms_p95"] > 150:
                bad.append(f"p95 {r['rtt_ms_p95']:.0f} > 150")
            if r.get("loss_pct", 0) >= 1:
                bad.append(f"loss {r['loss_pct']}% >= 1")
        items.append(("T1 latency under load", PASS if not bad else FAIL,
                      f"idle p50 {ip50:.1f} ms; {len(loaded)} loaded runs; " + ("; ".join(bad) if bad else "all within limits")))
    else:
        items.append(("T1 latency under load", NA, "needs an idle echo run and loaded runs"))
    # client vs server bytes, matched in order per mode
    srv = {"up": [r for r in server_rows if r.get("mode") == "up"],
           "down": [r for r in server_rows if r.get("mode") == "down"]}
    worst, pairs = 0.0, 0
    for mode in ("up", "down"):
        for c, s in zip(bulk[mode], srv[mode]):
            if s.get("bytes"):
                worst = max(worst, abs(c.get("bytes", 0) - s["bytes"]) / s["bytes"])
                pairs += 1
    if pairs:
        items.append(("T1 client vs server bytes", PASS if worst <= 0.01 else FAIL,
                      f"worst {worst:.2%} over {pairs} pairs (down: server counts bytes handed to TCP)"))
    # receipts around the batch
    if before is not None and after is not None:
        items.extend(receipt_items(before, after, stall=True))
    return items


# ---- L1 -----------------------------------------------------------------------------------

def receipt_items(before, after, stall=False):
    items = []
    for g in GATE:
        if g in after:
            items.append((f"gate {g}", PASS if after[g] == 0 else FAIL, f"{after[g]}"))
    if "ScbAuthoClear" in after:
        items.append(("ScbAuthoClear", INFO, f"{after['ScbAuthoClear']} clear readings (information)"))
    if stall:
        d = delta(before, after, "StallEpisodes")
        if d is not None:
            items.append(("StallEpisodes +0", PASS if d == 0 else FAIL, f"+{d}"))
        if "LiveTxPosted" in after and "LiveTxStatus" in after:
            items.append(("TxPosted = TxStatus", PASS if after["LiveTxPosted"] == after["LiveTxStatus"] else FAIL,
                          f"{after['LiveTxPosted']} / {after['LiveTxStatus']}"))
    return items


def read_l1(before, after, drops=None, boots=None, quality=None, r1_residual_expected=False):
    items = receipt_items(before, after, stall=True)
    if drops is not None:
        n = len(drops)
        times = []
        missing = 0
        for r in drops:
            t0, t1 = parse_time(r.get("drop_utc")), parse_time(r.get("connected_utc"))
            if t0 is None:
                continue
            if t1 is None:
                missing += 1
            else:
                times.append(t1 - t0)
        ok = sum(1 for t in times if t <= 15)
        items.append(("L1-b reconnect <= 15 s", PASS if n and ok == n else FAIL,
                      f"{ok}/{n} within 15 s; max {max(times):.0f} s" if times else f"0/{n}"))
        expect = {"DropLinkRuns": n, "WlanDisassociations": n, "WlanConnectTasks": n, "WlanConnectOk": n,
                  "WlanConnectFail": 0, "ScbAuthSent": n}
        for name, want in expect.items():
            d = delta(before, after, name)
            if d is None:
                items.append((f"L1-b {name}", NA, "not in both snapshots"))
            elif name == "WlanConnectFail" and d > 0:
                items.append((f"L1-b {name}", FAIL, f"+{d}: extra failed connect after a drop (the W2 race) - report it"))
            else:
                items.append((f"L1-b {name}", PASS if d == want else FAIL, f"+{d} (expect +{want})"))
        if missing:
            items.append(("L1-b no reconnect", FAIL, f"{missing} drop(s) never reconnected"))
    if boots is not None:
        ts = [parse_time(r.get("connected_utc")) - parse_time(r.get("logon_utc"))
              for r in boots if parse_time(r.get("connected_utc")) is not None and parse_time(r.get("logon_utc")) is not None]
        items.append(("L1-c auto-connect <= 30 s", PASS if ts and len(ts) == len(boots) and max(ts) <= 30 else FAIL,
                      f"{len(ts)}/{len(boots)} connected; max {max(ts):.0f} s" if ts else f"0/{len(boots)}"))
    if quality is not None and quality:
        sig_bad, rate_bad = [], []
        sig_rows = rate_rows = 0
        for r in quality:
            ll = int(float(r.get("linkq_last") or 0))
            q, txm = ll & 0xff, ll >> 8
            # EXP2728: signal and rate are judged separately - the bench may have no
            # permission-free signal source (netsh needs Location), only Get-NetAdapter rates
            try:
                sig = float(r.get("signal_pct") or "")
                sig_rows += 1
                if ll and abs(sig - q) > 10:
                    sig_bad.append(f"{r.get('utc')}: signal {sig:.0f} vs q {q}")
            except ValueError:
                pass
            try:
                tx = float(r.get("tx_mbps") or "")
                rate_rows += 1
                if ll and txm and abs(tx - txm) > 1:
                    rate_bad.append(f"{r.get('utc')}: tx {tx:g} vs {txm}")
            except ValueError:
                pass
        first, last = quality[0], quality[-1]
        ind0, ind1 = int(float(first.get("linkq_indications") or 0)), int(float(last.get("linkq_indications") or 0))
        smp0, smp1 = int(float(first.get("linkq_samples") or 0)), int(float(last.get("linkq_samples") or 0))
        if ind1 == 0 and smp1 > smp0:
            if r1_residual_expected:
                items.append(("L1-d indications", INFO, "no LINK_STATE_CHANGE while samples rise: known residual R1 on "
                              "0.1.66.0 (fixed in 0.1.67.1); signal/rate comparison not judged"))
            else:
                items.append(("L1-d indications", FAIL, "no LINK_STATE_CHANGE while samples rise - R1 is fixed since "
                              "0.1.67.1, so this is a defect (use --r1-residual-expected only for 0.1.66.0)"))
        else:
            if sig_rows:
                items.append(("L1-d signal vs quality (+-10)", PASS if not sig_bad else FAIL,
                              f"{sig_rows} samples; " + ("; ".join(sig_bad[:3]) if sig_bad else "all within 10")))
            else:
                items.append(("L1-d signal vs quality (+-10)", NA, "no signal column (no permission-free source)"))
            if rate_rows:
                items.append(("L1-d tx rate vs indicated", PASS if not rate_bad else FAIL,
                              f"{rate_rows} samples; " + ("; ".join(rate_bad[:3]) if rate_bad else "all within 1 Mbit/s")))
            else:
                items.append(("L1-d tx rate vs indicated", NA, "no rate column"))
    return items


# ---- output -------------------------------------------------------------------------------

def report(items, as_json=False, out=sys.stdout):
    if as_json:
        out.write(json.dumps([{"item": i, "verdict": v, "detail": d} for i, v, d in items]) + "\n")
    else:
        w = max((len(i) for i, _, _ in items), default=10)
        for i, v, d in items:
            out.write(f"{i:<{w}}  {v:<4}  {d}\n")
    return 1 if any(v == FAIL for _, v, _ in items) else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    t = sp.add_parser("t1")
    t.add_argument("--client", nargs="+", required=True)
    t.add_argument("--server", required=True)
    t.add_argument("--phy-tx", type=float)
    t.add_argument("--phy-rx", type=float)
    t.add_argument("--rssi", type=float)
    t.add_argument("--before")
    t.add_argument("--after")
    t.add_argument("--json", action="store_true")
    l = sp.add_parser("l1")
    l.add_argument("--before", required=True)
    l.add_argument("--after", required=True)
    l.add_argument("--drops")
    l.add_argument("--boots")
    l.add_argument("--quality")
    l.add_argument("--r1-residual-expected", action="store_true", help="only for 0.1.66.0 (R1 not yet fixed)")
    l.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "t1":
            items = read_t1(a.client, load_jsonl(a.server), a.phy_tx, a.phy_rx, a.rssi,
                            load_receipts(a.before) if a.before else None, load_receipts(a.after) if a.after else None)
        else:
            items = read_l1(load_receipts(a.before), load_receipts(a.after),
                            load_csv(a.drops) if a.drops else None, load_csv(a.boots) if a.boots else None,
                            load_csv(a.quality) if a.quality else None, a.r1_residual_expected)
    except (OSError, ValueError, KeyError) as e:
        sys.stderr.write(f"input error: {e}\n")
        return 2
    return report(items, a.json)


if __name__ == "__main__":
    sys.exit(main())
