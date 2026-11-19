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

Usage: xhci_obs_read.py <full.log> [--since-line N] [--json]
Prints the port states, the last heartbeats and one verdict line:
  VERDICT guest-alive        the guest's xHCI driver consumes events (network problem
                             outside the guest's USB path: cable, link, NIC driver, IP)
  VERDICT adapter-gone       a root port that had a device reports no connect
  VERDICT guest-xhci-stopped erdp quiet for >= 2 windows with the controller running
                             (the guest is hung or its USB stack stopped)
  VERDICT controller-halted  run=0 (the guest halted or reset its controller)
  VERDICT no-data            no observer lines (image without USB_XHCI_OBSERVE)
No address of any kind is printed or read; the lines carry register states and counts only.
"""
import argparse
import json
import re
import sys

PORT_RE = re.compile(r"usb-xhci: port(\d+) ccs=(\d) ped=(\d) pls=(\S+) speed=(\S+) portsc=0x([0-9a-fA-F]+)")
HB_RE = re.compile(r"usb-xhci: heartbeat erdp=\+(\d+) iman=\+(\d+) quiet=(\d+) run=(\d) usbsts=0x([0-9a-fA-F]+)")
ON_RE = re.compile(r"usb-xhci: observer on, (\d+) root ports")


def parse(lines):
    ports, seen_connected, beats, on = {}, set(), [], None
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
                          "usbsts": int(m.group(5), 16)})
    return on, ports, seen_connected, beats


def verdict(on, ports, seen_connected, beats):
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
        return "guest-xhci-stopped", "no guest ERDP write for %d heartbeat windows" % last["quiet"]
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
    on, ports, seen, beats = parse(lines)
    v, why = verdict(on, ports, seen, beats)
    if a.json:
        print(json.dumps({"verdict": v, "why": why, "root_ports": on, "ports": ports,
                          "heartbeats": beats[-6:]}, sort_keys=True))
        return 0
    for p in sorted(ports):
        s = ports[p]
        print("port%d ccs=%d ped=%d pls=%s speed=%s (line %d)" % (p, s["ccs"], s["ped"], s["pls"],
                                                                 s["speed"], s["line"]))
    for b in beats[-6:]:
        print("heartbeat line %d erdp=+%d iman=+%d quiet=%d run=%d" % (b["line"], b["erdp"], b["iman"],
                                                                      b["quiet"], b["run"]))
    print("VERDICT %s: %s" % (v, why))
    return 0


if __name__ == "__main__":
    sys.exit(main())
