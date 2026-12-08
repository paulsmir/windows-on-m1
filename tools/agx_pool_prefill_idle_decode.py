#!/usr/bin/env python3
"""Decode the KMD receipt Wom1PoolPrefillIdle (PREFILL-IDLE, v2).

Layout: ADMISSION_POOL_PREFILL_IDLE_RECEIPT in
drivers/apple-agx/render-admission/include/render_pool_demand.h, 10 u64
(80 bytes): Version, IdleOnly, PrefillEnabled, Waits, WaitUs, MaxWaitUs,
SlabsBuiltAfterWait (v1 at the v1 offsets), then WaitsPacketBusy,
WaitsQuietWindow (their sum is Waits) and MaxSleepers (must be <= 1).  The counters are cumulative since boot; --pre prints
the deltas against an earlier dump of the same boot.

Input: a raw .bin of the value, or a kmd-receipts-<tag>.txt dump (lines
"<ValueName> <hex>").  No live registry access.  Exit 2 when the value is
missing or its size or version is wrong.
"""
import argparse
import struct
import sys

NAME = "Wom1PoolPrefillIdle"
FIELDS = ("version", "idle_only", "prefill", "waits", "wait_us",
          "max_wait_us", "slabs_built_after_wait", "waits_packet_busy",
          "waits_quiet_window", "max_sleepers")
VERSION = 2
SIZE = 8 * len(FIELDS)


class DecodeError(Exception):
    pass


def load(path):
    data = open(path, "rb").read()
    if path.endswith(".bin"):
        return data
    for line in data.decode("utf-8", "replace").splitlines():
        parts = line.split(" ", 1)
        if len(parts) == 2 and parts[0] == NAME:
            try:
                return bytes.fromhex(parts[1].strip())
            except ValueError:
                raise DecodeError("%s: %s is not hex" % (path, NAME))
    raise DecodeError("%s: no %s value" % (path, NAME))


def decode(blob):
    if len(blob) != SIZE:
        raise DecodeError("unexpected size %d (v2 is %d bytes)" % (len(blob), SIZE))
    row = dict(zip(FIELDS, struct.unpack("<%dQ" % len(FIELDS), blob)))
    if row["version"] != VERSION:
        raise DecodeError("unexpected version %d" % row["version"])
    return row


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("receipt")
    parser.add_argument("--pre", help="earlier dump of the same boot")
    args = parser.parse_args(argv)
    try:
        row = decode(load(args.receipt))
        pre = decode(load(args.pre)) if args.pre else None
    except DecodeError as error:
        print("PREFILL_IDLE_ERROR %s" % error)
        return 2
    print("PREFILL_IDLE " + " ".join("%s=%d" % (k, row[k]) for k in FIELDS))
    if pre is not None:
        print("PREFILL_IDLE_DELTA " + " ".join(
            "%s=%d" % (k, row[k] - pre[k])
            for k in ("waits", "wait_us", "slabs_built_after_wait",
                      "waits_packet_busy", "waits_quiet_window")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
