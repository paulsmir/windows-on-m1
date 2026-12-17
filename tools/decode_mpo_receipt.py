#!/usr/bin/env python3
"""Decode Wom1MpoReceipt (ADMISSION_MPO_RECEIPT) and Wom1MpoTiming (ADMISSION_MPO_TIMING).

The receipt layout is read from the driver header at run time
(drivers/apple-agx/render-admission/include/render_admission.h), so a new
receipt version needs no decoder edit as long as the header and the dumped
receipt agree (Version and Bytes are checked).

Input: kmd-receipts text dumps ("Name hex" lines) or raw binaries.
  decode_mpo_receipt.py AFTER                 one snapshot
  decode_mpo_receipt.py --before BEFORE AFTER deltas of every counter
  --json                                      full field dump
Timing: per-kind counts, latch-to-latch gaps, Set3 -> next commit lag (ms).
The ring is written in place while live: an entry with Kind 0 is skipped.
"""
import argparse
import json
from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "drivers/apple-agx/render-admission/include/render_admission.h"
SCANOUT = ROOT / "drivers/apple-agx/shared/include/apple_agx_scanout.h"
TIMING_KINDS = {1: "set3-first", 2: "set3-second", 3: "set3-busy", 4: "commit-dpc",
                5: "commit-latch", 6: "commit-tick", 7: "latch", 8: "commit-deadline"}
COMMITS = {4, 5, 6, 8}
SUMMARY = ["Effective", "Check3Calls", "Check3Supported", "Check3Unsupported", "Set3Calls",
           "TwoPlaneCommits", "RemovalCommits", "Busy", "Set3Refusals", "BrokerRefusals",
           "HoldMerges", "HoldBusy", "HoldCommits", "HoldDropped", "H3CommitsDeadline",
           "H3CommitsLate", "H3MissedVblanks", "H3MissedDeadline", "H3LeadUs",
           "SwapFailures", "SwapRetries", "ForeignErrors", "MaxConsecutiveBusy",
           "PublishWorkerRuns"]


