#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""PWR-R1 v2: SMC census that leaves the coprocessor exactly as found (RUNSHEETS.md PWR-R1).

Runs at `Running proxy`, before any chainload, through raw m1n1 proxy register access (no
proxyclient ASC/RTKit/SMC client objects, so nothing is sent implicitly). It
  1. records the ADT /arm-io/smc node and PASSIVE register reads: ASC CPU_CONTROL (+0x44),
     CPU_STATUS (+0x48), mailbox A2I/I2A CONTROL (+0x8110/+0x8114);
  2. pops (and records) any messages already waiting in the I2A FIFO (max 64) - the only
     effect on the coprocessor side is that these undelivered messages are consumed;
  3. sends ONE live probe on the SMC endpoint 0x20: READ_KEY "#KEY" size 4. No RTKit management
     message (endpoint 0) is ever sent: no IOP/AP power state, no HELLO reply, no STARTEP, and no
     SMC INITIALIZE (so no shared buffer, so only reads of <= 4 bytes, returned in the reply);
  4. if the probe is answered within 500 ms: READ_KEY of each allow-listed key (<= 4 bytes), then
     an end-of-run READ_KEY "#KEY" that must return the same value; if it is not answered:
     sends nothing else and records "endpoint not live without a wake";
  5. reads PMU NVMEM cells over SPMI (reads only; the tool never imports m1n1.setup, whose import
     resets the PMU panic counter);
  6. writes a JSON receipt with the exact list of messages sent.
Messages the tool can send (rev 3):
  - READ_KEY (0x10) on endpoint 0x20, size 1..4: send() raises for anything else;
  - the RTKit system ack, through a separate gate (_ack): the message just received, echoed
    unchanged, only for SYSLOG_LOG on endpoint 2 or IOREPORT type 0x8/0xc on endpoint 4.
Nothing else is constructible: no RTKit management message (endpoint 0), no SMC key write.
It never writes ASC CPU_CONTROL.

Usage (bench, preregistered run only):
  M1N1DEVICE=<proxy tty> python3 tools/smc_census.py --out <receipt.json>
Offline self-check: python3 tools/smc_census.py --selftest
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import time
from pathlib import Path

SCHEMA = "apple-smc-census/2"

SMC_ENDPOINT = 0x20
SMC_READ_KEY = 0x10
SMC_NOTIFICATION = 0x18
ASC_CPU_CONTROL = 0x44
ASC_CPU_STATUS = 0x48
MBOX = 0x8000
A2I_CONTROL, I2A_CONTROL = MBOX + 0x110, MBOX + 0x114
A2I_SEND0, A2I_SEND1 = MBOX + 0x800, MBOX + 0x808
I2A_RECV0, I2A_RECV1 = MBOX + 0x830, MBOX + 0x838
MBOX_FULL, MBOX_EMPTY = 1 << 16, 1 << 17
PROBE_TIMEOUT_S = 0.5  # Asahi SMC_TIMEOUT_MS
MAX_DRAIN = 64
PROBE_ID = 0xF  # AppleSmc starts its ids at 1; a stale reply could only ever carry id 15

# (key, size) pairs read by value; sizes from Asahi macsmc-power/-input/hwmon reads.
# Keys whose size differs on this firmware answer with an error result: recorded, harmless.
VALUE_KEYS = (
    ("B0AV", 2), ("B0AC", 2), ("B0AP", 4), ("BUIC", 1), ("B0RM", 2), ("B0FC", 2), ("B0DC", 2),
    ("B0AT", 2), ("B0CT", 2), ("B0TE", 2), ("B0TF", 2), ("BNCB", 1), ("BITV", 2), ("BVVN", 2),
    ("BBAD", 1), ("BSFC", 1), ("BCF0", 1), ("BCF0", 4), ("CHCE", 1), ("CHCC", 1), ("CHIS", 4),
    ("CH0R", 4), ("CHSC", 1), ("ACSt", 4), ("AC-n", 2), ("AC-i", 2), ("ACPW", 4), ("CHWA", 1),
    ("CHLS", 2), ("CHTE", 4), ("CH0C", 1), ("CH0I", 1), ("CH0K", 1), ("CH0B", 1),
    ("MSLD", 1), ("bHLD", 4), ("NTAP", 1),
    ("PSTR", 4), ("PDTR", 4), ("PMVR", 4), ("PHPC", 4), ("TB0T", 4), ("TCHP", 4), ("TW0P", 4),
    ("TH0x", 4), ("SBAV", 4), ("VD0R", 4), ("ID0R", 4),
)

