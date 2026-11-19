#!/usr/bin/env python3
"""Decode AppleSmc receipts from `reg query` output (PWR-B0 bench gate).

Input: the text of
  reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\APPL0008\\0\\Device Parameters"
Layouts: drivers/power/applesmc/windows/include/applesmc_ioctl.h
  APPLESMC_TELEMETRY v3..v6, APPLESMC_START_RECEIPT v1..v2.

Usage:
  smc_receipt_decode.py FILE            print the decoded fields
  smc_receipt_decode.py FILE --b0-gate  also check the PWR-B0 default-path gate; exit 1 on FAIL
  smc_receipt_decode.py --selftest
"""
import re
import struct
import sys

KEYS = ("B0AV B0AC B0AP BUIC B0RM B0FC B0DC B0AT B0CT B0TE B0TF BNCB BITV BBAD BSFC BCF0 "
        "CHCE CHCC CHIS CHNC CH0R ACSt AC-i ACPW CHWA CHLS CHSC").split()
VERDICT = {0: "unchecked", 1: "absent", 2: "not-readable", 3: "size", 4: "type", 5: "usable",
           6: "live-ok", 7: "live-fail"}
PATH = {0: "none", 1: "live", 2: "woken", 3: "live-fault", 4: "wake-failed", 5: "no-answer"}
CHARGE = {0: "unknown", 1: "discharging", 2: "charging", 3: "not-charging", 4: "full"}
QUIESCE = {0: "none", 1: "not-owned", 2: "skipped", 3: "ok", 4: "failed"}

T_HEAD = ("Magic Version LastStartStatus RtkPhase RtkFault RtkFlags RtkVersion").split()
T_MID = ("KeyCount BatteryUsable Bcf0Size Polls Commands Timeouts Errors IdMismatch MboxFull "
         "Notifications KeysChecked KeysUsable KeysMismatch SyslogAcks IoreportAcks UnknownMsgs "
         "BatteryTag AllowRtkitWake InD0 PowerState Capacity FullCapacity DesignCapacity Voltage "
         "Rate TemperatureDk EstimatedTimeS CycleCount Percent ChargeState ChargeLimitPct Healthy "
         "RawPresent").split()
T_V3 = ("InterruptPresent IsrCalls IsrMessages IsrSpurious RingDropped EventsSeen EventsUnknown "
        "ButtonsEnabled LidPresent PwrPresent LidClosed LidChanges PwrPresses ButtonPolls "
        "ButtonReadErrors LidReported PwrReported SweepDiscarded SweepMgmt").split()
T_V5 = "StartMode BringUpPath StartDurationUs QuiesceResult".split()
T_V6 = "SentMgmt SentSystem SentSmc WakeFallback".split()
T_V7 = "ProbeMisses LastResult CapacityPct TelemetryWrites IdFallback".split()
R_V1 = ("Magic Version StartCount Mode Path ClientStatus NtStatus DurationUs RtkPhase RtkFault "
        "RtkFlags Commands Timeouts KeysUsable BatteryUsable PrevQuiesce").split()
R_V2 = ("WakeFallback SentMgmt SentSystem SentSmc PowerState Capacity FullCapacity "
        "DesignCapacity ChargeState Percent").split()
SIGNED = {"LastStartStatus", "Rate", "ClientStatus", "NtStatus"}


def _u32s(b, off, names):
    out = {}
    for i, n in enumerate(names):
        v = struct.unpack_from("<i" if n in SIGNED else "<I", b, off + 4 * i)[0]
        out[n] = v
    return out, off + 4 * len(names)


