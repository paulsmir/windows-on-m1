/* SPDX-License-Identifier: MIT */
/* Host test of bcm_bp.c against a synthetic backplane (sparse word map). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_bp.h"

#define MAXW 2048
static uint32_t waddr[MAXW], wval[MAXW];
static unsigned nw;
static uint32_t log_addr[64], log_val[64];
static unsigned nlog;
static uint32_t delays;
static uint32_t bank_sel;
static uint32_t bank_info[8];
static uint32_t cr4_base;

static void set(uint32_t a, uint32_t v)
{
    for (unsigned i = 0; i < nw; i++)
        if (waddr[i] == a) {
            wval[i] = v;
            return;
        }
    assert(nw < MAXW);
    waddr[nw] = a;
    wval[nw++] = v;
}
static uint32_t rd32(void *ctx, uint32_t a)
{
    (void)ctx;
    if (cr4_base && a == cr4_base + BCM_CR4_REG_BANKINFO)
        return bank_info[bank_sel & 7u];
    for (unsigned i = 0; i < nw; i++)
        if (waddr[i] == a)
            return wval[i];
    return 0xffffffffu; /* unmapped: bus noise */
}
static void wr32(void *ctx, uint32_t a, uint32_t v)
{
    (void)ctx;
    if (cr4_base && a == cr4_base + BCM_CR4_REG_BANKIDX)
        bank_sel = v;
    if (nlog < 64) {
        log_addr[nlog] = a;
        log_val[nlog++] = v;
    }
    set(a, v);
}
static uint16_t rd16(void *ctx, uint32_t a)
{
    uint32_t w = rd32(ctx, a & ~3u);
    return (uint16_t)((a & 2u) ? w >> 16 : w & 0xffffu);
}
static void dly(void *ctx, uint32_t us)
{
    (void)ctx;
    delays += us;
}

static const bcm_bp BP = {NULL, rd32, wr32, rd16, dly};

/* EROM descriptor builders (PL-368 DMP encoding as decoded by brcmfmac). */
static uint32_t compA(uint32_t part) { return (0x4bfu << 20) | (part << 8) | 0x1u; }
static uint32_t compB(uint32_t rev, uint32_t nsw, uint32_t nmw)
{
    return (rev << 24) | (nsw << 19) | (nmw << 14) | 0x1u;
}
static uint32_t mport(void) { return 0x3u; }
static uint32_t addr(uint32_t base, uint32_t stype, uint32_t sz)
{
    return base | (stype << 6) | (sz << 4) | 0x5u;
}

static void build_erom(uint32_t erom)
{
    uint32_t d[] = {
        /* ChipCommon rev 69: master port, slave 4K, master wrapper */
        compA(0x800), compB(69, 0, 1), mport(), addr(0x18000000u, 0, 0), addr(0x18100000u, 3, 0),
        /* PCIe2 rev 70 */
        compA(0x83c), compB(70, 0, 1), mport(), addr(0x18003000u, 0, 0), addr(0x18103000u, 3, 0),
        /* ARM CR4 rev 40 with an 8K slave and a >32-bit address descriptor before it */
        compA(0x83e), compB(40, 0, 1), mport(), addr(0x00000000u, 0, 2) | 0x8u, 0x0u,
        addr(0x18002000u, 0, 1), addr(0x18102000u, 3, 0),
        /* GCI: no wrappers but kept (slave wrapper path) */
        compA(0x840), compB(7, 0, 0), addr(0x18010000u, 0, 0), addr(0x18110000u, 2, 0),
        /* a core without ports is skipped */
        compA(0x123), compB(1, 0, 0),
        0xfu, /* EOT */
    };
    for (unsigned i = 0; i < sizeof(d) / sizeof(d[0]); i++)
        set(erom + 4u * i, d[i]);
}

