/* SPDX-License-Identifier: MIT */
/*
 * Backplane access for Broadcom AI (AXI) wireless chips, OS-independent and host-tested.
 *
 * The caller supplies a 32/16-bit backplane accessor (on PCIe: BAR0 window register at
 * config 0x80 + a 4 KiB BAR0 view).  Everything chip-specific comes from the chip table
 * (bcm_chips.c) or from the enumeration ROM walked at runtime.
 *
 * Behaviour reference (ported, not copied): brcmfmac chip.c / pcie.c (ISC, Broadcom +
 * Asahi Linux), sections brcmf_chip_dmp_erom_scan, brcmf_chip_ai_coredisable/resetcore,
 * brcmf_chip_tcm_ramsize, brcmf_pcie_read_otp, brcmf_pcie_reset_device.
 * Generic constants: Linux include/linux/bcma/bcma.h + bcma_regs.h (core IDs, agent
 * registers) and brcm80211 include/chipcommon.h (register offsets, CC_WD_* masks).
 */
#ifndef BCM_BP_H
#define BCM_BP_H

#include "bcm_chip.h"
#include "bcm_fw.h"

/* Agent (wrapper) registers, common to every AI core: bcma_regs.h */
#define BCM_AI_IOCTL            0x0408u
#define BCM_AI_IOCTL_CLK        0x0001u
#define BCM_AI_IOCTL_FGC        0x0002u
#define BCM_AI_RESET_CTL        0x0800u
#define BCM_AI_RESET_CTL_RESET  0x0001u

/* BCMA core IDs: bcma.h */
#define BCM_COREID_CHIPCOMMON   0x800u
#define BCM_COREID_80211        0x812u
#define BCM_COREID_PMU          0x827u
#define BCM_COREID_PCIE2        0x83cu
#define BCM_COREID_ARM_CR4      0x83eu
#define BCM_COREID_GCI          0x840u

/* ChipCommon registers: chipcommon.h struct chipcregs */
#define BCM_CC_REG_INTSTATUS    0x20u
#define BCM_CC_REG_WATCHDOG     0x80u
#define BCM_CC_REG_EROMPTR      0xfcu
#define BCM_CC_WD_SSRESET_PCIE_F0_EN     0x10000000u
#define BCM_CC_WD_SSRESET_PCIE_ALL_FN_EN 0x80000000u
#define BCM_CC_WD_COUNTER_MASK  0x0fffffffu
#define BCM_CC_WD_ENABLE_MASK   0xf0000000u

/* PCIe2 core registers, reached through the fixed BAR0 view at BCM_PCIE_BAR0_PCIE2
 * (brcmfmac pcie.c brcmf_pcie_read_pcie32): mailbox pair moved at PCIe2 rev 64. */
#define BCM_PCIE_BAR0_PCIE2          0x2000u
#define BCM_PCIE_BAR0_MIN_MAP        0x3000u
#define BCM_PCIE2_CONFIGADDR         0x120u
#define BCM_PCIE2_CONFIGDATA         0x124u
#define BCM_PCIE2_MAILBOXINT         0x48u
#define BCM_PCIE2_MAILBOXMASK        0x4cu
#define BCM_PCIE2_64_MAILBOXINT      0xc30u
#define BCM_PCIE2_64_MAILBOXMASK     0xc34u
#define BCM_PCIE2_CFG_BAR1_WINSZ     0x4e0u /* brcmf_pcie_attach: rewrite to size BAR1 */
#define BCM_PCIE2_CFG_TLCNTRL_5      0x814u
#define BCM_PCIE_CFG_INTMASK         0x94u  /* PCI config space */
#define BCM_FW_UP_TIMEOUT_MS         5000u

/* ARM CR4 core registers: brcmfmac chip.c */
#define BCM_CR4_REG_CAP         0x04u
#define BCM_CR4_REG_BANKIDX     0x40u
#define BCM_CR4_REG_BANKINFO    0x44u
#define BCM_CR4_IOCTL_CPUHALT   0x0020u
/* D11 agent IOCTL bits: brcmfmac chip.c */
#define BCM_D11_IOCTL_PHYCLOCKEN 0x0004u
#define BCM_D11_IOCTL_PHYRESET   0x0008u

typedef struct bcm_bp {
    void *ctx;
    uint32_t (*rd32)(void *ctx, uint32_t addr);
    void (*wr32)(void *ctx, uint32_t addr, uint32_t value);
    uint16_t (*rd16)(void *ctx, uint32_t addr);
    void (*delay_us)(void *ctx, uint32_t us);
} bcm_bp;

typedef struct bcm_bp_core {
    uint16_t id;
    uint8_t rev;
    uint32_t base;   /* register space (4 KiB/8 KiB slave) */
    uint32_t wrap;   /* agent (wrapper) space */
} bcm_bp_core;

#define BCM_BP_MAX_CORES 32u

typedef struct bcm_bp_cores {
    unsigned count;
    bcm_bp_core core[BCM_BP_MAX_CORES];
} bcm_bp_cores;

enum bcm_bp_err {
    BCM_BP_OK = 0,
    BCM_BP_ERR_EROM = -1,      /* malformed enumeration ROM */
    BCM_BP_ERR_TOO_MANY = -2,  /* more cores than BCM_BP_MAX_CORES */
    BCM_BP_ERR_NO_CORE = -3,
    BCM_BP_ERR_RANGE = -4,     /* value outside sane bounds (bus noise) */
    BCM_BP_ERR_OTP = -5,
};

