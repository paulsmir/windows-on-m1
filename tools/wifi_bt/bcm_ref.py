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


# --- platform MAC redaction (bcm_redact_mac in bcm_fw.c) -----------------------------------

def redact_mac(buf: bytes, mac: bytes | None) -> tuple[bytes, int]:
    """Raw 6-byte occurrences -> zeros, "hh:hh:hh:hh:hh:hh" (either case) -> "xx:..."."""
    if not mac:
        return bytes(buf), 0
    b = bytearray(buf)
    text = ":".join("%02x" % c for c in mac).encode()
    hits, i = 0, 0
    while i + 6 <= len(b):
        if b[i:i + 6] == mac:
            b[i:i + 6] = b"\0" * 6
            hits += 1
            i += 6
            continue
        if i + 17 <= len(b) and bytes(b[i:i + 17]).lower() == text:
            b[i:i + 17] = b"xx:xx:xx:xx:xx:xx"
            hits += 1
            i += 17
            continue
        i += 1
    return bytes(b), hits


# --- msgbuf shared area / ring info (brcmfmac pcie.c offsets, as bcm_msgbuf.h) ---------------

SH_FLAG_BITS = {0x10000: "DMA_INDEX", 0x100000: "DMA_2B_IDX", 0x2000000: "USE_MAILBOX",
                0x8000000: "TIMESTAMP_DB0", 0x10000000: "HOSTRDY_DB1", 0x20000000: "NO_OOB_DW",
                0x40000000: "INBAND_DS", 0x80000000: "DAR"}
# bcm_msgbuf.c ring_max_item / item sizes (v7) for CTRL_SUBMIT, RXPOST, CTRL_CPL, TX_CPL, RX_CPL
HOST_RING_MAX_ITEM = (64, 2048, 64, 1024, 2048)
HOST_RING_ITEM_V7 = (40, 32, 24, 24, 40)


def decode_shared(rd32, sh: int) -> dict:
    flags = rd32(sh + 0)
    w34 = rd32(sh + 32)
    d = {"flags": flags, "version": flags & 0xFF,
         "flag_names": [n for bit, n in SH_FLAG_BITS.items() if flags & bit],
         "console_addr": rd32(sh + 20), "fwid": rd32(sh + 28),
         "max_rxbufpost": (w34 >> 16) & 0xFFFF, "rx_dataoffset": rd32(sh + 36),
         "htod_mb_data_addr": rd32(sh + 40), "dtoh_mb_data_addr": rd32(sh + 44),
         "ring_info_addr": rd32(sh + 48), "dma_scratch_len": rd32(sh + 52),
         "dma_ringupd_len": rd32(sh + 64), "flags2": rd32(sh + 80), "host_cap": rd32(sh + 84),
         "flags3": rd32(sh + 108), "host_cap2": rd32(sh + 112)}
    d["dma_idx_sz"] = (2 if flags & 0x100000 else 4) if flags & 0x10000 else 0
    d["mb_via_ctl"] = not (flags & 0x2000000)
    return d


def decode_ringinfo(rd32, ri: int) -> dict:
    w52, w56 = rd32(ri + 52), rd32(ri + 56)
    return {"ringmem": rd32(ri + 0), "h2d_w_idx_ptr": rd32(ri + 4), "h2d_r_idx_ptr": rd32(ri + 8),
            "d2h_w_idx_ptr": rd32(ri + 12), "d2h_r_idx_ptr": rd32(ri + 16),
            "max_flowrings": w52 & 0xFFFF, "max_submissionrings": (w52 >> 16) & 0xFFFF,
            "max_completionrings": w56 & 0xFFFF}


def check_r4(sh: dict, ri: dict | None, tcm_len: int) -> list[str]:
    """The conditions AppleBcmProbe ProbeMsgbufUp relies on (MsgbufStatus 2/4/5 and the TCM
    index layout); empty list = the probe's parse would accept this firmware."""
    bad = []
    if not 5 <= sh["version"] <= 7:
        bad.append("version %d outside 5..7 (MsgbufStatus 2)" % sh["version"])
    if not sh["ring_info_addr"] or sh["ring_info_addr"] + 64 > tcm_len:
        bad.append("ring_info_addr out of TCM (MsgbufStatus 4)")
        return bad
    if ri is None:
        return bad + ["ring info not read"]
    if not ri["ringmem"] or ri["ringmem"] + 5 * 16 > tcm_len:
        bad.append("ringmem out of TCM (MsgbufStatus 5)")
    for k in ("h2d_w_idx_ptr", "h2d_r_idx_ptr", "d2h_w_idx_ptr", "d2h_r_idx_ptr"):
        if not ri[k] or ri[k] + 4 * 3 > tcm_len:
            bad.append("%s out of TCM (TCM indices unusable)" % k)
    if sh["version"] >= 6 and (ri["max_submissionrings"] < 2 or ri["max_completionrings"] < 3):
        bad.append("fewer common rings than 2 H2D + 3 D2H")
    if ri["max_flowrings"] > 512:
        bad.append("max_flowrings > 512 (brcmfmac rejects)")
    return bad
