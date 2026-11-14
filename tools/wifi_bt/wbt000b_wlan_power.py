#!/usr/bin/env python3
"""WBT000b v2: wireless power rail, one state-changing action per invocation.

v1 (EXP2410) reset the SoC somewhere between the ADT gate and the end, with no record
of the step.  v2 changes:
  * one mode = at most one state-changing action, then the tool exits and reports;
  * every step prints "STEP <name> BEGIN"/"END" (flushed) and rewrites the receipt on
    disk (fsync) before and after the step, so after a reset the receipt names the
    step that was running;
  * a read-only pre-state dump in every mode;
  * the SMC session is never stopped: SMCClient.stop() sends SetAPPower(0x10) and
    SetIOPPower(0x10) (quiesce the SMC IOP), which Linux macsmc does only at system
    shutdown; the mandatory full proxy reboot ends the session instead.

WBT000d (v5): every pre/post_state also dumps the port PHY lane registers, PORT_REFCLK,
PORT_APPCLK, PORT_LTSSMCTL, PORT_LINKCMDSTS and the controller PHY control (read-only),
and mode
  refclk         the port refclk enable of Asahi apple_pcie_setup_refclk
                 (pcie-apple.c:514-539) on the port PHY + PORT_REFCLK_EN, which m1n1
                 pcie_init does only for T602X (pcie.c:566-588); refuses unless the dump
                 shows it is off; stops at the first missing ACK
WBT000c (v3) adds, after smc-write in the same boot (the rail is lost on reboot):
  pcie-up        m1n1 pcie_init only (refclk, APPCLK, port PERST register), NO shutdown
  perst-release  ONE AP GPIO write: PERST# pin DATA bit 0 -> 1, then 100 ms
  link           ONE port write PORT_LTSSMCTL = START, poll link up <= link_up_timeout,
                 then (if up) root-port bus numbers -> device bus, fn0/fn1 config reads,
                 bus numbers restored; no pcie_shutdown
Order and timings: Asahi pcie-apple.c:604-634 (pwren, refclk, 100 ms, PERST release,
100 ms), :734 (LTSSM start), :36 (500 ms).  Each mode's pre_state proves the state the
previous invocation left (rail: LINKSTS bit 3 clear, EXP2414; pcie_init: PORT_STATUS
RUN; pin level) and the mode refuses to act if it is not the expected one.

v2 modes, run in this order in one proxy slot, each only if the previous one returned and
the proxy still answers:
  read        no write: PERST# pin (AP GPIO), PORT_LINKSTS/STATUS, root-port ID
  smc-attach  SMC ASC start + endpoint 0x20 start + get_key_info(key); no write
  smc-write   smc-attach, then ONE write32(key, base|1); no pcie_init
  pcie        no SMC: m1n1 pcie_init + WBT000 config reads + restore + pcie_shutdown
              (in the same boot as smc-write, the rail is still on)
The ADT gate (live /amfm function-reg_on == machine row, single consumer, gP namespace,
PERST function) runs in every mode before any proxy write or SMC access.
Capture the m1n1 TTY (the bench's usbmodem...43 endpoint) for the whole slot.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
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
MODES = ("read", "smc-attach", "smc-write", "pcie", "pcie-up", "refclk", "perst-release", "link")
TOOL_VERSION = 5
# Asahi pcie-apple.c:54-62, :106-113 (identical in Mu AppleSiliconPciPlatformDxe.h)
PHY_LANE_CFG, PHY_LANE_CTL = 0x0, 0x4
LANE_REFCLK0REQ, LANE_REFCLK1REQ, LANE_REFCLK0ACK, LANE_REFCLK1ACK = 1 << 0, 1 << 1, 1 << 2, 1 << 3
LANE_REFCLKEN, LANE_REFCLKCGEN, LANE_CTL_CFGACC = (1 << 9) | (1 << 10), (3 << 30), 1 << 15
PORT_APPCLK, PORT_REFCLK, PORT_LINKCMDSTS = 0x800, 0x810, 0x210
CLK_EN, CLK_CGDIS = 1 << 0, 1 << 8
PORT_LTSSMCTL, PORT_LTSSMCTL_START = 0x80, 0x1   # Asahi pcie-apple.c:64-65
PORT_STATUS_RUN = 0x1                            # m1n1 pcie.c APCIE_PORT_STATUS_RUN


class GateRefused(Exception):
    pass


class Recorder:
    """Receipt that is on disk before and after every step."""

    def __init__(self, path: Path | None, out=sys.stdout):
        self.path, self.out = path, out
        self.receipt: dict = {"tool_version": TOOL_VERSION, "steps": []}
        if path is not None:
            fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
            os.close(fd)
        self._flush()

    def _flush(self):
        if self.path is None:
            return
        data = (json.dumps(self.receipt, indent=2, sort_keys=True) + "\n").encode()
        with open(self.path, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())

    def say(self, line: str):
        print(f"{time.strftime('%H:%M:%S')} {line}", file=self.out, flush=True)

    def begin(self, name: str):
        self.receipt["steps"].append({"step": name, "state": "begun", "t": time.time()})
        self.receipt["last_step"] = name
        self._flush()
        self.say(f"STEP {name} BEGIN")

    def end(self, name: str, result=None):
        st = self.receipt["steps"][-1]
        assert st["step"] == name
        st.update(state="done", result=result, t_end=time.time())
        self._flush()
        self.say(f"STEP {name} END {json.dumps(result, sort_keys=True)[:160]}")

    def set(self, **kw):
        self.receipt.update(kw)
        self._flush()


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
    pc = row["pcie"]
    try:
        live = adt_raw.apcie_bases(nodes, pc["controller"], int(pc["port"]))
    except (KeyError, ValueError) as e:
        raise GateRefused(f"APCIE bases not derivable from the live ADT: {e}")
    for k in ("ecam_base", "rc_base", "port_base"):
        if live[k] != int(pc[k], 16):
            raise GateRefused(f"row {k} {pc[k]} != live ADT {live[k]:#x}")
    return {"key": key, "value": value, "consumer": f"{path} {prop}", "perst": pf,
            "apcie": {k: (hex(v) if isinstance(v, int) else v) for k, v in live.items()}}


def read_facts(p, row, nodes) -> dict:
    pe = row["pcie"]["perst"]
    pc = row["pcie"]
    port = int(pc["port_base"], 16)
    ecam = int(pc["ecam_base"], 16)
    gbase = adt_raw.reg0_absolute(nodes, pe["gpio_node"])
    live = adt_raw.apcie_bases(nodes, pc["controller"], int(pc["port"]))
    port, phy, cphy = live["port_base"], live["port_phy_base"], live["phy_base"]
    regs = (("perst_gpio_reg", gbase + 4 * pe["pin"]),
            ("port_phy_lane_cfg", phy + PHY_LANE_CFG), ("port_phy_lane_ctl", phy + PHY_LANE_CTL),
            ("port_refclk", port + PORT_REFCLK), ("port_appclk", port + PORT_APPCLK),
            ("port_ltssmctl", port + PORT_LTSSMCTL), ("port_linkcmdsts", port + PORT_LINKCMDSTS),
            ("ctrl_phy_ctrl", cphy),
            ("clkreq_gpio_reg", gbase + 4 * pc["clkreq"]["pin"]),
            ("port_linksts", port + w0.PORT_LINKSTS), ("port_status", port + w0.PORT_STATUS),
            ("port_intstat", port + w0.PORT_INTSTAT),
            ("root_port_id", w0.ecam_addr(ecam, 0, int(pc["port"]), 0, w0.CFG_ID)))
    out = {}
    for name, a in regs:
        before = p.get_exc_count()
        v = p.read32(a)
        out[name] = {"addr": hex(a), "value": hex(v), "fault": p.get_exc_count() != before}
    g = int(out["perst_gpio_reg"]["value"], 16)
    mode = (g >> GPIO_MODE_SHIFT) & GPIO_MODE_MASK
    level = g & GPIO_DATA
    out["perst_pin"] = {"mode": mode, "output": mode == 1, "level": level,
                        "asserted": (mode == 1 and level == 0) if pe["active_low"] else None}
    c = int(out["clkreq_gpio_reg"]["value"], 16)
    out["clkreq_pin"] = {"mode": (c >> GPIO_MODE_SHIFT) & GPIO_MODE_MASK, "periph": (c >> 5) & 3,
                         "level": c & GPIO_DATA}
    ls = int(out["port_linksts"]["value"], 16)
    out["rail_on_hint"] = not (ls & 0x8)          # EXP2414: 0x20c -> 0x204 after gP0d
    out["pcie_init_done"] = bool(int(out["port_status"]["value"], 16) & PORT_STATUS_RUN)
    out["link_up"] = bool(ls & 0x1)
    lc = int(out["port_phy_lane_cfg"]["value"], 16)
    rf = int(out["port_refclk"]["value"], 16)
    ap = int(out["port_appclk"]["value"], 16)
    out["refclk"] = {"req0": bool(lc & LANE_REFCLK0REQ), "ack0": bool(lc & LANE_REFCLK0ACK),
                     "req1": bool(lc & LANE_REFCLK1REQ), "ack1": bool(lc & LANE_REFCLK1ACK),
                     "lane_en": (lc & LANE_REFCLKEN) == LANE_REFCLKEN,
                     "port_en": bool(rf & CLK_EN), "port_cgdis": bool(rf & CLK_CGDIS),
                     "appclk_en": bool(ap & CLK_EN), "appclk_cgdis": bool(ap & CLK_CGDIS)}
    out["refclk_on"] = out["refclk"]["lane_en"] and out["refclk"]["port_en"]
    return out


def run(p, smc_factory, row, nodes, mode, rec: Recorder, sleep=time.sleep, expected=None):
    if mode not in MODES:
        raise ValueError(mode)
    rec.set(mode=mode)
    rec.begin("gate")
    try:
        g = gate(row, nodes)
    except GateRefused as e:
        rec.end("gate", {"refused": str(e)})
        rec.set(verdict="GATE_REFUSED")
        return rec.receipt
    rec.end("gate", g)

    rec.begin("pre_state")
    rec.end("pre_state", read_facts(p, row, nodes))
    if mode == "read":
        rec.set(verdict="READ_ONLY_DONE")
        return rec.receipt

    pre = rec.receipt["steps"][-1]["result"]
    if mode == "pcie-up":
        if pre["pcie_init_done"]:
            rec.set(verdict="REFUSED_STATE", state_error="pcie_init already done in this boot")
            return rec.receipt
        rec.begin("pcie_init")
        rc = p.pcie_init()
        rec.end("pcie_init", {"rc": rc})
        rec.begin("post_state")
        post = read_facts(p, row, nodes)
        rec.end("post_state", post)
        rec.set(verdict="PCIE_UP_DONE" if rc == 0 and post["pcie_init_done"] else "PCIE_INIT_FAILED")
        return rec.receipt
    if mode == "refclk":
        if not (pre["pcie_init_done"] and pre["perst_pin"]["asserted"]) or pre["refclk_on"]:
            rec.set(verdict="REFUSED_STATE",
                    state_error="needs pcie_init done, PERST# asserted and port refclk off")
            return rec.receipt
        return _refclk(p, row, nodes, rec, sleep)
    if mode == "perst-release":
        if not (pre["rail_on_hint"] and pre["pcie_init_done"] and pre["perst_pin"]["asserted"]):
            rec.set(verdict="REFUSED_STATE",
                    state_error="needs rail on, pcie_init done and PERST# asserted")
            return rec.receipt
        addr = int(pre["perst_gpio_reg"]["addr"], 16)
        old = int(pre["perst_gpio_reg"]["value"], 16)
        rec.begin("perst_release")
        p.write32(addr, old | GPIO_DATA)
        rec.end("perst_release", {"addr": hex(addr), "old": hex(old), "new": hex(old | GPIO_DATA)})
        rec.begin("settle_100ms")
        sleep(0.1)
        rec.end("settle_100ms")
        rec.begin("post_state")
        post = read_facts(p, row, nodes)
        rec.end("post_state", post)
        rec.set(verdict="PERST_RELEASED" if not post["perst_pin"]["asserted"] else "PERST_STILL_ASSERTED")
        return rec.receipt
    if mode == "link":
        if not (pre["pcie_init_done"] and pre["perst_pin"]["asserted"] is False):
            rec.set(verdict="REFUSED_STATE", state_error="needs pcie_init done and PERST# released")
            return rec.receipt
        return _link(p, row, nodes, rec, sleep, expected)
    if mode == "pcie":
        rec.begin("pcie_probe")
        probe = w0.run_probe(p, row, {}, expected=expected)
        rec.end("pcie_probe", {"verdict": probe["verdict"]})
        rec.set(probe=probe, verdict=probe["verdict"])
        return rec.receipt

    rec.begin("smc_attach")
    smc = smc_factory()
    rec.end("smc_attach")
    rec.begin("smc_key_info")
    length = smc.key_length(g["key"])
    rec.end("smc_key_info", {"key": g["key"], "length": length})
    if length != 4:
        rec.set(verdict="GATE_REFUSED", gate_error=f"SMC key length {length}, expected 4")
        return rec.receipt
    if mode == "smc-attach":
        rec.set(verdict="SMC_ATTACH_DONE", smc_session="left open; full proxy reboot ends it")
        return rec.receipt

    rec.begin("smc_write")
    smc.write32(g["key"], g["value"])
    rec.end("smc_write", {"key": g["key"], "value": hex(g["value"])})
    rec.begin("settle_100ms")
    sleep(0.1)
    rec.end("settle_100ms")
    rec.begin("post_state")
    rec.end("post_state", read_facts(p, row, nodes))
    rec.set(verdict="SMC_WRITE_DONE", smc_session="left open; full proxy reboot ends it")
    return rec.receipt


def _refclk(p, row, nodes, rec, sleep):
    """Asahi pcie-apple.c apple_pcie_setup_refclk() for a t8103-type port (:514-539)."""
    live = adt_raw.apcie_bases(nodes, row["pcie"]["controller"], int(row["pcie"]["port"]))
    phy, port = live["port_phy_base"], live["port_base"]

    def rmw(name, addr, set_bits=0, clear_bits=0):
        rec.begin(name)
        old = _guarded(p, addr)
        new = (old | set_bits) & ~clear_bits
        p.write32(addr, new)
        rec.end(name, {"addr": hex(addr), "old": hex(old), "new": hex(new)})

    def wait_ack(name, bit):
        rec.begin(name)
        waited, v = 0, 0
        while waited <= 50:                    # Asahi: poll 100 us, timeout 50 ms
            v = _guarded(p, phy + PHY_LANE_CFG)
            if v & bit:
                rec.end(name, {"ack": True, "lane_cfg": hex(v), "waited_ms": waited})
                return True
            sleep(0.001)
            waited += 1
        rec.end(name, {"ack": False, "lane_cfg": hex(v), "waited_ms": waited})
        return False

    rmw("lane_ctl_cfgacc_set", phy + PHY_LANE_CTL, set_bits=LANE_CTL_CFGACC)        # :515
    rmw("refclk0_req", phy + PHY_LANE_CFG, set_bits=LANE_REFCLK0REQ)               # :517
    if not wait_ack("refclk0_ack", LANE_REFCLK0ACK):                               # :519
        rec.set(verdict="REFCLK_ACK_TIMEOUT", ack="0")
        return rec.receipt
    rmw("refclk1_req", phy + PHY_LANE_CFG, set_bits=LANE_REFCLK1REQ)               # :526
    if not wait_ack("refclk1_ack", LANE_REFCLK1ACK):                               # :527
        rec.set(verdict="REFCLK_ACK_TIMEOUT", ack="1")
        return rec.receipt
    rmw("lane_ctl_cfgacc_clear", phy + PHY_LANE_CTL, clear_bits=LANE_CTL_CFGACC)   # :534
    rmw("lane_refclken", phy + PHY_LANE_CFG, set_bits=LANE_REFCLKEN)               # :536
    rmw("port_refclk_en", port + PORT_REFCLK, set_bits=CLK_EN)                     # :539
    rec.begin("post_state")
    post = read_facts(p, row, nodes)
    rec.end("post_state", post)
    rec.set(verdict="REFCLK_ON" if post["refclk_on"] else "REFCLK_NOT_ON")
    return rec.receipt


def _link(p, row, nodes, rec, sleep, expected):
    pc = row["pcie"]
    port, ecam, bus = int(pc["port_base"], 16), int(pc["ecam_base"], 16), int(pc["bus"])
    rp = int(pc["port"])
    rec.begin("ltssm_start")
    p.write32(port + PORT_LTSSMCTL, PORT_LTSSMCTL_START)
    rec.end("ltssm_start", {"addr": hex(port + PORT_LTSSMCTL), "value": PORT_LTSSMCTL_START})
    rec.begin("wait_link")
    waited, step, up, ls = 0, 10, False, 0
    while waited <= int(pc["link_up_timeout_ms"]):
        ls = p.read32(port + w0.PORT_LINKSTS)
        if ls & 1:
            up = True
            break
        sleep(step / 1000)
        waited += step
    rec.end("wait_link", {"link_up": up, "linksts": hex(ls), "waited_ms": waited})
    if not up:
        rec.set(verdict="LINK_DOWN")
        return rec.receipt
    guarded = lambda a: _guarded(p, a)  # noqa: E731
    rec.begin("bus_numbers")
    cfg = w0.ecam_addr(ecam, 0, rp, 0, w0.CFG_BUSNO)
    saved = guarded(cfg)
    p.write32(cfg, (saved & 0xFF000000) | (bus << 16) | (bus << 8))
    rec.end("bus_numbers", {"saved": hex(saved)})
    fns = {}
    try:
        for key, fn in (("wlan", int(pc["wlan_function"])), ("bt", int(pc["bt_function"]))):
            rec.begin(f"config_{key}")
            fns[key] = w0.function_facts(lambda off, fn=fn: guarded(w0.ecam_addr(ecam, bus, 0, fn, off)))
            rec.end(f"config_{key}", fns[key])
    finally:
        rec.begin("bus_numbers_restore")
        p.write32(cfg, saved)
        rec.end("bus_numbers_restore")
    exp = expected if expected is not None else w0._expected_devices(row)
    verdict = w0.verdict(row, {}, {"link_up": True}, fns, 0)
    if verdict == "BOTH_FUNCTIONS" and exp:
        if {k: int(fns[k]["device"], 16) for k in ("wlan", "bt")} != exp:
            verdict = "UNEXPECTED_DEVICE"
    rec.set(functions=fns, verdict=verdict)
    return rec.receipt


def _guarded(p, addr):
    before = p.get_exc_count()
    v = p.read32(addr)
    if p.get_exc_count() != before:
        raise w0.Fault(f"MMIO fault at {addr:#x}")
    return v


class _ProxySMC:
    """m1n1 proxyclient SMCClient started as in experiments/pcie_enable_devices.py, but
    never stopped (no SetIOPPower quiesce of the SMC)."""

    def __init__(self, u):
        from m1n1.fw.smc import SMCClient
        self.c = SMCClient(u, u.adt["arm-io/smc"].get_reg(0)[0], None)
        self.c.start()
        self.c.start_ep(SMC_EP)

    def key_length(self, key):
        return self.c.smcep.get_key_info(key)[0]

    def write32(self, key, value):
        self.c.smcep.write32(key, value)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--confirm-experiment", required=True)
    ap.add_argument("--machine", required=True)
    ap.add_argument("--mode", choices=MODES, required=True)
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
    a.output.parent.mkdir(parents=True, exist_ok=True)
    rec = Recorder(a.output)
    rec.set(experiment=a.confirm_experiment, machine=a.machine)
    sys.path.insert(0, str(a.proxyclient.resolve()))
    rec.begin("proxy_connect")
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
    rec.end("proxy_connect", {"adt_sha256": hashlib.sha256(blob).hexdigest()})
    nodes = adt_raw.parse(blob)
    p.set_exc_guard(GUARD.SKIP | GUARD.SILENT)
    try:
        receipt = run(p, lambda: _ProxySMC(u), row, nodes, a.mode, rec)
    finally:
        p.set_exc_guard(GUARD.OFF)
    data = a.output.read_bytes()
    rec.say(f"{receipt['verdict']} sha256={hashlib.sha256(data).hexdigest()} -> {a.output}")
    return 0 if receipt["verdict"] in ("BOTH_FUNCTIONS", "READ_ONLY_DONE", "SMC_ATTACH_DONE",
                                       "SMC_WRITE_DONE", "PCIE_UP_DONE", "PERST_RELEASED",
                                       "REFCLK_ON") else 3


if __name__ == "__main__":
    sys.exit(main())