PMU_CELLS = {
    "boot_stage": (0x9f01, 1),
    "error_counts": (0x9f02, 1),   # bits 0-3 boot_error_count, 4-7 panic_count
    "boot_error_stage": (0x9f03, 1),
    "shutdown_flag_byte": (0x9f0f, 1),  # bit 3 = shutdown_flag
    "pm_setting": (0xd001, 1),
    "rtc_offset": (0xd100, 6),
}


def key_int(k):
    return int.from_bytes(k.encode("ascii"), "big")


def read_msg(key, size, mid):
    assert 1 <= size <= 4 and 0 <= mid <= 0xF
    return SMC_READ_KEY | (mid << 12) | (size << 16) | (key_int(key) << 32)


def rtc_seconds(clkm_le6, offset_le6):
    """Asahi rtc-macsmc: seconds = sign_extend48(CLKM + offset) >> 15 (used after R2)."""
    v = (int.from_bytes(clkm_le6, "little") + int.from_bytes(offset_le6, "little")) & ((1 << 48) - 1)
    if v & (1 << 47):
        v -= 1 << 48
    return v >> 15


def pmu_cells(read):
    out = {}
    for name, (addr, size) in PMU_CELLS.items():
        try:
            out[name] = read(addr, size).hex()
        except Exception as e:
            out[name] = f"error: {e}"
    return out


RTKIT_EP_SYSLOG, RTKIT_EP_IOREPORT = 2, 4
SYSLOG_LOG = 5


def rtkit_ack_required(ep, msg):
    """SYSLOG_LOG on ep 2, IOREPORT type 0x8 / 0xc on ep 4 (type = bits 59:52)."""
    typ = (msg >> 52) & 0xff
    return (ep == RTKIT_EP_SYSLOG and typ == SYSLOG_LOG) or (ep == RTKIT_EP_IOREPORT and typ in (0x8, 0xc))


class Mailbox:
    """The only path to the SMC. read32/read64/write64 take absolute addresses."""

    def __init__(self, base, read32, read64, write64, now=time.monotonic):
        self.base, self._r32, self._r64, self._w64, self.now = base, read32, read64, write64, now
        self.sent = []      # (ep, msg) in order
        self.received = []  # (ep, msg) in order
        self.acked = []     # (ep, msg) RTKit system acks (echoes), also in sent

    def r32(self, off):
        return self._r32(self.base + off)

    def send(self, ep, msg):
        # The invariant of this tool: SMC endpoint, READ_KEY, size 1..4. Nothing else.
        # Explicit raises (not assert): the gate must hold under python -O as well.
        if ep != SMC_ENDPOINT or msg & 0xff != SMC_READ_KEY or not 1 <= (msg >> 16) & 0xff <= 4:
            raise PermissionError(f"PWR-R1 sends only READ_KEY <= 4 bytes on ep 0x20: {ep:#x} {msg:#x}")
        self._write(ep, msg)

    def _write(self, ep, msg):
        deadline = self.now() + PROBE_TIMEOUT_S
        while self.r32(A2I_CONTROL) & MBOX_FULL:
            if self.now() > deadline:
                raise TimeoutError("A2I mailbox full")
        self._w64(self.base + A2I_SEND0, msg)
        self._w64(self.base + A2I_SEND1, ep)
        self.sent.append((ep, msg))

    def _ack(self, ep, msg):
        """R1 rev 3: popping an RTKit system request without its ack can hang the co-processor
        (Asahi rtkit.c apple_rtkit_ioreport_rx: "must be ACKed or the co-processor will hang";
        apple_rtkit_syslog_rx_log ends with apple_rtkit_send_message(rtk, EP_SYSLOG, msg); m1n1
        rtkit.c asc_try_send of the received message). The ack is the received message echoed
        unchanged on its own endpoint: no management message, no SMC key operation."""
        if (ep, msg) != self.received[-1] or not rtkit_ack_required(ep, msg):
            raise PermissionError(f"PWR-R1 acks only a just-received SYSLOG_LOG / IOREPORT 8,0xc: {ep:#x} {msg:#x}")
        self._write(ep, msg)
        self.acked.append((ep, msg))

    def recv(self):
        if self.r32(I2A_CONTROL) & MBOX_EMPTY:
            return None
        m0 = self._r64(self.base + I2A_RECV0)
        m1 = self._r64(self.base + I2A_RECV1) & 0xffffffff
        self.received.append((m1, m0))
        if rtkit_ack_required(m1, m0):
            self._ack(m1, m0)
        return m1, m0


def wait_reply(mb, mid):
    deadline = mb.now() + PROBE_TIMEOUT_S
    while mb.now() <= deadline:
        r = mb.recv()
        if r is None:
            continue
        ep, m0 = r
        if ep == SMC_ENDPOINT and m0 & 0xff != SMC_NOTIFICATION and (m0 >> 12) & 0xf == mid:
            return m0
    return None


