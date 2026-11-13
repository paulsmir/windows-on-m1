#!/usr/bin/env python3
"""WBT000b: wireless module power rail via one SMC GPIO write, then the WBT000 probe.

Proxy-only, no guest, no radio.  Follows WBT000 = LINK_DOWN (EXP2398).

Fail-closed gate (before any write; mismatch -> verdict GATE_REFUSED, no SMC access):
  * the live ADT /amfm function-reg_on must be exactly the machine row's
    pcie.pwren.adt_function_value: provider smc-pmu, op "pKW4", args [key, base];
  * the key must be the row's smc_key, match ^gP[0-9a-f]{2}$ (PMU GPIO namespace), and
    be referenced by no other ADT function (so the pin has exactly one consumer);
  * the value written is base | 1 and must equal the row's on_value;
  * the row's PERST pin must equal the live ADT pci-bridge function-perst.
Phase "read" stops after read-only facts (AP GPIO register of the PERST# pin, port
status, SMC key info is NOT read in this phase: no SMC access at all).
Phase "power": SMC start, get_key_info(key) must report 4 bytes, ONE write32(key,
on_value), SMC stop, 100 ms (PCIe CEM Tpvperl, as Asahi pcie-apple), then the WBT000
sequence (pcie_init, root port + fn0/fn1 config, restore, pcie_shutdown).
The rail is left on; the mandatory full proxy reboot afterwards is the restore.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import adt_raw  # noqa: E402
import wbt000_apcie_probe as w0  # noqa: E402

ROOT = HERE.parents[1]
MACHINES = ROOT / "config/wireless-machines.json"
GPIO_DATA, GPIO_MODE_SHIFT, GPIO_MODE_MASK = 0x1, 1, 0x7
SMC_EP = 0x20


class GateRefused(Exception):
    pass


def gate(row: dict, nodes: dict) -> dict:
    pw = row["pcie"]["pwren"]
    fv = pw["adt_function_value"]
    key = pw["smc_key"]
    if not re.fullmatch(r"gP[0-9a-f]{2}", key):
        raise GateRefused(f"key {key!r} outside the PMU GPIO namespace")
    path, prop = pw["adt_function"].split(" ")
    f = adt_raw.function(nodes, path, prop)
    want_args = [int(fv["key"], 16), int(fv["base"], 16)]
    if f is None:
        raise GateRefused(f"{pw['adt_function']} absent in the live ADT")
    if f["provider"] != fv["provider"] or f["op"] != fv["op"] or f["args"] != want_args:
        raise GateRefused(f"live {pw['adt_function']} = {f} differs from the row")
    if adt_raw.key_u32(key) != want_args[0]:
        raise GateRefused("row smc_key and ADT key differ")
    refs = adt_raw.references(nodes, want_args[0])
    if refs != [(path, prop)]:
        raise GateRefused(f"key {key} has other consumers: {refs}")
    value = want_args[1] | 1
    if value != int(pw["on_value"], 16):
        raise GateRefused("on_value is not ADT base | 1")
    pe = row["pcie"]["perst"]
    ppath, pprop = pe["adt_function"].split(" ")
    pf = adt_raw.function(nodes, ppath, pprop)
    if not pf or pf["provider"] != pe["gpio_node"] or pf["args"][:1] != [pe["pin"]]:
        raise GateRefused(f"live PERST function {pf} differs from the row")
    return {"key": key, "value": value, "consumer": f"{path} {prop}", "perst": pf}


def read_facts(p, row, nodes) -> dict:
    pe = row["pcie"]["perst"]
    port = int(row["pcie"]["port_base"], 16)
    addr = adt_raw.reg0_absolute(nodes, pe["gpio_node"]) + 4 * pe["pin"]
    out = {}
    for name, a in (("perst_gpio_reg", addr), ("port_linksts", port + w0.PORT_LINKSTS),
                    ("port_status", port + w0.PORT_STATUS)):
        before = p.get_exc_count()
        v = p.read32(a)
        out[name] = {"addr": hex(a), "value": hex(v), "fault": p.get_exc_count() != before}
    g = int(out["perst_gpio_reg"]["value"], 16)
    mode = (g >> GPIO_MODE_SHIFT) & GPIO_MODE_MASK
    level = g & GPIO_DATA
    out["perst_pin"] = {"mode": mode, "output": mode == 1, "level": level,
                        "asserted": (mode == 1 and level == 0) if pe["active_low"] else None}
    return out


def run(p, smc_factory, row, nodes, phase, sleep=time.sleep, expected=None):
    receipt = {"phase": phase}
    try:
        receipt["gate"] = gate(row, nodes)
    except GateRefused as e:
        receipt["verdict"] = "GATE_REFUSED"
        receipt["gate_error"] = str(e)
        return receipt
    receipt["pre"] = read_facts(p, row, nodes)
    if phase == "read":
        receipt["verdict"] = "READ_ONLY_DONE"
        return receipt
    g = receipt["gate"]
    smc = smc_factory()
    try:
        length = smc.key_length(g["key"])
        if length != 4:
            receipt["verdict"] = "GATE_REFUSED"
            receipt["gate_error"] = f"SMC key {g['key']} length {length}, expected 4"
            return receipt
        smc.write32(g["key"], g["value"])
        receipt["smc_write"] = {"key": g["key"], "value": hex(g["value"])}
    finally:
        smc.stop()
    sleep(0.1)
    probe = w0.run_probe(p, row, {}, expected=expected)
    receipt.update(probe=probe, verdict=probe["verdict"])
    return receipt


class _ProxySMC:
    """m1n1 proxyclient SMCClient, as in m1n1 experiments/pcie_enable_devices.py."""

    def __init__(self, u):
        from m1n1.fw.smc import SMCClient
        self.c = SMCClient(u, u.adt["arm-io/smc"].get_reg(0)[0], None)
        self.c.start()
        self.c.start_ep(SMC_EP)

    def key_length(self, key):
        return self.c.smcep.get_key_info(key)[0]

    def write32(self, key, value):
        self.c.smcep.write32(key, value)

    def stop(self):
        self.c.stop()


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--confirm-experiment", required=True)
    ap.add_argument("--machine", required=True)
    ap.add_argument("--phase", choices=("read", "power"), required=True)
    ap.add_argument("--proxyclient", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    ap.add_argument("--private-dir", type=Path, required=True)
    a = ap.parse_args(argv)
    if not a.confirm_experiment.startswith("WBT"):
        ap.error("a WBT experiment id is required")
    if a.output.exists():
        ap.error("refusing to overwrite existing evidence")
    if not (a.proxyclient / "m1n1/proxy.py").is_file():
        ap.error(f"no m1n1 proxyclient at {a.proxyclient}")
    row = json.loads(MACHINES.read_text())["machines"][a.machine]
    sys.path.insert(0, str(a.proxyclient.resolve()))
    from m1n1.proxy import UartInterface, M1N1Proxy, GUARD  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402

    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    u = ProxyUtils(p)
    blob = u.adt.build()
    priv = a.private_dir.resolve()
    priv.mkdir(parents=True, exist_ok=True)
    (priv / f"adt-{a.confirm_experiment}.bin").write_bytes(blob)
    nodes = adt_raw.parse(blob)
    p.set_exc_guard(GUARD.SKIP | GUARD.SILENT)
    try:
        receipt = run(p, lambda: _ProxySMC(u), row, nodes, a.phase)
    finally:
        p.set_exc_guard(GUARD.OFF)
    receipt.update(experiment=a.confirm_experiment, machine=a.machine,
                   adt_sha256=hashlib.sha256(blob).hexdigest())
    data = (json.dumps(receipt, indent=2, sort_keys=True) + "\n").encode()
    a.output.parent.mkdir(parents=True, exist_ok=True)
    with a.output.open("xb") as f:
        f.write(data)
    print(f"{receipt['verdict']} sha256={hashlib.sha256(data).hexdigest()} -> {a.output}")
    return 0 if receipt["verdict"] in ("BOTH_FUNCTIONS", "READ_ONLY_DONE") else 3


if __name__ == "__main__":
    sys.exit(main())
