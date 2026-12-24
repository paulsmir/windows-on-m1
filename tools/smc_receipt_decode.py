#!/usr/bin/env python3
"""Decode AppleSmc receipts from `reg query` output (PWR-B0 bench gate).

Input: the text of
  reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\APPL0008\\0\\Device Parameters"
Layouts: drivers/power/applesmc/windows/include/applesmc_ioctl.h
  APPLESMC_TELEMETRY v3..v6, APPLESMC_START_RECEIPT v1..v2.

Usage:
  smc_receipt_decode.py FILE            print the decoded fields
  smc_receipt_decode.py FILE --b0-gate --boot-id ID --start-count N --device-status STATUS
        check the PWR-B0 default-path gate for THIS boot and THIS device start; exit 1 on FAIL.
        ID: Windows' boot sequence number of the running boot, KUSER_SHARED_DATA.BootId, read in
        the guest with  [Runtime.InteropServices.Marshal]::ReadInt32([IntPtr]0x7FFE02C4)
        (offset 0x2c4, pinned by the driver's C_ASSERT against the WDK); N: the StartCount the
        receipt must carry (the previous start's + 1); STATUS: the pnputil device status text
        ("Started" required). Missing arguments, a receipt from another boot or start, a
        receipt that is only STARTED, or a receipt older than v4 FAIL (EXP2788: boot 2 judged on
        boot 1's receipts; EXP2794: the wall clock is not corrected yet when the driver starts on
        a cold boot, so the identity no longer uses it).
  smc_receipt_decode.py --zone-gate TYPEPERF.csv --zone TZCP --psv 3832 --tc1 1 --tc2 1 --mtl 50
        --utc-offset-min 60 --block NAME cpu|gm HH:MM:SS HH:MM:SS [--block ...]
        PWR11 zone controller predicates (architect 2026-11-27, replaces predicate 6 for runs after
        EXP2995): law conformance, per-run step bound, stability (CPU blocks). Block times in UTC;
        the typeperf timestamps are local = UTC + offset. Exit 1 when any block FAILs, else 2 when
        any block is INCONCLUSIVE (CPU block with < 80 % of engaged samples judgeable), else 0.
  smc_receipt_decode.py AFTER --lid-gate BEFORE --mode observe|lid --changes N   (PWR12 lid counters)
  smc_receipt_decode.py --selftest
"""
import datetime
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
T_V8 = "BootTimeUnix StartCount".split()
T_V9 = "BootId CapacityPermille SinceBootMs".split()
T_V10 = "KeyAccess KeyRequests KeyCommands KeyRefused KeyTimeouts KeyDisabled KeyErrors".split()
T_V11 = ("RxMessages TimeoutsAbsent TimeoutsTx RetriesOk RetriesFailed KeyRetriesOk ThermalTimeouts "
         "ThermalRetriesOk TimeoutRecordCount").split()
TO_REC = ("Seq ElapsedUs MsgType KeyClass TxWritten Outcome A2iBefore A2iAfter A2iAtTimeout "
          "I2aAtTimeout TxTotal RxTotal RxSinceSend IrqSinceSend LateDrained").split()
TO_RECORDS = 8
TO_DET = ("Seq WriteUs FullWaitUs A2iPrevOk I2aPrevOk PrevOkAgeUs ProbeA2i ProbeI2a ProbeDelayUs "
          "RetryA2iBefore RetryA2iAfter RetryI2aAfter RetryWriteUs RetryFullWaitUs RetryA2iReply "
          "RetryI2aReply RetryReplyUs").split()
TO_DET13 = TO_DET + "SendUsLo SendUsHi RetryOffsetUs Key Caller".split()
CALLER = {0: "unknown", 1: "keypath", 2: "thermal", 3: "battery", 4: "events", 5: "start"}
SMC_WINDOW_US = 500000  # architect 2026-11-27 (0.1.0.23 gate): the SMC must have had 500 ms after the write
TO_OUTCOME = {0: "not-retried", 1: "retry-ok", 2: "retry-failed", 3: "is-retry"}
MBOX_EMPTY = 1 << 17
ABSENT_PER_COMMANDS = 10000  # architect 2026-11-27: at most 1 absent reply per 10 000 commands
R_V1 = ("Magic Version StartCount Mode Path ClientStatus NtStatus DurationUs RtkPhase RtkFault "
        "RtkFlags Commands Timeouts KeysUsable BatteryUsable PrevQuiesce").split()
R_V2 = ("WakeFallback SentMgmt SentSystem SentSmc PowerState Capacity FullCapacity "
        "DesignCapacity ChargeState Percent").split()
R_V3 = "BootTimeUnix State".split()
R_V4 = "BootId SinceBootMs".split()
RECEIPT_STARTED, RECEIPT_RESULT = 1, 2
BOOT_TOLERANCE_S = 30
# PWR11 thermal sensor receipt (APPLESMC_SENSOR_RECEIPT v1, "SensorReceipt" on each APPL0009 devnode)
SENSOR_V1 = ("Magic Version Uid Key Size Type PollMs ConfigStatus ReportedDk LastValidDk FailsafeDk "
             "Failsafe Ticks Valid Invalid FailsafeEntries FailsafeTicks CrtSuppressed ReadOk "
             "ReadRefused ReadSmcError ReadNoSmc ReadUndecoded LastRefusal WaitRequests WaitImmediate "
             "WaitQueued WaitSatisfied WaitExpired WaitBad BootId SinceBootMs Writes").split()
SENSOR_CFG = {0: "ok", 1: "dsd-eval", 2: "missing", 3: "invalid"}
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
    if v >= 8:
        x, off = _u32s(b, off, T_V8)
        t.update(x)
    if v >= 9:
        x, off = _u32s(b, off, T_V9)
        t.update(x)
    if v >= 10:
        x, off = _u32s(b, off, T_V10)
        t.update(x)
    if v >= 11:
        x, off = _u32s(b, off, T_V11)
        t.update(x)
        recs = []
        for i in range(TO_RECORDS):
            r, off = _u32s(b, off, TO_REC)
            if r["Seq"]:
                recs.append(r)
        t["TimeoutRecords"] = recs
    if v >= 12:
        det = {}
        for i in range(TO_RECORDS):
            r, off = _u32s(b, off, TO_DET13 if v >= 13 else TO_DET)
            if v >= 13:
                r["SendUs"] = r["SendUsLo"] | (r["SendUsHi"] << 32)
            if r["Seq"]:
                det[r["Seq"]] = r
        for r in t["TimeoutRecords"]:
            if r["Seq"] in det:
                r["Detail"] = det[r["Seq"]]
    return t


