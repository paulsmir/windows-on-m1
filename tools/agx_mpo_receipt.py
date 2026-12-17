#!/usr/bin/env python3
"""Wom1MpoReceipt decoder for package 30.0.3018.0 (source 2b8853a91, ADMISSION_MPO_RECEIPT v9, 1968 bytes) and the B24 P3
verdict of KIT-C2PE2 (architect 2026-12-02; thresholds registered here before any data).

The receipt is the whole Context->Mpo counter block, copied at PASSIVE_LEVEL and published at most once a second (receipts.c
AdmissionRecordMpo / AdmissionRecordMpoPeriodic, from DxgkDdiPresent and from the MPO publish work item). OFFSETS are the C
offsetof of every LONG field (first element for arrays) of the struct at 2b8853a91 compiled on the host; the test
tests/test_agx_mpo_receipt.py recompiles that struct from git and fails on any size or offset change.

Usage:
  agx_mpo_receipt.py snap KMD-RECEIPTS.txt [FIELD ...]          decode the Wom1MpoReceipt line of one kmd-receipts dump
  agx_mpo_receipt.py p3 BEFORE.txt AFTER.txt --seconds S        one arm: deltas, freshness gate, P3 reading

P3 (B24-LATEST-WINS-FLIP.md, registered before data): rate = delta H3SameLayerBusyL1 / S over the GM off arm.
  rate >= 2.0 /s   LATEST_WINS_ARM   (a quarter of the ~8 /s loss: a latest-wins arm is justified)
  rate <  0.5 /s   LEAD_ARM          (latest-wins is not the GM lever; the shorter lead is the next variable)
  otherwise        INCONCLUSIVE
Freshness gate: PublishWorkerRuns AND Set3Calls must both advance between the two snapshots, and both snapshots must decode
(version 9, Bytes 1968); otherwise INVALID (a stale receipt would read as 0 /s, i.e. a false LEAD_ARM).
Context, printed with every verdict: delta H3SameLayerBusyL0, HoldBusy, HoldMerges, H3NoLatchFramesL1, H3HeldAtLatch per second.
"""
import argparse
import struct
import sys