def _strip(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def _defines(text):
    out = {}
    for name, value in re.findall(r"(?m)^#define\s+(\w+)\s+(\d+)u?\b", text):
        out[name] = int(value)
    return out


def _struct_body(text, name):
    m = re.search(r"typedef struct _%s \{(.*?)\} %s;" % (name, name), text, re.S)
    if not m:
        raise ValueError("struct %s not found" % name)
    return _strip(m.group(1))


class Layout:
    """Field offsets of a C struct of LONG/ULONG/u32/u64 members and known nested types."""

    def __init__(self, header=HEADER, scanout=SCANOUT):
        text = header.read_text(errors="replace")
        stext = scanout.read_text(errors="replace")
        self.defines = _defines(text)
        self.types = {"LONG": (4, 4, "i"), "ULONG": (4, 4, "I"), "LONGLONG": (8, 8, "q"),
                      "ULONGLONG": (8, 8, "Q"), "UCHAR": (1, 1, "B"),
                      "APPLE_AGX_SCANOUT_U32": (4, 4, "I"), "APPLE_AGX_SCANOUT_U64": (8, 8, "Q")}
        self.structs = {}
        for name, src in (("ADMISSION_MPO_CLIP_ROW", text), ("ADMISSION_MPO_CLIP_SAMPLE", text),
                          ("APPLE_AGX_SCANOUT_LAYER", stext), ("ADMISSION_MPO_RECEIPT", text)):
            self.structs[name] = self._fields(_struct_body(src, name))
            size, align = self._measure(name)
            self.types[name] = (size, align, None)

    def _fields(self, body):
        fields = []
        for stmt in body.split(";"):
            stmt = " ".join(stmt.replace("volatile", " ").split())
            if not stmt:
                continue
            ctype, rest = stmt.split(" ", 1)
            for decl in rest.split(","):
                decl = decl.strip()
                m = re.fullmatch(r"(\w+)(?:\[(\w+)\])?", decl)
                if not m:
                    raise ValueError("cannot parse field %r" % decl)
                count = m.group(2)
                n = 1 if count is None else (int(count) if count.isdigit() else self.defines[count])
                fields.append((m.group(1), ctype, n, count is not None))
        return fields

    def _measure(self, name):
        offset, align = 0, 1
        for _, ctype, n, _ in self.structs[name]:
            size, a, _ = self.types[ctype]
            offset = (offset + a - 1) // a * a + size * n
            align = max(align, a)
        return (offset + align - 1) // align * align, align

    def offsets(self, name, base=0, prefix=""):
        """[(dotted name, offset, ctype)] for every scalar leaf."""
        out, offset = [], 0
        for field, ctype, n, is_array in self.structs[name]:
            size, a, _ = self.types[ctype]
            offset = (offset + a - 1) // a * a
            for i in range(n):
                label = prefix + field + ("[%d]" % i if is_array else "")
                at = base + offset + i * size
                if ctype in self.structs:
                    out += self.offsets(ctype, at, label + ".")
                else:
                    out.append((label, at, ctype))
            offset += size * n
        return out

    def size(self, name):
        return self.types[name][0]

    def decode(self, name, data):
        values = {}
        for label, at, ctype in self.offsets(name):
            values[label] = struct.unpack_from("<" + self.types[ctype][2], data, at)[0]
        return values


def decode_receipt(data, layout=None):
    layout = layout or Layout()
    size = layout.size("ADMISSION_MPO_RECEIPT")
    if len(data) != size:
        raise ValueError("Wom1MpoReceipt: %d bytes, header layout is %d" % (len(data), size))
    values = layout.decode("ADMISSION_MPO_RECEIPT", data)
    want = layout.defines["ADMISSION_MPO_RECEIPT_VERSION"]
    if values["Version"] != want or values["Bytes"] != size:
        raise ValueError("Wom1MpoReceipt version %d bytes %d, header has v%d %d"
                         % (values["Version"], values["Bytes"], want, size))
    return values


def decode_timing(data):
    version, nxt, frequency = struct.unpack_from("<IiQ", data, 0)
    count = (len(data) - 16) // 16
    if version != 1 or len(data) != 16 + 16 * count or frequency == 0:
        raise ValueError("Wom1MpoTiming: unsupported layout")
    entries = []
    for i in range(count):
        qpc, pid, kind, cpu, irql, mask = struct.unpack_from("<QIBBBB", data, 16 + 16 * i)
        if kind:
            entries.append({"qpc": qpc, "id": pid, "kind": kind, "cpu": cpu,
                            "irql": irql, "mask": mask})
    entries.sort(key=lambda e: e["qpc"])
    ms = 1000.0 / frequency
    kinds = {}
    for e in entries:
        kinds[TIMING_KINDS.get(e["kind"], str(e["kind"]))] = kinds.get(
            TIMING_KINDS.get(e["kind"], str(e["kind"])), 0) + 1
    latches = [e["qpc"] for e in entries if e["kind"] == 7]
    gaps = [(b - a) * ms for a, b in zip(latches, latches[1:])]
    lags, pending = [], None
    for e in entries:
        if e["kind"] in (1, 2) and pending is None:
            pending = e["qpc"]
        elif e["kind"] in COMMITS and pending is not None:
            lags.append((e["qpc"] - pending) * ms)
            pending = None

    def stats(xs):
        if not xs:
            return {"n": 0}
        s = sorted(xs)
        return {"n": len(s), "min": round(s[0], 3), "p50": round(s[len(s) // 2], 3),
                "p95": round(s[min(len(s) - 1, int(len(s) * 0.95))], 3),
                "max": round(s[-1], 3), "over_17ms": sum(1 for x in s if x > 17.0),
                "over_34ms": sum(1 for x in s if x > 34.0)}

    span = (entries[-1]["qpc"] - entries[0]["qpc"]) * ms if entries else 0.0
    return {"next": nxt, "frequency": frequency, "entries": len(entries),
            "span_ms": round(span, 3), "kinds": kinds, "latch_gap_ms": stats(gaps),
            "set3_to_commit_ms": stats(lags)}


def read_values(path):
    raw = Path(path).read_bytes()
    out = {}
    for line in raw.decode(errors="replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in ("Wom1MpoReceipt", "Wom1MpoTiming"):
            try:
                out[parts[0]] = bytes.fromhex(parts[1])
            except ValueError:
                pass
    if not out:
        out["Wom1MpoReceipt"] = raw
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("after")
    parser.add_argument("--before")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    layout = Layout()
    after = read_values(args.after)
    if "Wom1MpoReceipt" not in after:
        print("MPO_RECEIPT absent")
        return
    a = decode_receipt(after["Wom1MpoReceipt"], layout)
    b = decode_receipt(read_values(args.before)["Wom1MpoReceipt"], layout) if args.before else None
    label = "MPO_RECEIPT_DELTA" if b else "MPO_RECEIPT"
    print(label + " v%d " % a["Version"] + " ".join(
        "%s=%d" % (k, a[k] - (b[k] if b and k not in ("Effective", "H3LeadUs") else 0))
        for k in SUMMARY if k in a))
    if b:
        moved = {k: a[k] - b[k] for k in a if a[k] != b[k] and k not in ("Version", "Bytes")}
        print("MPO_RECEIPT_CHANGED " + json.dumps(moved, sort_keys=True))
    if "Wom1MpoTiming" in after:
        print("MPO_TIMING " + json.dumps(decode_timing(after["Wom1MpoTiming"]), sort_keys=True))
    if args.json:
        print(json.dumps(a, indent=1))


if __name__ == "__main__":
    main()
