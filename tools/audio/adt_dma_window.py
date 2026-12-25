#!/usr/bin/env python3
"""What the ADT says about device addresses behind the ADMAC's DART: adt_dma_window.py <adt.bin>...

A coprocessor's firmware has fixed device addresses in the DART it shares with the audio DMA (segment-ranges, field "remap"),
and vm-base is the first address the OS may give away.  On J313 the speaker ring at 0x200000 lay on SIO's __TEXT and the
amplifiers never got it (EXP3314).  Prints these facts and the lowest window that keeps off them, and compares the window of
the machine contract whose ADMAC DART has the same vm-base.  Nodes are found by their links (iommu-parent), not by address.
Read only; an ADT dump is private and stays out of git.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools import generate_audio_contract as gen  # noqa: E402


def nodes(data):
    """[(path, properties, path of the parent)] of a flattened Apple device tree."""
    out = []

    def walk(o, parent):
        nprops, nchildren = struct.unpack_from("<II", data, o)
        o += 8
        props = {}
        for _ in range(nprops):
            size = struct.unpack_from("<I", data, o + 32)[0] & 0x7fffffff
            props[data[o:o + 32].split(b"\0")[0].decode("latin1")] = data[o + 36:o + 36 + size]
            o += 36 + (size + 3 & ~3)
        path = parent + "/" + props.get("name", b"").rstrip(b"\0").decode("latin1")
        out.append((path, props, parent))
        for _ in range(nchildren):
            o = walk(o, path)
        return o

    walk(0, "")
    return out


def facts(data):
    """One entry per DART that an ADMAC uses: vm_base and the firmware segments of every user of that DART."""
    tree = nodes(data)
    word = lambda b: int.from_bytes(b, "little")
    parent_of = {word(p["AAPL,phandle"]): parent for _, p, parent in tree if "AAPL,phandle" in p}
    props = {path: p for path, p, _ in tree}

    def dart(p):
        path = parent_of.get(word(p["iommu-parent"]))
        if path is None or "vm-base" not in props[path]:
            raise ValueError("iommu-parent leads to no DART with a vm-base")
        return path

    out = {}
    for path, p, _ in tree:
        if p.get("compatible", b"").startswith(b"admac,") and "iommu-parent" in p:
            out.setdefault(dart(p), {"admac": []})["admac"].append(path)
    if not out:
        raise ValueError("no ADMAC behind a DART")
    for d, e in out.items():
        e.update(dart=d, vm_base=word(props[d]["vm-base"]), firmware=[])
    for path, p, _ in tree:
        if "segment-ranges" not in p or "iommu-parent" not in p or parent_of.get(word(p["iommu-parent"])) not in out:
            continue
        names = p.get("segment-names", b"").rstrip(b"\0").decode("latin1").split(";")
        for i in range(len(p["segment-ranges"]) // 32):
            _, _, remap, size, _ = struct.unpack_from("<QQQII", p["segment-ranges"], 32 * i)
            out[dart(p)]["firmware"].append(dict(name=path + " " + (names[i] if i < len(names) else str(i)), base=remap, size=size))
    return list(out.values())


def main(files):
    bad = 0
    contracts = [gen.load_contract(p)["dma"] for p in gen.contract_paths()]
    for name in files:
        print(name)
        for e in facts(Path(name).read_bytes()):
            fw = [(s["base"], s["size"]) for s in e["firmware"]]
            print("  %s (%s): vm-base 0x%x" % (e["dart"], ", ".join(e["admac"]), e["vm_base"]))
            for s in e["firmware"]:
                print("    0x%x..0x%x %s" % (s["base"], s["base"] + s["size"], s["name"]))
            for dma in contracts:
                span = gen.iova_span(dma)
                print("    lowest window of 0x%x bytes: 0x%x" % (span, gen.lowest_iova_base(e["vm_base"], fw, span)))
                if int(dma["dart_vm_base"], 16) != e["vm_base"]:
                    continue
                same = fw == [(int(s["base"], 16), int(s["size"], 16)) for s in dma["dart_firmware"]]
                problem = gen.iova_window_problem(int(dma["iova_base"], 16), span, e["vm_base"], fw)
                bad += not same or problem is not None
                print("    contract window %s: %s; its list of firmware segments is %s" % (
                      dma["iova_base"], problem or "OK", "the same" if same else "DIFFERENT"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