VERSION, SIZE = 9, 1968
SOURCE_COMMIT = "2b8853a913b78e8dde7afbce3e2f8403bebc1545"
OFFSETS = {
    "Version": 0, "Bytes": 4, "SwitchSet": 8, "BrokerAdvertised": 12, "Effective": 16, "ContractVersion": 20,
    "CapsCalls": 24, "Check3Calls": 28, "Check3Supported": 32, "Check3Unsupported": 36, "LastCheck3Reason": 40,
    "LastCheck3FailingPlane": 44, "LastCheck3Planes": 48, "Check3Reasons": 52, "Set3Calls": 212,
    "TwoPlaneCommits": 216, "RemovalCommits": 220, "V2Presents": 224, "PlaneOffCompletions": 228,
    "TwoPlaneLatches": 232, "RemovalLatches": 236, "Set3TableRefusals": 240, "LastSet3TableReason": 244,
    "Set3Refusals": 248, "Busy": 252, "NotVisible": 256, "TransportFailures": 260, "BrokerRefusals": 264,
    "LastBrokerRefusal": 268, "LastRefusalCount": 272, "Slot1Retires": 392, "Slot1RetireFailures": 396,
    "Slot1RetireRefusals": 400, "LastSlot1RetireStage": 404, "ScalingSupported": 408, "CapsStretchRgb": 412,
    "CapsMaxStretchBits": 416, "CapsMaxShrinkBits": 420, "Check3ScaledSupported": 424, "Check3ScaledRefused": 428,
    "LastScaledReason": 432, "LastScaledStretchQuality": 436, "LastScaledSourceSize": 440,
    "LastScaledDestinationSize": 444, "LastScaledFactorX": 448, "LastScaledFactorY": 452,
    "ScaledTwoPlaneCommits": 456, "OnePlaneRecordCommits": 460, "ScaledOnePlaneCommits": 464, "ClipChecks": 468,
    "ClipHandleChanges": 472, "ClipOverflow": 476, "ClipOnePlane": 480, "LastClipHandle": 484, "ClipReadSwitch": 776,
    "ClipReads": 780, "ClipNotPlaced": 784, "ClipNotEligible": 788, "ClipZero1x1": 792, "ClipNonZero1x1": 796,
    "ClipStraight": 800, "QpcFrequencyKhz": 804, "ReadTicks1x1": 808, "ReadTicksOther": 824, "ClipSampleCount": 840,
    "ClipLastSampleMs": 844, "PublishAboveDispatch": 1520, "PublishAtOrBelowDispatch": 1524, "Set3MaxIrql": 1528,
    "PublishWorkerRuns": 1532, "Set3StretchQuality": 1536, "LastSet3StretchQuality": 1552,
    "Set3RefusedAfterSupport": 1556, "LastSet3RefusedAfterSupportReason": 1560, "LastBusyPresentId": 1564,
    "LastBusyPresentId1": 1568, "BusyOutstanding": 1572, "NextSuccessPresentId": 1576, "BusyThenSameLatched": 1580,
    "BusyThenSuperseded": 1584, "S3BusyNoRuntime": 1588, "S3BusyNotVisible": 1592, "S3BusyNotQualified": 1596,
    "S3BusyTransport": 1600, "LastTransportResult": 1604, "S3BusyBrokerRejected": 1608, "S3BusyBuild": 1612,
    "S3BusyLegacy": 1616, "LastLegacyStatus": 1620, "ConsecutiveBusy": 1624, "MaxConsecutiveBusy": 1628,
    "LoneChecksSupported": 1632, "LoneChecksRefused": 1636, "LoneCommits": 1640, "ScaledLoneCommits": 1644,
    "LastForm": 1648, "ToLone": 1652, "FromLone": 1656, "HoldMerges": 1660, "HoldBusy": 1664, "HoldContended": 1668,
    "HoldCommits": 1672, "HoldCommitRetries": 1676, "HoldDropped": 1680, "AcceptedIds0": 1684, "AcceptedIds1": 1688,
    "ReportedIds0": 1692, "ReportedIds1": 1696, "H2Set3MergedFirst": 1700, "H2Set3MergedSecond": 1704,
    "H2CommitsFromDpc": 1708, "H2CommitsFromLatch": 1712, "H2CommitsFromTick": 1716, "H2TwoLayerCommits": 1720,
    "H2MaxSet3ToCommitUs": 1724, "VidMmSegment2Kib": 1728, "PoolKib": 1732, "ScratchOffsetKib": 1736,
    "ScratchReady": 1740, "ScratchNonZeroBytes": 1744, "ScratchCommits": 1748, "CropCommits": 1752,
    "ScratchSkippedWrites": 1756, "ScratchCopyTicks": 1760, "H3CommitsDeadline": 1776, "H3CommitsLate": 1780,
    "H3TimerArms": 1784, "H3DeadlineErrN": 1788, "H3DeadlineErrMinUs": 1792, "H3DeadlineErrMaxUs": 1796,
    "H3DeadlineErrSumUs": 1800, "H3MissedVblanks": 1804, "H3LeadUs": 1808, "H3PhaseL0": 1812, "H3PhaseL1": 1848,
    "H3HeldAtLatch": 1884, "H3SameLayerBusyL0": 1888, "H3SameLayerBusyL1": 1892, "H3NoLatchFramesL0": 1896,
    "H3NoLatchFramesL1": 1900, "H3MaxNoLatchRunL0": 1904, "H3MaxNoLatchRunL1": 1908, "H3MissedDeadline": 1912,
    "H3StaleReference": 1916, "H3MadeMinUs": 1920, "H3MissMaxUs": 1924, "H3TickReference": 1928,
    "H3TickOffsetUs": 1932, "H3TickPairsRejected": 1936, "SwapFailures": 1940, "SwapRetries": 1944,
    "SwapRetryLatched": 1948, "SwapRetryExhaustedReported": 1952, "LastSwapFailureResult": 1956,
    "ForeignErrors": 1960,
}