int main(void)
{
    bcm_bp_cores cores;
    const bcm_chip_desc *chip = bcm_chip_by_id(0x4378u);
    assert(chip);

    /* no EROM pointer (all-ones bus) -> error, not a hang */
    assert(bcm_bp_erom_scan(&BP, 0x18000000u, &cores) == BCM_BP_ERR_EROM);

    set(0x18000000u + BCM_CC_REG_EROMPTR, 0x1803f000u);
    build_erom(0x1803f000u);
    assert(bcm_bp_erom_scan(&BP, 0x18000000u, &cores) == BCM_BP_OK);
    assert(cores.count == 4);
    const bcm_bp_core *cc = bcm_bp_find(&cores, BCM_COREID_CHIPCOMMON);
    const bcm_bp_core *cr4 = bcm_bp_find(&cores, BCM_COREID_ARM_CR4);
    const bcm_bp_core *gci = bcm_bp_find(&cores, BCM_COREID_GCI);
    assert(cc && cc->rev == 69 && cc->base == 0x18000000u && cc->wrap == 0x18100000u);
    assert(cr4 && cr4->rev == 40 && cr4->base == 0x18002000u && cr4->wrap == 0x18102000u);
    assert(gci && gci->base == 0x18010000u && gci->wrap == 0x18110000u);
    assert(!bcm_bp_find(&cores, 0x123));
    assert(bcm_bp_coreid(chip->wlan_otp.core) == BCM_COREID_GCI);

    /* EROM without EOT inside the bound -> error */
    {
        bcm_bp_cores c2;
        set(0x18000000u + BCM_CC_REG_EROMPTR, 0x18200000u);
        for (uint32_t i = 0; i < 1100; i += 2) {
            set(0x18200000u + 4u * i, 0x0u);
            set(0x18200000u + 4u * (i + 1u), 0x0u);
        }
        assert(bcm_bp_erom_scan(&BP, 0x18000000u, &c2) == BCM_BP_ERR_EROM);
        set(0x18000000u + BCM_CC_REG_EROMPTR, 0x1803f000u);
    }

    /* agent state */
    set(cr4->wrap + BCM_AI_IOCTL, BCM_AI_IOCTL_CLK | BCM_CR4_IOCTL_CPUHALT);
    set(cr4->wrap + BCM_AI_RESET_CTL, 0);
    assert(bcm_bp_core_state(&BP, cr4) == BCM_BP_CORE_UP);
    set(cr4->wrap + BCM_AI_RESET_CTL, 1);
    assert(bcm_bp_core_state(&BP, cr4) == (BCM_BP_CORE_UP | BCM_BP_CORE_IN_RESET));

    /* CR4 TCM: 2 A banks + 1 B bank, 8K blocks; one 1K-block bank */
    cr4_base = cr4->base;
    set(cr4->base + BCM_CR4_REG_CAP, (1u << 4) | 2u);
    bank_info[0] = 63;          /* 64 x 8K = 512K */
    bank_info[1] = 63;          /* 512K */
    bank_info[2] = 0x200u | 7u; /* 8 x 1K = 8K */
    assert(bcm_bp_cr4_ramsize(&BP, cr4) == 1024u * 1024u + 8u * 1024u);
    set(cr4->base + BCM_CR4_REG_CAP, 0xffu); /* noise: 30 banks of 1 MiB -> rejected */
    bank_info[0] = bank_info[1] = bank_info[2] = 127;
    for (int i = 3; i < 8; i++)
        bank_info[i] = 127;
    assert(bcm_bp_cr4_ramsize(&BP, cr4) == 0);

    /* OTP: one unknown tuple, then SYS_VENDOR with the J313 module string */
    {
        uint8_t otp[64] = {0};
        static const char board[] = "M=RASP V=u m=6.1";
        size_t p = 0;
        otp[p++] = 0x80; otp[p++] = 2; otp[p++] = 0xaa; otp[p++] = 0xbb;
        otp[p++] = 0x15;
        otp[p++] = (uint8_t)(4 + 1 + sizeof(board));
        otp[p++] = 8; otp[p++] = 0; otp[p++] = 0; otp[p++] = 0;
        otp[p++] = 0; /* empty chip params */
        memcpy(otp + p, board, sizeof(board));
        bcm_otp_info info;
        assert(bcm_otp_parse(otp, sizeof(otp), &info) == BCM_BP_OK);
        assert(!strcmp(info.module, "RASP") && !strcmp(info.vendor, "u") &&
               !strcmp(info.version, "6.1"));
        otp[6] = 9; /* bad header */
        assert(bcm_otp_parse(otp, sizeof(otp), &info) == BCM_BP_ERR_OTP);
        otp[6] = 8;
        otp[5] = 60; /* tuple runs past the end */
        assert(bcm_otp_parse(otp, sizeof(otp), &info) == BCM_BP_ERR_OTP);
        otp[5] = (uint8_t)(4 + 1 + sizeof(board));

        /* read through the backplane: words at GCI base + 0x1120 */
        for (uint32_t i = 0; i < sizeof(otp); i += 4)
            set(gci->base + chip->wlan_otp.base + i,
                (uint32_t)otp[i] | (uint32_t)otp[i + 1] << 8 | (uint32_t)otp[i + 2] << 16 |
                    (uint32_t)otp[i + 3] << 24);
        for (uint32_t i = sizeof(otp); i < 2u * chip->wlan_otp.words; i += 4)
            set(gci->base + chip->wlan_otp.base + i, 0);
        uint8_t buf[2 * 0x170];
        assert(bcm_bp_otp_read(&BP, chip, &cores, buf, sizeof(buf), &info) == BCM_BP_OK);
        assert(!strcmp(info.vendor, "u") && !strcmp(info.module, "RASP"));
        assert(bcm_bp_otp_read(&BP, chip, &cores, buf, 10, &info) == BCM_BP_ERR_RANGE);
    }

    /* watchdog reset, ChipCommon rev 69 / PCIe2 rev 70: F0 only, counter 4, 10 ms */
    set(cc->base + BCM_CC_REG_WATCHDOG, 0);
    set(cc->base + BCM_CC_REG_INTSTATUS, 0x1u);
    nlog = 0;
    delays = 0;
    assert(bcm_bp_watchdog_reset(&BP, &cores) == BCM_BP_OK);
    assert(nlog == 3);
    assert(log_addr[0] == cc->base + BCM_CC_REG_WATCHDOG && log_val[0] == 0x10000000u);
    assert(log_addr[1] == cc->base + BCM_CC_REG_WATCHDOG && log_val[1] == 0x10000004u);
    assert(log_addr[2] == cc->base + BCM_CC_REG_INTSTATUS && log_val[2] == 0x10000001u);
    assert(delays == 10000);

    printf("test_bcm_bp: all tests passed\n");
    return 0;
}
