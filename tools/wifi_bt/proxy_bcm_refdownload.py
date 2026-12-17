#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reference BCM4378 firmware boot from the m1n1 proxy, no guest OS (EXP2510 discriminator).

Runs the brcmfmac PCIe bring-up through m1n1's own Device-nGnRE mapping of the PCIe window,
with the same firmware and NVRAM bytes the Windows probe uses, and reports whether the
dongle publishes its shared-area pointer.  Logic = tools/wifi_bt/bcm_ref.py (host-tested
1:1 against drivers/wireless/common).

Prerequisites: J313 at "Running proxy" on the WIFI_PCIE_LINK m1n1 image (wifi/bench-int),
freshly rebooted proxy, no guest.  Run with the bench's complete proxyclient tree:

  M1N1DEVICE=... PYTHONPATH=<proxyclient> python3 proxy_bcm_refdownload.py \
      --fw shikoku.trx --nvram nvram-u.txt --out <evidence dir>

Never calls pcie_shutdown; touches only the APCIE port-0 root port config, the wireless
function's config/BARs, and the chip behind them.  Bus mastering stays OFF (no DART set up
in proxy mode; the firmware boot to the shared pointer performs no host DMA).
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bcm_ref as r  # noqa: E402

from m1n1.setup import p, u, iface  # noqa: E402  (bench proxyclient on PYTHONPATH)

MACHINE = json.loads((Path(__file__).resolve().parents[2] / "config/wireless-machines.json").read_text())["machines"]["j313"]
ENUM_BASE = 0x18000000
RAMBASE = 0x352000              # chip table tcm_rambase for 0x4378
OTP_BASE, OTP_WORDS = 0x1120, 0x170
GUARD_ADDR = 0x362350           # __stack_chk_guard of this image (file value 0xBAADF00D)
END_MAGIC = 0xFEED0E2D          # brcmf_alloc_rtlv END type (Asahi: only with a signature)

# Table-driven variants; each runs as: watchdog reset + passive + download + release +
# 5 s poll + dumps (console tail, 0x40ded8 arena, guard word), back to back.
VARIANTS = {
    "V1": dict(seed=True, footer=True, end_rtlv=False,
               why="Linux-identical baseline (brcmf_pcie_add_random_seed)"),
    "V2": dict(seed=False, footer=False, end_rtlv=False,
               why="no seed, no footer: same failure as V1 => the seed is not seen"),
    "V6": dict(seed=True, footer=True, end_rtlv=False, macaddr=True,
               why="V1 + macaddr= from the ADT local-mac-address, as Asahi brcmfmac appends it"),
    "V7": dict(seed=True, footer=True, end_rtlv=False, macaddr=True, decode=True,
               why="V6 + read-only decode of the shared area, ring info, ring descriptors and "
                   "the firmware console (MAC-redacted), checked against the probe's R4 parse"),
    "V3": dict(seed=True, footer=True, end_rtlv=True,
               why="only if V1 == V2: seed rTLV followed by an END rTLV (the trailer form "
                   "Asahi writes for signed firmwares), no signature/memmap"),
}


