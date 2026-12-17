/* SPDX-License-Identifier: MIT */
/* See bcm_iovar.h for contracts and behaviour references. */
#include "bcm_iovar.h"

#include <string.h>

static size_t str_len(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v & 0xffffu);
    put16(p + 2, v >> 16);
}

size_t bcm_iovar_build(uint8_t *out, size_t cap, const char *name, const void *data, size_t len)
{
    size_t nl;
    if (!out || !name || (len && !data))
        return 0;
    nl = str_len(name) + 1u;
    if (nl + len > cap)
        return 0;
    memcpy(out, name, nl);
    if (len)
        memcpy(out + nl, data, len);
    return nl + len;
}

size_t bcm_iovar_build_u32(uint8_t *out, size_t cap, const char *name, uint32_t value)
{
    uint8_t v[4];
    put32(v, value);
    return bcm_iovar_build(out, cap, name, v, sizeof(v));
}

uint32_t bcm_dload_chunks(size_t total)
{
    return (uint32_t)((total + BCM_DLOAD_MAX_CHUNK - 1u) / BCM_DLOAD_MAX_CHUNK);
}

int bcm_dload_next(size_t total, size_t off, uint16_t *flag, uint32_t *len)
{
    size_t left;
    uint32_t f = BCM_DLOAD_HANDLER_VER << BCM_DLOAD_VER_SHIFT;
    if (!flag || !len || off >= total)
        return -1;
    left = total - off;
    if (off == 0)
        f |= BCM_DL_BEGIN;
    if (left > BCM_DLOAD_MAX_CHUNK) {
        *len = BCM_DLOAD_MAX_CHUNK;
    } else {
        *len = (uint32_t)left;
        f |= BCM_DL_END;
    }
    *flag = (uint16_t)f;
    return 0;
}

size_t bcm_dload_build(uint8_t *out, size_t cap, const char *var, uint16_t flag,
                       const uint8_t *data, uint32_t len)
{
    size_t nl;
    if (!out || !var || (len && !data))
        return 0;
    nl = str_len(var) + 1u;
    if (nl + BCM_DLOAD_HDR_LEN + len > cap)
        return 0;
    memcpy(out, var, nl);
    put16(out + nl, flag);
    put16(out + nl + 2, BCM_DL_TYPE_CLM);
    put32(out + nl + 4, len);
    put32(out + nl + 8, 0);
    if (len)
        memcpy(out + nl + BCM_DLOAD_HDR_LEN, data, len);
    return nl + BCM_DLOAD_HDR_LEN + len;
}

int bcm_country_parse(const uint8_t *buf, size_t len, bcm_country *out)
{
    unsigned i;
    if (!buf || !out || len < 12u)
        return -1;
    for (i = 0; i < 4; i++) {
        out->abbrev[i] = (buf[i] >= 0x20 && buf[i] < 0x7f) ? (char)buf[i] : 0;
        out->ccode[i] = (buf[8 + i] >= 0x20 && buf[8 + i] < 0x7f) ? (char)buf[8 + i] : 0;
    }
    out->abbrev[4] = out->ccode[4] = 0;
    out->rev = (int32_t)((uint32_t)buf[4] | (uint32_t)buf[5] << 8 | (uint32_t)buf[6] << 16 |
                         (uint32_t)buf[7] << 24);
    return 0;
}
