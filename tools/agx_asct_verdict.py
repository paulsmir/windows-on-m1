#!/usr/bin/env python3
"""KIT-H1RWT trace verdict: the m1n1-asct GPU ASC trace of one warm-restart drill, read offline.

Input: the HV console log (full.log) of the boot. The trace image (m1n1 AGX_ASC_TRACE, hv_asc_trace.c) prints, when its
window ends, one line per event and a summary:
  ASCT ev <i> t_us=<us since the window opened> kind=<k> off=0x<off> val=0x<v> aux=0x<a>
  HV: ASCT summary state=<s> end=<runclear+200ms|window-2s|no-start-10s|host|none> events=<n> dropped=<d> ...
kind 1 = guest write (off, val), 2 = guest read of +0x44 CPU_CONTROL / +0x48 CPU_STATUS (val read), 3 = HV read-back of
+0x44 right after a guest +0x44 write (val = read-back, aux = the value written), 4 = OUTBOX pop (val payload, aux endpoint).

Readings, as registered in H1RW-WARM-RESTART-CAUSE.md (ab36a91ec) before the run, plus the INVALID outcome (architect):
  RUN set     the first +0x44 write with RUN (bit 4) set AFTER the first +0x44 write that clears RUN (the warm stop).
  INVALID     no record, the window never opened (end=no-start-10s), no RUN set inside the window, or fewer than 2
              CPU_STATUS (+0x48) reads after the RUN set: the trace cannot decide (NOT C1).
  write reached  the read-back event after the RUN set has bit 4 = 1.
  C2          write lost: that read-back has bit 4 = 0 (decided first: nothing else is meaningful then).
  C3          reset needed: some CPU_STATUS read after the RUN set has bit 1 (STOPPED) = 1.
  C1          wake missing: every CPU_STATUS read after the RUN set has bit 0 = 0 and bit 1 = 0, and no POP after the RUN
              set. Its second registered clause (bit 0 = 0 while quiesced with RUN still on) is reported separately:
              EVALUATED when a +0x48 read exists after the window opened and before the RUN clear, else NOT_SAMPLED.
  OTHER       none of the above (e.g. RUNNING seen, or a POP without RUNNING): reported with the counts, no cause named.
Warm-wake reading (KIT-H1WW, C1 fix package 3029, H1-WARM-WAKE-C1-FIX.md; architect TODO 2026-12-02):
  wake sent   after the RUN set, an INBOX0 (+0x8800) write of 0x0060000000000220 (IOP_PWR_STATE 0x220) followed by the
              INBOX1 (+0x8808) write of endpoint 0. With the wake sent, C2 and C3 are decided first as above; otherwise
              WAKE_POPPED (a POP after the wake) or WAKE_NO_POP_IN_WINDOW. The trace window ends 200 ms after the RUN
              clear, so a missing POP inside it is NOT a wake failure: the wake is judged by the KMD receipts
              (Wom1RtkitHelloSeen, completed mask, Wom1RtkitWarmCpuStatus) and the drill verdict. The fewer-than-2-samples
              INVALID rule applies only without a wake (the fixed driver reads CPU_STATUS once, then wakes).
Prints ASCT_VERDICT <outcome> and the facts it used. Exit 0 for C1/C2/C3/WAKE_*, 1 for OTHER, 2 for INVALID.
"""
import re
import sys

EV = re.compile(r"ASCT ev (\d+) t_us=(\d+) kind=(\d+) off=0x([0-9a-fA-F]+) val=0x([0-9a-fA-F]+) aux=0x([0-9a-fA-F]+)")
SUM = re.compile(r"HV: ASCT summary state=(\d+) end=(\S+) events=(\d+) dropped=(\d+)")
CPU_CONTROL, CPU_STATUS, RUN, RUNNING, STOPPED = 0x44, 0x48, 1 << 4, 1 << 0, 1 << 1
W, R, RB, POP = 1, 2, 3, 4
INBOX0, INBOX1, WAKE_MSG = 0x8800, 0x8808, 0x0060000000000220