def h(v):
    return int(v, 16) if isinstance(v, str) else v


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fw", required=True)
    ap.add_argument("--nvram", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--variants", default="V1,V2", help="comma list from VARIANTS")
    ap.add_argument("--perst-first", action="store_true",
                    help="V4: m1n1 asserts PERST# before switching the wlan rail at pcie_init "
                         "(Asahi order; needs m1n1 wifi/bench-int 257d408e or later, fresh proxy)")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    res = {"steps": []}

    def step(name, **kv):
        res["steps"].append(dict(name=name, t=round(time.time(), 3), **kv))
        print("REF:", name, kv, flush=True)

    fw = Path(a.fw).read_bytes()
    wlan = u.adt["/arm-io/wlan"]
    wlan_mac = bytes(getattr(wlan, "local_mac_address", b"")[:6]) or None   # never logged
    nv_text = Path(a.nvram).read_bytes()
    nv = r.nvram_image(nv_text)
    res["fw_sha256"] = hashlib.sha256(fw).hexdigest()
    res["nvram_text_sha256"] = hashlib.sha256(nv_text).hexdigest()
    res["nvram_image_len"], res["nvram_token"] = len(nv), hex(struct.unpack("<I", nv[-4:])[0])
    step("inputs", fw_len=len(fw), nv_len=len(nv), token=res["nvram_token"])

    # --- link up through m1n1 (same code path as the guest boot) ---
    if a.perst_first:
        p.wlan_perst_first(True)
        res["perst_first"] = True
    rc = p.pcie_init()
    step("pcie_init", rc=rc)
    if rc != 0:
        raise SystemExit("pcie_init failed")

    ecam = h(MACHINE["pcie"]["ecam_base"])
    win = next(w for w in MACHINE["pcie"]["windows"] if w["kind"] == "mem32")
    pci0, cpu0 = h(win["pci"]), h(win["cpu"])

    def cfg(bus, dev, fn, reg):
        return ecam + (bus << 20) + (dev << 15) + (fn << 12) + reg

    rp = lambda reg: cfg(0, 0, 0, reg)
    f0 = lambda reg: cfg(1, 0, 0, reg)

    # root port: bus numbers, a 16 MiB memory window at bus 0xc0000000, memory decode on
    p.write32(rp(0x18), 0x00010100)
    p.write32(rp(0x20), ((pci0 + 0x00F00000) & 0xFFF00000) | ((pci0 >> 16) & 0xFFF0))
    p.write32(rp(0x24), 0x0000FFF0)          # prefetchable window closed
    p.write16(rp(0x04), (p.read16(rp(0x04)) | 0x0002) & ~0x0004)
    ids = p.read32(f0(0x00))
    step("function", ids=hex(ids))
    if ids & 0xFFFF != 0x14E4:
        raise SystemExit("no Broadcom function on bus 1")

    # BAR sizing and assignment (64-bit BAR0 at 0x10, BAR2 at 0x18)
    def bar_size(reg):
        old = p.read32(f0(reg))
        p.write32(f0(reg), 0xFFFFFFFF)
        m = p.read32(f0(reg)) & ~0xF
        p.write32(f0(reg), old)
        return (~m + 1) & 0xFFFFFFFF
    p.write16(f0(0x04), 0)                  # decode off while sizing
    s0, s2 = bar_size(0x10), bar_size(0x18)
    bar0, bar2 = pci0, pci0 + 0x00800000
    p.write32(f0(0x10), bar0); p.write32(f0(0x14), 0)
    p.write32(f0(0x18), bar2); p.write32(f0(0x1C), 0)
    p.write16(f0(0x04), 0x0002)             # memory decode on, bus master OFF
    regs, tcm = cpu0 + (bar0 - pci0), cpu0 + (bar2 - pci0)
    step("bars", bar0_size=hex(s0), bar2_size=hex(s2), bar0=hex(bar0), bar2=hex(bar2),
         cmd=hex(p.read16(f0(0x04))))

    # backplane accessor: config 0x80 window + 4 KiB BAR0 view (brcmf_pcie_buscore_*)
    cur = [None]
    def setwin(addr):
        w = addr & ~0xFFF
        if cur[0] != w:
            p.write32(f0(0x80), w)
            cur[0] = w
    def rd32(addr):
        setwin(addr); return p.read32(regs + (addr & 0xFFC))
    def wr32(addr, v):
        setwin(addr); p.write32(regs + (addr & 0xFFC), v)
    def rd16(addr):
        setwin(addr); return p.read16(regs + (addr & 0xFFE))
    pcie2_rd = lambda reg: p.read32(regs + 0x2000 + reg)
    pcie2_wr = lambda reg, v: p.write32(regs + 0x2000 + reg, v)

    chip = rd32(ENUM_BASE)
    step("chipid", raw=hex(chip))
    cores = r.erom_scan(rd32, ENUM_BASE)
    step("erom", cores=[repr(c) for c in cores])
    cc, pcie, cr4, gci = (r.find(cores, i) for i in (r.COREID_CC, r.COREID_PCIE2, r.COREID_CR4, r.COREID_GCI))
    d11s = [c for c in cores if c.id == r.COREID_80211]

    def core_disable(c, pre, rst):
        if not (rd32(c.wrap + r.AI_RESET_CTL) & 1):
            wr32(c.wrap + r.AI_IOCTL, pre | r.AI_IOCTL_FGC | r.AI_IOCTL_CLK); rd32(c.wrap + r.AI_IOCTL)
            wr32(c.wrap + r.AI_RESET_CTL, 1); time.sleep(0.00002)
            for _ in range(30):
                if rd32(c.wrap + r.AI_RESET_CTL) == 1:
                    break
                time.sleep(0.00001)
        wr32(c.wrap + r.AI_IOCTL, rst | r.AI_IOCTL_FGC | r.AI_IOCTL_CLK); rd32(c.wrap + r.AI_IOCTL)

    def core_reset(c, pre, rst, post):
        core_disable(c, pre, rst)
        for _ in range(51):
            if not (rd32(c.wrap + r.AI_RESET_CTL) & 1):
                break
            wr32(c.wrap + r.AI_RESET_CTL, 0); time.sleep(0.00005)
        wr32(c.wrap + r.AI_IOCTL, post | r.AI_IOCTL_CLK); rd32(c.wrap + r.AI_IOCTL)

    def set_passive():
        halt = rd32(cr4.wrap + r.AI_IOCTL) & r.CR4_CPUHALT
        core_reset(cr4, halt, r.CR4_CPUHALT, r.CR4_CPUHALT)
        for d in d11s:
            core_disable(d, r.D11_PHYRESET | r.D11_PHYCLOCKEN, r.D11_PHYCLOCKEN)

    def run_variant(name, var):
        nonlocal nv
        nv = r.nvram_image(nv_text, mac=wlan_mac if var.get("macaddr") else None)
        vout = out / name
        vout.mkdir(exist_ok=True)
        vres = res.setdefault("variants", {}).setdefault(name, {"config": var})
        step("variant", variant=name, **{k: v for k, v in var.items() if k != "why"})
        p.write16(f0(0x04), 0x0002)     # the previous variant's quiesce turned decode off
        cur[0] = None
        step("agents", cr4=(hex(rd32(cr4.wrap + r.AI_IOCTL)), hex(rd32(cr4.wrap + r.AI_RESET_CTL))))
        set_passive()

        # brcmf_pcie_reset_device: ASPM off, watchdog (cc rev >= 65 path), ASPM restore
        cap = 0
        ptr = p.read8(f0(0x34)) & 0xFC
        for _ in range(48):
            if ptr < 0x40:
                break
            hdr = p.read32(f0(ptr))
            if hdr & 0xFF == 0x10:
                cap = ptr
                break
            ptr = (hdr >> 8) & 0xFC
        lnk = p.read32(f0(cap + 0x10)) if cap else 0
        if cap:
            p.write16(f0(cap + 0x10), lnk & ~0x3 & 0xFFFF)
        if cc.rev >= 65:
            mask = r.WD_F0_EN | (r.WD_ALL_FN_EN if pcie.rev < 66 else 0)
            v = (rd32(cc.base + r.CC_WATCHDOG) & ~r.WD_ENABLE_MASK) | mask
            wr32(cc.base + r.CC_WATCHDOG, v)
            wr32(cc.base + r.CC_WATCHDOG, (v & ~r.WD_COUNTER_MASK) | 4)
            time.sleep(0.010)
            cur[0] = None
            wr32(cc.base + r.CC_INTSTATUS, rd32(cc.base + r.CC_INTSTATUS) | mask)
        else:
            wr32(cc.base + r.CC_WATCHDOG, 4); time.sleep(0.1); cur[0] = None
        if cap:
            p.write16(f0(cap + 0x10), lnk & 0xFFFF)
        mbint, mbmask = (r.PCIE2_64_MBINT, r.PCIE2_64_MBMASK) if pcie.rev >= 64 else (r.PCIE2_MBINT, r.PCIE2_MBMASK)
        v = pcie2_rd(mbint)
        if v != 0xFFFFFFFF:
            pcie2_wr(mbint, v)
        # the F0 subsystem reset must not have lost the function's BARs/decode (it did not in
        # EXP2506: Bar0AfterReset unchanged); re-assign if it did, and say so
        if (p.read32(f0(0x10)) & ~0xF) != bar0 or (p.read32(f0(0x18)) & ~0xF) != bar2:
            step("bars_lost_after_reset", bar0=hex(p.read32(f0(0x10))), bar2=hex(p.read32(f0(0x18))))
            p.write32(f0(0x10), bar0); p.write32(f0(0x14), 0)
            p.write32(f0(0x18), bar2); p.write32(f0(0x1C), 0)
        p.write16(f0(0x04), 0x0002)
        cur[0] = None
        step("reset", chipid_after=hex(rd32(ENUM_BASE)), linkctl=hex(lnk), cmd=hex(p.read16(f0(0x04))))
        set_passive()

        # raminfo (brcmf_chip_tcm_ramsize)
        capv = rd32(cr4.base + r.CR4_CAP)
        banks = (capv & 0xF) + ((capv >> 4) & 0xF)
        ramsize = 0
        for i in range(banks):
            wr32(cr4.base + r.CR4_BANKIDX, i)
            info = rd32(cr4.base + r.CR4_BANKINFO)
            ramsize += ((info & 0x7F) + 1) * (8192 >> 3 if info & 0x200 else 8192)
        step("raminfo", ramsize=hex(ramsize))

        # OTP after the reset (brcmf_pcie_probe order)
        otp = b"".join(struct.pack("<H", rd16(gci.base + OTP_BASE + 2 * i)) for i in range(OTP_WORDS))
        (vout / "otp.bin").write_bytes(otp)
        step("otp", sha256=hashlib.sha256(otp).hexdigest()[:16])

        # brcmf_pcie_attach + enter_download_state
        setwin(pcie.base)
        pcie2_wr(r.PCIE2_CONFIGADDR, r.PCIE2_CFG_BAR1_WINSZ)
        pcie2_wr(r.PCIE2_CONFIGDATA, pcie2_rd(r.PCIE2_CONFIGDATA))
        pcie2_wr(mbmask, 0)
        pcie2_wr(mbint, 0xFFFFFFFF)
        p.write32(f0(r.PCIE_CFG_INTMASK), 0)
        pcie2_wr(r.PCIE2_CONFIGADDR, r.PCIE2_CFG_TLCNTRL_5)
        pcie2_wr(r.PCIE2_CONFIGDATA, 0xFFFFFFFF)

        # download: firmware, last word 0, NVRAM, footer + seed, clear (brcmf_pcie_download_fw_nvram)
        pl = r.dl_plan(RAMBASE, ramsize, s2, len(fw), len(nv))
        seed = os.urandom(r.SEED_LEN)
        (vout / "seed.bin").write_bytes(seed)
        buf = u.malloc(len(fw) + 0x1000)
        t0 = time.time()
        iface.writemem(buf, fw + b"\0" * ((-len(fw)) % 4))
        p.memcpy32(tcm + pl["fw_addr"], buf, (len(fw) + 3) & ~3)
        p.write32(tcm + pl["last_word"], 0)
        iface.writemem(buf, nv)
        p.memcpy32(tcm + pl["nvram_addr"], buf, len(nv))
        clear_to = pl["nvram_addr"]
        if var["footer"]:
            iface.writemem(buf, r.seed_footer())
            p.memcpy32(tcm + pl["seed_footer_addr"], buf, 8)
            clear_to = pl["seed_footer_addr"]
        if var["seed"]:
            iface.writemem(buf, seed)
            p.memcpy32(tcm + pl["seed_addr"], buf, r.SEED_LEN)
            clear_to = pl["seed_addr"]
        if var["end_rtlv"]:
            # brcmf_alloc_rtlv(END, 0): footer {len 0 | 0xffff<<16, END} directly below the seed
            iface.writemem(buf, struct.pack("<II", 0 | (0xFFFF << 16), END_MAGIC))
            p.memcpy32(tcm + pl["seed_addr"] - 8, buf, 8)
            clear_to = pl["seed_addr"] - 8
        clr = (clear_to - pl["clear_from"]) & ~3
        p.memset32(tcm + ((pl["clear_from"] + 3) & ~3), 0, clr & ~3)
        step("download", seconds=round(time.time() - t0, 2), plan={k: hex(v) for k, v in pl.items()})

        # read-back verify of the image
        p.memcpy32(buf, tcm + pl["fw_addr"], (len(fw) + 3) & ~3)
        back = iface.readmem(buf, len(fw))
        step("verify", fw_equal=back == fw, nvram_last_word=hex(p.read32(tcm + pl["last_word"])))

        # exit_download_state: vector to TCM 0, release CR4 (brcmf_chip_cr4_set_active)
        vec = struct.unpack("<I", fw[:4])[0]
        p.write32(tcm, vec)
        before = p.read32(tcm + pl["last_word"])
        core_reset(cr4, r.CR4_CPUHALT, 0, 0)
        t1 = time.time()
        shared = before
        while time.time() - t1 < 5.0:
            time.sleep(0.05)
            shared = p.read32(tcm + pl["last_word"])
            if shared != before:
                break
        up_ms = int((time.time() - t1) * 1000)
        ok = shared != before and RAMBASE <= shared < RAMBASE + ramsize
        step("firmware_up", ok=ok, shared=hex(shared), ms=up_ms, vector=hex(vec),
             cr4=(hex(rd32(cr4.wrap + r.AI_IOCTL)), hex(rd32(cr4.wrap + r.AI_RESET_CTL))))
        vres["firmware_up"] = ok
        vres["guard_word"] = hex(p.read32(tcm + GUARD_ADDR))

        # dumps: RAM tail (console/trap), the early arena 0x40ded8.., shared area if any
        def dump(name, addr, length):
            p.memcpy32(buf, tcm + addr, length)
            data = iface.readmem(buf, length)
            (vout / f"{name}.bin").write_bytes(data)
            return data
        tail = dump("tail64k", RAMBASE + ramsize - 0x10000, 0x10000)
        dump("arena_40ded8", 0x40DED8 & ~3, 0x7F80)
        tail_red, _ = r.redact_mac(tail, wlan_mac)
        texts = [t.decode() for t in __import__("re").findall(rb"[\x20-\x7e\n]{8,}", tail_red) if b"=" not in t[:40]]
        vres["console_like_text"] = texts[:40]
        if ok:
            dump("shared256", shared, 0x100)
        if ok and var.get("decode"):
            # read-only: what AppleBcmProbe ProbeMsgbufUp will parse (R4), no TCM writes
            rd = lambda a: p.read32(tcm + a)  # noqa: E731
            sh = r.decode_shared(rd, shared)
            ri = r.decode_ringinfo(rd, sh["ring_info_addr"]) if sh["ring_info_addr"] and \
                sh["ring_info_addr"] + 64 <= s2 else None
            rings = []
            if ri and ri["ringmem"] and ri["ringmem"] + 80 <= s2:
                for i in range(5):
                    d = ri["ringmem"] + 16 * i
                    w4, base_lo, base_hi = rd(d + 4), rd(d + 8), rd(d + 12)
                    rings.append({"max_item": w4 & 0xFFFF, "len_items": w4 >> 16,
                                  "base": hex(base_hi << 32 | base_lo)})
            idx = {}
            if ri:
                for k in ("h2d_w_idx_ptr", "h2d_r_idx_ptr", "d2h_w_idx_ptr", "d2h_r_idx_ptr"):
                    if ri[k] and ri[k] + 12 <= s2:
                        idx[k] = [rd(ri[k] + 4 * j) & 0xFFFF for j in range(3)]
            con = {}
            ca = sh["console_addr"]
            if ca and ca + 20 <= s2:
                cbuf, csize, cwidx = rd(ca + 8), rd(ca + 12), rd(ca + 16)
                con = {"buf": hex(cbuf), "size": csize, "widx": cwidx}
                if 0 < csize <= 0x10000 and cwidx < csize and cbuf + csize <= s2:
                    p.memcpy32(buf, tcm + cbuf, (csize + 3) & ~3)
                    ring = iface.readmem(buf, (csize + 3) & ~3)[:csize]   # redacted before saving
                    text = ring[cwidx:] + ring[:cwidx]
                    text, hits = r.redact_mac(text, wlan_mac)
                    (vout / "console.txt").write_bytes(text)
                    con["mac_redactions"] = hits
                    con["tail"] = [l for l in text.decode("ascii", "replace").split("\n") if l.strip()][-25:]
            bad = r.check_r4(sh, ri, s2)
            step("decode", version=sh["version"], flags=hex(sh["flags"]), flag_names=sh["flag_names"],
                 dma_idx_sz=sh["dma_idx_sz"], mb_via_ctl=sh["mb_via_ctl"],
                 max_rxbufpost=sh["max_rxbufpost"], ring_info=hex(sh["ring_info_addr"]),
                 flags2=hex(sh["flags2"]), flags3=hex(sh["flags3"]),
                 ringinfo={k: (hex(v) if "ptr" in k or k == "ringmem" else v) for k, v in (ri or {}).items()},
                 rings=rings, indices=idx, console={k: v for k, v in con.items() if k != "tail"})
            vres["decode"] = {"shared": {k: v for k, v in sh.items()}, "ringinfo": ri, "rings": rings,
                              "indices": idx, "console": con, "r4_parse_failures": bad}
            for line in con.get("tail", []):
                print("REF_CONSOLE:", line, flush=True)
            print("R4_OFFLINE_PARSE %s %s" % ("OK" if not bad else "FAIL", bad), flush=True)

        # quiet: reset the chip again (firmware stopped), decode off
        v = (rd32(cc.base + r.CC_WATCHDOG) & ~r.WD_ENABLE_MASK) | r.WD_F0_EN
        wr32(cc.base + r.CC_WATCHDOG, (v & ~r.WD_COUNTER_MASK) | 4)
        time.sleep(0.01)
        p.write16(f0(0x04), 0)
        step("quiesced")

        return vres

    for name in a.variants.split(","):
        vres = run_variant(name.strip(), VARIANTS[name.strip()])
        print("REF_RESULT %s firmware_up=%s guard=%s console=%s" % (
            name, vres.get("firmware_up"), vres.get("guard_word"),
            [t for t in vres.get("console_like_text", []) if "RO " in t or "EL:" in t]), flush=True)
    (out / "result.json").write_text(json.dumps(res, indent=1))


if __name__ == "__main__":
    main()
