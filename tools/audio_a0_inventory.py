#!/usr/bin/env python3
"""Checkpoint AUDIO-A0 rev 6: read-only audio inventory through the m1n1 proxy.

A0 must prove from the LIVE machine every constant the m1n1 M0/A1 plan then writes without
looking (bench review 2026-11-17). Each constant has one comparison row in ``compare``, and a
missing property is a mismatch, never a pass:

  - target-type (the plan's ADT gate);
  - the six MMIO ranges A1 maps;
  - the mca-switch reg[2] clock-mux block clk_set_mca_muxes() writes;
  - AIC 626/630 (A1 routes);
  - the clock gates of the nodes whose power domains A1 (and, with APPLE_AUDIO_AMP_BUS, P1) enables
    (each gate resolved to a PMGR device);
  - the NCO reference clock;
  - the speaker SDZ pin M0/A1 drive low: proven from the amplifier nodes' GPIO function
    properties (J313 ADT: function-reset = <&gpio 181> on the left amp; the union over the amp
    nodes must be exactly the contract pin, on the controller at /arm-io/gpio, inside its range);
  - the codec reset pin A1 drives high: the codec node's nub-GPIO function pin;
  - the DART stream A1 turns off: admac-sio's iommu-parent names exactly one mapper child of
    /arm-io/dart-sio whose reg is the contract stream (J313: mapper-admac, reg [2]), and no other
    node's iommu-parent names that mapper;
  - audio-DART sharing;
  - rev 6, P1 (the left speaker amp's I2C1 bus, contract role mmio.amp_i2c): /arm-io/i2c1 reg[0]
    (with the MMIO rows), its clock gates (with the power rows: the m1n1 APPLE_AUDIO_AMP_BUS plan
    powers it), the amp at its contract address as the bus's ONLY child (any other device on the
    bus stops P1 for review), the bus's gpio-iic_sda/scl naming the contract AP pins (199/201),
    and, live, those pins' config words in the I2C peripheral function (PERIPH [6:5] = 1).

Recorded only (rev 6): every I2C bus's gpio-iic_* pins and #size-cells (i2c0 too, where the
USB-PD controllers m1n1 drives sit), and the AP GPIO config words of AP_GPIO_PINS: the I2C1
SDA/SCL pins and, for the R3 inventory (AP_GPIO_INVENTORY.md), pins 181, 195, 106 and 152,
each decoded into DATA bit 0, MODE [3:1] and PERIPH [6:5] (Linux pinctrl-apple-gpio.c fields).

I2C children are matched by address, decoded by the reg cell layout (bus #size-cells 3 -> one
address cell, see _i2c_reg); the receipt records each child's path, raw reg bytes and cells.

Read-only:
  - it reads the ADT, the PMGR PS registers and (rev 6) six AP GPIO pin config words, all through
    one read helper (_read32); PMGR and the AP GPIO block are always powered; no audio MMIO and
    no write of any kind;
  - it connects as tools/smc_census.py rev 3 does (UartInterface + M1N1Proxy + bootstrap_port +
    ProxyUtils);
  - it NEVER imports m1n1.setup, whose import resets the PMU panic counter twice
    (an SPMI NVMEM write).

Run (machine at "Running proxy"; from the worktree root; the bench proxy environment, which has
construct; the --out directory is created):
    M1N1DEVICE=/dev/cu.usbmodem<SERIAL>41 /Volumes/pwdev/public_windows/proxyenv/bin/python3 \\
        tools/audio_a0_inventory.py --proxyclient .local/m1n1-wt-audio-platform/proxyclient \\
        --machine j313 --out .local/experiments/EXP<n>-audio-a0/a0.json
Dry run (no machine; same adt.py / LazyADT path over a recorded ADT blob):
    ... the same command with --offline-adt <adt blob> and another --out
Host-tested (tests/test_audio_a0_inventory.py): ``compare``; ``collect`` on an adt.py-shaped tree
behind a LazyADT with a read-only proxy; and the tool's own entry point with --offline-adt over the
recorded J313 ADT (EXP2417) through the real proxyclient adt.py (runs when the private blob and
the proxy environment are present).
"""
import argparse
import hashlib
import json
import sys
import time
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# The nodes whose clock gates hv_apple_audio.c powers (hv_apple_audio_power_paths, same order;
# a host test keeps the two lists equal).
POWER_PATHS = ("/arm-io/mca-switch", "/arm-io/admac-sio", "/arm-io/dart-sio", "/arm-io/i2c3", "/arm-io/i2c1")
GPIO_CONTROLLERS = ("/arm-io/gpio", "/arm-io/nub-gpio")
I2C_BUSES = ("i2c0", "i2c1", "i2c3")
# Rev 6: AP GPIO pin config words read (never written).  Pin numbers from the ADT/DT
# (AP_GPIO_INVENTORY.md); the I2C1 pins are also the contract's mmio.amp_i2c.pins.
AP_GPIO_PINS = {199: "i2c1 sda (P1)", 201: "i2c1 scl (P1)", 181: "speaker SDZ (R3)",
                195: "AppleInput spi_en (R3)", 106: "USB-PD port-controller IRQ (R3)",
                152: "Wi-Fi/BT PCIe PERST# (R3)"}
