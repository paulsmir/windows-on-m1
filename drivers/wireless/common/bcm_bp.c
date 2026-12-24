/* SPDX-License-Identifier: MIT */
/* See bcm_bp.h for contracts and behaviour references. */
#include "bcm_bp.h"

/* EROM (PL-368 DMP) descriptor fields: brcmfmac chip.c DMP_* */
#define DMP_DESC_TYPE_MSK      0x0000000fu
#define DMP_DESC_VALID         0x00000001u
#define DMP_DESC_COMPONENT     0x00000001u
#define DMP_DESC_MASTER_PORT   0x00000003u
#define DMP_DESC_ADDRESS       0x00000005u
#define DMP_DESC_ADDRSIZE_GT32 0x00000008u
#define DMP_DESC_EOT           0x0000000fu
#define DMP_COMP_PARTNUM       0x000fff00u
#define DMP_COMP_PARTNUM_S     8
#define DMP_COMP_REVISION      0xff000000u
#define DMP_COMP_REVISION_S    24
#define DMP_COMP_NUM_SWRAP     0x00f80000u
#define DMP_COMP_NUM_SWRAP_S   19
#define DMP_COMP_NUM_MWRAP     0x0007c000u
#define DMP_COMP_NUM_MWRAP_S   14
#define DMP_SLAVE_ADDR_BASE    0xfffff000u
#define DMP_SLAVE_TYPE         0x000000c0u
#define DMP_SLAVE_TYPE_S       6
#define DMP_SLAVE_TYPE_SLAVE   0u
#define DMP_SLAVE_TYPE_SWRAP   2u
#define DMP_SLAVE_TYPE_MWRAP   3u
#define DMP_SLAVE_SIZE_TYPE    0x00000030u
#define DMP_SLAVE_SIZE_TYPE_S  4
#define DMP_SLAVE_SIZE_4K      0u
#define DMP_SLAVE_SIZE_8K      1u
#define DMP_SLAVE_SIZE_DESC    3u

/* An EROM is a few hundred words; anything longer is bus noise. */
#define EROM_MAX_WORDS 1024u

#define CR4_TCBANB_MASK  0xfu
#define CR4_TCBBNB_MASK  0xf0u
#define CR4_TCBBNB_SHIFT 4
#define CR4_BSZ_MASK     0x7fu
#define CR4_BSZ_MULT     8192u
#define CR4_BLK_1K_MASK  0x200u
#define CR4_MAX_RAMSIZE  (8u * 1024u * 1024u)


typedef struct erom_cursor {
    const bcm_bp *bp;
    uint32_t addr, start;
} erom_cursor;

static int erom_next(erom_cursor *c, uint32_t *val, uint8_t *type)
{
    if ((c->addr - c->start) / 4u >= EROM_MAX_WORDS)
        return BCM_BP_ERR_EROM;
    *val = c->bp->rd32(c->bp->ctx, c->addr);
    c->addr += 4u;
    if (type) {
        uint8_t t = (uint8_t)(*val & DMP_DESC_TYPE_MSK);
        if ((t & ~DMP_DESC_ADDRSIZE_GT32) == DMP_DESC_ADDRESS)
            t = DMP_DESC_ADDRESS;
        *type = t;
    }
    return BCM_BP_OK;
}

