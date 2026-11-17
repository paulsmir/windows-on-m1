#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""PWR-R1: read-only SMC census through the m1n1 proxy (docs/drivers/power/PWR1_DESIGN.md 8.1).

Runs at `Running proxy`, before any chainload. It
  1. records the ADT /arm-io/smc node (reg, interrupts, compatible) and the ASC CPU state,
  2. wakes the SMC RTKit endpoint WITHOUT touching ASC CPU_CONTROL (no boot(), only the
     management INIT message the Asahi driver also sends),
  3. reads #KEY and the key-info (size, type, flags) of every key (metadata only),
  4. reads the VALUE of allow-listed keys only, and only if readable and not a FUNCTION key,
  5. quiesces the RTKit session (AP then IOP QUIESCED, Asahi apple_rtkit_quiesce),
  6. writes a JSON receipt.
It never sends WRITE_KEY or RW_KEY: the endpoint object is wrapped and those methods raise.

Usage (bench, preregistered run only):
  M1N1DEVICE=<proxy tty> python3 tools/smc_census.py --out <receipt.json>
Offline self-check (no hardware):  python3 tools/smc_census.py --selftest
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import time
from pathlib import Path

SCHEMA = "apple-smc-census/1"

# Keys whose VALUES may be read (PWR1 1.3-1.6). Everything else: metadata only.
VALUE_KEYS = (
    # battery
    "B0AV", "B0AC", "B0AP", "BUIC", "B0RM", "B0FC", "B0DC", "B0AT", "B0CT", "B0TE", "B0TF",
    "BNCB", "BITV", "BVVN", "BLPM", "BLPX", "B0RC", "B0RI", "B0RV", "BBAD", "BSFC", "BCF0",
    "BMDN", "BMSN", "BMDT", "BAAC",
    # charger / AC (read only; CHWA/CHLS/CHTE/CH0x are policy state, read to learn the layout)
    "CHCE", "CHCC", "CHIS", "CHNC", "CH0R", "CHSC", "ACSt", "AC-n", "AC-i", "ACPW", "CHWA",
    "CHLS", "CHTE", "CH0C", "CH0I", "CH0K", "CH0B",
    # input + notifications
    "MSLD", "bHLD", "NTAP",
    # power / temperature receipts (Asahi hwmon-common/-laptop + macsmc-power debug)
    "PSTR", "PDTR", "PMVR", "PHPC", "PSVR", "PPMC", "PPSC", "TH0x", "TB0T", "TCHP", "TW0P",
    "SBAV", "VD0R", "ID0R",
    # RTC counter
    "CLKM",
)
FLAG_READ, FLAG_WRITE, FLAG_FUNCTION = 0x80, 0x40, 0x10
MAX_VALUE_SIZE = 32


def value_allowed(key, size, flags):
    """The only gate for reading a value."""
    return (key in VALUE_KEYS and bool(flags & FLAG_READ) and not flags & FLAG_FUNCTION
            and 0 < size <= MAX_VALUE_SIZE)


class ReadOnlySMC:
    """Wraps the proxyclient SMCEndpoint; any write path raises before reaching the SMC."""

    WRITE_METHODS = ("write", "rw", "write8", "write16", "write32", "write64", "rw32")

    def __init__(self, ep):
        self._ep = ep

    def __getattr__(self, name):
        if name in self.WRITE_METHODS:
            raise PermissionError(f"PWR-R1 is read-only: {name} refused")
        return getattr(self._ep, name)


# PMU NVMEM cells (Asahi t8103.dtsi nub_spmi pmic@f, fixed layout): read-only, informational for
# the RTC read path (PWR2) and the power-off contract (does a watchdog reset count as a panic?).
PMU_CELLS = {
    "boot_stage": (0x9f01, 1),
    "error_counts": (0x9f02, 1),   # bits 0-3 boot_error_count, 4-7 panic_count
    "boot_error_stage": (0x9f03, 1),
    "shutdown_flag_byte": (0x9f0f, 1),  # bit 3 = shutdown_flag
    "pm_setting": (0xd001, 1),
    "rtc_offset": (0xd100, 6),
}


def rtc_seconds(clkm_le6, offset_le6):
    """Asahi rtc-macsmc: seconds = sign_extend48(CLKM + offset) >> 15."""
    v = (int.from_bytes(clkm_le6, "little") + int.from_bytes(offset_le6, "little")) & ((1 << 48) - 1)
    if v & (1 << 47):
        v -= 1 << 48
    return v >> 15


def pmu_cells(read):
    """read(addr, size) -> bytes; only reads, never writes."""
    out = {}
    for name, (addr, size) in PMU_CELLS.items():
        try:
            out[name] = read(addr, size).hex()
        except Exception as e:
            out[name] = f"error: {e}"
    return out


