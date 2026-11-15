"""Reference brcmfmac PCIe bring-up logic in Python, a 1:1 port of drivers/wireless/common.

Used by proxy_bcm_refdownload.py (m1n1 proxy, no guest) and host-tested against the C
code (tests/test_wifi_bt_bcm_ref.py).  Behaviour reference: brcmfmac chip.c / pcie.c /
firmware.c (ISC), as for the C port.
"""
from __future__ import annotations

import struct

# agent / core constants (bcma_regs.h, bcma.h, chipcommon.h, brcmfmac chip.c)
AI_IOCTL, AI_IOCTL_CLK, AI_IOCTL_FGC = 0x408, 0x1, 0x2
AI_RESET_CTL, AI_RESET_CTL_RESET = 0x800, 0x1
COREID_CC, COREID_80211, COREID_PMU, COREID_PCIE2, COREID_CR4, COREID_GCI = 0x800, 0x812, 0x827, 0x83C, 0x83E, 0x840
CC_INTSTATUS, CC_WATCHDOG, CC_EROMPTR = 0x20, 0x80, 0xFC
WD_F0_EN, WD_ALL_FN_EN, WD_COUNTER_MASK, WD_ENABLE_MASK = 0x10000000, 0x80000000, 0x0FFFFFFF, 0xF0000000
CR4_CAP, CR4_BANKIDX, CR4_BANKINFO, CR4_CPUHALT = 0x04, 0x40, 0x44, 0x20
D11_PHYCLOCKEN, D11_PHYRESET = 0x4, 0x8
PCIE2_CONFIGADDR, PCIE2_CONFIGDATA = 0x120, 0x124
PCIE2_MBINT, PCIE2_MBMASK, PCIE2_64_MBINT, PCIE2_64_MBMASK = 0x48, 0x4C, 0xC30, 0xC34
PCIE2_CFG_BAR1_WINSZ, PCIE2_CFG_TLCNTRL_5, PCIE_CFG_INTMASK = 0x4E0, 0x814, 0x94
SEED_LEN, SEED_MAGIC = 0x100, 0xFEEDC0DE


class Core:
    def __init__(self, cid, rev, base, wrap):
        self.id, self.rev, self.base, self.wrap = cid, rev, base, wrap

    def __repr__(self):
        return f"core {self.id:#x} r{self.rev} base {self.base:#x} wrap {self.wrap:#x}"


def erom_scan(rd32, enum_base: int) -> list[Core]:
    """brcmf_chip_dmp_erom_scan; bounded like bcm_bp_erom_scan."""
    addr = rd32(enum_base + CC_EROMPTR)
    start = addr
    if addr in (0, 0xFFFFFFFF) or addr & 3:
        raise ValueError("bad EROM pointer")
    cores = []

    def nxt():
        nonlocal addr
        if (addr - start) // 4 >= 1024:
            raise ValueError("EROM too long")
        v = rd32(addr)
        addr += 4
        t = v & 0xF
        if (t & ~0x8) == 0x5:
            t = 0x5
        return v, t

    def regaddr():
        nonlocal addr
        base = wrap = 0
        v, d = nxt()
        if d == 0x3:
            wraptype = 3
        elif d == 0x5:
            addr -= 4
            wraptype = 2
        else:
            addr -= 4
            return None
        while base == 0 or wrap == 0:
            while True:
                v, d = nxt()
                if d == 0xF:
                    addr -= 4
                    return None
                if d in (0x5, 0x1):
                    break
            if d == 0x1:
                addr -= 4
                return base, wrap
            if v & 0x8:
                nxt()
            sz = (v >> 4) & 3
            if sz == 3:
                s, _ = nxt()
                if s & 0x8:
                    nxt()
            if sz not in (0, 1):
                continue
            st = (v >> 6) & 3
            if base == 0 and st == 0:
                base = v & 0xFFFFF000
            if wrap == 0 and st == wraptype:
                wrap = v & 0xFFFFF000
        return base, wrap

    t = 0
    while t != 0xF:
        v, t = nxt()
        if not (v & 1) or t != 0x1:
            continue
        cid = (v >> 8) & 0xFFF
        v, t = nxt()
        if (v & 0xF) != 0x1:
            raise ValueError("EROM: second component word missing")
        nmw, nsw, rev = (v >> 14) & 0x1F, (v >> 19) & 0x1F, (v >> 24) & 0xFF
        if nmw + nsw == 0 and cid not in (COREID_PMU, COREID_GCI):
            continue
        r = regaddr()
        if r is None:
            continue
        cores.append(Core(cid, rev, r[0], r[1]))
        t = 0
    return cores