def read_key(mb, key, size, mid):
    mb.send(SMC_ENDPOINT, read_msg(key, size, mid))
    r = wait_reply(mb, mid)
    if r is None:
        return {"key": key, "size": size, "timeout": True}
    res, rsize, val = r & 0xff, (r >> 16) & 0xff, r >> 32
    e = {"key": key, "size": size, "result": res, "reply_size": rsize}
    if res == 0:
        e["value_hex"] = struct.pack("<I", val)[:size].hex()
    return e


def census(mb, log=print):
    out = {"passive": {
        "asc_cpu_control": hex(mb.r32(ASC_CPU_CONTROL)), "asc_cpu_status": hex(mb.r32(ASC_CPU_STATUS)),
        "a2i_control": hex(mb.r32(A2I_CONTROL)), "i2a_control": hex(mb.r32(I2A_CONTROL))}}
    drained = []
    while len(drained) < MAX_DRAIN:
        r = mb.recv()
        if r is None:
            break
        drained.append([r[0], hex(r[1])])
    out["drained_before_probe"] = drained
    probe = read_key(mb, "#KEY", 4, PROBE_ID)
    out["probe"] = probe
    if probe.get("timeout") or probe.get("result"):
        out["endpoint_live"] = False
        log("SMC endpoint 0x20 not live without a wake: nothing else sent")
        return out
    out["endpoint_live"] = True
    mid = 1
    out["keys"] = []
    for key, size in VALUE_KEYS:
        out["keys"].append(read_key(mb, key, size, mid))
        mid = mid % 14 + 1  # ids 1..14; 15 is reserved for the #KEY probes
    end = read_key(mb, "#KEY", 4, PROBE_ID)
    out["end_check"] = end
    out["end_check_ok"] = end.get("value_hex") == probe.get("value_hex")
    log(f"SMC census: key count {probe.get('value_hex')}, {len(out['keys'])} reads, end check "
        f"{'OK' if out['end_check_ok'] else 'FAILED'}")
    return out


def run(args):
    sys.path.insert(0, str(Path(args.proxyclient).resolve()))
    # NOT `from m1n1.setup import ...`: that module calls PMU(u).reset_panic_counter() twice, an
    # SPMI NVMEM write. Connect the way run_uefi.py does (proxy, bootstrap, utils) and nothing else.
    from m1n1.proxy import UartInterface, M1N1Proxy  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402
    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    u = ProxyUtils(p)
    t0 = time.time()
    node = u.adt["/arm-io/smc"]
    base = node.get_reg(0)[0]
    mb = Mailbox(base, p.read32, p.read64, p.write64)
    receipt = {
        "schema": SCHEMA, "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "adt": {"reg": [[hex(a), hex(s)] for a, s in (node.get_reg(i) for i in range(len(node.reg)))],
                "interrupts": list(getattr(node, "interrupts", [])),
                "compatible": list(getattr(node, "compatible", []))},
    }
    receipt.update(census(mb))
    receipt["asc_cpu_control_after"] = hex(mb.r32(ASC_CPU_CONTROL))
    receipt["sent"] = [[ep, hex(m)] for ep, m in mb.sent]
    receipt["received"] = [[ep, hex(m)] for ep, m in mb.received]
    try:
        from m1n1.hw.pmu import PMU  # noqa: E402  (SPMI reads only)
        pmu = PMU(u)
        receipt["pmu_adt"] = pmu.adt_path
        receipt["pmu"] = pmu_cells(lambda a, n: pmu.spmi.read(pmu.reg, a, n))
    except Exception as e:
        receipt["pmu_error"] = str(e)
    receipt["elapsed_s"] = round(time.time() - t0, 3)
    data = json.dumps(receipt, indent=1, sort_keys=True).encode()
    Path(args.out).write_bytes(data)
    print(f"receipt {args.out} sha256 {hashlib.sha256(data).hexdigest()}")


