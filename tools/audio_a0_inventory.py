#!/usr/bin/env python3
"""Checkpoint AUDIO-A0: read-only audio inventory through the m1n1 proxy.

Reads only the ADT and the PMGR PS registers (PMGR is always powered); it never
touches audio MMIO, so it cannot fault an unpowered block.  Output: one JSON
file with every audio node's reg/interrupts/compatible/clock gates and the
PS register value of each gate, plus a verdict against
config/<machine>-audio.json (``compare``).

Run (machine at "Running proxy", m1n1 proxyclient on PYTHONPATH):
    M1N1DEVICE=... python3 tools/audio_a0_inventory.py --machine j313 --out <dir>/a0.json
Host-tested part: ``compare`` (tests/test_audio_a0_inventory.py).
"""
import argparse
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# ADT nodes of interest -> contract MMIO role (None = recorded only).
NODES = {
    "/arm-io/mca-switch": "mca",
    "/arm-io/admac-sio": "admac",
    "/arm-io/nco": "nco",
    "/arm-io/dart-sio": None,
    "/arm-io/i2c1": None,
    "/arm-io/i2c3": "codec_i2c",
    "/arm-io/gpio": None,
    "/arm-io/nub-gpio": None,
}
AOP_PREFIXES = ("/arm-io/aop", "/arm-io/dart-aop", "/arm-io/admac-aop")


def _hex(v):
    return f"0x{v:x}"


def collect(u, p):
    """Live part: returns the inventory dict.  Needs a proxy session."""
    dt = u.adt
    pmgr = dt["/arm-io/pmgr"]
    dev_by_id = {dt.pmgr_dev_get_id(d): d for d in pmgr.devices}
    inv = {"nodes": {}, "clock_frequencies": list(getattr(dt["/arm-io"], "clock_frequencies", []) or [])}
    paths = list(NODES)
    for node in dt["/arm-io"]:
        if node._path.startswith(AOP_PREFIXES) and node._path not in paths:
            paths.append(node._path)
    for path in paths:
        try:
            node = dt[path]
        except KeyError:
            inv["nodes"][path] = {"present": False}
            continue
        entry = {"present": True, "compatible": list(getattr(node, "compatible", []) or [])}
        regs = []
        i = 0
        while True:
            try:
                base, size = node.get_reg(i)
            except Exception:
                break
            regs.append([_hex(base), _hex(size)])
            i += 1
        entry["reg"] = regs
        entry["interrupts"] = list(getattr(node, "interrupts", []) or [])
        entry["clock_ids"] = list(getattr(node, "clock_ids", []) or [])
        gates = []
        for gid in list(getattr(node, "clock_gates", []) or []):
            dev = dev_by_id.get(gid)
            g = {"id": gid, "name": dev.name if dev else None}
            if dev is not None and not dev.flags.no_ps:
                ps = pmgr.ps_regs[dev.psreg]
                addr = pmgr.get_reg(ps.reg)[0] + ps.offset + dev.psidx * 8
                g["ps_addr"] = _hex(addr)
                g["ps_value"] = _hex(p.read32(addr))  # PMGR read: always safe
            gates.append(g)
        entry["clock_gates"] = gates
        inv["nodes"][path] = entry
    # DART exclusivity evidence: every /arm-io node property that refers to the
    # audio DART (by phandle) or mentions a DART, recorded raw for review.
    dart_node = dt["/arm-io/dart-sio"]
    dart_ph = dart_node._properties.get("AAPL,phandle")
    inv["dart_phandle"] = dart_ph
    refs = {}
    for node in dt["/arm-io"]:
        for name, val in node._properties.items():
            if "iommu" in name or "dart" in name.lower():
                refs.setdefault(node._path, {})[name] = repr(val)[:200]
            elif isinstance(val, int) and dart_ph is not None and val == dart_ph and name != "AAPL,phandle":
                refs.setdefault(node._path, {})[name] = val
    inv["dart_refs"] = refs
    return inv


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


def compare(inv, contract):
    """Pure: list of mismatches between a live inventory and a machine contract."""
    problems = []
    nodes = inv.get("nodes", {})
    mm = contract["mmio"]

    def reg(path, idx):
        n = nodes.get(path, {})
        if not n.get("present"):
            problems.append(f"{path}: missing")
            return None
        regs = n.get("reg", [])
        if idx >= len(regs):
            problems.append(f"{path}: reg[{idx}] missing")
            return None
        return int(regs[idx][0], 16), int(regs[idx][1], 16)

    for role in ("mca_cluster", "mca_switch", "admac", "nco", "codec_i2c"):
        want = mm[role]
        got = reg(want["adt_path"], want["reg_index"])
        if got is not None and got != (int(want["base"], 16), int(want["size"], 16)):
            problems.append(f"{role}: live {hex(got[0])}+{hex(got[1])} != contract {want['base']}+{want['size']}")
    for role, irq in contract["interrupts"].items():
        path = mm[role]["adt_path"]
        live = nodes.get(path, {}).get("interrupts", [])
        if live and irq["aic"] not in live:
            problems.append(f"{role}: AIC {irq['aic']} not in live interrupts {live}")
    nco = nodes.get(mm["nco"]["adt_path"], {})
    freqs = inv.get("clock_frequencies", [])
    ids = nco.get("clock_ids", [])
    if ids and freqs:
        idx = ids[0] - 256
        if 0 <= idx < len(freqs) and freqs[idx] != contract["soc"]["nco_ref_hz"]:
            problems.append(f"nco ref: live {freqs[idx]} != contract {contract['soc']['nco_ref_hz']}")
    allowed = {contract["mmio"]["admac"]["adt_path"], contract["dma"]["dart"], "/arm-io/sio"}
    others = [u for u in dart_users(inv) if u not in allowed]
    if others:
        problems.append(f"audio DART shared with: {others}")
    return problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--machine", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    from m1n1.setup import u, p  # noqa: F401  (live proxy session)
    inv = collect(u, p)
    contract = json.loads((ROOT / "config" / f"{args.machine}-audio.json").read_text())
    inv["verdict"] = compare(inv, contract)
    Path(args.out).write_text(json.dumps(inv, indent=2))
    print("A0_MISMATCHES", len(inv["verdict"]))
    for line in inv["verdict"]:
        print("A0_MISMATCH", line)
    print("A0_DONE")


if __name__ == "__main__":
    main()