def decode_telemetry(b):
    t, off = _u32s(b, 0, T_HEAD)
    if t["Magic"] != 0x31434D53:
        raise ValueError("not SMC1 telemetry")
    t["Shmem"] = struct.unpack_from("<Q", b, 32)[0]
    mid, off = _u32s(b, 40, T_MID)
    t.update(mid)
    off = (off + 7) // 8 * 8
    t["Raw"] = {KEYS[i]: struct.unpack_from("<q", b, off + 8 * i)[0] for i in range(27)}
    off += 8 * 27
    v = t["Version"]
    if v >= 3:
        x, off = _u32s(b, off, T_V3)
        t.update(x)
    if v >= 4:
        x, off = _u32s(b, off, ["KeysNegative", "BatteryDeclSigned"])
        t.update(x)
        ki = {}
        for i in range(27):
            typ, size, flags, verdict, result = struct.unpack_from("<IBBBB", b, off + 8 * i)
            ki[KEYS[i]] = (typ.to_bytes(4, "big").decode("latin1"), size, flags,
                           VERDICT.get(verdict, verdict), result)
        t["KeyInfo"] = ki
        off += 8 * 27
    if v >= 5:
        x, off = _u32s(b, off, T_V5)
        t.update(x)
    if v >= 6:
        x, off = _u32s(b, off, T_V6)
        t.update(x)
    if v >= 7:
        x, off = _u32s(b, off, T_V7)
        t.update(x)
    return t


def decode_receipt(b):
    r, off = _u32s(b, 0, R_V1)
    if r["Magic"] != 0x30424D53:
        raise ValueError("not SMB0 start receipt")
    if r["Version"] >= 2:
        x, off = _u32s(b, off, R_V2)
        r.update(x)
    return r


def parse_reg(text):
    vals = {}
    for m in re.finditer(r"^\s+(\S+)\s+(REG_BINARY|REG_DWORD)\s+(\S+)", text, re.M):
        name, typ, data = m.groups()
        vals[name] = bytes.fromhex(data) if typ == "REG_BINARY" else int(data, 16)
    return vals


def b0_gate(vals):
    """PWR-B0 default path: live, no RTKit management message, battery in mWh."""
    fails = []
    t = decode_telemetry(vals["SmcTelemetry"])
    r = decode_receipt(vals["StartReceipt"]) if "StartReceipt" in vals else None
    need = [("telemetry Version >= 6", t["Version"] >= 6),
            ("Errors 0 (runtime; v7 counts probe misses apart)", t["Version"] < 7 or t["Errors"] == 0),
            ("LastStartStatus 0", t["LastStartStatus"] == 0),
            ("RtkPhase 4 (READY)", t["RtkPhase"] == 4),
            ("RtkFlags LIVE (0x200)", bool(t["RtkFlags"] & 0x200)),
            ("RtkFlags not WOKEN (0x400)", not t["RtkFlags"] & 0x400),
            ("RtkFault 0", t["RtkFault"] == 0),
            ("SentMgmt 0", t.get("SentMgmt") == 0),
            ("StartMode 1 (standing)", t.get("StartMode") == 1),
            ("BringUpPath 1 (live)", t.get("BringUpPath") == 1),
            ("WakeFallback 0", t.get("WakeFallback") == 0),
            ("capacity in mWh (not relative)", not t["PowerState"] & 0x40000000
             and t["DesignCapacity"] > 100 and t["FullCapacity"] > 100),
            ("StartReceipt present", r is not None)]
    if r is not None:
        need += [("receipt Path 1", r["Path"] == 1), ("receipt SentMgmt 0", r.get("SentMgmt") == 0),
                 ("receipt NtStatus 0", r["NtStatus"] == 0)]
    for label, ok in need:
        if not ok:
            fails.append(label)
    return fails, t, r