NODES = ("/arm-io/mca-switch", "/arm-io/admac-sio", "/arm-io/nco", "/arm-io/dart-sio",
         "/arm-io/i2c1", "/arm-io/i2c3")
AOP_PREFIXES = ("/arm-io/aop", "/arm-io/dart-aop", "/arm-io/admac-aop")
MCA_MUX_REG_INDEX = 2  # clk_set_mca_muxes(): adt_get_reg(mca-switch, "reg", 2)


def _hex(v):
    return f"0x{v:x}"


# ----------------------------------------------------------------------------- live part --

def _regs(node):
    regs, i = [], 0
    while True:
        try:
            base, size = node.get_reg(i)
        except Exception:
            break
        regs.append([_hex(base), _hex(size)])
        i += 1
    return regs


def _u32_list(v):
    """A u32 / u32-array ADT property as decoded by m1n1 adt.py (int, list or raw bytes)."""
    if v is None:
        return []
    if isinstance(v, int):
        return [v]
    if isinstance(v, (bytes, bytearray)):
        return [int.from_bytes(v[i:i + 4], "little") for i in range(0, len(v) - len(v) % 4, 4)]
    try:
        return [int(x) for x in v]
    except Exception:
        return []


def _npath(node):
    """Contract-style path of a live node: m1n1 adt.py names the root 'device-tree', so a live
    _path reads '/device-tree/arm-io/...'; the contract and the compare() rules use '/arm-io/...'."""
    path = node._path
    if path.startswith("/device-tree"):
        path = path[len("/device-tree"):] or "/"
    return path


def _walk(node):
    yield node
    for child in node:
        yield from _walk(child)


def _function(v):
    """ADT function-* property (m1n1 adt.Function: phandle, fourcc name, args) -> dict."""
    if v is None or isinstance(v, str):
        return {"raw": repr(v)}
    try:
        return {"phandle": int(v.phandle), "name": str(v.name), "args": [int(a) for a in v.args]}
    except Exception:
        return {"raw": repr(v)[:200]}


def _raw_prop(node, name):
    """Exact property bytes: adt.py keeps the construct type it parsed each property with
    (node._types[name] = (type, is_template)); building the decoded value with it gives the
    original bytes (adt.py asserts that round trip itself).  None if not reconstructible."""
    v = node._properties.get(name)
    if v is None:
        return None
    if isinstance(v, (bytes, bytearray)):
        return bytes(v)
    t = (getattr(node, "_types", None) or {}).get(name, (None,))[0]
    if t is None:
        return None
    try:
        return bytes(t.build(v))
    except Exception:
        return None


def _read32(p, addr):
    """The tool's only MMIO access: one 32-bit read (PMGR PS word, AP GPIO pin config word)."""
    return p.read32(addr)


def _pin_word(addr, word):
    """AP GPIO pin config word decoded (Linux pinctrl-apple-gpio.c: DATA bit 0, MODE [3:1],
    PERIPH [6:5]); word None offline."""
    rec = {"addr": _hex(addr), "word": None, "data": None, "mode": None, "periph": None}
    if word is not None:
        rec.update(word=_hex(word), data=word & 1, mode=(word >> 1) & 7, periph=(word >> 5) & 3)
    return rec


