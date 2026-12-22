#!/usr/bin/env python3
"""Output gate verdict for a kernel that writes an image: agx_image_gate.py FILE (APPLE_AGX_D3D12_GATE_PROFILE=image).

The file (agx_d3d12_k48_gate.h, version 4) holds every image view before the dispatch (A), after our kernel (B) and after the
variant on the restored input (C). Rules, fixed before the first run:
  PASS_EXACT    every image is equal in B and C, word for word, and our kernel changed at least one texel
  FAIL          any difference
  INCONCLUSIVE  no image captured, or our kernel changed nothing: the check saw nothing
Buffer views are only named (kind 5): the file cannot show a write to them, and the output says so.
The capture copies through a blit in the texture's own format. It keeps every value, but a NaN may lose its bit pattern, so a
difference between two NaNs can be hidden: NaN words are counted for 8-byte (half) and 16-byte (float) texels."""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import agx_k48_gate as g  # noqa: E402


def nans(data, block):
    """NaN words when read as half (8-byte texels) or float (16-byte texels); None for other sizes"""
    if block == 8:
        return sum(1 for (w,) in struct.iter_unpack("<H", data) if w & 0x7C00 == 0x7C00 and w & 0x3FF)
    if block == 16:
        return sum(1 for (w,) in struct.iter_unpack("<I", data) if w & 0x7F800000 == 0x7F800000 and w & 0x7FFFFF)
    return None


def texels(x, y, block):
    return [i for i in range(len(x) // block) if x[i * block:(i + 1) * block] != y[i * block:(i + 1) * block]] if x != y else []


def verdict(path, out=sys.stdout):
    def done(v, why=""):
        print(f"IMAGE_GATE_VERDICT {v}{f' ({why})' if why else ''}", file=out)
        return v
    try:
        tag, regions = g.load(path)
    except ValueError as e:
        return done("INCONCLUSIVE", str(e))
    if g.load.meta["profile"] != 3:
        return done("INCONCLUSIVE", f"not an image gate file (profile {g.load.meta['profile']})")
    images = [r for r in regions if r["kind"] == 4 and len(r["data"]) == 3]
    unseen = [r["slot"] for r in regions if r["kind"] == 5]
    print(f"IMAGE_GATE tag {tag:08x} nth {g.load.meta['nth']} images {[r['slot'] for r in images]} buffer views not captured "
          f"{unseen}", file=out)
    if not images:
        return done("INCONCLUSIVE", "no image captured")
    changed = differing = 0
    for r in images:
        s, (a, b, c) = r["shape"], r["data"]
        n, d = len(texels(a, b, s["block"])), texels(b, c, s["block"])
        changed += n
        differing += len(d)
        print(f"IMAGE_GATE_VIEW slot {r['slot']} {s['width']}x{s['height']} level {s['level']} layers {s['first']}+{s['layers']} "
              f"texel {s['block']} bytes format {s['format']}: ours changed {n} texels, {len(d)} differ, NaN words ours "
              f"{nans(b, s['block'])} variant {nans(c, s['block'])}", file=out)
        if d:
            i, area = d[0], s["width"] * s["height"]
            print(f"IMAGE_GATE_FIRST layer {s['first'] + i // area} x {i % area % s['width']} y {i % area // s['width']} "
                  f"ours {b[i * s['block']:(i + 1) * s['block']].hex()} variant {c[i * s['block']:(i + 1) * s['block']].hex()}",
                  file=out)
    if differing:
        return done("FAIL", f"{differing} texels differ")
    if not changed:
        return done("INCONCLUSIVE", "our kernel changed no texel")
    return done("PASS_EXACT")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file")
    return 0 if verdict(ap.parse_args(argv).file) == "PASS_EXACT" else 1


if __name__ == "__main__":
    sys.exit(main())