def timeline_line(t, r):
    """0.1.0.23: absolute times of one timeout (interrupt time since boot; UTC via BootTimeUnix,
    informative: the driver takes BootTimeUnix at start, before a cold-boot clock correction)."""
    d = r["Detail"]
    s0 = d["SendUs"]

    def at(us):
        utc = datetime.datetime.fromtimestamp(t.get("BootTimeUnix", 0) + us / 1e6, datetime.timezone.utc)
        return f"{us / 1e6:.6f}s({utc.strftime('%H:%M:%S.%f')[:-3]}Z)"
    key = d["Key"].to_bytes(4, "big").decode("latin1") if d["Key"] else "-"
    parts = [f"TIMEOUT_TIME seq={r['Seq']} key={key} caller={CALLER.get(d['Caller'], d['Caller'])}",
             f"send={at(s0)}", f"write={at(s0 + d['WriteUs'])}", f"timeout={at(s0 + r['ElapsedUs'])}",
             f"smc_window_us={smc_window_us(r)}"]
    if d["RetryOffsetUs"]:
        parts.append(f"retry_send={at(s0 + d['RetryOffsetUs'])}")
        if d["RetryReplyUs"]:
            parts.append(f"retry_reply={at(s0 + d['RetryOffsetUs'] + d['RetryReplyUs'])}")
    return " ".join(parts)


def mbox_ctrl(w):
    """ASC mailbox CONTROL word, fields from m1n1 proxyclient hw/asc.py R_MBOX_CTRL."""
    return {"cnt": (w >> 20) & 15, "ovf": (w >> 18) & 1, "empty": (w >> 17) & 1,
            "full": (w >> 16) & 1, "r": (w >> 12) & 15, "w": (w >> 8) & 15, "en": w & 1}


def ctrl_str(w):
    c = mbox_ctrl(w)
    return (f"{w:#x}[cnt{c['cnt']} r{c['r']} w{c['w']}" + (" E" if c["empty"] else "") +
            (" F" if c["full"] else "") + (" OVF" if c["ovf"] else "") + "]")


def a2i_pointer_note(before, after):
    """One write between the two reads: WPTR advances by one (mod 16) and RPTR does not go
    backwards. Anything else means the FIFO pointers were reset or moved by someone else."""
    b, a = mbox_ctrl(before), mbox_ctrl(after)
    if a["w"] == (b["w"] + 1) % 16 and (a["r"] - b["r"]) % 16 <= 1:
        return "a2i_ptr=ok"
    return f"a2i_ptr=JUMP(r{b['r']}w{b['w']}->r{a['r']}w{a['w']})"


def discriminate(r):
    """0.1.0.22: what happened to the original message (EXP2995 question)."""
    d = r.get("Detail")
    if not d or r["Outcome"] not in (1, 2) or not d["ProbeDelayUs"]:
        return None
    at, pr = mbox_ctrl(r["A2iAtTimeout"]), mbox_ctrl(d["ProbeA2i"])
    ra, rr = mbox_ctrl(d["RetryA2iAfter"]), mbox_ctrl(d["RetryA2iReply"])
    if pr["ovf"] or ra["ovf"]:
        return "OVERWRITE (A2I overflow bit: a write while full)"
    if not r["TxWritten"]:
        return "NOT_WRITTEN (A2I full to the deadline)"
    if at["cnt"] == 0 and at["empty"]:
        return "TAKEN_NO_REPLY (SMC took the original before the deadline and never answered)"
    if pr["cnt"] == 0 and pr["empty"]:
        return "TAKEN_LATE_NO_REPLY (queued at the timeout, taken within the probe window, never answered)"
    if pr["cnt"] >= 1 and ra["cnt"] >= pr["cnt"] + 1:
        tail = ("both drained at the retry's reply: the SMC took the original and answered only the retry"
                if d["RetryReplyUs"] and rr["cnt"] == 0 else
                "retry answered with A2I still non-empty" if d["RetryReplyUs"] else "retry not answered")
        return f"QUEUED_AT_RETRY (original still in A2I when the retry was written; {tail})"
    return f"UNCLASSIFIED (at_timeout cnt{at['cnt']} probe cnt{pr['cnt']} retry_after cnt{ra['cnt']})"


def smc_window_us(r):
    """Time the SMC had between our write landing and the timeout decision (v12+)."""
    d = r.get("Detail")
    if not d or not r["TxWritten"]:
        return None
    return r["ElapsedUs"] - d["WriteUs"]


def retry_gate_0123(t):
    """0.1.0.23 runs (architect, fixed 2026-11-27): the v11 totals except TimeoutsTx, and per
    timeout a class instead of 'TX accepted, no RX'. TAKEN_NO_REPLY / TAKEN_LATE_NO_REPLY with
    the retry OK, and QUEUED_AT_RETRY when the SMC had >= 500 ms (reported as an SMC stall), are
    allowed up to 1 per 10 000 commands. Any timeout where the SMC had < 500 ms after the write
    fails (the deadline fix did not hold); every other class fails. Returns (fails, notes)."""
    fails, notes = [], []
    for label, ok in (("KeyErrors 0", t["KeyErrors"] == 0),
                      ("KeyDisabled 0 (no hold-off)", t["KeyDisabled"] == 0),
                      ("IdMismatch 0", t["IdMismatch"] == 0),
                      ("RetriesFailed 0", t["RetriesFailed"] == 0),
                      ("KeyRefused 0", t["KeyRefused"] == 0),
                      ("every timeout has a record (<= 8)", t["TimeoutRecordCount"] <= TO_RECORDS
                       and len(t["TimeoutRecords"]) == t["TimeoutRecordCount"])):
        if not ok:
            fails.append(label)
    allowed = 0
    for r in t["TimeoutRecords"]:
        w = smc_window_us(r)
        cls = discriminate(r) or ""
        if w is not None and w < SMC_WINDOW_US:
            fails.append(f"timeout {r['Seq']}: SMC had {w} us after the write (< {SMC_WINDOW_US}; deadline fix did not hold)")
            continue
        if r["Outcome"] == 1 and cls.startswith(("TAKEN_NO_REPLY", "TAKEN_LATE_NO_REPLY")):
            allowed += 1
            notes.append(f"timeout {r['Seq']}: {cls.split(' ')[0]} recovered (SMC window {w} us)")
        elif r["Outcome"] == 1 and cls.startswith("QUEUED_AT_RETRY"):
            allowed += 1
            notes.append(f"timeout {r['Seq']}: SMC_STALL (QUEUED_AT_RETRY, SMC window {w} us) - report with the timeline")
        else:
            fails.append(f"timeout {r['Seq']}: class {cls.split(' ')[0] or 'none'} outcome "
                         f"{TO_OUTCOME.get(r['Outcome'], r['Outcome'])} not allowed")
    if allowed * ABSENT_PER_COMMANDS > t["Commands"]:
        fails.append(f"allowed timeouts {allowed} > Commands/{ABSENT_PER_COMMANDS}")
    return fails, notes


def retry_gate(t):
    """0.1.0.21+ (architect, fixed 2026-11-27): the telemetry part of the run gate.
    Hold-off rows (smc-log.csv) and the zone sensor receipts are checked by the bench."""
    if t.get("Version", 0) < 11:
        return ["telemetry v11 required (0.1.0.21 timeout records)"]
    fails = []
    for label, ok in (("KeyErrors 0", t["KeyErrors"] == 0),
                      ("KeyDisabled 0 (no hold-off)", t["KeyDisabled"] == 0),
                      ("IdMismatch 0", t["IdMismatch"] == 0),
                      ("RetriesFailed 0", t["RetriesFailed"] == 0),
                      ("KeyRefused 0", t["KeyRefused"] == 0),
                      ("TimeoutsTx 0 (our TX always accepted)", t["TimeoutsTx"] == 0),
                      (f"TimeoutsAbsent <= Commands/{ABSENT_PER_COMMANDS}",
                       t["TimeoutsAbsent"] * ABSENT_PER_COMMANDS <= t["Commands"]),
                      ("every timeout has a record (<= 8)", t["TimeoutRecordCount"] <= TO_RECORDS
                       and len(t["TimeoutRecords"]) == t["TimeoutRecordCount"])):
        if not ok:
            fails.append(label)
    for r in t["TimeoutRecords"]:
        if not (r["TxWritten"] == 1 and r["A2iAtTimeout"] & MBOX_EMPTY and r["RxSinceSend"] == 0):
            fails.append(f"timeout {r['Seq']} not 'TX accepted, no RX' (TxWritten {r['TxWritten']} "
                         f"A2iAtTimeout {r['A2iAtTimeout']:#x} RxSinceSend {r['RxSinceSend']})")
    return fails