def census(smcep, log=print):
    keys = []
    count = struct.unpack(">I", smcep.read("#KEY", 4))[0]
    for i in range(count):
        k = smcep.get_key_by_index(i)
        entry = {"index": i, "key": k}
        try:
            size, typ, flags = smcep.get_key_info(k)
            entry.update(size=size, type=typ, flags=flags)
        except Exception as e:  # key-info error is data
            entry["info_error"] = str(e)
            keys.append(entry)
            continue
        if value_allowed(k, size, flags):
            try:
                entry["value_hex"] = smcep.read(k, size).hex()
            except Exception as e:
                entry["read_error"] = str(e)
        keys.append(entry)
    log(f"SMC census: {count} keys, {sum('value_hex' in e for e in keys)} values read")
    return count, keys


def run(args):
    sys.path.insert(0, str(Path(args.proxyclient).resolve()))
    from m1n1.setup import u  # noqa: E402  (connects to the proxy; M1N1DEVICE)
    from m1n1.fw.smc import SMCClient  # noqa: E402

    t0 = time.time()
    node = u.adt["/arm-io/smc"]
    receipt = {
        "schema": SCHEMA,
        "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "adt": {
            "reg": [[hex(a), hex(s)] for a, s in (node.get_reg(i) for i in range(len(node.reg)))],
            "interrupts": list(getattr(node, "interrupts", [])),
            "compatible": list(getattr(node, "compatible", [])),
        },
    }
    smc_base = node.get_reg(0)[0]
    smc = SMCClient(u, smc_base)
    receipt["asc_cpu_control_before"] = hex(smc.asc.CPU_CONTROL.val)
    # No smc.start(): that calls ASC boot() = CPU_CONTROL RUN write. The SMC is running
    # (iBoot); only the management wake message is sent, as Asahi apple_rtkit_wake does.
    smc.mgmt.start()
    smc.mgmt.wait_boot(3)
    smc.start_ep(0x20)
    ep = ReadOnlySMC(smc.epmap[0x20])
    receipt["shmem"] = hex(smc.epmap[0x20].shmem)
    receipt["key_count"], receipt["keys"] = census(ep)
    smc.stop()  # AP QUIESCED, then IOP QUIESCED (0x10); not shutdown
    receipt["asc_cpu_control_after"] = hex(smc.asc.CPU_CONTROL.val)
    # PMU NVMEM over SPMI, reads only (proxyclient PMU/SPMI, MIT).
    try:
        from m1n1.hw.pmu import PMU  # noqa: E402
        pmu = PMU(u)
        receipt["pmu_adt"] = pmu.adt_path
        receipt["pmu"] = pmu_cells(lambda a, n: pmu.spmi.read(pmu.reg, a, n))
        clkm = next((k.get("value_hex") for k in receipt["keys"] if k["key"] == "CLKM"), None)
        off = receipt["pmu"].get("rtc_offset", "")
        if clkm and len(off) == 12:
            secs = rtc_seconds(bytes.fromhex(clkm)[:6], bytes.fromhex(off))
            receipt["rtc_unix_s"] = secs
            receipt["host_unix_s"] = int(time.time())
    except Exception as e:
        receipt["pmu_error"] = str(e)
    receipt["elapsed_s"] = round(time.time() - t0, 3)
    data = json.dumps(receipt, indent=1, sort_keys=True).encode()
    Path(args.out).write_bytes(data)
    print(f"receipt {args.out} sha256 {hashlib.sha256(data).hexdigest()}")


def selftest():
    class Fake:
        def __init__(self):
            self.keys = {"#KEY": (4, "ui32", 0x80, b"\x00\x00\x00\x04"),
                         "B0AV": (2, "ui16", 0x80, b"\xa2\x30"),
                         "MBSE": (4, "ch8*", 0x50, b"offw"),
                         "CHWA": (1, "flag", 0xc0, b"\x00"),
                         "XXXX": (2, "ui16", 0x80, b"\x01\x02")}
            self.order = ["B0AV", "CHWA", "MBSE", "XXXX"]
            self.reads = []

        def read(self, k, size):
            self.reads.append(k)
            return self.keys[k][3][:size]

        def get_key_by_index(self, i):
            return self.order[i]

        def get_key_info(self, k):
            return self.keys[k][:3]

        def write(self, *a):
            raise AssertionError("write reached the SMC")

    f = Fake()
    ro = ReadOnlySMC(f)
    try:
        ro.write("NTAP", b"\x01")
        raise AssertionError("write not refused")
    except PermissionError:
        pass
    count, keys = census(ro, log=lambda *_: None)
    assert count == 4
    assert f.reads == ["#KEY", "B0AV", "CHWA"], f.reads  # MBSE (function) and XXXX not read
    assert keys[0]["value_hex"] == "a230"
    assert "value_hex" not in keys[2] and "value_hex" not in keys[3]
    assert not value_allowed("MBSE", 4, 0xd0)
    # RTC arithmetic (Asahi rtc-macsmc): 2^15 ticks per second, 48-bit sign extension
    t = 1763340000
    off = (t << 15) - 123456
    assert rtc_seconds((123456).to_bytes(6, "little"), (off & ((1 << 48) - 1)).to_bytes(6, "little")) == t
    reads = []
    cells = pmu_cells(lambda a, n: reads.append((a, n)) or bytes(n))
    assert cells["rtc_offset"] == "00" * 6 and (0xd100, 6) in reads and len(reads) == len(PMU_CELLS)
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
