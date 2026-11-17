#!/usr/bin/env python3
"""CAM-E0: read-only inventory of the camera ISP from the live (or a recorded) ADT.

Reads /arm-io/isp, /arm-io/dart-isp and /chosen through the real proxyclient
adt.py + proxyutils.LazyADT, decodes segment-ranges exactly as the driver
core (aisp_adt_segments: 32-byte {u64 phys, u64 iova, u64 remap, u32 size,
u32 unk}), maps /chosen firmware-version like aisp_fw_from_iboot, and
compares everything with config/<machine>-isp.json.  Live mode also reads
the two PMGR parent-domain words (read32 only).

Safety: never imports m1n1.setup (it writes the PMU panic counter); the live
path only opens the proxy, reads the ADT and two PMGR words.

  offline:  proxyenv/bin/python -I tools/aisp_e0_adt.py --adt-blob FILE --out e0.json
  live:     proxyenv/bin/python -I tools/aisp_e0_adt.py --live [--device /dev/cu...] --out e0.json

Exit status: 0 all checks pass, 2 a check failed (see "failures"), 1 error.
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROXYCLIENT = Path("/Volumes/pwdev/public_windows/m1n1_windows/proxyclient")

# aisp_fwabi.c aisp_fw_from_iboot (keep identical; test_aisp_e0_adt checks it)
IBOOT_TO_OS = {
    "iBoot-7459.101.2": "12.3",
    "iBoot-7459.101.3": "12.3",
    "iBoot-7459.121.3": "12.4",
    "iBoot-8422.141.2": "13.5",
    "iBoot-8422.141.2.700.1": "13.5",
}
SEGMENT_SIZE = 32
DAPF_REG_INDEX = 5  # hv_camera_isp generated header (dapf_init("/arm-io/dart-isp", 5))


class BlobUtils:
    """Stand-in for ProxyUtils in offline mode: LazyADT only calls get_adt()."""

    def __init__(self, data: bytes):
        self._data = data

    def get_adt(self):
        return self._data


def lazy_adt(utils):
    sys.path.insert(0, str(PROXYCLIENT))
    from m1n1.proxyutils import LazyADT  # noqa: E402  (no m1n1.setup)

    return LazyADT(utils)


def text(value) -> str:
    if isinstance(value, (bytes, bytearray)):
        return bytes(value).split(b"\0", 1)[0].decode("ascii", "replace")
    return str(value)


def raw_prop(node, name):
    """Property bytes as stored in the ADT (re-encoded by adt.py if parsed)."""
    v = node._properties[name]
    if isinstance(v, (bytes, bytearray)):
        return bytes(v)
    sys.path.insert(0, str(PROXYCLIENT))
    from m1n1 import adt as adtmod  # noqa: E402

    t = node._types.get(name, (None, False))[0]
    return adtmod.build_prop(node._path, name, v, t=t)


def decode_segments(data: bytes):
    if len(data) < 2 * SEGMENT_SIZE or len(data) % SEGMENT_SIZE:
        raise ValueError(f"segment-ranges length {len(data)} is not 2+ entries of 32 bytes")
    out = []
    for i in range(len(data) // SEGMENT_SIZE):
        phys, iova, remap, size, unk = struct.unpack_from("<QQQII", data, i * SEGMENT_SIZE)
        out.append({"phys": phys, "iova": iova, "remap": remap, "size": size, "unk": unk})
    return out


def interrupts(node):
    v = node._properties.get("interrupts")
    return [int(x) for x in v] if v is not None else []


def regs(node):
    out = []
    for i in range(len(node.reg)):
        addr, size = node.get_reg(i)
        out.append({"index": i, "base": int(addr), "size": int(size)})
    return out


def analyse(adt, config: dict, pmgr_words=None) -> dict:
    """Pure read of the ADT object (LazyADT or adt.ADTNode) against the config."""
    failures, notes = [], []
    isp = adt["/arm-io/isp"]
    dart = adt["/arm-io/dart-isp"]
    chosen = adt["/chosen"]

    isp_regs, dart_regs = regs(isp), regs(dart)
    isp_irqs, dart_irqs = interrupts(isp), interrupts(dart)
    segs = decode_segments(raw_prop(isp, "segment-ranges"))
    names = text(isp._properties.get("segment-names", b"")) if "segment-names" in isp._properties else ""
    iboot = text(chosen._properties.get("firmware-version", b""))
    os_fw = IBOOT_TO_OS.get(iboot)

    windows = {w["name"]: w for w in config["mmio_windows"]}
    want_isp_irq = next(i["aic"] for i in config["interrupts"] if i["name"] == "isp")
    want_dart_irq = next(i["aic"] for i in config["interrupts"] if i["name"] == "dart")
    ram_base = int(config["dma_view"]["ram_base"], 16)
    ram_end = int(config["dma_view"]["ram_end"], 16)

    coproc = int(windows["coproc"]["base"], 16)
    if not isp_regs or isp_regs[0]["base"] != coproc:
        failures.append(f"isp reg[0] base {isp_regs[0]['base']:#x} != config coproc {coproc:#x}" if isp_regs
                        else "isp has no reg")
    elif isp_regs[0]["size"] < int(windows["coproc"]["size"], 16):
        failures.append("isp reg[0] smaller than the config coproc window")
    dart_bases = [r["base"] for r in dart_regs]
    for i, name in enumerate(("dart0", "dart1", "dart2")):
        want = int(windows[name]["base"], 16)
        if i >= len(dart_bases) or dart_bases[i] != want:
            failures.append(f"dart-isp reg[{i}] != config {name} {want:#x}")
    if not isp_irqs or isp_irqs[0] != want_isp_irq:
        failures.append(f"isp interrupts[0] {isp_irqs[:1]} != {want_isp_irq}")
    if not dart_irqs or dart_irqs[0] != want_dart_irq:
        failures.append(f"dart-isp interrupts[0] {dart_irqs[:1]} != {want_dart_irq}")
    if len(isp_irqs) > 1:
        notes.append(f"isp has {len(isp_irqs)} interrupts {isp_irqs}; the driver and m1n1 route only the first")
    for i, s in enumerate(segs[:2]):
        if s["size"] == 0:
            failures.append(f"segment {i} has size 0")
        if ram_base <= s["phys"] < ram_end or ram_base < s["phys"] + s["size"] <= ram_end:
            failures.append(f"segment {i} phys {s['phys']:#x}+{s['size']:#x} overlaps guest RAM")
    if len(segs) > 2:
        notes.append(f"{len(segs)} segment entries; the driver uses the first two (text, data)")
    if os_fw is None:
        failures.append(f"firmware-version {iboot!r} has no OS-firmware mapping (driver fails closed)")
    elif os_fw != "13.5":
        notes.append(f"OS firmware {os_fw}: heap top differs from the 13.5 run sheets")
    if len(dart_regs) <= DAPF_REG_INDEX:
        failures.append(f"dart-isp has no reg[{DAPF_REG_INDEX}] for the DAPF")
    if "filter-data-instance-0" not in dart._properties:
        notes.append("dart-isp has no filter-data-instance-0 (dapf_init would do nothing)")
    if "pre-loaded" in isp._properties:
        notes.append(f"isp pre-loaded = {isp._properties['pre-loaded']}")

    result = {
        "format_version": 1,
        "isp_path": isp._path,
        "isp_reg": isp_regs,
        "isp_interrupts": isp_irqs,
        "isp_compatible": [text(c) for c in isp._properties.get("compatible", [])],
        "segment_names": names,
        "segments": segs,
        "dart_reg": dart_regs,
        "dart_interrupts": dart_irqs,
        "dart_has_filter_data": "filter-data-instance-0" in dart._properties,
        "firmware_version": iboot,
        "os_firmware": os_fw,
        "pmgr": pmgr_words,
        "failures": failures,
        "notes": notes,
    }
    return result


def live(device, config):
    sys.path.insert(0, str(PROXYCLIENT))
    from m1n1.proxy import M1N1Proxy, UartInterface  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402

    iface = UartInterface(device) if device else UartInterface()
    try:
        proxy = M1N1Proxy(iface, debug=False)
        bootstrap_port(iface, proxy)
        utils = ProxyUtils(proxy)
        adt = lazy_adt(utils)
        base = int(config["pmgr_base"], 16)
        words = {}
        for name, off in config["pmgr_parent_domains"].items():
            v = proxy.read32(base + int(off, 16))
            words[name] = {"addr": base + int(off, 16), "value": v, "target": v & 0xf, "actual": (v >> 4) & 0xf}
        return analyse(adt, config, words)
    finally:
        iface.dev.close()


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--adt-blob", type=Path)
    src.add_argument("--live", action="store_true")
    ap.add_argument("--device", default=None)
    ap.add_argument("--config", type=Path, default=ROOT / "config/j313-isp.json")
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args(argv)
    config = json.loads(a.config.read_text())
    if a.live:
        result = live(a.device, config)
    else:
        result = analyse(lazy_adt(BlobUtils(a.adt_blob.read_bytes())), config)
        result["source"] = str(a.adt_blob)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = a.out.with_name(a.out.name + ".tmp")
    tmp.write_text(json.dumps(result, indent=2, default=hex) + "\n")
    tmp.replace(a.out)
    print(json.dumps({"failures": result["failures"], "notes": result["notes"],
                      "firmware_version": result["firmware_version"], "segments": len(result["segments"])}))
    return 2 if result["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