def decode_receipt(b):
    r, off = _u32s(b, 0, R_V1)
    if r["Magic"] != 0x30424D53:
        raise ValueError("not SMB0 start receipt")
    if r["Version"] >= 2:
        x, off = _u32s(b, off, R_V2)
        r.update(x)
    if r["Version"] >= 3:
        x, off = _u32s(b, off, R_V3)
        r.update(x)
    if r["Version"] >= 4:
        x, off = _u32s(b, off, R_V4)
        r.update(x)
    return r


def decode_sensor(b):
    r, _ = _u32s(b, 0, SENSOR_V1)
    if r["Magic"] != 0x52534D53:
        raise ValueError("not SMSR sensor receipt")
    return r


def fourcc(v):
    return "".join(chr(c) if 32 <= c < 127 else "?" for c in v.to_bytes(4, "big"))


def dk_c(dk):
    return f"{(dk - 2731.5) / 10:.1f}C"


def sensor_gate(vals, boot_id=None):
    """T0/T1 per-sensor gate: configured, reading the SMC, not in fail-safe now, no fail-safe
    entry, no critical suppression, this boot."""
    if "SensorReceipt" not in vals:
        return ["no SensorReceipt"]
    r = decode_sensor(vals["SensorReceipt"])
    fails = []
    if r["ConfigStatus"]:
        fails.append(f"ConfigStatus {SENSOR_CFG.get(r['ConfigStatus'], r['ConfigStatus'])}")
    if not r["ReadOk"]:
        fails.append("ReadOk 0 (never read the SMC)")
    if r["Failsafe"]:
        fails.append("Failsafe 1 now")
    if r["FailsafeEntries"]:
        fails.append(f"FailsafeEntries {r['FailsafeEntries']}")
    if r["CrtSuppressed"]:
        fails.append(f"CrtSuppressed {r['CrtSuppressed']}")
    if r["WaitRequests"] == 0:
        fails.append("WaitRequests 0 (no thermal-manager read: zone not bound, U2)")
    if boot_id is not None and r["BootId"] != boot_id:
        fails.append(f"BootId {r['BootId']} != {boot_id}")
    return fails


def parse_reg(text):
    vals = {}
    for m in re.finditer(r"^\s+(\S+)\s+(REG_BINARY|REG_DWORD)\s+(\S+)", text, re.M):
        name, typ, data = m.groups()
        vals[name] = bytes.fromhex(data) if typ == "REG_BINARY" else int(data, 16)
    return vals


def identity_fails(t, r, boot_id, start_count, device_status):
    """EXP2788/EXP2794: the receipts must belong to this boot (BootId) and this device start."""
    fails = []
    if boot_id is None or start_count is None or device_status is None:
        return ["gate needs --boot-id, --start-count and --device-status"]
    if device_status.strip().lower() != "started":
        fails.append(f"device status {device_status!r} is not Started")
    if r is None:
        return fails + ["StartReceipt missing"]
    if r["Version"] < 4:
        return fails + [f"StartReceipt v{r['Version']} has no BootId identity"]
    if r["State"] != RECEIPT_RESULT:
        fails.append("StartReceipt is STARTED only (no result for this start)")
    if r["BootId"] != boot_id:
        fails.append(f"StartReceipt BootId {r['BootId']} is not this boot ({boot_id})")
    if r["StartCount"] != start_count:
        fails.append(f"StartReceipt StartCount {r['StartCount']} != expected {start_count}")
    if t.get("Version", 0) < 9:
        fails.append("telemetry has no BootId identity (v9)")
    elif (t["BootId"], t["StartCount"]) != (r["BootId"], r["StartCount"]):
        fails.append("telemetry identity differs from the StartReceipt")
    return fails


def b0_gate(vals, boot_id=None, start_count=None, device_status=None):
    """PWR-B0 default path: live, no RTKit management message, battery in mWh, for this boot."""
    fails = []
    if "SmcTelemetry" not in vals:
        return ["SmcTelemetry missing"], None, None
    t = decode_telemetry(vals["SmcTelemetry"])
    r = decode_receipt(vals["StartReceipt"]) if "StartReceipt" in vals else None
    fails += identity_fails(t, r, boot_id, start_count, device_status)
    need = [("telemetry Version >= 6", t["Version"] >= 6),
            ("Errors 0 (runtime; v7 counts probe misses apart)", t["Version"] < 7 or t["Errors"] == 0),
            ("LastStartStatus 0", t["LastStartStatus"] == 0),
            ("RtkPhase 4 (READY)", t["RtkPhase"] == 4),
            ("RtkFlags LIVE (0x200)", bool(t["RtkFlags"] & 0x200)),
            ("RtkFlags not WOKEN (0x400)", not t["RtkFlags"] & 0x400),
            ("RtkFault 0", t["RtkFault"] == 0),
            ("SentMgmt 0", t.get("SentMgmt") == 0),
            ("SentSystem = SyslogAcks + IoreportAcks (only RTKit system acks besides SMC reads)",
             t.get("SentSystem") == t["SyslogAcks"] + t["IoreportAcks"]),
            ("StartMode 1 (standing)", t.get("StartMode") == 1),
            ("BringUpPath 1 (live)", t.get("BringUpPath") == 1),
            ("WakeFallback 0", t.get("WakeFallback") == 0),
            ("capacity in mWh (not relative)", not t["PowerState"] & 0x40000000
             and t["DesignCapacity"] > 100 and t["FullCapacity"] > 100),
            ("StartReceipt present", r is not None),
            ("KeyDisabled 0 (no key-path timeout, v10)", t.get("KeyDisabled", 0) == 0)]
    if t["Version"] >= 11:
        need += [(f, False) for f in retry_gate(t)]
    else:
        need.append(("KeyTimeouts 0 (v10)", t.get("KeyTimeouts", 0) == 0))
    if r is not None:
        need += [("receipt Path 1", r["Path"] == 1), ("receipt SentMgmt 0", r.get("SentMgmt") == 0),
                 ("receipt NtStatus 0", r["NtStatus"] == 0)]
    for label, ok in need:
        if not ok:
            fails.append(label)
    return fails, t, r


LID_MODE = {"observe": 4, "lid": 1}