/* Walk the EROM from ChipCommon's eromptr; bounded (never loops on bus noise). */
int bcm_bp_erom_scan(const bcm_bp *bp, uint32_t enum_base, bcm_bp_cores *out);
const bcm_bp_core *bcm_bp_find(const bcm_bp_cores *cores, uint16_t id);
/* Symbolic table core (bcm_chip.h) -> BCMA ID. */
uint16_t bcm_bp_coreid(bcm_core core);

/* Agent state: bit0 = clock on without force, bit1 = in reset. */
#define BCM_BP_CORE_UP       1u
#define BCM_BP_CORE_IN_RESET 2u
unsigned bcm_bp_core_state(const bcm_bp *bp, const bcm_bp_core *c);
/* A core's own registers may be touched only with its clock enabled and out of reset
 * (EXP2499: CR4 bank registers read before set_passive -> bus error -> SError).  Cores
 * without an agent (wrap == 0, e.g. GCI on some chips) are always-on and accessible. */
int bcm_bp_core_accessible(const bcm_bp *bp, const bcm_bp_core *c);
uint32_t bcm_bp_core_resetctl(const bcm_bp *bp, const bcm_bp_core *c);
uint32_t bcm_bp_core_ioctl(const bcm_bp *bp, const bcm_bp_core *c);

/* ARM CR4 TCM size in bytes from its bank registers; 0 when undeterminable or when the
 * core is not accessible (call bcm_bp_cr4_set_passive first, as brcmfmac does). */
uint32_t bcm_bp_cr4_ramsize(const bcm_bp *bp, const bcm_bp_core *cr4);

/* Reads chip->wlan_otp.words 16-bit words of the OTP shadow into buf (size >= 2 * words)
 * and parses the SYS_VENDOR record with bcm_otp_parse (bcm_fw.c). */
int bcm_bp_otp_read(const bcm_bp *bp, const bcm_chip_desc *chip, const bcm_bp_cores *cores,
                    uint8_t *buf, size_t size, bcm_otp_ids *out);

/*
 * Whole-chip watchdog reset as brcmfmac does it (ChipCommon rev >= 65: PCIe function-0
 * subsystem reset enabled first, ALL_FN as well below PCIe2 rev 66).  The caller saves
 * and restores PCIe LinkCtl/ASPM around it and re-validates the chip ID afterwards.
 */
int bcm_bp_watchdog_reset(const bcm_bp *bp, const bcm_bp_cores *cores);
/* 0.1.52.0 (EXP2639: reads after the reset at a stop faulted): arm the whole-chip watchdog
 * and return.  Every read happens before the arming writes; after the last write there is
 * no access, no delay and no INTSTATUS ack - for the stop path, where the function stops
 * answering once the reset (it also resets PCIe function 0) takes effect. */
int bcm_bp_watchdog_fire(const bcm_bp *bp, const bcm_bp_cores *cores);

/* AI agent sequences (brcmf_chip_ai_coredisable / brcmf_chip_ai_resetcore). */
void bcm_bp_core_disable(const bcm_bp *bp, const bcm_bp_core *c, uint32_t prereset,
                         uint32_t reset);
void bcm_bp_core_reset(const bcm_bp *bp, const bcm_bp_core *c, uint32_t prereset,
                       uint32_t reset, uint32_t postreset);
/* CR4 chips: ARM halted in reset, every D11 core disabled (brcmf_chip_cr4_set_passive). */
int bcm_bp_cr4_set_passive(const bcm_bp *bp, const bcm_bp_cores *cores);
/* Release the halted CR4 (brcmf_chip_cr4_set_active); the caller has written the reset
 * vector to TCM offset 0 first. */
int bcm_bp_cr4_set_active(const bcm_bp *bp, const bcm_bp_cores *cores);

/*
 * TCM layout for a PCIe firmware download (brcmf_pcie_download_fw_nvram + Apple random
 * seed footer).  All addresses are offsets into the TCM BAR.  Top of RAM down:
 * NVRAM image (ends at rambase + ramsize, its last word is the length token that the
 * firmware later replaces with the shared-area address), an rTLV footer {0x100,
 * 0xfeedc0de} and 0x100 random bytes below it.  Fails when the seed would reach into the
 * bootloader heap above the firmware (fw end + 0x1000 gap + 0x10000 heap).
 */
#define BCM_DL_SEED_LEN   0x100u
#define BCM_DL_SEED_MAGIC 0xfeedc0deu
typedef struct bcm_dl_plan {
    uint32_t fw_addr;          /* = rambase */
    uint32_t nvram_addr;
    uint32_t seed_footer_addr; /* 8 bytes: le32 length, le32 magic */
    uint32_t seed_addr;
    uint32_t clear_from, clear_to; /* free TCM zeroed for readable dumps */
    uint32_t last_word;        /* rambase + ramsize - 4: the shared-area pointer */
} bcm_dl_plan;
int bcm_dl_make_plan(uint32_t rambase, uint32_t ramsize, uint32_t tcm_bar_len, uint32_t fw_len,
                     uint32_t nvram_len, bcm_dl_plan *out);

/*
 * Stage-1 memory type of a BAR mapping, from PAR_EL1 after AT S1E1R: MAIR format, 0x00 =
 * Device-nGnRnE, 0x04 = Device-nGnRE, 0x44 = Normal non-cacheable (write-combining).
 * The Apple PCIe window takes posted writes only (EXP2499-EXP2503).  Combined with a stage-2
 * Device-nGnRE window, stage 1 must be 0x44 or 0x04: Device wins over Normal, and the stricter
 * Device type wins, so 0x00 would stay non-posted.
 */
#define BCM_ATTR_NONE 0xffffffffu
uint32_t bcm_par_attr(uint64_t par);
int bcm_attr_posted_ok(uint32_t attr);

#endif
