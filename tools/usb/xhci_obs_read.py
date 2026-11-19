#!/usr/bin/env python3
"""Classify a quiet guest control channel from m1n1's USB_XHCI_OBSERVE console lines.

The bench reaches the guest only through a USB network adapter on the guest's xHCI
(usb-drd1).  When that channel goes quiet the host cannot tell a loose cable from a dead
guest.  An image built with USB_XHCI_OBSERVE=1 prints (m1n1 src/hv_usb_xhci_obs.c):

  usb-xhci: observer on, <n> root ports, sample <ms> ms, heartbeat <ms> ms (read-only)
  usb-xhci: port<N> ccs=<0|1> ped=<0|1> pls=<name> speed=<name> portsc=0x<hex>
  usb-xhci: heartbeat erdp=+<n> iman=+<n> quiet=<n> run=<0|1> usbsts=0x<hex>

erdp = guest writes of the event ring dequeue pointer in the last window (the guest's xHCI
driver consuming events); quiet = consecutive windows without one.

A quiet event ring alone does NOT mean a hung guest (m1n1 review C1, 2026-11-19): with only
the network cable out the adapter stays enumerated and may raise no events while the guest
is fine.  A hang is declared only when the hypervisor's own 10 s lines agree:
  HV: EXITS dt_ms=.. wfi=.. dabt=.. brk=.. icc=.. msr=.. smc=.. hvc=.. impdef=.. other=.. irq=.. fiq=..
      -> no guest-initiated exit (every counter but irq/fiq is 0) in a window, or
  HV: IRQSTAT dt_ms=.. other=.. v<id>=<n> ...   (top 8 lines per window)
      -> no delivery on the USB line v857 in the last two windows (listed as 0, or absent
         from a list shorter than 8 entries).

Usage: xhci_obs_read.py <full.log> [--since-line N] [--json]
Prints the port states, the last heartbeats, the event-rate baseline with a device
connected, and one verdict line:
  VERDICT guest-alive        the guest's xHCI driver consumes events (a quiet network is
                             outside the guest's USB path: cable, link, NIC driver, IP)
  VERDICT adapter-gone       a root port that had a device reports no connect
  VERDICT guest-xhci-quiet   no event consumed for >= 2 windows, the hypervisor still sees
                             the guest running: NOT a hang (cable out, idle adapter)
  VERDICT guest-hung         >= 2 quiet windows AND the hypervisor lines agree
  VERDICT controller-halted  run=0 (the guest halted or reset its controller)
  VERDICT no-data            no observer lines (image without USB_XHCI_OBSERVE)
No address of any kind is read or printed; the lines carry register states and counts only.
"""
import argparse
import json
import re
import statistics
import sys

PORT_RE = re.compile(r"usb-xhci: port(\d+) ccs=(\d) ped=(\d) pls=(\S+) speed=(\S+) portsc=0x([0-9a-fA-F]+)")
HB_RE = re.compile(r"usb-xhci: heartbeat erdp=\+(\d+) iman=\+(\d+) quiet=(\d+) run=(\d) usbsts=0x([0-9a-fA-F]+)")
ON_RE = re.compile(r"usb-xhci: observer on, (\d+) root ports")
EXITS_RE = re.compile(r"HV: EXITS dt_ms=(\d+)((?: \w+=\d+)+)")
IRQ_RE = re.compile(r"HV: IRQSTAT dt_ms=(\d+) other=(\d+)((?: v\d+=\d+)*)")
USB_VINTID = 857
IRQSTAT_TOP = 8           # m1n1 HV_IRQ_STAT_TOP
HOST_EXITS = ("irq", "fiq")  # exits the host causes; a hung guest still takes them


def parse(lines):
    ports, seen_connected, beats, on = {}, set(), [], None
    exits, irqs = [], []
    for n, line in enumerate(lines, 1):
        m = ON_RE.search(line)
        if m:
            on = int(m.group(1))
            continue
        m = PORT_RE.search(line)
        if m:
            p = int(m.group(1))
            st = {"line": n, "ccs": int(m.group(2)), "ped": int(m.group(3)), "pls": m.group(4),
                  "speed": m.group(5), "portsc": int(m.group(6), 16)}
            ports[p] = st
            if st["ccs"]:
                seen_connected.add(p)
            continue
        m = HB_RE.search(line)
        if m:
            beats.append({"line": n, "erdp": int(m.group(1)), "iman": int(m.group(2)),
                          "quiet": int(m.group(3)), "run": int(m.group(4)),
                          "usbsts": int(m.group(5), 16),
                          "connected": any(s["ccs"] for s in ports.values())})
            continue
        m = EXITS_RE.search(line)
        if m and int(m.group(1)) > 0:
            c = dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", m.group(2)))
            exits.append({"line": n, "guest": sum(v for k, v in c.items() if k not in HOST_EXITS)})
            continue
        m = IRQ_RE.search(line)
        if m and int(m.group(1)) > 0:
            v = dict((int(k), int(x)) for k, x in re.findall(r"v(\d+)=(\d+)", m.group(3)))
            if USB_VINTID in v:
                usb = v[USB_VINTID]
            elif len(v) < IRQSTAT_TOP:
                usb = 0
            else:
                usb = None  # not in a full top-8 list: unknown
            irqs.append({"line": n, "usb": usb})
    return on, ports, seen_connected, beats, exits, irqs


