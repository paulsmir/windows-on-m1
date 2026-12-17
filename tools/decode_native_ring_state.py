#!/usr/bin/env python3
"""Decode REG_BINARY Wom1NativeRingState v1 (render_native_staging_receipt.h).

Accepts a binary file, or a kmd-receipts text dump ("Name hex" lines).
Prints one NATIVE_RING_STATE summary line, one NATIVE_RING_SLOT line per live
global ring slot with its D2 path, then the JSON record (--json only).

D2 paths for a slot still registered after its process ended:
  (i)   destroy-never-called: DestroyCalls 0, no binding left;
  (ii)  destroy-refused:      DestroyProcess called, last result not OK;
  (iii) binding-kept:         Bindings > 0 (BusyAllocations > 0: a
                              DestroyAllocation of a bound allocation was refused).
"""
import argparse
import json
from pathlib import Path
import struct

NAME = "Wom1NativeRingState"
HEAD = ["Version", "Bytes", "Sequence", "LastEvent", "LastOsProcessId", "LastResult",
        "Maps", "MapRefusedFull", "ExitUnmaps", "Unbinds", "DestroyCalls",
        "EarlyReleased", "EarlyKept", "FinalReleased", "AllocationBusyOpen",
        "AllocationBusyScanout"]
RESULTS = 16
REASONS = 8
SLOTS = 4
SLOT_U32 = ["OsProcessId", "Bytes", "Bindings", "Flags", "DestroyCalls",
            "LastDestroyResult", "LastKeepReason", "BusyAllocations"]
SLOT_FMT = "<%dIQ" % len(SLOT_U32)
SLOT_SIZE = struct.calcsize(SLOT_FMT)
HEAD_FMT = "<%dI" % (len(HEAD) + RESULTS + REASONS)
SIZE = struct.calcsize(HEAD_FMT) + SLOTS * SLOT_SIZE

EVENTS = {1: "map", 2: "map-full", 3: "unbind", 4: "exit-unmap", 5: "destroy",
          6: "early-release", 7: "early-keep", 8: "final-release",
          9: "allocation-busy", 10: "cancel"}
DESTROY = {0: "never", 1: "ok", 2: "native-busy", 3: "scene", 4: "device-refs",
           5: "context-refs", 6: "map-refs", 7: "uncertain", 8: "graph",
           9: "storage", 10: "shadow", 11: "bootstrap", 12: "handle"}
KEEP = {0: "none", 1: "not-idle", 2: "uncertain", 3: "pte", 4: "no-memory"}
FLAGS = ((1, "mapped"), (2, "closing"), (4, "preparing"), (8, "releasing"),
         (16, "ever-bound"))


def d2_path(slot):
    if slot["Bindings"]:
        return "(iii) binding-kept"
    if slot["DestroyCalls"] == 0:
        return "(i) destroy-never-called"
    if slot["LastDestroyResult"] != 1:
        return "(ii) destroy-refused"
    return "released-pending"


def decode(data):
    if len(data) != SIZE:
        raise ValueError(f"expected {SIZE} bytes, got {len(data)}")
    head = struct.unpack_from(HEAD_FMT, data, 0)
    out = dict(zip(HEAD, head[:len(HEAD)]))
    if out["Version"] != 1 or out["Bytes"] != SIZE:
        raise ValueError("unsupported version/layout")
    out["DestroyResults"] = {DESTROY.get(i, str(i)): v
                             for i, v in enumerate(head[len(HEAD):len(HEAD) + RESULTS]) if v}
    out["KeepReasons"] = {KEEP.get(i, str(i)): v
                          for i, v in enumerate(head[len(HEAD) + RESULTS:]) if v}
    out["LastEventName"] = EVENTS.get(out["LastEvent"], "unknown")
    slots = []
    offset = struct.calcsize(HEAD_FMT)
    for index in range(SLOTS):
        values = struct.unpack_from(SLOT_FMT, data, offset + index * SLOT_SIZE)
        slot = dict(zip(SLOT_U32 + ["Token"], values))
        if slot["OsProcessId"] == 0 and slot["Token"] == 0:
            continue
        slot["Index"] = index
        slot["FlagNames"] = [n for b, n in FLAGS if slot["Flags"] & b]
        slot["LastDestroyName"] = DESTROY.get(slot["LastDestroyResult"], "unknown")
        slot["LastKeepName"] = KEEP.get(slot["LastKeepReason"], "unknown")
        slot["D2Path"] = d2_path(slot)
        slots.append(slot)
    out["Slots"] = slots
    return out


def lines(state):
    yield ("NATIVE_RING_STATE seq %d last %s pid %d result %d maps %d full %d exit_unmaps %d "
           "unbinds %d destroys %d early_released %d early_kept %d final_released %d "
           "alloc_busy open %d scanout %d live_slots %d destroy_results %s keep %s" % (
               state["Sequence"], state["LastEventName"], state["LastOsProcessId"],
               state["LastResult"], state["Maps"], state["MapRefusedFull"],
               state["ExitUnmaps"], state["Unbinds"], state["DestroyCalls"],
               state["EarlyReleased"], state["EarlyKept"], state["FinalReleased"],
               state["AllocationBusyOpen"], state["AllocationBusyScanout"],
               len(state["Slots"]), json.dumps(state["DestroyResults"], sort_keys=True),
               json.dumps(state["KeepReasons"], sort_keys=True)))
    for slot in state["Slots"]:
        yield ("NATIVE_RING_SLOT %d pid %d bytes 0x%x bindings %d flags %s destroys %d "
               "last_destroy %s keep %s busy_allocations %d D2 %s" % (
                   slot["Index"], slot["OsProcessId"], slot["Bytes"], slot["Bindings"],
                   "+".join(slot["FlagNames"]) or "none", slot["DestroyCalls"],
                   slot["LastDestroyName"], slot["LastKeepName"],
                   slot["BusyAllocations"], slot["D2Path"]))


def read(path):
    raw = path.read_bytes()
    if len(raw) == SIZE:
        return raw
    for line in raw.decode(errors="replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == NAME:
            return bytes.fromhex(parts[1])
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    raw = read(args.path)
    if raw is None:
        print("NATIVE_RING_STATE absent")
        return
    state = decode(raw)
    for line in lines(state):
        print(line)
    if args.json:
        print(json.dumps(state, indent=2))


if __name__ == "__main__":
    main()