/* brcmf_chip_dmp_get_regaddr: 0 with base/wrap, or < 0 (component skipped). */
static int erom_regaddr(erom_cursor *c, uint32_t *base, uint32_t *wrap)
{
    uint32_t val, sz;
    uint8_t desc, stype, sztype, wraptype;

    *base = 0;
    *wrap = 0;
    if (erom_next(c, &val, &desc))
        return BCM_BP_ERR_EROM;
    if (desc == DMP_DESC_MASTER_PORT) {
        wraptype = DMP_SLAVE_TYPE_MWRAP;
    } else if (desc == DMP_DESC_ADDRESS) {
        c->addr -= 4u;
        wraptype = DMP_SLAVE_TYPE_SWRAP;
    } else {
        c->addr -= 4u;
        return BCM_BP_ERR_EROM;
    }
    do {
        do {
            if (erom_next(c, &val, &desc))
                return BCM_BP_ERR_EROM;
            if (desc == DMP_DESC_EOT) {
                c->addr -= 4u;
                return BCM_BP_ERR_EROM;
            }
        } while (desc != DMP_DESC_ADDRESS && desc != DMP_DESC_COMPONENT);
        if (desc == DMP_DESC_COMPONENT) {
            c->addr -= 4u;
            return BCM_BP_OK;
        }
        if (val & DMP_DESC_ADDRSIZE_GT32) {
            if (erom_next(c, &sz, NULL))
                return BCM_BP_ERR_EROM;
        }
        sztype = (uint8_t)((val & DMP_SLAVE_SIZE_TYPE) >> DMP_SLAVE_SIZE_TYPE_S);
        if (sztype == DMP_SLAVE_SIZE_DESC) {
            if (erom_next(c, &sz, NULL))
                return BCM_BP_ERR_EROM;
            if ((sz & DMP_DESC_ADDRSIZE_GT32) && erom_next(c, &sz, NULL))
                return BCM_BP_ERR_EROM;
        }
        if (sztype != DMP_SLAVE_SIZE_4K && sztype != DMP_SLAVE_SIZE_8K)
            continue;
        stype = (uint8_t)((val & DMP_SLAVE_TYPE) >> DMP_SLAVE_TYPE_S);
        if (*base == 0 && stype == DMP_SLAVE_TYPE_SLAVE)
            *base = val & DMP_SLAVE_ADDR_BASE;
        if (*wrap == 0 && stype == wraptype)
            *wrap = val & DMP_SLAVE_ADDR_BASE;
    } while (*base == 0 || *wrap == 0);
    return BCM_BP_OK;
}

int bcm_bp_erom_scan(const bcm_bp *bp, uint32_t enum_base, bcm_bp_cores *out)
{
    erom_cursor c;
    uint32_t val, base, wrap;
    uint8_t type = 0;

    out->count = 0;
    c.bp = bp;
    c.addr = bp->rd32(bp->ctx, enum_base + BCM_CC_REG_EROMPTR);
    c.start = c.addr;
    if (c.addr == 0 || c.addr == 0xffffffffu || (c.addr & 3u))
        return BCM_BP_ERR_EROM;

    while (type != DMP_DESC_EOT) {
        uint16_t id;
        uint8_t rev, nmw, nsw;
        if (erom_next(&c, &val, &type))
            return BCM_BP_ERR_EROM;
        if (!(val & DMP_DESC_VALID) || type != DMP_DESC_COMPONENT)
            continue;
        id = (uint16_t)((val & DMP_COMP_PARTNUM) >> DMP_COMP_PARTNUM_S);
        if (erom_next(&c, &val, &type))
            return BCM_BP_ERR_EROM;
        if ((val & DMP_DESC_TYPE_MSK) != DMP_DESC_COMPONENT)
            return BCM_BP_ERR_EROM;
        nmw = (uint8_t)((val & DMP_COMP_NUM_MWRAP) >> DMP_COMP_NUM_MWRAP_S);
        nsw = (uint8_t)((val & DMP_COMP_NUM_SWRAP) >> DMP_COMP_NUM_SWRAP_S);
        rev = (uint8_t)((val & DMP_COMP_REVISION) >> DMP_COMP_REVISION_S);
        if (nmw + nsw == 0 && id != BCM_COREID_PMU && id != BCM_COREID_GCI)
            continue;
        if (erom_regaddr(&c, &base, &wrap))
            continue;
        if (out->count >= BCM_BP_MAX_CORES)
            return BCM_BP_ERR_TOO_MANY;
        out->core[out->count].id = id;
        out->core[out->count].rev = rev;
        out->core[out->count].base = base;
        out->core[out->count].wrap = wrap;
        out->count++;
        type = 0;
    }
    return out->count ? BCM_BP_OK : BCM_BP_ERR_EROM;
}