def _gpio_iic(raw):
    """I2C bus gpio-iic_* property (live J313: 12 bytes, u32 pin, 4 flag bytes, controller tag
    "AP"); recorded raw and decoded."""
    if raw is None or len(raw) < 12:
        return {"raw": raw.hex() if raw is not None else None, "pin": None, "controller": None}
    return {"raw": raw.hex(), "pin": int.from_bytes(raw[0:4], "little"),
            "controller": raw[8:12].rstrip(b"\0").decode("ascii", "replace")}


def _i2c_reg(node, bus_size_cells):
    """I2C child reg decoded by its cell layout.

    Live J313 ADT: the bus nodes (/arm-io/i2c*) carry #size-cells = 3 and no #address-cells; each
    child's reg is 16 bytes = 4 u32 cells [addr, 0x9c4, 0, 0].  So the address part is
    4 - #size-cells = 1 cell (the 7-bit I2C address: 0x31, 0x34, 0x48 here, the Asahi DT values),
    and the 3-cell "size" part is [0x9c4, 0, 0] on every i2c child (2500; its meaning is not
    defined by any source on hand and A0 does not use it).  adt.py has no cell-aware rule for these
    nodes (the parent has no "ranges"), so it decodes the 16 bytes with its generic ADT2Tuple
    fallback as two Int64ul, [0x9c400000031, 0]; using that first word as the address was the
    EXP2622 defect.  Returns (addr or None, record)."""
    raw = _raw_prop(node, "reg")
    rec = {"reg_raw": raw.hex() if raw is not None else None, "reg_cells": None,
           "bus_size_cells": bus_size_cells, "address_cells": None}
    if raw is None or len(raw) % 4 or not isinstance(bus_size_cells, int):
        return None, rec
    cells = [int.from_bytes(raw[i:i + 4], "little") for i in range(0, len(raw), 4)]
    rec["reg_cells"] = [_hex(c) for c in cells]
    rec["address_cells"] = len(cells) - bus_size_cells
    if rec["address_cells"] != 1:
        return None, rec
    return cells[0], rec