def show(vals):
    if "SmcTelemetry" in vals:
        t = decode_telemetry(vals["SmcTelemetry"])
        keep = {k: v for k, v in t.items() if k not in ("Raw", "KeyInfo")}
        keep["ChargeState"] = CHARGE.get(t["ChargeState"], t["ChargeState"])
        if "BringUpPath" in t:
            keep["BringUpPath"] = PATH.get(t["BringUpPath"], t["BringUpPath"])
            keep["QuiesceResult"] = QUIESCE.get(t["QuiesceResult"], t["QuiesceResult"])
        print("TELEMETRY", " ".join(f"{k}={v:#x}" if k in ("RtkFlags", "Shmem", "LastStartStatus")
                                    and isinstance(v, int) else f"{k}={v}" for k, v in keep.items()))
        if "KeyInfo" in t:
            print("KEYS", " ".join(f"{k}:{vi[3]}/{vi[1]}" + (f"/r{vi[4]:#x}" if vi[4] else "")
                                   for k, vi in t["KeyInfo"].items()))
    if "StartReceipt" in vals:
        r = decode_receipt(vals["StartReceipt"])
        r["Path"] = PATH.get(r["Path"], r["Path"])
        r["PrevQuiesce"] = QUIESCE.get(r["PrevQuiesce"], r["PrevQuiesce"])
        if "ChargeState" in r:
            r["ChargeState"] = CHARGE.get(r["ChargeState"], r["ChargeState"])
        print("START_RECEIPT", " ".join(f"{k}={v}" for k, v in r.items()))
    for k in ("StartCount", "QuiesceReceipt", "SmcStartMode", "SmcWakeFallback", "AllowRtkitWake"):
        if k in vals:
            print(f"{k}={vals[k]}")


def selftest():
    # EXP2734 v3 blob (truncated to the v3 layout) decodes to the recorded values.
    head = struct.pack("<7I", 0x31434D53, 3, 0, 4, 0, 0x43B, 12) + b"\0" * 4
    b = bytearray(head + struct.pack("<Q", 0x23FE5C000))
    mid = [0] * len(T_MID)
    mid[T_MID.index("KeysUsable")] = 17
    mid[T_MID.index("Percent")] = 100
    b += struct.pack(f"<{len(T_MID)}I", *mid)
    b += b"\0" * ((8 - len(b) % 8) % 8) + b"\0" * (8 * 27) + b"\0" * (4 * len(T_V3))
    t = decode_telemetry(bytes(b))
    assert t["KeysUsable"] == 17 and t["Percent"] == 100 and t["RtkFlags"] == 0x43B
    assert t["Shmem"] == 0x23FE5C000
    # v6 + receipt v2: a passing default path
    v6 = bytearray(b)
    struct.pack_into("<I", v6, 4, 6)
    struct.pack_into("<I", v6, 20, 0x23B)  # LIVE, not WOKEN
    pw = 40 + 4 * T_MID.index("PowerState")
    struct.pack_into("<I", v6, pw, 1)
    struct.pack_into("<I", v6, 40 + 4 * T_MID.index("FullCapacity"), 40481)
    struct.pack_into("<I", v6, 40 + 4 * T_MID.index("DesignCapacity"), 49954)
    v6 += b"\0" * 8 + b"\0" * (8 * 27) + struct.pack("<4I", 1, 1, 1234, 1)
    v6 += struct.pack("<4I", 0, 0, 40, 0)
    rv = struct.pack("<16I", 0x30424D53, 2, 1, 1, 1, 0, 0, 1234, 4, 0, 0x23B, 40, 0, 20, 0, 0)
    rv += struct.pack("<10I", 0, 0, 0, 40, 1, 40481, 40481, 49954, 4, 100)
    vals = {"SmcTelemetry": bytes(v6), "StartReceipt": rv}
    fails, _, _ = b0_gate(vals)
    assert not fails, fails
    v6m = bytearray(v6)
    struct.pack_into("<I", v6m, len(v6m) - 16, 3)  # SentMgmt 3
    fails, _, _ = b0_gate({"SmcTelemetry": bytes(v6m), "StartReceipt": rv})
    assert "SentMgmt 0" in fails
    text = ("    SmcTelemetry    REG_BINARY    " + bytes(v6).hex().upper() + "\n"
            "    StartCount    REG_DWORD    0x2\n")
    assert parse_reg(text)["StartCount"] == 2
    print("smc_receipt_decode selftest OK")


def main(argv):
    if "--selftest" in argv:
        selftest()
        return 0
    vals = parse_reg(open(argv[1], encoding="utf-8", errors="replace").read())
    show(vals)
    if "--b0-gate" in argv:
        fails, _, _ = b0_gate(vals)
        print("B0_GATE PASS" if not fails else "B0_GATE FAIL " + "; ".join(fails))
        return 0 if not fails else 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
