#!/usr/bin/env python3
"""G1b: BAR types and sizes of the wireless functions at `Running proxy` (no guest).

Needs the m1n1 WIFI_PCIE_LINK image (G1): its P_PCIE_INIT trains the link.  Steps:
pcie_init -> root-port bus numbers to the device bus -> per function: COMMAND, raw
BARs (read), then standard BAR sizing with memory decode off (write 0xffffffff, read
back, restore the original value, verify) -> bus numbers restored -> pcie_shutdown.
The only writes are config-space BAR registers of the two endpoint functions (restored
and verified) and the root-port bus-number register (restored); the COMMAND register
is read, never written, and must show memory decode and bus mastering off, otherwise
the function is skipped.  No BAR is enabled, nothing is mapped, no DMA is possible.
Bases come from the live ADT (adt_raw.apcie_bases), the row is a cross-check.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import adt_raw  # noqa: E402
import wbt000_apcie_probe as w0  # noqa: E402

ROOT = HERE.parents[1]
MACHINES = ROOT / "config/wireless-machines.json"
CFG_COMMAND = 0x04
CMD_MEM, CMD_BUSMASTER = 1 << 1, 1 << 2
BAR0 = 0x10


def decode_bars(raw: list[int], sized: list[int]) -> list[dict]:
    """raw/sized: the six BAR dwords as read before and after writing all-ones."""
    out, i = [], 0
    while i < 6:
        lo, mask = raw[i], sized[i]
        if mask == 0:
            i += 1
            continue
        if lo & 1:  # I/O BAR
            size = (~(mask & ~0x3) + 1) & 0xFFFFFFFF
            out.append({"bar": i, "kind": "io", "base": hex(lo & ~0x3), "size": hex(size)})
            i += 1
            continue
        is64 = ((lo >> 1) & 3) == 2
        pref = bool(lo & 0x8)
        if is64 and i + 1 < 6:
            m = (sized[i + 1] << 32) | (mask & ~0xF)
            size = (~m + 1) & 0xFFFFFFFFFFFFFFFF
            base = (raw[i + 1] << 32) | (lo & ~0xF)
            out.append({"bar": i, "kind": "mem64", "prefetchable": pref, "base": hex(base),
                        "size": hex(size)})
            i += 2
        else:
            size = (~(mask & ~0xF) + 1) & 0xFFFFFFFF
            out.append({"bar": i, "kind": "mem32", "prefetchable": pref, "base": hex(lo & ~0xF),
                        "size": hex(size)})
            i += 1
    return out


def size_function(p, cfg_addr, guarded) -> dict:
    cmd = guarded(cfg_addr(CFG_COMMAND)) & 0xFFFF
    if cmd & (CMD_MEM | CMD_BUSMASTER):
        return {"skipped": f"COMMAND {cmd:#x} has decode or bus mastering on"}
    raw = [guarded(cfg_addr(BAR0 + 4 * i)) for i in range(6)]
    sized = []
    for i in range(6):
        a = cfg_addr(BAR0 + 4 * i)
        p.write32(a, 0xFFFFFFFF)
        sized.append(guarded(a))
        p.write32(a, raw[i])
    restored = [guarded(cfg_addr(BAR0 + 4 * i)) for i in range(6)]
    return {"command": hex(cmd), "raw": [hex(v) for v in raw], "sized": [hex(v) for v in sized],
            "restored_ok": restored == raw, "bars": decode_bars(raw, sized)}


def run(p, row: dict, nodes: dict) -> dict:
    pc = row["pcie"]
    live = adt_raw.apcie_bases(nodes, pc["controller"], int(pc["port"]))
    for k in ("ecam_base", "port_base"):
        if live[k] != int(pc[k], 16):
            return {"verdict": "GATE_REFUSED", "error": f"row {k} != live ADT"}
    ecam, port, bus, rp = live["ecam_base"], live["port_base"], int(pc["bus"]), int(pc["port"])

    def guarded(addr):
        before = p.get_exc_count()
        v = p.read32(addr)
        if p.get_exc_count() != before:
            raise w0.Fault(f"MMIO fault at {addr:#x}")
        return v

    r: dict = {}
    saved = None
    try:
        r["pcie_init_rc"] = p.pcie_init()
        ls = guarded(port + w0.PORT_LINKSTS)
        r["linksts"] = hex(ls)
        if not ls & 1:
            r["verdict"] = "LINK_DOWN"
            return r
        busno = w0.ecam_addr(ecam, 0, rp, 0, w0.CFG_BUSNO)
        saved = guarded(busno)
        p.write32(busno, (saved & 0xFF000000) | (bus << 16) | (bus << 8))
        fns = {}
        for key, fn in (("wlan", int(pc["wlan_function"])), ("bt", int(pc["bt_function"]))):
            cfg = lambda off, fn=fn: w0.ecam_addr(ecam, bus, 0, fn, off)  # noqa: E731
            ident = guarded(cfg(0))
            fns[key] = {"id": hex(ident), **size_function(p, cfg, guarded)}
        r["functions"] = fns
        ok = all(f.get("restored_ok") for f in fns.values())
        r["verdict"] = "BARS_SIZED" if ok else "BAR_RESTORE_MISMATCH"
    except w0.Fault as e:
        r["verdict"] = "FAULT"
        r["error"] = str(e)
    finally:
        if saved is not None:
            p.write32(w0.ecam_addr(ecam, 0, rp, 0, w0.CFG_BUSNO), saved)
        r["pcie_shutdown_rc"] = p.pcie_shutdown()
    return r


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--confirm-experiment", required=True)
    ap.add_argument("--machine", required=True)
    ap.add_argument("--proxyclient", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    a = ap.parse_args(argv)
    if not a.confirm_experiment.startswith("WBT"):
        ap.error("a WBT experiment id is required")
    if a.output.exists():
        ap.error("refusing to overwrite existing evidence")
    row = json.loads(MACHINES.read_text())["machines"][a.machine]
    sys.path.insert(0, str(a.proxyclient.resolve()))
    from m1n1.proxy import UartInterface, M1N1Proxy, GUARD  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402
    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    u = ProxyUtils(p)
    nodes = adt_raw.parse(u.adt.build())
    p.set_exc_guard(GUARD.SKIP | GUARD.SILENT)
    try:
        r = run(p, row, nodes)
    finally:
        p.set_exc_guard(GUARD.OFF)
    r.update(experiment=a.confirm_experiment, machine=a.machine)
    data = (json.dumps(r, indent=2, sort_keys=True) + "\n").encode()
    a.output.parent.mkdir(parents=True, exist_ok=True)
    with a.output.open("xb") as f:
        f.write(data)
    print(f"{r['verdict']} sha256={hashlib.sha256(data).hexdigest()} -> {a.output}", flush=True)
    return 0 if r["verdict"] == "BARS_SIZED" else 3


if __name__ == "__main__":
    sys.exit(main())