def lid_gate(before, after, mode, changes):
    """PWR12: two telemetry reads of the same driver start, `changes` lid moves between them, lid open
    at the end. observe (ButtonsEnabled 4) must report nothing to Windows; lid (1) must hand every move
    to Windows (LidReported counts the words pdc.sys took)."""
    d = {k: after[k] - before[k] for k in ("ButtonPolls", "ButtonReadErrors", "LidChanges", "LidReported")}
    need = [("same boot", after["BootId"] == before["BootId"]),
            ("same driver start", after["StartCount"] == before["StartCount"]),
            ("ButtonsEnabled %d" % LID_MODE[mode], after["ButtonsEnabled"] == LID_MODE[mode]),
            ("LidPresent 1 (the MSLD key answers)", after["LidPresent"] == 1),
            ("LidClosed 0 with the lid open", after["LidClosed"] == 0),
            ("polling runs (>= 300 ticks)", d["ButtonPolls"] >= 300),
            ("lid read errors <= 1 per 100 ticks", 0 <= d["ButtonReadErrors"] * 100 <= d["ButtonPolls"]),
            ("LidChanges +%d" % changes, d["LidChanges"] == changes),
            ("SMC session clean", after["Errors"] == 0 and after["IdMismatch"] == 0 and after["RtkFault"] == 0)]
    if mode == "observe":
        need.append(("LidReported 0 (nothing told to Windows)", after["LidReported"] == 0))
    else:
        need += [("LidReported +%d (Windows took every move)" % changes, d["LidReported"] == changes),
                 ("first state taken by Windows", before["LidReported"] >= 1)]
    return [label for label, ok in need if not ok], d