def find(cores, cid):
    return next((c for c in cores if c.id == cid), None)


def installer_process_nvram(text: bytes) -> bytes:
    """asahi-installer asahi_firmware/wifi.py process_nvram: strip whitespace around each
    key ("key =value" in macOS files); this is what Linux's brcmfmac actually receives."""
    lines = []
    for line in text.decode("ascii").split("\n"):
        if not line or "=" not in line:
            continue  # the installer would reject such a file; real files have none
        key, value = line.split("=", 1)
        lines.append(f"{key.strip()}={value}\n")
    return "".join(lines).encode("ascii")


def nvram_image(text: bytes, installer: bool = True, mac: bytes | None = None) -> bytes:
    """asahi-installer process_nvram (unless installer=False), then brcmf_fw_nvram_strip as
    its character state machine (IDLE/KEY/VALUE/COMMENT); single-device files only."""
    if installer:
        text = installer_process_nvram(text)
    data = text[:64000]
    n = len(data)
    def is_nv(c):
        return c != 0x23 and 0x20 <= c < 0x7F
    def is_ws(c):
        return c in (0x20, 0x0D, 0x0A, 0x09)
    out = bytearray()
    st, pos, entry, boardrev = "IDLE", 0, 0, False
    while pos < n:
        c = data[pos]
        if st == "IDLE":
            if c == 0x0A:
                st = "COMMENT"
                continue
            if is_ws(c) or c == 0:
                pos += 1
                continue
            if c == 0x23:
                st = "COMMENT"
                continue
            if is_nv(c):
                entry = pos
                st = "KEY"
                continue
            pos += 1
        elif st == "KEY":
            if c == 0x3D:
                key = data[entry:pos]
                st = "COMMENT" if key.startswith(b"RAW1") else "VALUE"
                if key.startswith(b"devpath") or key.startswith(b"pcie/"):
                    raise ValueError("multi-device NVRAM not supported")
                if key.startswith(b"boardrev"):
                    boardrev = True
                if mac is not None and key.startswith(b"macaddr"):
                    st = "COMMENT"
                pos += 1
                continue
            if not is_nv(c) or c == 0x20:
                st = "COMMENT"
                continue
            pos += 1
        elif st == "VALUE":
            if not is_nv(c):
                if len(out) + (pos - entry) + 1 >= 64000:
                    break
                out += data[entry:pos] + b"\0"
                st = "IDLE"
                continue
            pos += 1
        else:  # COMMENT: skip to after the next newline (or end)
            e = data.find(b"\n", pos)
            if e < 0:
                e2 = data.find(b"\0", pos)
                if e2 < 0:
                    break
                e = e2
            pos = e + 1
            st = "IDLE"
    if st == "VALUE" and pos >= n:
        pass  # brcmfmac drops a value not terminated before the buffer end
    if not boardrev:
        out += b"boardrev=0xff\0"
    if mac is not None:
        # brcmf_fw_add_macaddr ("macaddr=%pM"), appended when the platform supplies a MAC
        # (Asahi: m1n1 fills local-mac-address from the ADT); a macaddr line in the file
        # would have been stripped by the parser in that case
        out += b"macaddr=" + b":".join(b"%02x" % c for c in mac) + b"\0"
    padded = (len(out) + 1 + 3) & ~3
    out += b"\0" * (padded - len(out))
    words = padded // 4
    token = ((~words & 0xFFFF) << 16) | (words & 0xFFFF)
    return bytes(out) + struct.pack("<I", token)


def dl_plan(rambase: int, ramsize: int, tcm_len: int, fw_len: int, nv_len: int) -> dict:
    """bcm_dl_make_plan."""
    top = rambase + ramsize
    heap_end = ((rambase + fw_len + 0x1000 + 3) & ~3) + 0x10000
    if not ramsize or not fw_len or not nv_len or nv_len & 3 or top > tcm_len:
        raise ValueError("plan range")
    if top - nv_len - SEED_LEN - 8 < heap_end:
        raise ValueError("seed would reach the bootloader heap")
    nv = top - nv_len
    return {"fw_addr": rambase, "nvram_addr": nv, "seed_footer_addr": nv - 8,
            "seed_addr": nv - 8 - SEED_LEN, "clear_from": rambase + fw_len,
            "clear_to": nv - 8 - SEED_LEN, "last_word": top - 4}


def seed_footer() -> bytes:
    return struct.pack("<II", SEED_LEN, SEED_MAGIC)