const bcm_bp_core *bcm_bp_find(const bcm_bp_cores *cores, uint16_t id)
{
    for (unsigned i = 0; i < cores->count; i++)
        if (cores->core[i].id == id)
            return &cores->core[i];
    return NULL;
}

uint16_t bcm_bp_coreid(bcm_core core)
{
    switch (core) {
        case BCM_CORE_CHIPCOMMON:
            return BCM_COREID_CHIPCOMMON;
        case BCM_CORE_GCI:
            return BCM_COREID_GCI;
    }
    return 0;
}

uint32_t bcm_bp_core_ioctl(const bcm_bp *bp, const bcm_bp_core *c)
{
    return bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL);
}

unsigned bcm_bp_core_state(const bcm_bp *bp, const bcm_bp_core *c)
{
    uint32_t io = bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL);
    uint32_t rc = bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL);
    unsigned s = 0;
    if ((io & (BCM_AI_IOCTL_FGC | BCM_AI_IOCTL_CLK)) == BCM_AI_IOCTL_CLK)
        s |= BCM_BP_CORE_UP;
    if (rc & BCM_AI_RESET_CTL_RESET)
        s |= BCM_BP_CORE_IN_RESET;
    return s;
}

int bcm_bp_core_accessible(const bcm_bp *bp, const bcm_bp_core *c)
{
    if (!c->wrap)
        return 1;
    return (bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL) & BCM_AI_IOCTL_CLK) &&
           !(bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL) & BCM_AI_RESET_CTL_RESET);
}

uint32_t bcm_bp_core_resetctl(const bcm_bp *bp, const bcm_bp_core *c)
{
    return c->wrap ? bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL) : 0xffffffffu;
}

uint32_t bcm_bp_cr4_ramsize(const bcm_bp *bp, const bcm_bp_core *cr4)
{
    if (!bcm_bp_core_accessible(bp, cr4))
        return 0;
    uint32_t cap = bp->rd32(bp->ctx, cr4->base + BCM_CR4_REG_CAP);
    uint32_t banks = (cap & CR4_TCBANB_MASK) + ((cap & CR4_TCBBNB_MASK) >> CR4_TCBBNB_SHIFT);
    uint32_t size = 0;

    for (uint32_t i = 0; i < banks; i++) {
        uint32_t info, blk = CR4_BSZ_MULT;
        bp->wr32(bp->ctx, cr4->base + BCM_CR4_REG_BANKIDX, i);
        info = bp->rd32(bp->ctx, cr4->base + BCM_CR4_REG_BANKINFO);
        if (info & CR4_BLK_1K_MASK)
            blk >>= 3;
        size += ((info & CR4_BSZ_MASK) + 1u) * blk;
    }
    return (size && size <= CR4_MAX_RAMSIZE) ? size : 0;
}

int bcm_bp_otp_read(const bcm_bp *bp, const bcm_chip_desc *chip, const bcm_bp_cores *cores,
                    uint8_t *buf, size_t size, bcm_otp_ids *out)
{
    const bcm_bp_core *c = bcm_bp_find(cores, bcm_bp_coreid(chip->wlan_otp.core));
    uint32_t words = chip->wlan_otp.words;
    if (!c)
        return BCM_BP_ERR_NO_CORE;
    if (!words || size < 2u * words)
        return BCM_BP_ERR_RANGE;
    if (!bcm_bp_core_accessible(bp, c))
        return BCM_BP_ERR_NO_CORE;
    for (uint32_t i = 0; i < words; i++) {
        uint16_t w = bp->rd16(bp->ctx, c->base + chip->wlan_otp.base + 2u * i);
        buf[2u * i] = (uint8_t)(w & 0xffu);
        buf[2u * i + 1u] = (uint8_t)(w >> 8);
    }
    return bcm_otp_parse(buf, 2u * words, out) == 0 ? BCM_BP_OK : BCM_BP_ERR_OTP;
}