def show(vals):
    if "SmcTelemetry" in vals:
        t = decode_telemetry(vals["SmcTelemetry"])
        keep = {k: v for k, v in t.items() if k not in ("Raw", "KeyInfo", "TimeoutRecords")}
        keep["ChargeState"] = CHARGE.get(t["ChargeState"], t["ChargeState"])
        if "BringUpPath" in t:
            keep["BringUpPath"] = PATH.get(t["BringUpPath"], t["BringUpPath"])
            keep["QuiesceResult"] = QUIESCE.get(t["QuiesceResult"], t["QuiesceResult"])
        print("TELEMETRY", " ".join(f"{k}={v:#x}" if k in ("RtkFlags", "Shmem", "LastStartStatus")
                                    and isinstance(v, int) else f"{k}={v}" for k, v in keep.items()))
        for r in t.get("TimeoutRecords", []):
            cls = chr(r["KeyClass"]) if 32 < r["KeyClass"] < 127 else "-"
            print(f"TIMEOUT seq={r['Seq']} type={r['MsgType']:#04x} class={cls} "
                  f"outcome={TO_OUTCOME.get(r['Outcome'], r['Outcome'])} tx_written={r['TxWritten']} "
                  f"a2i={r['A2iBefore']:#x}/{r['A2iAfter']:#x}/{r['A2iAtTimeout']:#x} "
                  f"i2a={r['I2aAtTimeout']:#x} tx_total={r['TxTotal']} rx_total={r['RxTotal']} "
                  f"rx_since={r['RxSinceSend']} irq_since={r['IrqSinceSend']} "
                  f"late_drained_msgs={max(r['LateDrained'] - 1, 0)} "
                  f"elapsed_us={r['ElapsedUs']} {a2i_pointer_note(r['A2iBefore'], r['A2iAfter'])}")
            print(f"TIMEOUT_CTRL seq={r['Seq']} a2i_before={ctrl_str(r['A2iBefore'])} "
                  f"a2i_after={ctrl_str(r['A2iAfter'])} a2i_at_timeout={ctrl_str(r['A2iAtTimeout'])} "
                  f"i2a_at_timeout={ctrl_str(r['I2aAtTimeout'])}")
            d = r.get("Detail")
            if d:
                age = "none" if d["PrevOkAgeUs"] == 0xFFFFFFFF else d["PrevOkAgeUs"]
                print(f"TIMEOUT_DETAIL seq={r['Seq']} write_us={d['WriteUs']} full_wait_us={d['FullWaitUs']} "
                      f"prev_ok a2i={ctrl_str(d['A2iPrevOk'])} i2a={ctrl_str(d['I2aPrevOk'])} age_us={age} "
                      f"probe(+{d['ProbeDelayUs']}us) a2i={ctrl_str(d['ProbeA2i'])} i2a={ctrl_str(d['ProbeI2a'])} "
                      f"retry a2i={ctrl_str(d['RetryA2iBefore'])}->{ctrl_str(d['RetryA2iAfter'])} "
                      f"i2a={ctrl_str(d['RetryI2aAfter'])} write_us={d['RetryWriteUs']} "
                      f"full_wait_us={d['RetryFullWaitUs']} reply a2i={ctrl_str(d['RetryA2iReply'])} "
                      f"i2a={ctrl_str(d['RetryI2aReply'])} reply_us={d['RetryReplyUs']}")
                v = discriminate(r)
                if v:
                    print(f"DISCRIMINATOR seq={r['Seq']} {v}")
                if "SendUs" in d:
                    print(timeline_line(t, r))
        if t.get("Version", 0) >= 11:
            g = retry_gate(t)
            print("RETRY_GATE", "PASS" if not g else "FAIL " + "; ".join(g))
        if t.get("Version", 0) >= 13:
            g, notes = retry_gate_0123(t)
            print("GATE_0123", "PASS" if not g else "FAIL " + "; ".join(g))
            for n in notes:
                print("GATE_0123_NOTE", n)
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
    if "SensorReceipt" in vals:
        r = decode_sensor(vals["SensorReceipt"])
        out = dict(r)
        out["Key"], out["Type"] = fourcc(r["Key"]), fourcc(r["Type"])
        out["ConfigStatus"] = SENSOR_CFG.get(r["ConfigStatus"], r["ConfigStatus"])
        for k in ("ReportedDk", "LastValidDk", "FailsafeDk"):
            out[k] = f"{r[k]}({dk_c(r[k])})"
        print("SENSOR_RECEIPT", " ".join(f"{k}={v}" for k, v in out.items() if k != "Magic"))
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
    # v6 / v8 without BootId can no longer pass (EXP2788, EXP2794)
    fails, _, _ = b0_gate({"SmcTelemetry": bytes(v6), "StartReceipt": rv}, 41, 1, "Started")
    assert any("no BootId identity" in f for f in fails), fails
    # v9 telemetry + v4 receipt for BootId 41, start 2
    boot_id = 41
    v9 = bytearray(v6)
    struct.pack_into("<I", v9, 4, 9)
    v9 += struct.pack("<5I", 0, 0, 97, 3, 1) + struct.pack("<2I", 1795370000, 2)
    v9 += struct.pack("<3I", boot_id, 989, 12000)
    r4 = bytearray(rv)
    struct.pack_into("<I", r4, 4, 4)
    struct.pack_into("<I", r4, 8, 2)
    r4 += struct.pack("<2I", 1795369848, RECEIPT_RESULT) + struct.pack("<2I", boot_id, 12000)
    good = {"SmcTelemetry": bytes(v9), "StartReceipt": bytes(r4)}
    # a wall-clock stamp 152 s off (EXP2794, cold boot) does not matter any more
    assert not b0_gate(good, boot_id, 2, "Started")[0], b0_gate(good, boot_id, 2, "Started")[0]
    # stale: the previous boot's receipt
    assert any("is not this boot" in f for f in b0_gate(good, boot_id + 1, 2, "Started")[0])
    # non-advancing start count
    assert any("StartCount 2 != expected 3" in f for f in b0_gate(good, boot_id, 3, "Started")[0])
    # device not started (EXP2788) fails even with good receipts
    assert any("not Started" in f for f in b0_gate(good, boot_id, 2, "Disabled")[0])
    # missing arguments and a missing receipt fail
    assert b0_gate(good)[0][0] == "gate needs --boot-id, --start-count and --device-status"
    assert any("StartReceipt missing" in f for f in b0_gate({"SmcTelemetry": bytes(v9)}, boot_id, 2, "Started")[0])
    # STARTED only (a start that died before its result)
    r4s = bytearray(r4)
    struct.pack_into("<I", r4s, 104 + 4, RECEIPT_STARTED)
    assert any("STARTED only" in f for f in b0_gate({"SmcTelemetry": bytes(v9), "StartReceipt": bytes(r4s)}, boot_id, 2, "Started")[0])
    # telemetry from another boot than the receipt
    v9o = bytearray(v9)
    struct.pack_into("<I", v9o, 752, boot_id + 1)
    assert "telemetry identity differs from the StartReceipt" in b0_gate({"SmcTelemetry": bytes(v9o), "StartReceipt": bytes(r4)}, boot_id, 2, "Started")[0]
    # a v3 receipt (wall-clock identity only) fails
    r3 = bytes(r4[:112])
    r3 = r3[:4] + struct.pack("<I", 3) + r3[8:]
    assert any("v3 has no BootId" in f for f in b0_gate({"SmcTelemetry": bytes(v9), "StartReceipt": r3}, boot_id, 2, "Started")[0])
    # management message sent
    v9m = bytearray(v9)
    struct.pack_into("<I", v9m, 708, 3)  # SentMgmt 3
    assert "SentMgmt 0" in b0_gate({"SmcTelemetry": bytes(v9m), "StartReceipt": bytes(r4)}, boot_id, 2, "Started")[0]
    # a system send that is not a syslog/ioreport ack
    v9s = bytearray(v9)
    struct.pack_into("<I", v9s, 712, 5)  # SentSystem 5, SyslogAcks 0
    assert any(f.startswith("SentSystem = SyslogAcks") for f in b0_gate({"SmcTelemetry": bytes(v9s), "StartReceipt": bytes(r4)}, boot_id, 2, "Started")[0])
    # v10: key-path counters decode; a key-path timeout fails the gate; key traffic alone does not
    v10 = bytearray(v9)
    struct.pack_into("<I", v10, 4, 10)
    v10 += struct.pack("<7I", 1, 40, 38, 2, 0, 0, 5)
    t10 = decode_telemetry(bytes(v10))
    assert (t10["KeyRequests"], t10["KeyCommands"], t10["KeyErrors"]) == (40, 38, 5)
    assert b0_gate({"SmcTelemetry": bytes(v10), "StartReceipt": bytes(r4)}, boot_id, 2, "Started")[0] == []
    v10t = bytearray(v10)
    struct.pack_into("<2I", v10t, len(v9) + 16, 1, 1)
    assert "KeyDisabled 0 (no key-path timeout, v10)" in b0_gate({"SmcTelemetry": bytes(v10t), "StartReceipt": bytes(r4)}, boot_id, 2, "Started")[0]
    # v11: an explained absent reply passes; a TX not accepted, a failed retry, a ratio over the bound fail
    v10clean = bytearray(v10)
    struct.pack_into("<I", v10clean, len(v9) + 4 * T_V10.index("KeyRefused"), 0)
    struct.pack_into("<I", v10clean, len(v9) + 4 * T_V10.index("KeyErrors"), 0)

    def v11(commands=40000, absent=1, tx=0, rok=1, rfail=0, recs=None, count=None):
        b = bytearray(v10clean)
        struct.pack_into("<I", b, 4, 11)
        struct.pack_into("<I", b, 40 + 4 * T_MID.index("Commands"), commands)
        b += struct.pack("<9I", 500, absent, tx, rok, rfail, 0, 0, 0,
                         len(recs or []) if count is None else count)
        for i in range(TO_RECORDS):
            r = (recs or [])[i] if i < len(recs or []) else dict.fromkeys(TO_REC, 0)
            b += struct.pack(f"<{len(TO_REC)}I", *(r[n] for n in TO_REC))
        return bytes(b)
    ok_rec = dict.fromkeys(TO_REC, 0)
    ok_rec.update(Seq=1, ElapsedUs=2360000, MsgType=0x10, KeyClass=ord("T"), TxWritten=1, Outcome=1,
                  A2iBefore=MBOX_EMPTY, A2iAfter=MBOX_EMPTY, A2iAtTimeout=MBOX_EMPTY,
                  I2aAtTimeout=MBOX_EMPTY, TxTotal=100, RxTotal=99)
    t11 = decode_telemetry(v11(recs=[ok_rec]))
    assert t11["TimeoutRecords"][0]["ElapsedUs"] == 2360000 and retry_gate(t11) == []
    assert retry_gate(decode_telemetry(bytes(v10clean))) == ["telemetry v11 required (0.1.0.21 timeout records)"]
    bad_rec = dict(ok_rec, A2iAtTimeout=0)
    assert any("not 'TX accepted, no RX'" in f for f in retry_gate(decode_telemetry(v11(tx=1, recs=[bad_rec]))))
    assert "RetriesFailed 0" in retry_gate(decode_telemetry(v11(rfail=1, recs=[ok_rec])))
    assert "TimeoutsAbsent <= Commands/10000" in retry_gate(decode_telemetry(v11(commands=9999, recs=[ok_rec])))
    assert "every timeout has a record (<= 8)" in retry_gate(decode_telemetry(v11(recs=[], count=1)))
    # EXP2995 record (v11): the A2I pointers jumped from r6w6 to r0w1 across one write
    assert a2i_pointer_note(0x26601, 0x100101) == "a2i_ptr=JUMP(r6w6->r0w1)"
    assert a2i_pointer_note(0x26601, 0x106701) == "a2i_ptr=ok"
    assert ctrl_str(0x100101) == "0x100101[cnt1 r0 w1]" and ctrl_str(0x20001) == "0x20001[cnt0 r0 w0 E]"
    # v12: details joined by Seq; each discriminator class
    def v12(recs, dets):
        b = bytearray(v11(tx=1, recs=recs))
        struct.pack_into("<I", b, 4, 12)
        for i in range(TO_RECORDS):
            d = dets[i] if i < len(dets) else dict.fromkeys(TO_DET, 0)
            b += struct.pack(f"<{len(TO_DET)}I", *(d[n] for n in TO_DET))
        return bytes(b)
    q = dict(ok_rec, A2iBefore=0x26601, A2iAfter=0x106701, A2iAtTimeout=0x106701)
    det = dict.fromkeys(TO_DET, 0)
    det.update(Seq=1, WriteUs=3, ProbeDelayUs=10010, ProbeA2i=0x106701, RetryA2iBefore=0x106701,
               RetryA2iAfter=0x206801, RetryReplyUs=40, RetryA2iReply=0x28801, PrevOkAgeUs=0xFFFFFFFF)
    t12 = decode_telemetry(v12([q], [det]))
    assert t12["TimeoutRecords"][0]["Detail"]["RetryA2iAfter"] == 0x206801
    assert discriminate(t12["TimeoutRecords"][0]).startswith("QUEUED_AT_RETRY") and "answered only the retry" in discriminate(t12["TimeoutRecords"][0])
    assert discriminate(dict(q, Detail=dict(det, ProbeA2i=0x27701))).startswith("TAKEN_LATE_NO_REPLY")
    assert discriminate(dict(q, A2iAtTimeout=0x27701, Detail=det)).startswith("TAKEN_NO_REPLY")
    assert discriminate(dict(q, Detail=dict(det, RetryA2iAfter=0x206801 | (1 << 18)))).startswith("OVERWRITE")
    assert discriminate(dict(q, Outcome=0, Detail=det)) is None
    assert retry_gate(t12) and "TimeoutsTx 0 (our TX always accepted)" in retry_gate(t12)
    # v13 (0.1.0.23): timeline fields + GATE_0123 classes
    def v13(recs, dets, commands=40000):
        b = bytearray(v11(tx=1, recs=recs, commands=commands))
        struct.pack_into("<I", b, 4, 13)
        for i in range(TO_RECORDS):
            d = dets[i] if i < len(dets) else dict.fromkeys(TO_DET13, 0)
            b += struct.pack(f"<{len(TO_DET13)}I", *(d[n] for n in TO_DET13))
        return bytes(b)
    taken = dict(ok_rec, ElapsedUs=520000, A2iBefore=0x26601, A2iAfter=0x106701, A2iAtTimeout=0x27701)
    d13 = dict.fromkeys(TO_DET13, 0)
    d13.update(Seq=1, WriteUs=5, ProbeDelayUs=10010, ProbeA2i=0x27701, RetryA2iAfter=0x27801,
               RetryReplyUs=40, RetryA2iReply=0x28801, PrevOkAgeUs=40000, SendUsLo=0x5000_0000,
               SendUsHi=1, RetryOffsetUs=531000, Key=0x54434D7A, Caller=2)
    t13 = decode_telemetry(v13([taken], [d13]))
    dd = t13["TimeoutRecords"][0]["Detail"]
    assert dd["SendUs"] == (1 << 32) | 0x5000_0000 and dd["Caller"] == 2
    g, notes = retry_gate_0123(t13)
    assert g == [] and "TAKEN_NO_REPLY recovered" in notes[0], (g, notes)
    line = timeline_line(t13, t13["TimeoutRecords"][0])
    assert "key=TCMz caller=thermal" in line and "smc_window_us=519995" in line and "retry_reply=" in line
    # the SMC had < 500 ms after the write -> FAIL (EXP2995 V1 shape)
    v1 = dict(taken, ElapsedUs=2428532)
    g, _ = retry_gate_0123(decode_telemetry(v13([v1], [dict(d13, WriteUs=2000000)])))
    assert any("deadline fix did not hold" in f for f in g), g
    # queued at the retry with a full window -> allowed, SMC_STALL note
    q13 = dict(taken, A2iAtTimeout=0x106701)
    g, notes = retry_gate_0123(decode_telemetry(v13([q13], [dict(d13, ProbeA2i=0x106701, RetryA2iAfter=0x206801)])))
    assert g == [] and "SMC_STALL" in notes[0], (g, notes)
    # not written / not retried / ratio -> FAIL
    g, _ = retry_gate_0123(decode_telemetry(v13([dict(taken, TxWritten=0)], [d13])))
    assert any("NOT_WRITTEN" in f for f in g), g
    g, _ = retry_gate_0123(decode_telemetry(v13([dict(taken, Outcome=0)], [d13])))
    assert any("not allowed" in f for f in g), g
    g, _ = retry_gate_0123(decode_telemetry(v13([taken], [d13], commands=9999)))
    assert any("Commands/10000" in f for f in g), g
    text = ("    SmcTelemetry    REG_BINARY    " + bytes(v6).hex().upper() + "\n"
            "    StartCount    REG_DWORD    0x2\n")
    assert parse_reg(text)["StartCount"] == 2

    # PWR11 sensor receipt
    import struct as _st
    sv = dict.fromkeys(SENSOR_V1, 0)
    sv.update(Magic=0x52534D53, Version=1, Key=0x54434D7A, Type=0x666C7420, Size=4, PollMs=1000,
              ReportedDk=3632, LastValidDk=3632, FailsafeDk=3852, Ticks=60, Valid=60, ReadOk=60,
              WaitRequests=12, BootId=5305, Writes=3)
    blob = b"".join(_st.pack("<I", sv[n]) for n in SENSOR_V1)
    assert len(blob) == 33 * 4
    d = decode_sensor(blob)
    assert fourcc(d["Key"]) == "TCMz" and fourcc(d["Type"]) == "flt " and dk_c(3632) == "90.0C"
    assert sensor_gate({"SensorReceipt": blob}, 5305) == []
    sv.update(Failsafe=1, FailsafeEntries=1)
    bad = b"".join(_st.pack("<I", sv[n]) for n in SENSOR_V1)
    f = sensor_gate({"SensorReceipt": bad}, 5305)
    assert "Failsafe 1 now" in f and "FailsafeEntries 1" in f, f
    assert sensor_gate({}, None) == ["no SensorReceipt"]
    print("smc_receipt_decode selftest OK")