def collect(u, p):
    """Live part: returns the inventory dict.  Needs a proxy session.  Reads only."""
    dt = u.adt
    pmgr = dt["/arm-io/pmgr"]
    dev_by_id = {dt.pmgr_dev_get_id(d): d for d in pmgr.devices}
    inv = {"tool": "audio_a0_inventory rev 6",
           # dt is proxyutils.LazyADT: item/attribute access only (no iteration); the root's
           # properties via _properties (dt["/"] would look up a child named "").
           "target_type": dt._properties.get("target-type"),
           "nodes": {}, "gpio_controllers": {}, "i2c_children": {}, "i2c_buses": {}, "ap_gpio_pins": {},
           "clock_frequencies": list(getattr(dt["/arm-io"], "clock_frequencies", []) or [])}
    paths = list(dict.fromkeys(NODES + POWER_PATHS))
    for node in dt["/arm-io"]:
        if _npath(node).startswith(AOP_PREFIXES) and _npath(node) not in paths:
            paths.append(_npath(node))
    for path in paths:
        try:
            node = dt[path]
        except KeyError:
            inv["nodes"][path] = {"present": False}
            continue
        entry = {"present": True, "compatible": list(getattr(node, "compatible", []) or []),
                 "reg": _regs(node), "interrupts": list(getattr(node, "interrupts", []) or []),
                 "clock_ids": list(getattr(node, "clock_ids", []) or [])}
        gates = []
        for gid in list(getattr(node, "clock_gates", []) or []):
            dev = dev_by_id.get(gid)
            g = {"id": gid, "name": dev.name if dev else None}
            if dev is not None and not dev.flags.no_ps:
                ps = pmgr.ps_regs[dev.psreg]
                addr = pmgr.get_reg(ps.reg)[0] + ps.offset + dev.psidx * 8
                g["ps_addr"] = _hex(addr)
                # PMGR read: always safe; offline (recorded ADT, p is None) records no value
                g["ps_value"] = _hex(_read32(p, addr)) if p is not None else None
            gates.append(g)
        entry["clock_gates"] = gates
        inv["nodes"][path] = entry
    for path in GPIO_CONTROLLERS:
        try:
            node = dt[path]
        except KeyError:
            inv["gpio_controllers"][path] = {"present": False}
            continue
        inv["gpio_controllers"][path] = {"present": True, "reg": _regs(node),
                                         "phandle": node._properties.get("AAPL,phandle")}
    # Rev 6: AP GPIO pin config words (read only; always-on block; offline: addresses only).
    ap = inv["gpio_controllers"].get("/arm-io/gpio") or {}
    if ap.get("present") and ap.get("reg"):
        ap_base, ap_size = int(ap["reg"][0][0], 16), int(ap["reg"][0][1], 16)
        for pin, role in AP_GPIO_PINS.items():
            if pin * 4 + 4 > ap_size:
                inv["ap_gpio_pins"][str(pin)] = {"role": role, "outside": True}
                continue
            addr = ap_base + pin * 4
            rec = _pin_word(addr, _read32(p, addr) if p is not None else None)
            rec["role"] = role
            inv["ap_gpio_pins"][str(pin)] = rec
    for bus in I2C_BUSES:
        children = []
        try:
            busnode = dt[f"/arm-io/{bus}"]
        except KeyError:
            inv["i2c_children"][bus] = children
            continue
        bus_size_cells = busnode._properties.get("#size-cells")
        inv["i2c_buses"][bus] = {"path": _npath(busnode), "size_cells": bus_size_cells,
                                 "gpio_iic": {name[len("gpio-iic_"):]: _gpio_iic(_raw_prop(busnode, name))
                                              for name in sorted(busnode._properties)
                                              if name.startswith("gpio-iic_")}}
        for child in busnode:
            addr, reg_rec = _i2c_reg(child, bus_size_cells)
            children.append({
                "path": _npath(child), "addr": addr, "reg": reg_rec,
                "compatible": list(getattr(child, "compatible", []) or []),
                "functions": {k: _function(v) for k, v in child._properties.items() if k.startswith("function-")},
                "interrupts": list(getattr(child, "interrupts", []) or []),
                "interrupt_parent": child._properties.get("interrupt-parent"),
                "properties": sorted(child._properties.keys()),
            })
        inv["i2c_children"][bus] = children
    # DART exclusivity evidence (recorded raw for review).
    dart_node = dt["/arm-io/dart-sio"]
    dart_ph = dart_node._properties.get("AAPL,phandle")
    inv["dart_phandle"] = dart_ph
    refs = {}
    for node in dt["/arm-io"]:
        for name, val in node._properties.items():
            if "iommu" in name or "dart" in name.lower():
                refs.setdefault(_npath(node), {})[name] = repr(val)[:200]
            elif isinstance(val, int) and dart_ph is not None and val == dart_ph and name != "AAPL,phandle":
                refs.setdefault(_npath(node), {})[name] = val
    inv["dart_refs"] = refs
    # DART stream evidence: mapper children of the audio DART (phandle, reg = stream id) and every
    # node in the tree whose iommu-parent names one of them.
    mappers = {}
    for child in dart_node:
        mappers[_npath(child)] = {"phandle": child._properties.get("AAPL,phandle"),
                                "reg": _u32_list(child._properties.get("reg"))}
    inv["dart_mappers"] = mappers
    mapper_ph = {m["phandle"] for m in mappers.values() if m["phandle"] is not None}
    parents = {}
    for n in _walk(dt["/arm-io"]):
        ip = _u32_list(n._properties.get("iommu-parent"))
        if set(ip) & mapper_ph:
            parents[_npath(n)] = ip
    inv["iommu_parents"] = parents
    return inv


# ------------------------------------------------------------------------ pure verdict --

def dart_users(inv):
    """Pure: nodes whose properties name the audio DART phandle."""
    ph = inv.get("dart_phandle")
    users = []
    for path, props in inv.get("dart_refs", {}).items():
        for v in props.values():
            if ph is not None and (v == ph or (isinstance(v, str) and str(ph) in v.split())):
                users.append(path)
                break
    return sorted(set(users))