LATEST_WINS_MIN, LEAD_MAX = 2.0, 0.5
CONTEXT = ("H3SameLayerBusyL0", "HoldBusy", "HoldMerges", "H3NoLatchFramesL1", "H3HeldAtLatch")


def from_receipts(path):
    """bytes of the Wom1MpoReceipt value in a kmd-receipts dump ('Wom1MpoReceipt <hex>'), or None"""
    with open(path, errors="ignore") as fh:
        for line in fh:
            if line.startswith("Wom1MpoReceipt ") or line.startswith("Wom1MpoReceipt="):
                h = line.split(None, 1)[1] if " " in line else line.split("=", 1)[1]
                h = "".join(h.split()).lstrip("=")
                try:
                    return bytes.fromhex(h)
                except ValueError:
                    return None
    return None


def decode(b):
    """dict of every field, or raises ValueError (absent, wrong size, wrong version or Bytes)"""
    if b is None:
        raise ValueError("no Wom1MpoReceipt")
    if len(b) != SIZE:
        raise ValueError(f"Wom1MpoReceipt has {len(b)} bytes, v9 of {SOURCE_COMMIT[:9]} has {SIZE}")
    d = {n: struct.unpack_from("<i", b, o)[0] for n, o in OFFSETS.items()}
    if d["Version"] != VERSION or d["Bytes"] != SIZE:
        raise ValueError(f"Wom1MpoReceipt version {d['Version']} bytes {d['Bytes']} (want {VERSION} / {SIZE})")
    return d


def p3(before, after, seconds):
    """(reading, facts)"""
    f = {"seconds": seconds}
    try:
        a, b = decode(before), decode(after)
    except ValueError as e:
        return "INVALID", {"why": str(e)}
    if seconds <= 0:
        return "INVALID", {"why": f"arm length {seconds} s"}
    d = {n: b[n] - a[n] for n in ("H3SameLayerBusyL1", "PublishWorkerRuns", "Set3Calls") + CONTEXT}
    f.update({f"d_{n}": v for n, v in d.items()})
    if d["PublishWorkerRuns"] <= 0 or d["Set3Calls"] <= 0:
        f["why"] = "stale receipt: PublishWorkerRuns or Set3Calls did not advance within the arm"
        return "INVALID", f
    rate = d["H3SameLayerBusyL1"] / seconds
    f["rate_L1_per_s"] = round(rate, 3)
    f.update({f"rate_{n}_per_s": round(d[n] / seconds, 3) for n in CONTEXT})
    if rate >= LATEST_WINS_MIN:
        return "LATEST_WINS_ARM", f
    if rate < LEAD_MAX:
        return "LEAD_ARM", f
    return "INCONCLUSIVE", f


def main(argv=None):
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("snap"); s.add_argument("file"); s.add_argument("fields", nargs="*")
    q = sub.add_parser("p3"); q.add_argument("before"); q.add_argument("after"); q.add_argument("--seconds", type=float, required=True)
    a = ap.parse_args(argv)
    if a.cmd == "snap":
        try:
            d = decode(from_receipts(a.file))
        except ValueError as e:
            print(f"MPO_RECEIPT INVALID ({e})")
            return 2
        names = a.fields or ("Set3Calls", "PublishWorkerRuns", "H3SameLayerBusyL1") + CONTEXT
        print("MPO_RECEIPT " + " ".join(f"{n}={d[n]}" for n in names))
        return 0
    r, f = p3(from_receipts(a.before), from_receipts(a.after), a.seconds)
    print("MPO_P3_FACTS " + " ".join(f"{k}={v}" for k, v in f.items()))
    print(f"MPO_P3_VERDICT {r} (thresholds: >= {LATEST_WINS_MIN} /s latest-wins arm, < {LEAD_MAX} /s lead arm)")
    return 0 if r in ("LATEST_WINS_ARM", "LEAD_ARM", "INCONCLUSIVE") else 2


if __name__ == "__main__":
    sys.exit(main())