ZONE_CONFORM_POINTS = 3       # |logged - law| per engaged sample
ZONE_CONFORM_SHARE = 0.95     # of engaged samples
ZONE_REENTRY_PER_100 = 1      # CPU blocks: returns to 100 re-engaged within 3 samples, per 100 engaged
ZONE_MEAN_BAND_K = 0.5        # CPU blocks: last-300 s engaged mean T within +-0.5 K of _PSV
ZONE_LOOP_GAIN_MAX = 0.5      # CPU blocks: TC2 x G


def read_typeperf(path, zone, utc_offset_min):
    """(utc datetime, T kelvin, passive limit %) per row with both values; columns by name."""
    import csv
    rows = list(csv.reader(open(path, encoding="utf-8", errors="replace")))
    head = rows[0]
    tag = f"(\\_SB.{zone})\\"
    ti = next(i for i, h in enumerate(head) if tag in h and h.endswith("High Precision Temperature"))
    pi = next(i for i, h in enumerate(head) if tag in h and h.endswith("% Passive Limit"))
    out = []
    for r in rows[1:]:
        try:
            t = datetime.datetime.strptime(r[0], "%m/%d/%Y %H:%M:%S.%f") - datetime.timedelta(minutes=utc_offset_min)
            out.append((t, int(r[ti]) / 10.0, int(r[pi])))
        except (ValueError, IndexError):
            continue
    return out


ZONE_SLEW_K = 3.0              # |dT| per logger second above which the zone's own read is not observable
ZONE_MIN_JUDGED = 20          # fewer judgeable samples: (a) reported, not gated
ZONE_CPU_JUDGED_SHARE = 0.80  # CPU blocks: judged/engaged below this -> INCONCLUSIVE (instrument)
ZONE_MODEL_RATIO = 0.80       # declared law's mean residual <= this x the best wrong model's
ZONE_MODEL_SEPARATION = 0.5   # a wrong model is compared only if its predictions differ from the
                              # declared law's by >= this many points on average (identifiable)


