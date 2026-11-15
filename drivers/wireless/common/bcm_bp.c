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

#define OTP_SYS_VENDOR   0x15u
#define OTP_VENDOR_HDR   0x00000008u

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

uint32_t bcm_bp_cr4_ramsize(const bcm_bp *bp, const bcm_bp_core *cr4)
{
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

static size_t bounded_strlen(const uint8_t *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n])
        n++;
    return n;
}

static int otp_sys_vendor(const uint8_t *d, size_t size, bcm_otp_info *out)
{
    size_t idx = 4;
    if (size < 6)
        return BCM_BP_ERR_OTP;
    if (((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24) !=
        OTP_VENDOR_HDR)
        return BCM_BP_ERR_OTP;
    idx += bounded_strlen(d + idx, size - idx) + 1; /* chip params */
    if (idx >= size)
        return BCM_BP_ERR_OTP;
    size_t end = idx + bounded_strlen(d + idx, size - idx); /* board params */
    if (end >= size)
        return BCM_BP_ERR_OTP;

    out->module[0] = out->vendor[0] = out->version[0] = 0;
    size_t p = idx;
    while (p < end && d[p] == ' ')
        p++;
    while (p < end) {
        uint8_t tag = d[p++];
        size_t q, len;
        char *dst = NULL;
        if (p >= end || d[p++] != '=')
            return BCM_BP_ERR_OTP;
        for (q = p; q < end && d[q] != ' '; q++) {
        }
        len = q - p;
        if (len > BCM_OTP_PARAM_LEN - 1)
            return BCM_BP_ERR_OTP;
        if (tag == 'M')
            dst = out->module;
        else if (tag == 'V')
            dst = out->vendor;
        else if (tag == 'm')
            dst = out->version;
        if (dst) {
            for (size_t i = 0; i < len; i++)
                dst[i] = (char)d[p + i];
            dst[len] = 0;
        }
        p = q;
        while (p < end && d[p] == ' ')
            p++;
    }
    return (out->module[0] && out->vendor[0] && out->version[0]) ? BCM_BP_OK : BCM_BP_ERR_OTP;
}

int bcm_otp_parse(const uint8_t *otp, size_t size, bcm_otp_info *out)
{
    size_t p = 0;
    int ret = BCM_BP_ERR_OTP;
    while (size >= 2 && p < size - 1) {
        uint8_t type = otp[p], len = otp[p + 1];
        if (type == 0 || p + 2u + len > size)
            break;
        if (type == OTP_SYS_VENDOR)
            ret = otp_sys_vendor(otp + p + 2, len, out);
        p += 2u + len;
    }
    return ret;
}

int bcm_bp_otp_read(const bcm_bp *bp, const bcm_chip_desc *chip, const bcm_bp_cores *cores,
                    uint8_t *buf, size_t size, bcm_otp_info *out)
{
    const bcm_bp_core *c = bcm_bp_find(cores, bcm_bp_coreid(chip->wlan_otp.core));
    uint32_t words = chip->wlan_otp.words;
    if (!c)
        return BCM_BP_ERR_NO_CORE;
    if (!words || size < 2u * words)
        return BCM_BP_ERR_RANGE;
    for (uint32_t i = 0; i < words; i++) {
        uint16_t w = bp->rd16(bp->ctx, c->base + chip->wlan_otp.base + 2u * i);
        buf[2u * i] = (uint8_t)(w & 0xffu);
        buf[2u * i + 1u] = (uint8_t)(w >> 8);
    }
    return bcm_otp_parse(buf, 2u * words, out);
}

int bcm_bp_watchdog_reset(const bcm_bp *bp, const bcm_bp_cores *cores)
{
    const bcm_bp_core *cc = bcm_bp_find(cores, BCM_COREID_CHIPCOMMON);
    const bcm_bp_core *pcie = bcm_bp_find(cores, BCM_COREID_PCIE2);
    if (!cc)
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