int bcm_bp_watchdog_reset(const bcm_bp *bp, const bcm_bp_cores *cores)
{
    const bcm_bp_core *cc = bcm_bp_find(cores, BCM_COREID_CHIPCOMMON);
    const bcm_bp_core *pcie = bcm_bp_find(cores, BCM_COREID_PCIE2);
    if (!cc || !bcm_bp_core_accessible(bp, cc))
        return BCM_BP_ERR_NO_CORE;
    if (cc->rev >= 65) {
        uint32_t mask = BCM_CC_WD_SSRESET_PCIE_F0_EN, val;
        if (!pcie)
            return BCM_BP_ERR_NO_CORE;
        if (pcie->rev < 66)
            mask |= BCM_CC_WD_SSRESET_PCIE_ALL_FN_EN;
        val = bp->rd32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG);
        val = (val & ~BCM_CC_WD_ENABLE_MASK) | mask;
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, val);
        val = (val & ~BCM_CC_WD_COUNTER_MASK) | 4u;
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, val);
        bp->delay_us(bp->ctx, 10000);
        val = bp->rd32(bp->ctx, cc->base + BCM_CC_REG_INTSTATUS);
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_INTSTATUS, val | mask);
    } else {
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, 4u);
        bp->delay_us(bp->ctx, 100000);
    }
    return BCM_BP_OK;
}

int bcm_bp_watchdog_fire(const bcm_bp *bp, const bcm_bp_cores *cores)
{
    const bcm_bp_core *cc = bcm_bp_find(cores, BCM_COREID_CHIPCOMMON);
    const bcm_bp_core *pcie = bcm_bp_find(cores, BCM_COREID_PCIE2);
    if (!cc || !bcm_bp_core_accessible(bp, cc))
        return BCM_BP_ERR_NO_CORE;
    if (cc->rev >= 65) {
        uint32_t mask = BCM_CC_WD_SSRESET_PCIE_F0_EN, val;
        if (!pcie)
            return BCM_BP_ERR_NO_CORE;
        if (pcie->rev < 66)
            mask |= BCM_CC_WD_SSRESET_PCIE_ALL_FN_EN;
        val = bp->rd32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG);
        val = (val & ~BCM_CC_WD_ENABLE_MASK) | mask;
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, val);
        val = (val & ~BCM_CC_WD_COUNTER_MASK) | 4u;
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, val);   /* the last access */
    } else {
        bp->wr32(bp->ctx, cc->base + BCM_CC_REG_WATCHDOG, 4u);     /* the last access */
    }
    return BCM_BP_OK;
}

void bcm_bp_core_disable(const bcm_bp *bp, const bcm_bp_core *c, uint32_t prereset,
                         uint32_t reset)
{
    if (!(bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL) & BCM_AI_RESET_CTL_RESET)) {
        bp->wr32(bp->ctx, c->wrap + BCM_AI_IOCTL, prereset | BCM_AI_IOCTL_FGC | BCM_AI_IOCTL_CLK);
        (void)bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL);
        bp->wr32(bp->ctx, c->wrap + BCM_AI_RESET_CTL, BCM_AI_RESET_CTL_RESET);
        bp->delay_us(bp->ctx, 20);
        for (unsigned i = 0; i < 30 && bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL) !=
                                           BCM_AI_RESET_CTL_RESET; i++)
            bp->delay_us(bp->ctx, 10);
    }
    bp->wr32(bp->ctx, c->wrap + BCM_AI_IOCTL, reset | BCM_AI_IOCTL_FGC | BCM_AI_IOCTL_CLK);
    (void)bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL);
}