def hv_agrees_hung(beats, exits, irqs):
    """Hypervisor evidence for a hang over the quiet span (lines after the last ERDP-moving
    heartbeat): a window with no guest exit, or two IRQSTAT windows without v857."""
    start = 0
    for b in beats:
        if b["erdp"] > 0:
            start = b["line"]
    ex = [e for e in exits if e["line"] > start]
    ir = [i for i in irqs if i["line"] > start]
    if any(e["guest"] == 0 for e in ex):
        return True, "HV EXITS window without a guest-initiated exit"
    if len(ir) >= 2 and all(i["usb"] == 0 for i in ir[-2:]):
        return True, "HV IRQSTAT: no v%d delivery in the last two windows" % USB_VINTID
    if not ex and not ir:
        return False, "no HV EXITS/IRQSTAT lines in the quiet span (image without IRQ_STAT?)"
    return False, "HV lines show the guest running"


def baseline(beats):
    """ERDP writes per window with a device connected and the controller running (the idle
    rate X1 records; windows of a quiet span count as 0)."""
    vals = [b["erdp"] for b in beats if b["connected"] and b["run"]]
    if not vals:
        return None
    return {"windows": len(vals), "min": min(vals), "median": statistics.median(vals), "max": max(vals)}


def verdict(on, ports, seen_connected, beats, exits, irqs):
    if on is None and not beats and not ports:
        return "no-data", "no usb-xhci lines (image without USB_XHCI_OBSERVE?)"
    gone = sorted(p for p in seen_connected if not ports[p]["ccs"])
    if gone:
        return "adapter-gone", "port(s) %s had a device and now report no connect" % gone
    if not beats:
        return "no-data", "port lines only, no heartbeat yet"
    last = beats[-1]
    if not last["run"]:
        return "controller-halted", "USBCMD.RS=0 or USBSTS.HCH=1 at the last heartbeat"
    if last["quiet"] >= 2:
        hung, why = hv_agrees_hung(beats, exits, irqs)
        q = "no guest ERDP write for %d heartbeat windows; " % last["quiet"]
        return ("guest-hung", q + why) if hung else ("guest-xhci-quiet", q + why + " -> not a hang")
    if last["erdp"] > 0:
        return "guest-alive", "guest consumed %d events in the last window" % last["erdp"]
    return "guest-alive", "one quiet window only (quiet=%d); re-read after the next heartbeat" % last["quiet"]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log")
    ap.add_argument("--since-line", type=int, default=0)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    with open(a.log, "r", errors="replace") as f:
        lines = f.read().splitlines()[a.since_line:]
    on, ports, seen, beats, exits, irqs = parse(lines)
    v, why = verdict(on, ports, seen, beats, exits, irqs)
    base = baseline(beats)
    if a.json:
        print(json.dumps({"verdict": v, "why": why, "root_ports": on, "ports": ports,
                          "heartbeats": beats[-6:], "erdp_baseline": base,
                          "hv_exits_windows": len(exits), "hv_irqstat_windows": len(irqs)},
                         sort_keys=True))
        return 0
    for p in sorted(ports):
        s = ports[p]
        print("port%d ccs=%d ped=%d pls=%s speed=%s (line %d)" % (p, s["ccs"], s["ped"], s["pls"],
                                                                 s["speed"], s["line"]))
    for b in beats[-6:]:
        print("heartbeat line %d erdp=+%d iman=+%d quiet=%d run=%d" % (b["line"], b["erdp"], b["iman"],
                                                                      b["quiet"], b["run"]))
    if base:
        print("baseline erdp/window (device connected, controller running): min=%d median=%s max=%d over %d windows"
              % (base["min"], base["median"], base["max"], base["windows"]))
    print("VERDICT %s: %s" % (v, why))
    return 0


if __name__ == "__main__":
    sys.exit(main())
