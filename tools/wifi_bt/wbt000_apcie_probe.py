#!/usr/bin/env python3
"""WBT000: wireless PCIe port facts at `Running proxy` (no guest, no radio).

Answers U-1, U-2, U-6, U-11 of docs/drivers/wifi-bt/DESIGN.md for one machine row of
config/wireless-machines.json:
  * ADT of the APCIE controller, its port bridge, the port DART, the wlan and
    bluetooth nodes: property names, lengths, SHA-256; values only for an allowlist of
    non-personal properties (MAC addresses and calibration blobs are never printed);
  * PORT_LINKSTS / PORT_STATUS before and after m1n1's existing P_PCIE_INIT;
  * config space of the root port and of the wireless functions on the device bus:
    vendor/device, class/revision, interrupt pin, capability IDs (MSI/MSI-X/PCIe/PM);
  * P_PCIE_SHUTDOWN at the end, root-port bus numbers restored first.

The only writes are the root port's bus-number register (needed to reach the device
bus through ECAM, restored afterwards) and m1n1's own pcie_init/pcie_shutdown.  No
function BAR is enabled, nothing touches the chip's backplane, the radio stays off.
Every MMIO read is guarded and checked against the m1n1 exception counter; the first
fault ends the probe (verdict FAULT) after pcie_shutdown.

The raw ADT goes only to --private-dir (outside the repository: it holds the
machine's MAC addresses and calibration).  The receipt (--output) is safe to commit.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MACHINES = ROOT / "config/wireless-machines.json"

# APCIE port registers (Asahi pcie-apple.c / m1n1 pcie.c, identical on all APCIE types
# that use the T81xx/T600x register set).
PORT_LINKSTS = 0x208
PORT_STATUS = 0x804
PORT_INTSTAT = 0x100
PORT_INTMSK = 0x104

# PCI config
CFG_ID, CFG_CLASS, CFG_BUSNO, CFG_CAP_PTR, CFG_INT = 0x00, 0x08, 0x18, 0x34, 0x3C
CAP_NAMES = {0x01: "PM", 0x05: "MSI", 0x10: "PCIe", 0x11: "MSI-X", 0x09: "VENDOR"}

# Properties whose values are not personal and settle a design question.
VALUE_ALLOWLIST = {
    "compatible", "reg", "interrupts", "interrupt-parent", "#ports", "maximum-link-speed",
    "target-link-speed", "expected-link-speed", "device_type", "name", "AAPL,phandle",
    "wifi-antenna-sku-info", "module-instance", "function-pwren", "function-perst",
    "function-dev_pwren", "function-wlan_pwren", "pcie-port", "pci-l1pm-control",
    "dart-options", "vm-size", "sids", "bus-range", "ranges", "clock-gates", "power-gates",
}
PERSONAL_HINTS = ("mac-address", "calibration", "local-mac", "bd-address", "serial")


class Fault(Exception):
    pass


def ecam_addr(ecam_base: int, bus: int, dev: int, fn: int, off: int) -> int:
    return ecam_base + (bus << 20) + (dev << 15) + (fn << 12) + off


def walk_caps(read_cfg, max_caps: int = 16) -> list[dict]:
    """Capability list from 0x34; bounded and loop-safe."""
    caps, seen = [], set()
    ptr = read_cfg(CFG_CAP_PTR) & 0xFC
    while ptr and ptr not in seen and len(caps) < max_caps and 0x40 <= ptr < 0x100:
        seen.add(ptr)
        hdr = read_cfg(ptr)
        cid = hdr & 0xFF
        caps.append({"offset": hex(ptr), "id": hex(cid), "name": CAP_NAMES.get(cid, "?")})
        ptr = (hdr >> 8) & 0xFC
    return caps


def function_facts(read_cfg) -> dict | None:
    ident = read_cfg(CFG_ID)
    if ident in (0xFFFFFFFF, 0):
        return None
    cls = read_cfg(CFG_CLASS)
    intr = read_cfg(CFG_INT)
    caps = walk_caps(read_cfg)
    return {
        "vendor": hex(ident & 0xFFFF), "device": hex(ident >> 16),
        "class": hex(cls >> 8), "revision": hex(cls & 0xFF),
        "interrupt_pin": (intr >> 8) & 0xFF,
        "capabilities": caps,
        "has_msi": any(c["name"] == "MSI" for c in caps),
        "has_msix": any(c["name"] == "MSI-X" for c in caps),
    }


def sanitize_property(name: str, value) -> dict:
    raw = value if isinstance(value, (bytes, bytearray)) else repr(value).encode()
    out = {"length": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}
    if name in VALUE_ALLOWLIST and not any(h in name for h in PERSONAL_HINTS):
        out["value"] = raw.hex() if isinstance(value, (bytes, bytearray)) else repr(value)
    return out


def verdict(row: dict, before: dict, after: dict, fns: dict, init_rc) -> str:
    if after.get("fault") or before.get("fault"):
        return "FAULT"
    if init_rc not in (0, None):
        return "PCIE_INIT_FAILED"
    if not after.get("link_up"):
        return "LINK_DOWN"
    wl = fns.get("wlan")
    bt = fns.get("bt")
    if not wl:
        return "NO_WLAN_FUNCTION"
    if not bt:
        return "WLAN_ONLY"
    return "BOTH_FUNCTIONS"


def run_probe(p, row: dict, adt_nodes: dict, expected: dict | None = None) -> dict:
    """p: read32/write32/pcie_init/pcie_shutdown/get_exc_count.  Pure orchestration so
    the sequence is testable offline with a fake proxy."""
    pc = row["pcie"]
    ecam = int(pc["ecam_base"], 16)
    port = int(pc["port_base"], 16)
    bus = int(pc["bus"])
    rp_dev = int(pc["port"])

    def guarded(addr):
        before = p.get_exc_count()
        v = p.read32(addr)
        if p.get_exc_count() != before:
            raise Fault(f"MMIO fault at {addr:#x}")
        return v

    def port_state():
        try:
            ls = guarded(port + PORT_LINKSTS)
            st = guarded(port + PORT_STATUS)
            return {"linksts": hex(ls), "status": hex(st), "link_up": bool(ls & 1),
                    "intstat": hex(guarded(port + PORT_INTSTAT))}
        except Fault as e:
            return {"fault": str(e)}

    receipt = {"adt": {k: {n: sanitize_property(n, v) for n, v in props.items()}
                       for k, props in adt_nodes.items()}}
    receipt["port_before"] = port_state()
    init_rc = None
    fns: dict = {}
    saved_busno = None
    try:
        init_rc = p.pcie_init()
        receipt["pcie_init_rc"] = init_rc
        receipt["port_after"] = port_state()
        rp = lambda off: guarded(ecam_addr(ecam, 0, rp_dev, 0, off))  # noqa: E731
        receipt["root_port"] = function_facts(rp)
        if receipt["port_after"].get("link_up") and receipt["root_port"]:
            saved_busno = rp(CFG_BUSNO)
            # primary 0, secondary = subordinate = device bus; latency byte kept
            p.write32(ecam_addr(ecam, 0, rp_dev, 0, CFG_BUSNO),
                      (saved_busno & 0xFF000000) | (bus << 16) | (bus << 8))
            for key, fn in (("wlan", int(pc["wlan_function"])), ("bt", int(pc["bt_function"]))):
                fns[key] = function_facts(lambda off, fn=fn: guarded(ecam_addr(ecam, bus, 0, fn, off)))
            receipt["functions"] = fns
    except Fault as e:
        receipt.setdefault("port_after", {})["fault"] = str(e)
    finally:
        if saved_busno is not None:
            p.write32(ecam_addr(ecam, 0, rp_dev, 0, CFG_BUSNO), saved_busno)
        receipt["pcie_shutdown_rc"] = p.pcie_shutdown()
    receipt["verdict"] = verdict(row, receipt["port_before"], receipt.get("port_after", {}),
                                 fns, init_rc)
    if expected is None:
        expected = _expected_devices(row)
    receipt["expected"] = {k: hex(v) for k, v in expected.items()} if expected else None
    if receipt["verdict"] == "BOTH_FUNCTIONS" and expected:
        got = {k: int(fns[k]["device"], 16) for k in ("wlan", "bt")}
        if got != expected:
            receipt["verdict"] = "UNEXPECTED_DEVICE"
    return receipt


def _expected_devices(row: dict) -> dict | None:
    """Wi-Fi/BT device IDs for the row's chip, from the C chip table (single source)."""
    common = ROOT / "drivers/wireless/common"
    try:
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / "q.c", Path(tmp) / "q"
            src.write_text('#include "bcm_chip.h"\n#include <stdio.h>\n#include <stdlib.h>\n'
                           'int main(int c,char**v){const bcm_chip_desc*d=bcm_chip_by_id('
                           '(uint16_t)strtoul(v[1],0,16));if(!d)return 1;'
                           'printf("%x %x\\n",d->wlan_pci_device,d->bt_pci_device);return 0;}\n')
            subprocess.run(["cc", "-std=c11", "-I", str(common), str(src),
                            str(common / "bcm_chips.c"), "-o", str(exe)], check=True,
                           capture_output=True)
            out = subprocess.run([str(exe), row["chip_id"]], capture_output=True, text=True,
                                 check=True).stdout.split()
        return {"wlan": int(out[0], 16), "bt": int(out[1], 16)}
    except (OSError, subprocess.CalledProcessError, IndexError, ValueError):
        return None