def parse(text):
    """The LAST complete record in the log: its events (in order) and its summary."""
    events, records = [], []
    for line in text.splitlines():
        m = EV.search(line)
        if m:
            i = int(m.group(1))
            if i == 0:
                events = []
            events.append({"i": i, "t": int(m.group(2)), "kind": int(m.group(3)), "off": int(m.group(4), 16),
                           "val": int(m.group(5), 16), "aux": int(m.group(6), 16)})
            continue
        m = SUM.search(line)
        if m:
            records.append((events, {"state": int(m.group(1)), "end": m.group(2), "events": int(m.group(3)),
                                     "dropped": int(m.group(4))}))
            events = []
    return records[-1] if records else (None, None)


def verdict(events, summary):
    """Returns (outcome, facts dict)."""
    f = {}
    if summary is None:
        return "INVALID", {"why": "no ASCT record in the log"}
    f["end"], f["events"], f["dropped"] = summary["end"], summary["events"], summary["dropped"]
    if summary["end"] == "no-start-10s":
        f["why"] = "the window never opened (arm expired after 10 s)"
        return "INVALID", f
    clear = next((k for k, e in enumerate(events) if e["kind"] == W and e["off"] == CPU_CONTROL and not e["val"] & RUN), None)
    if clear is None:
        f["why"] = "no RUN-clearing CPU_CONTROL write (the warm stop) in the window"
        return "INVALID", f
    rset = next((k for k in range(clear + 1, len(events))
                 if events[k]["kind"] == W and events[k]["off"] == CPU_CONTROL and events[k]["val"] & RUN), None)
    if rset is None:
        f["why"] = "the window closed before the RUN set"
        return "INVALID", f
    after = events[rset + 1:]
    status = [e for e in after if e["kind"] == R and e["off"] == CPU_STATUS]
    pops = [e for e in after if e["kind"] == POP]
    rb = next((e for e in after if e["kind"] == RB), None)
    f.update({"run_clear_t_us": events[clear]["t"], "run_set_t_us": events[rset]["t"],
              "status_samples_after": len(status), "pops_after": len(pops),
              # hex (EXP3052: the decimal list [40] was misread as 0x40; the register read 0x28)
              "status_values": ",".join(f"0x{v:x}" for v in sorted({e["val"] for e in status})) or "none"})
    wk = next((k for k in range(len(after) - 1) if after[k]["kind"] == W and after[k]["off"] == INBOX0
               and after[k]["val"] == WAKE_MSG and after[k + 1]["kind"] == W and after[k + 1]["off"] == INBOX1
               and after[k + 1]["val"] == 0), None)
    f["wake"] = "NOT_SENT" if wk is None else f"SENT t_us={after[wk]['t']}"
    if wk is not None:
        f["pops_after_wake"] = sum(1 for e in after[wk + 2:] if e["kind"] == POP)
    if wk is None and len(status) < 2:
        f["why"] = f"{len(status)} CPU_STATUS sample(s) after the RUN set (< 2)"
        return "INVALID", f
    f["write_reached"] = None if rb is None else bool(rb["val"] & RUN)
    pre = [e for e in events[:clear] if e["kind"] == R and e["off"] == CPU_STATUS]
    f["c1_quiesced_clause"] = ("NOT_SAMPLED" if not pre else
                              "EVALUATED bit0=" + ",".join(str(e["val"] & RUNNING) for e in pre))
    if rb is not None and not rb["val"] & RUN:
        return "C2", f
    if any(e["val"] & STOPPED for e in status):
        return "C3", f
    if wk is not None:
        return ("WAKE_POPPED" if f["pops_after_wake"] else "WAKE_NO_POP_IN_WINDOW"), f
    if all(not e["val"] & (RUNNING | STOPPED) for e in status) and not pops:
        return "C1", f
    return "OTHER", f


def main(argv):
    if len(argv) != 1:
        print("usage: agx_asct_verdict.py <full.log>")
        return 2
    with open(argv[0], errors="ignore") as fh:
        events, summary = parse(fh.read())
    outcome, f = verdict(events or [], summary)
    print("ASCT_FACTS " + " ".join(f"{k}={v}" for k, v in f.items()))
    print(f"ASCT_VERDICT {outcome}")
    return {"C1": 0, "C2": 0, "C3": 0, "WAKE_POPPED": 0, "WAKE_NO_POP_IN_WINDOW": 0, "OTHER": 1}.get(outcome, 2)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