def _gpio_pins(child, phandle):
    """AP/nub GPIO pins a node's function-* properties name on the controller `phandle`."""
    pins = {}
    for name, f in (child.get("functions") or {}).items():
        if f.get("name") == "GPIO" and f.get("phandle") == phandle and f.get("args"):
            pins.setdefault(f["args"][0], []).append(name)
    return pins


def _find_child(inv, bus, addr):
    for c in inv.get("i2c_children", {}).get(bus, []) or []:
        if c.get("addr") == addr:
            return c
    return None


def compare(inv, contract):
    """Pure: list of mismatches between a live inventory and a machine contract.
    Every comparison that cannot be made (missing node, property or list) is a mismatch."""
    problems = []
    nodes = inv.get("nodes", {})
    mm = contract["mmio"]

    def node(path):
        n = nodes.get(path, {})
        if not n.get("present"):
            problems.append(f"{path}: missing")
            return None
        return n

    def reg(path, idx, what):
        n = node(path)
        if n is None:
            return None
        regs = n.get("reg", [])
        if idx >= len(regs):
            problems.append(f"{what}: {path} reg[{idx}] missing")
            return None
        return int(regs[idx][0], 16), int(regs[idx][1], 16)

    # Target-type: the m1n1 plan's ADT gate.
    want_tt = contract.get("m1n1_target_type", contract["machine_id"].upper())
    if inv.get("target_type") != want_tt:
        problems.append(f"target-type: live {inv.get('target_type')!r} != {want_tt!r}")

    # Every ADT-backed MMIO range of the contract (all roles with an adt_path).  The synthetic
    # sdz_guard role (P2: an m1n1 EL2 page outside /arm-io, no ADT node) has no live row.
    for role, want in mm.items():
        if "adt_path" not in want:
            continue
        got = reg(want["adt_path"], want["reg_index"], role)
        if got is not None and got != (int(want["base"], 16), int(want["size"], 16)):
            problems.append(f"{role}: live {hex(got[0])}+{hex(got[1])} != contract {want['base']}+{want['size']}")

    # The MCA clock-mux block clk_set_mca_muxes() writes (mca-switch reg[2]).
    mux = reg(mm["mca_switch"]["adt_path"], MCA_MUX_REG_INDEX, "mca mux block")
    if mux is not None and (mux[1] == 0 or mux[1] % 4):
        problems.append(f"mca mux block: reg[{MCA_MUX_REG_INDEX}] size {hex(mux[1])} not a word array")

    # A1 routes: the AIC number must be in the node's live interrupt list (missing list = mismatch).
    for role, irq in contract["interrupts"].items():
        path = mm[role]["adt_path"]
        live = (nodes.get(path) or {}).get("interrupts") or []
        if irq["aic"] not in live:
            problems.append(f"{role}: AIC {irq['aic']} not in live interrupts {live}")

    # Power domains A1 enables: each node present with resolvable clock gates.
    for path in POWER_PATHS:
        n = node(path)
        if n is None:
            continue
        gates = n.get("clock_gates") or []
        if not gates:
            problems.append(f"power: {path} has no clock gates")
        for g in gates:
            if not g.get("name"):
                problems.append(f"power: {path} gate {g.get('id')} not a PMGR device")

    # NCO reference clock.
    nco = nodes.get(mm["nco"]["adt_path"]) or {}
    freqs, ids = inv.get("clock_frequencies") or [], nco.get("clock_ids") or []
    if not ids or not freqs:
        problems.append("nco ref: clock_ids or /arm-io clock-frequencies missing")
    else:
        idx = ids[0] - 256
        if not 0 <= idx < len(freqs):
            problems.append(f"nco ref: clock id {ids[0]} outside clock-frequencies")
        elif freqs[idx] != contract["soc"]["nco_ref_hz"]:
            problems.append(f"nco ref: live {freqs[idx]} != contract {contract['soc']['nco_ref_hz']}")

    # GPIO controllers the plan writes into.
    ctl = {}
    for path in GPIO_CONTROLLERS:
        g = inv.get("gpio_controllers", {}).get(path) or {}
        if not g.get("present") or g.get("phandle") is None or not g.get("reg"):
            problems.append(f"{path}: missing (controller, phandle or reg)")
            continue
        ctl[path] = (g["phandle"], int(g["reg"][0][1], 16))

    # Speaker SDZ (M0 and A1 drive it low): proven from the amplifier nodes.  The live J313 ADT
    # (EXP2417 dump) declares the shared line once: function-reset = <&gpio 181> on the left amp
    # only.  Rule: the union of AP-GPIO function pins over all amp nodes is exactly {sdz}, and at
    # least one amp declares it; a second pin, another controller or no declaration fails.
    sdz = contract["speakers"]["sdz_ap_gpio"]
    if "/arm-io/gpio" in ctl:
        ap_ph, ap_size = ctl["/arm-io/gpio"]
        union, names = set(), {}
        for amp in contract["speakers"]["amps"]:
            child = _find_child(inv, amp["i2c_bus"], int(amp["addr"], 16))
            if child is None:
                problems.append(f"amp {amp['name']}: no node at {amp['i2c_bus']}@{amp['addr']}")
                continue
            pins = _gpio_pins(child, ap_ph)
            names[amp["name"]] = pins
            union |= set(pins)
            for f in (child.get("functions") or {}).values():  # a GPIO function on another controller
                if f.get("name") == "GPIO" and f.get("phandle") != ap_ph:
                    problems.append(f"SDZ: amp {amp['name']} names a GPIO on controller {f.get('phandle')}, "
                                    f"not /arm-io/gpio ({ap_ph})")
        if union != {sdz}:
            problems.append(f"SDZ: AP-GPIO pin(s) declared by the amp nodes {sorted(union)} != contract {sdz} "
                            f"(per amp: {names})")
        if sdz >= ap_size // 4:
            problems.append(f"SDZ: pin {sdz} outside /arm-io/gpio ({hex(ap_size)} bytes)")

    # Codec reset (A1 drives it high): the codec node's nub-GPIO pin.
    hp = contract["headphone"]
    want_rst = hp["codec_reset_nub_gpio"]
    if "/arm-io/nub-gpio" in ctl:
        nub_ph, nub_size = ctl["/arm-io/nub-gpio"]
        bus = mm["codec_i2c"]["adt_path"].rsplit("/", 1)[-1]
        codec = _find_child(inv, bus, int(hp["codec_i2c_addr"], 16))
        if codec is None:
            problems.append(f"codec reset: no codec node at {bus}@{hp['codec_i2c_addr']}")
        else:
            pins = _gpio_pins(codec, nub_ph)
            if set(pins) != {want_rst}:
                problems.append(f"codec reset: nub-GPIO pin(s) {sorted(pins)} != contract {want_rst} ({pins})")
        if want_rst >= nub_size // 4:
            problems.append(f"codec reset: pin {want_rst} outside /arm-io/nub-gpio ({hex(nub_size)} bytes)")

    # DART stream A1 turns off and AppleAudio owns: admac's iommu-parent names exactly one mapper
    # child of the audio DART, its reg is the contract stream, and no other node uses that mapper.
    want_sid = contract["dma"]["dart_stream"]
    admac = mm["admac"]["adt_path"]
    mappers = inv.get("dart_mappers")
    parents = inv.get("iommu_parents") or {}
    pp = parents.get(admac) or []
    if not mappers:
        problems.append(f"dart sid: no mapper children recorded for {contract['dma']['dart']}")
    elif len(pp) != 1:
        problems.append(f"dart sid: {admac} iommu-parent {pp} (need exactly one mapper)")
    else:
        hits = [path for path, m in mappers.items() if m.get("phandle") == pp[0]]
        if len(hits) != 1:
            problems.append(f"dart sid: iommu-parent {pp[0]} matches {len(hits)} mapper(s) of "
                            f"{contract['dma']['dart']} {hits}")
        elif mappers[hits[0]].get("reg") != [want_sid]:
            problems.append(f"dart sid: {hits[0]} reg {mappers[hits[0]].get('reg')} != contract stream {want_sid}")
        else:
            sharers = sorted(n for n, ph in parents.items() if n != admac and pp[0] in ph)
            if sharers:
                problems.append(f"dart sid: stream {want_sid} ({hits[0]}) shared with {sharers}")

    # Rev 6, P1: the left speaker amp's bus (optional contract role amp_i2c).  Its reg[0] is a
    # MMIO row above and its clock gates a power row (POWER_PATHS); here the device set and pins.
    amp_mm = mm.get("amp_i2c")
    if amp_mm:
        bus = amp_mm["adt_path"].rsplit("/", 1)[-1]
        want = sorted(int(a["addr"], 16) for a in contract["speakers"]["amps"] if a["i2c_bus"] == bus)
        kids = inv.get("i2c_children", {}).get(bus)
        got = sorted((k.get("addr") for k in kids or []), key=lambda a: (a is None, a or 0))
        if kids is None or got != want:
            problems.append(f"amp bus: {bus} children at {[hex(a) if isinstance(a, int) else a for a in got]} "
                            f"!= contract amp(s) {[hex(a) for a in want]} (the amp must be the bus's only device)")
        bus_rec = (inv.get("i2c_buses") or {}).get(bus) or {}
        for sig, pin in sorted((amp_mm.get("pins") or {}).items()):
            iic = (bus_rec.get("gpio_iic") or {}).get(sig) or {}
            if iic.get("pin") != pin or iic.get("controller") != "AP":
                problems.append(f"amp bus: {bus} gpio-iic_{sig} names {iic.get('controller')} pin "
                                f"{iic.get('pin')} != AP pin {pin}")
            if inv.get("offline"):
                continue  # dry run: no register read, the word is checked on the machine
            word = (inv.get("ap_gpio_pins") or {}).get(str(pin)) or {}
            if word.get("word") is None:
                problems.append(f"amp bus: AP GPIO {pin} ({sig}) config word not recorded")
            elif word.get("periph") != amp_mm["pin_function"]:
                problems.append(f"amp bus: AP GPIO {pin} ({sig}) word {word['word']} PERIPH {word.get('periph')} "
                                f"!= I2C function {amp_mm['pin_function']}")
        if not amp_mm.get("pins"):
            problems.append("amp bus: contract mmio.amp_i2c has no pins")

    # Audio DART used only by ADMAC (and its parent SIO).
    allowed = {mm["admac"]["adt_path"], contract["dma"]["dart"], "/arm-io/sio"}
    others = [x for x in dart_users(inv) if x not in allowed]
    if others:
        problems.append(f"audio DART shared with: {others}")
    return problems


