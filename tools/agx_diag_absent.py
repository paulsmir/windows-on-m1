#!/usr/bin/env python3
"""Package check: diagnostic-build features are compiled into experiment packages only.

Each diagnostic feature is built only under its own define (set by the experiment recipe, never by the standing
recipe) and leaves fixed marker strings in the binary (its receipt tags and environment switch: ASCII in the UMD,
UTF-16LE registry value names in the KMD). A standing candidate must contain none of them; an experiment package built
for a feature must contain all of its markers. Removed experiment plumbing (a switch whose item became a default) is
listed the same way, so a stale build of it fails the standing check.

Usage:
  agx_diag_absent.py PACKAGE_DIR                        standing check: every feature absent (exit 1 otherwise)
  agx_diag_absent.py PACKAGE_DIR --expect <feature>     experiment check: that feature present, every other absent
Output: one DIAG_<ABSENT|PRESENT|PARTIAL> line per feature, then DIAG_CHECK PASS|FAIL.
"""
import argparse
import pathlib
import sys

FEATURES = {
    # D3D12-C84 premise diagnostic (agx_d3d12_ingress_probe.h, APPLE_AGX_D3D12_DIAG_INGRESS)
    "c84-ingress": (b"APPLE_AGX_D3D12_INGRESS_PROBE", b"measure-d3d12-ingress-probe", b"measure-d3d12-ingress-setup",
                    b"measure-d3d12-ingress-final", b"measure-d3d12-ingress-exec"),
    # K48 transplant hook (agx_win32_shader_replace.h, APPLE_AGX_D3D12_SHADER_REPLACE_BUILD)
    "k48-replace": (b"APPLE_AGX_D3D12_SHADER_REPLACE", b"measure-d3d12-shader-replace-setup",
                    b"measure-d3d12-shader-replace", b"APPLE_AGX_D3D12_K48_GATE", b"measure-d3d12-k48-gate",
                    b"measure-d3d12-split-replay"),
    # WICDUMP work-item dump (render_wic_dump.h, fb1565dd5; never on the standing lineage)
    "wic-dump": ("Wom1WorkItemDump".encode("utf-16-le"),),
    # C4 / B8 experiment switch and read-back (9945c13b7); the core mask is the default since EXP3016-3019
    "c4-switch": ("Wom1TaCoreMask".encode("utf-16-le"),),
    # B19 per-process conformance selection (2852372db / 6df4531ac); C2/C3/C5/C6 are defaults since EXP3021
    "b19-conformance": (b"APPLE_AGX_D3D12_CONFORMANCE", b"measure-d3d12-conformance"),
    # KIT-ARW measurement plumbing (APPLE_AGX_ARRIVAL_WAKE_MEASURE, 4cbebfb7b): the in-boot re-read gate and the
    # Wom1ArrivalWake receipt export; the wake itself (Wom1JobArrivalWake, default on) is standing since EXP3123
    "arw-measure": ("Wom1ArrivalWakeLive".encode("utf-16-le"), "Wom1ArrivalWake".encode("utf-16-le")),
    # position-selective replace (traversal cut series; agx_win32_shader_replace.h, same define)
    "replace-pos": (b"APPLE_AGX_D3D12_SHADER_REPLACE_POS", b"measure-d3d12-replace-pos"),
    # in-run variant switch (agx_win32_shader_ab.h, the same define)
    "shader-ab": (b"APPLE_AGX_D3D12_AB_LIST", b"APPLE_AGX_D3D12_AB_FRAME", b"APPLE_AGX_D3D12_AB_GATE",
                  b"APPLE_AGX_D3D12_AB_STATS", b"measure-d3d12-ab-stats",
                  b"measure-d3d12-ab-setup", b"measure-d3d12-ab-variant", b"measure-d3d12-ab-own"),
}
SUFFIXES = {".dll", ".sys", ".exe"}


def scan(package):
    blobs = [p.read_bytes() for p in sorted(pathlib.Path(package).iterdir()) if p.suffix.lower() in SUFFIXES]
    if not blobs:
        raise SystemExit(f"DIAG_CHECK FAIL no binaries in {package}")
    return {name: [m for m in markers if any(m in b for b in blobs)] for name, markers in FEATURES.items()}


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("package")
    ap.add_argument("--expect", action="append", default=[], choices=sorted(FEATURES))
    a = ap.parse_args(argv)
    found, ok = scan(a.package), True
    for name, markers in FEATURES.items():
        hit = found[name]
        state = "ABSENT" if not hit else "PRESENT" if len(hit) == len(markers) else "PARTIAL"
        want = "PRESENT" if name in a.expect else "ABSENT"
        ok &= state == want
        print(f"DIAG_{state} {name} markers {len(hit)}/{len(markers)} (want {want})")
    print(f"DIAG_CHECK {'PASS' if ok else 'FAIL'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