def zone_eval(samples, psv_dk, tc1, tc2, mtl, kind):
    """Evaluate one block against the ACPI passive law (EXP2995 fit, PWR11):
    PL(n) = clamp(PL(n-1) - TC1*(Tz - Tz_prev) - TC2*(Tz - Tt), MTL, 100), whole kelvin, where Tz is the
    zone's own read. The 1 s logger and the zone's 1 s poll drift in phase, so Tz is the logged
    T(n-1) (lag 1, the common case) or T(n) (lag 0): a sample conforms when either phase predicts the
    logged limit within ZONE_CONFORM_POINTS. When T moves more than ZONE_SLEW_K between logger rows the
    zone may have read a value the logger never saw; such samples are counted as not observable.
    Only runs of consecutive 1 s samples are used."""
    tt = psv_dk / 10.0
    res = {"samples": len(samples)}

    def consec(n, k):
        return all((samples[j][0] - samples[j - 1][0]).total_seconds() <= 1.5 for j in range(n - k + 1, n + 1))

    def law(prev, a, b):
        return max(mtl, min(100.0, prev - tc1 * (a - b) - tc2 * (a - tt)))
    # Model check (architect negative controls 2026-11-27): the declared law must explain the log
    # better than plausible wrong laws; a per-sample 3-point tolerance alone cannot see a missing
    # proportional term when |dT| <= 3 K. Same phase tolerance (lag 1 or 0) for every model;
    # the late model uses lag 3 or 2.
    models = {"declared": (tc1, tc2, (1, 0)), "no_proportional": (0.0, tc2, (1, 0)),
              "no_integral": (tc1, 0.0, (1, 0)), "gains_x2": (2 * tc1, 2 * tc2, (1, 0)),
              "late_lag3": (tc1, tc2, (3, 2))}
    mres = {k: [0.0, 0] for k in models}
    msep = {k: 0.0 for k in models}

    def model_residual(n, k1, k2, lags):
        prev = samples[n - 1][2]
        best = None
        for lag in lags:
            a, b = samples[n - lag][1], samples[n - lag - 1][1]
            pr = max(mtl, min(100.0, prev - k1 * (a - b) - k2 * (a - tt)))
            if prev == 100 and a <= tt:
                pr = 100.0
            r = abs(pr - samples[n][2])
            best = r if best is None else min(best, r)
        return best
    ev = []  # (n, ok_either, ok_lag1, observable, dT, e)
    for n in range(2, len(samples)):
        if not consec(n, 2):
            continue
        prev = samples[n - 1][2]
        c1 = (samples[n - 1][1], samples[n - 2][1])
        c0 = (samples[n][1], samples[n - 1][1])
        if not (c1[0] > tt or c0[0] > tt or prev < 100):
            continue
        preds = [law(prev, *c) for c in (c1, c0)]
        if prev == 100:  # the zone evaluates only above the trip while unthrottled
            preds = [pr if c[0] > tt else 100.0 for pr, c in zip(preds, (c1, c0))]
        logged = samples[n][2]
        obs = max(abs(c0[0] - c0[1]), abs(c1[0] - c1[1])) <= ZONE_SLEW_K
        if obs and n >= 4 and consec(n, 4):
            prev = samples[n - 1][2]
            d0 = prev - tc1 * (c1[0] - c1[1]) - tc2 * (c1[0] - tt)
            for k, (k1, k2, lags) in models.items():
                mres[k][0] += model_residual(n, k1, k2, lags)
                mres[k][1] += 1
                a, b = samples[n - lags[0]][1], samples[n - lags[0] - 1][1]
                msep[k] += abs((prev - k1 * (a - b) - k2 * (a - tt)) - d0)
        ev.append((n, min(abs(pr - logged) for pr in preds) <= ZONE_CONFORM_POINTS,
                   abs(preds[0] - logged) <= ZONE_CONFORM_POINTS, obs, c1[0] - c1[1], c1[0] - tt))
    res["engaged"] = len(ev)
    fails, notes = [], []
    if not ev:
        res.update(conform=None)
        notes.append("never engaged")
        return res, fails, notes
    judged = [x for x in ev if x[3]]
    res["judged"] = len(judged)
    res["conform"] = sum(x[1] for x in judged) / len(judged) if judged else None
    res["conform_lag1_all"] = sum(x[2] for x in ev) / len(ev)
    res["judged_share"] = len(judged) / len(ev)
    res["model"] = {k: (v[0] / v[1] if v[1] else None) for k, v in mres.items()}
    inconclusive = []
    if kind == "cpu" and res["judged_share"] < ZONE_CPU_JUDGED_SHARE:
        inconclusive.append(f"(a) judged {len(judged)}/{len(ev)} = {res['judged_share']:.0%} of engaged samples "
                            f"(< {ZONE_CPU_JUDGED_SHARE:.0%}): instrument cannot evaluate the law")
    elif len(judged) < ZONE_MIN_JUDGED:
        notes.append(f"(a) not observable from a 1 s logger: {len(judged)} of {len(ev)} engaged samples with "
                     f"|dT| <= {ZONE_SLEW_K} K per logger second (< {ZONE_MIN_JUDGED}); reported, not gated")
    else:
        if res["conform"] < ZONE_CONFORM_SHARE:
            fails.append(f"(a) law conformance {sum(x[1] for x in judged)}/{len(judged)} = {res['conform']:.1%} "
                         f"within {ZONE_CONFORM_POINTS} points (< {ZONE_CONFORM_SHARE:.0%})")
        md = res["model"]
        res["separation"] = {k: (msep[k] / mres[k][1] if mres[k][1] else 0.0) for k in models}
        wrong = {k: v for k, v in md.items() if k != "declared" and v is not None
                 and res["separation"][k] >= ZONE_MODEL_SEPARATION}
        unid = [k for k in md if k != "declared" and k not in wrong]
        if unid:
            notes.append("(a) model check: not identifiable in this block (predictions within "
                         f"{ZONE_MODEL_SEPARATION} points of the declared law): " + ", ".join(unid))
        if md["declared"] is None:
            fails.append("(a) model check: no sample with four consecutive rows")
        elif wrong:
            alt = min(wrong, key=wrong.get)
            if md["declared"] > ZONE_MODEL_RATIO * wrong[alt]:
                fails.append(f"(a) model check: declared law mean residual {md['declared']:.2f} not <= "
                             f"{ZONE_MODEL_RATIO} x {alt} {wrong[alt]:.2f}")
    res["inconclusive"] = inconclusive
    bound = tc1 * max(abs(x[4]) for x in ev) + tc2 * max(max(x[5] for x in ev), 0.0)
    step = max(abs(samples[n][2] - samples[n - 1][2]) for n, *_ in ev)
    res.update(step_bound=bound, max_step=step)
    if step > bound + ZONE_CONFORM_POINTS:
        fails.append(f"(b) max step {step} > TC1*max|dT| + TC2*max e = {bound:.1f} (+{ZONE_CONFORM_POINTS})")
    P = [x[2] for x in samples]
    re = 0
    for k in range(1, len(P) - 3):
        if consec(k + 3, 4) and P[k - 1] < 100 and P[k] == 100 and min(P[k + 1:k + 4]) < 100:
            re += 1
    res["reentries"] = re
    # plant gain: dT(n) on dP(n-1) over consecutive samples with a limit change (closed loop: hypothesis)
    xs, ys = [], []
    for n in range(2, len(samples)):
        if not consec(n, 2):
            continue
        dp = samples[n - 1][2] - samples[n - 2][2]
        if dp:
            xs.append(dp)
            ys.append(samples[n][1] - samples[n - 1][1])
    g = None
    if len(xs) > 5:
        mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
        var = sum((a - mx) ** 2 for a in xs)
        g = sum((a - mx) * (b - my) for a, b in zip(xs, ys)) / var if var else None
    res["G"] = g
    t_end = samples[-1][0]
    last = [samples[n - 1][1] for n, *_ in ev if (t_end - samples[n][0]).total_seconds() <= 300]
    res["last300_mean_k"] = sum(last) / len(last) if last else None
    if kind == "cpu":
        if re * 100 > ZONE_REENTRY_PER_100 * len(ev):
            fails.append(f"(c) re-entries {re} > {ZONE_REENTRY_PER_100} per 100 engaged samples ({len(ev)})")
        if res["last300_mean_k"] is None:
            fails.append("(c) no engaged sample in the last 300 s")
        elif abs(res["last300_mean_k"] - tt) > ZONE_MEAN_BAND_K:
            fails.append(f"(c) last-300 s engaged mean {res['last300_mean_k'] - 273.15:.2f} C not within "
                         f"+-{ZONE_MEAN_BAND_K} K of _PSV {tt - 273.15:.2f} C")
        if g is None or tc2 * g > ZONE_LOOP_GAIN_MAX:
            fails.append(f"(c) TC2*G = {'n/a' if g is None else f'{tc2 * g:.2f}'} > {ZONE_LOOP_GAIN_MAX}")
    else:
        notes.append(f"re-entries {re} (reported, not gated): TZCP cannot control GPU-origin heat "
                     "(its _PSL holds the CPU cores only)")
    return res, fails, notes