def run(u, p, machine, out):
    """Collect, compare, write the receipt, print the A0 lines.  p is None offline."""
    inv = collect(u, p)
    inv["utc"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    inv["offline"] = p is None
    contract = json.loads((ROOT / "config" / f"{machine}-audio.json").read_text())
    inv["verdict"] = compare(inv, contract)
    data = json.dumps(inv, indent=1, sort_keys=True).encode()
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    Path(out).write_bytes(data)
    print("A0_MISMATCHES", len(inv["verdict"]))
    for line in inv["verdict"]:
        print("A0_MISMATCH", line)
    print(f"A0_RECEIPT {out} sha256 {hashlib.sha256(data).hexdigest()}")
    print("A0_DONE")
    return inv


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--proxyclient", required=True, help="m1n1 proxyclient directory")
    ap.add_argument("--machine", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--offline-adt", help="dry run: a recorded ADT blob instead of the proxy "
                    "(same adt.py / LazyADT path, no machine access, no PS values)")
    args = ap.parse_args()
    sys.path.insert(0, str(Path(args.proxyclient).resolve()))
    # NOT m1n1.setup (its import writes the PMU panic counter); the census pattern instead.
    from m1n1.proxyutils import LazyADT, ProxyUtils, bootstrap_port  # noqa: E402
    if args.offline_adt:
        blob = Path(args.offline_adt).read_bytes()
        run(types.SimpleNamespace(adt=LazyADT(types.SimpleNamespace(get_adt=lambda: blob))), None,
            args.machine, args.out)
        return
    from m1n1.proxy import UartInterface, M1N1Proxy  # noqa: E402
    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    run(ProxyUtils(p), p, args.machine, args.out)


if __name__ == "__main__":
    main()