def adt_nodes_for(adt, row: dict) -> dict:
    pc, d, a = row["pcie"], row["dart"], row["adt"]
    paths = [pc["controller"], f"{pc['controller']}/pci-bridge{pc['port']}", d["node"],
             a["wlan"], a["bluetooth"]]
    storage = row.get("power", {}).get("storage_node")
    if storage:
        paths.append(storage)  # read-only: which power/clock gates the SSD shares
    out = {}
    for path in paths:
        try:
            node = adt[path]
        except Exception:  # absent node is itself a finding
            out[path] = {}
            continue
        out[path] = dict(node._properties)
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--confirm-experiment", required=True)
    ap.add_argument("--machine", required=True)
    ap.add_argument("--output", type=Path, required=True, help="receipt JSON (committable)")
    ap.add_argument("--proxyclient", type=Path, required=True,
                    help="m1n1 proxyclient matching the m1n1 running on the bench")
    ap.add_argument("--private-dir", type=Path, required=True,
                    help="raw ADT destination, outside the repository")
    a = ap.parse_args(argv)
    if not a.confirm_experiment.startswith("WBT"):
        ap.error("a WBT experiment id is required")
    priv = a.private_dir.resolve()
    if ROOT.resolve() in priv.parents and ".local" not in priv.parts:
        ap.error("--private-dir must be outside the tracked tree (e.g. .local/...)")
    if a.output.exists() or (priv / "adt.bin").exists():
        ap.error("refusing to overwrite existing evidence")
    row = json.loads(MACHINES.read_text())["machines"][a.machine]
    if not row.get("validated"):
        ap.error("machine row not validated")

    if not (a.proxyclient / "m1n1/proxy.py").is_file():
        ap.error(f"no m1n1 proxyclient at {a.proxyclient}")
    sys.path.insert(0, str(a.proxyclient.resolve()))
    from m1n1.proxy import UartInterface, M1N1Proxy, GUARD  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402

    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    u = ProxyUtils(p)
    blob = u.adt.build()
    priv.mkdir(parents=True, exist_ok=True)
    with (priv / "adt.bin").open("xb") as f:
        f.write(blob)
    p.set_exc_guard(GUARD.SKIP | GUARD.SILENT)
    try:
        receipt = run_probe(p, row, adt_nodes_for(u.adt, row))
    finally:
        p.set_exc_guard(GUARD.OFF)
    receipt.update(experiment=a.confirm_experiment, machine=a.machine,
                   adt_sha256=hashlib.sha256(blob).hexdigest())
    data = (json.dumps(receipt, indent=2, sort_keys=True) + "\n").encode()
    a.output.parent.mkdir(parents=True, exist_ok=True)
    with a.output.open("xb") as f:
        f.write(data)
    print(f"{receipt['verdict']} sha256={hashlib.sha256(data).hexdigest()} -> {a.output}")
    return 0 if receipt["verdict"] == "BOTH_FUNCTIONS" else 3


if __name__ == "__main__":
    sys.exit(main())