class FakeSmc:
    """Host model of the mailbox registers; records every register write."""

    def __init__(self, base=0x23e400000, live=True, keys=None, stale=0, system=()):
        self.base, self.live, self.t = base, live, 0.0
        self.keys = keys if keys is not None else {"#KEY": b"\x00\x00\x05\x00", "B0AV": b"\xa2\x30",
                                                    "BUIC": b"\x32", "NTAP": b"\x00", "BCF0": b"\x00"}
        self.i2a = [(SMC_ENDPOINT, 0x18 | (0x72030100 << 32))] * stale + list(system)
        self.writes, self.send0 = [], None

    def now(self):
        self.t += 0.001
        return self.t

    def read32(self, a):
        off = a - self.base
        if off == I2A_CONTROL:
            return 0 if self.i2a else MBOX_EMPTY
        if off == A2I_CONTROL:
            return 0
        if off in (ASC_CPU_CONTROL, ASC_CPU_STATUS):
            return 0x10
        raise AssertionError(f"unexpected read32 {off:#x}")

    def read64(self, a):
        off = a - self.base
        if off == I2A_RECV0:
            return self.i2a[0][1]
        assert off == I2A_RECV1
        return self.i2a.pop(0)[0]

    def write64(self, a, v):
        off = a - self.base
        self.writes.append((off, v))
        assert off in (A2I_SEND0, A2I_SEND1), f"write to {off:#x}"
        if off == A2I_SEND0:
            self.send0 = v
            return
        if v != SMC_ENDPOINT:
            return  # an RTKit system ack: consumed, no reply
        if not self.live:
            return
        m = self.send0
        size, mid, key = (m >> 16) & 0xff, (m >> 12) & 0xf, (m >> 32).to_bytes(4, "big").decode()
        val = self.keys.get(key)
        if val is None or len(val) != size:
            self.i2a.append((SMC_ENDPOINT, 0x84 | (mid << 12)))
        else:
            self.i2a.append((SMC_ENDPOINT, (mid << 12) | (size << 16) |
                             (int.from_bytes(val, "little") << 32)))


def selftest():
    # live endpoint, two stale notifications waiting
    f = FakeSmc(stale=2)
    mb = Mailbox(f.base, f.read32, f.read64, f.write64, now=f.now)
    out = census(mb, log=lambda *_: None)
    assert out["endpoint_live"] and out["end_check_ok"], out.get("end_check")
    assert len(out["drained_before_probe"]) == 2
    assert out["probe"]["value_hex"] == "00000500"
    b0av = next(k for k in out["keys"] if k["key"] == "B0AV")
    assert b0av["value_hex"] == "a230"
    bcf0 = [k for k in out["keys"] if k["key"] == "BCF0"]
    assert bcf0[0].get("value_hex") == "00" and bcf0[1]["result"] == 0x84
    assert len(mb.sent) == 2 + len(VALUE_KEYS) and not mb.acked
    for ep, m in mb.sent:  # the invariant: SMC endpoint, READ_KEY, size 1..4, never mgmt
        assert ep == SMC_ENDPOINT and m & 0xff == SMC_READ_KEY and 1 <= (m >> 16) & 0xff <= 4
    assert all(off in (A2I_SEND0, A2I_SEND1) for off, _ in f.writes)
    # R1 rev 3: waiting RTKit system requests are acked by an exact echo, nothing else
    syslog, ioreport, other = (2, (5 << 52) | 7), (4, (0x8 << 52) | 0x1234), (2, (8 << 52) | 1)
    f = FakeSmc(stale=1, system=[syslog, ioreport, other])
    mb = Mailbox(f.base, f.read32, f.read64, f.write64, now=f.now)
    out = census(mb, log=lambda *_: None)
    assert out["endpoint_live"] and out["end_check_ok"]
    assert mb.acked == [syslog, ioreport], mb.acked          # SYSLOG_INIT (type 8 on ep 2) needs none
    assert [s for s in mb.sent if s[0] != SMC_ENDPOINT] == [syslog, ioreport]
    try:
        mb._ack(*syslog)                                       # not the message just received
        raise RuntimeError("ack gate let a non-echo through")
    except PermissionError:
        pass
    # endpoint not live: exactly one message, then nothing
    f = FakeSmc(live=False)
    mb = Mailbox(f.base, f.read32, f.read64, f.write64, now=f.now)
    out = census(mb, log=lambda *_: None)
    assert out["endpoint_live"] is False and len(mb.sent) == 1 and len(f.writes) == 2
    # the send gate refuses anything else
    for ep, m in ((0, 0x6 << 52 | 0x220), (SMC_ENDPOINT, 0x11 | (1 << 16)), (SMC_ENDPOINT, 0x17),
                  (SMC_ENDPOINT, 0x10 | (8 << 16))):
        try:
            mb.send(ep, m)
            raise RuntimeError("send gate let a forbidden message through")
        except PermissionError:
            pass
    # RTC arithmetic and PMU reads
    t = 1763340000
    off = (t << 15) - 123456
    assert rtc_seconds((123456).to_bytes(6, "little"), (off & ((1 << 48) - 1)).to_bytes(6, "little")) == t
    reads = []
    cells = pmu_cells(lambda a, n: reads.append((a, n)) or bytes(n))
    assert cells["rtc_offset"] == "00" * 6 and len(reads) == len(PMU_CELLS)
    print("smc_census selftest: OK")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out")
    ap.add_argument("--proxyclient", default=os.environ.get(
        "M1N1_PROXYCLIENT", str(Path(__file__).resolve().parents[1] / "m1n1_windows/proxyclient")))
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.out:
        ap.error("--out is required")
    return run(a)


if __name__ == "__main__":
    main()