def zone_gate_main(argv):
    def arg(name, conv):
        return conv(argv[argv.index(name) + 1]) if name in argv else None
    path = argv[argv.index("--zone-gate") + 1]
    zone = arg("--zone", str) or "TZCP"
    psv, tc1, tc2 = arg("--psv", int), arg("--tc1", float), arg("--tc2", float)
    mtl = arg("--mtl", float) or 0.0
    off = arg("--utc-offset-min", int) or 0
    if None in (psv, tc1, tc2):
        print("ZONE_GATE FAIL --psv, --tc1 and --tc2 are required (from the image's AML)")
        return 1
    data = read_typeperf(path, zone, off)
    blocks = [argv[i + 1:i + 5] for i, a in enumerate(argv) if a == "--block"]
    if not blocks:
        print("ZONE_GATE FAIL no --block given")
        return 1
    for b in blocks:
        ok = len(b) == 4 and b[1] in ("cpu", "gm")
        for x in b[2:4] if ok else ():
            try:
                datetime.datetime.strptime(x, "%H:%M:%S")
            except ValueError:
                ok = False
        if not ok:
            print(f"ZONE_GATE FAIL bad --block {' '.join(b)}: expected NAME cpu|gm HH:MM:SS HH:MM:SS (UTC clock time, not epoch)")
            return 1
    bad = 0
    for name, kind, a, z in blocks:
        day = data[0][0].date() if data else datetime.date.today()
        ta = datetime.datetime.combine(day, datetime.datetime.strptime(a, "%H:%M:%S").time())
        tz = datetime.datetime.combine(day, datetime.datetime.strptime(z, "%H:%M:%S").time())
        seg = [x for x in data if ta <= x[0] <= tz]
        r, f, notes = zone_eval(seg, psv, tc1, tc2, mtl, kind)
        g = "n/a" if r.get("G") is None else f"{r['G']:.3f}"
        m = "n/a" if r.get("last300_mean_k") is None else f"{r['last300_mean_k'] - 273.15:.2f}C"
        conf = "n/a" if r.get("conform") is None else f"{r['conform']:.1%}"
        conf += (f" judged={r.get('judged', 0)} judged_share={r.get('judged_share', 0):.1%}"
                 f" lag1_only_all={r.get('conform_lag1_all', 0):.1%}")
        md = r.get("model") or {}
        conf += " model_mean_residual=" + ",".join(
            f"{k}:{'n/a' if v is None else f'{v:.2f}'}" for k, v in md.items()) if md else ""
        print(f"ZONE_BLOCK {name} kind={kind} zone={zone} samples={r['samples']} engaged={r['engaged']} "
              f"conform={conf} max_step={r.get('max_step', 'n/a')} step_bound={r.get('step_bound', 0):.1f} "
              f"reentries={r.get('reentries', 0)} G={g}K/% last300_engaged_mean={m}")
        for n in notes:
            print(f"ZONE_NOTE {name} {n}")
        inc = r.get("inconclusive") or []
        if f:
            print(f"ZONE_GATE {name} FAIL " + "; ".join(f + inc))
            bad |= 1
        elif inc:
            print(f"ZONE_GATE {name} INCONCLUSIVE (instrument) " + "; ".join(inc))
            bad |= 2
        else:
            print(f"ZONE_GATE {name} PASS")
    return 1 if bad & 1 else (2 if bad else 0)


def main(argv):
    if "--selftest" in argv:
        selftest()
        return 0
    if "--zone-gate" in argv:
        return zone_gate_main(argv)
    vals = parse_reg(open(argv[1], encoding="utf-8", errors="replace").read())
    show(vals)
    def arg(name, conv):
        if name not in argv or argv.index(name) + 1 >= len(argv):
            return None
        return conv(argv[argv.index(name) + 1])
    if "--lid-gate" in argv:
        mode, changes = arg("--mode", str), arg("--changes", int)
        if mode not in LID_MODE or changes is None:
            print("LID_GATE FAIL usage: --mode observe|lid and --changes N are required")
            return 1
        old = parse_reg(open(arg("--lid-gate", str), encoding="utf-8", errors="replace").read())
        if "SmcTelemetry" not in vals or "SmcTelemetry" not in old:
            print("LID_GATE FAIL SmcTelemetry missing")
            return 1
        fails, d = lid_gate(decode_telemetry(old["SmcTelemetry"]), decode_telemetry(vals["SmcTelemetry"]),
                            mode, changes)
        print("LID_DELTA " + " ".join("%s=%d" % kv for kv in d.items()))
        print("LID_GATE PASS" if not fails else "LID_GATE FAIL " + "; ".join(fails))
        return 0 if not fails else 1
    if "--sensor-gate" in argv:
        fails = sensor_gate(vals, arg("--boot-id", int))
        print("SENSOR_GATE PASS" if not fails else "SENSOR_GATE FAIL " + "; ".join(fails))
        return 0 if not fails else 1
    if "--b0-gate" in argv:
        def arg(name, conv):
            if name not in argv or argv.index(name) + 1 >= len(argv):
                return None
            return conv(argv[argv.index(name) + 1])
        fails, _, _ = b0_gate(vals, arg("--boot-id", int), arg("--start-count", int),
                              arg("--device-status", str))
        print("B0_GATE PASS" if not fails else "B0_GATE FAIL " + "; ".join(fails))
        return 0 if not fails else 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