void bcm_bp_core_reset(const bcm_bp *bp, const bcm_bp_core *c, uint32_t prereset,
                       uint32_t reset, uint32_t postreset)
{
    bcm_bp_core_disable(bp, c, prereset, reset);
    for (unsigned i = 0; i <= 50 && (bp->rd32(bp->ctx, c->wrap + BCM_AI_RESET_CTL) &
                                     BCM_AI_RESET_CTL_RESET); i++) {
        bp->wr32(bp->ctx, c->wrap + BCM_AI_RESET_CTL, 0);
        bp->delay_us(bp->ctx, 50);
    }
    bp->wr32(bp->ctx, c->wrap + BCM_AI_IOCTL, postreset | BCM_AI_IOCTL_CLK);
    (void)bp->rd32(bp->ctx, c->wrap + BCM_AI_IOCTL);
}

int bcm_bp_cr4_set_passive(const bcm_bp *bp, const bcm_bp_cores *cores)
{
    const bcm_bp_core *cr4 = bcm_bp_find(cores, BCM_COREID_ARM_CR4);
    if (!cr4)
        return BCM_BP_ERR_NO_CORE;
    uint32_t halt = bp->rd32(bp->ctx, cr4->wrap + BCM_AI_IOCTL) & BCM_CR4_IOCTL_CPUHALT;
    bcm_bp_core_reset(bp, cr4, halt, BCM_CR4_IOCTL_CPUHALT, BCM_CR4_IOCTL_CPUHALT);
    for (unsigned i = 0; i < cores->count; i++)
        if (cores->core[i].id == BCM_COREID_80211)
            bcm_bp_core_disable(bp, &cores->core[i],
                                BCM_D11_IOCTL_PHYRESET | BCM_D11_IOCTL_PHYCLOCKEN,
                                BCM_D11_IOCTL_PHYCLOCKEN);
    return BCM_BP_OK;
}

int bcm_bp_cr4_set_active(const bcm_bp *bp, const bcm_bp_cores *cores)
{
    const bcm_bp_core *cr4 = bcm_bp_find(cores, BCM_COREID_ARM_CR4);
    if (!cr4)
        return BCM_BP_ERR_NO_CORE;
    bcm_bp_core_reset(bp, cr4, BCM_CR4_IOCTL_CPUHALT, 0, 0);
    return BCM_BP_OK;
}

#define DL_HEAP_GAP  0x1000u
#define DL_HEAP_SIZE 0x10000u

int bcm_dl_make_plan(uint32_t rambase, uint32_t ramsize, uint32_t tcm_bar_len, uint32_t fw_len,
                     uint32_t nvram_len, bcm_dl_plan *out)
{
    uint64_t top = (uint64_t)rambase + ramsize;
    uint64_t heap_end;
    if (!ramsize || !fw_len || !nvram_len || (nvram_len & 3u) || (rambase & 3u) ||
        top > tcm_bar_len || ramsize < 8u)
        return BCM_BP_ERR_RANGE;
    heap_end = (((uint64_t)rambase + fw_len + DL_HEAP_GAP + 3u) & ~(uint64_t)3u) + DL_HEAP_SIZE;
    if ((uint64_t)nvram_len + BCM_DL_SEED_LEN + 8u > top ||
        top - nvram_len - BCM_DL_SEED_LEN - 8u < heap_end)
        return BCM_BP_ERR_RANGE;
    out->fw_addr = rambase;
    out->nvram_addr = (uint32_t)(top - nvram_len);
    out->seed_footer_addr = out->nvram_addr - 8u;
    out->seed_addr = out->nvram_addr - 8u - BCM_DL_SEED_LEN;
    out->clear_from = rambase + fw_len;
    out->clear_to = out->seed_addr;
    out->last_word = (uint32_t)(top - 4u);
    return BCM_BP_OK;
}

uint32_t bcm_par_attr(uint64_t par)
{
    return (par & 1u) ? BCM_ATTR_NONE : (uint32_t)(par >> 56);
}

int bcm_attr_posted_ok(uint32_t attr)
{
    return attr == 0x44u || attr == 0x04u;
}
