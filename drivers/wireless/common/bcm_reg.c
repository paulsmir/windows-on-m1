/* SPDX-License-Identifier: MIT */
/* See bcm_reg.h for contracts and behaviour references. */
#include "bcm_reg.h"

#include <string.h>

static int upper2(const char iso[2])
{
    return iso && iso[0] >= 'A' && iso[0] <= 'Z' && iso[1] >= 'A' && iso[1] <= 'Z';
}

uint32_t bcm_country_config_parse(const uint16_t *w, size_t nch, char iso[2])
{
    if (iso)
        iso[0] = iso[1] = 0;
    if (!w)
        return BCM_CC_NOT_SET;
    while (nch && w[nch - 1] == 0)
        nch--;
    if (nch == 0 || (nch == 1 && w[0] == '0'))
        return BCM_CC_NOT_SET;
    if (nch != 2 || !iso || w[0] < 'A' || w[0] > 'Z' || w[1] < 'A' || w[1] > 'Z')
        return BCM_CC_BAD_CONFIG;
    iso[0] = (char)w[0];
    iso[1] = (char)w[1];
    return BCM_CC_APPLIED;
}

size_t bcm_country_build(uint8_t *out, size_t cap, const char iso[2])
{
    if (!out || cap < BCM_COUNTRY_LEN || !upper2(iso))
        return 0;
    memset(out, 0, BCM_COUNTRY_LEN);
    out[0] = (uint8_t)iso[0];
    out[1] = (uint8_t)iso[1];
    /* rev (bytes 4..7) = 0 */
    out[8] = (uint8_t)iso[0];
    out[9] = (uint8_t)iso[1];
    return BCM_COUNTRY_LEN;
}

uint32_t bcm_country_verdict(const char iso[2], int set_ok, int get_ok, const bcm_country *rb)
{
    if (!upper2(iso))
        return BCM_CC_BAD_CONFIG;
    if (!set_ok)
        return BCM_CC_SET_FAILED;
    if (!get_ok || !rb)
        return BCM_CC_GET_FAILED;
    if (rb->abbrev[0] != iso[0] || rb->abbrev[1] != iso[1] || rb->abbrev[2] != 0 ||
        rb->ccode[0] != iso[0] || rb->ccode[1] != iso[1] || rb->ccode[2] != 0 || rb->rev != 0)
        return BCM_CC_MISMATCH;
    return BCM_CC_APPLIED;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int bcm_chanspec_20_decode(uint16_t cs, uint32_t *band, uint32_t *ch)
{
    uint32_t b;
    if ((cs & BCM_CHSPEC_BW_MASK) != BCM_CHSPEC_BW_20)
        return -1;
    switch (cs & BCM_CHSPEC_BND_MASK) {
    case BCM_CHSPEC_BND_2G: b = BCM_RB_2G; break;
    case BCM_CHSPEC_BND_5G: b = BCM_RB_5G; break;
    case BCM_CHSPEC_BND_6G: b = BCM_RB_6G; break;
    default: return -1;
    }
    if ((cs & BCM_CHSPEC_CH_MASK) == 0)
        return -1;
    if (band)
        *band = b;
    if (ch)
        *ch = cs & BCM_CHSPEC_CH_MASK;
    return 0;
}

uint16_t bcm_chanspec_20(uint32_t band, uint32_t ch)
{
    static const uint16_t bnd[BCM_RB_N] = {BCM_CHSPEC_BND_2G, BCM_CHSPEC_BND_5G, BCM_CHSPEC_BND_6G};
    if (band >= BCM_RB_N || ch == 0 || ch > 0xffu)
        return 0;
    return (uint16_t)(bnd[band] | BCM_CHSPEC_BW_20 | ch);
}

size_t bcm_chanspecs_20(const uint8_t *buf, size_t len, uint16_t *cs20, size_t cap, uint32_t *total)
{
    uint32_t count, i;
    size_t n = 0, j;
    if (total)
        *total = 0;
    if (!buf || len < 4u || !cs20)
        return 0;
    count = rd32(buf);
    if (count > (len - 4u) / 4u)
        count = (uint32_t)((len - 4u) / 4u);
    if (total)
        *total = count;
    for (i = 0; i < count && n < cap; i++) {
        uint16_t cs = (uint16_t)(rd32(buf + 4u + 4u * i) & 0xffffu);
        if (bcm_chanspec_20_decode(cs, NULL, NULL) != 0)
            continue;
        for (j = 0; j < n; j++)
            if (cs20[j] == cs)
                break;
        if (j == n)
            cs20[n++] = cs;
    }
    return n;
}

void bcm_chan_census_build(const uint16_t *cs20, const uint32_t *flags, const uint8_t *known,
                           size_t n, bcm_chan_census *c)
{
    size_t i;
    if (!c)
        return;
    memset(c, 0, sizeof(*c));
    if (!cs20)
        return;
    for (i = 0; i < n; i++) {
        uint32_t b, ch;
        if (bcm_chanspec_20_decode(cs20[i], &b, &ch) != 0)
            continue;
        c->n[b]++;
        if (flags && known && known[i]) {
            c->flags_known++;
            if (flags[i] & BCM_WL_CHAN_PASSIVE)
                c->passive[b]++;
            if (flags[i] & BCM_WL_CHAN_RADAR)
                c->radar[b]++;
        }
        if (b == BCM_RB_2G) {
            if (ch == 12u || ch == 13u)
                c->ch12_13++;
            if (ch == 14u)
                c->ch14++;
        } else if (b == BCM_RB_5G) {
            if (ch >= 52u && ch <= 144u)
                c->dfs5++;
            if (ch >= 149u && ch <= 165u)
                c->unii3++;
            if (ch == 144u)
                c->ch144++;
        }
    }
}

size_t bcm_chan_receipt(const uint16_t *cs20, const uint32_t *flags, const uint8_t *known,
                        size_t n, uint8_t *out, size_t cap)
{
    size_t i, w = 0;
    if (!cs20 || !out)
        return 0;
    for (i = 0; i < n && w + 2u <= cap; i++) {
        uint32_t b, ch;
        uint8_t attr;
        if (bcm_chanspec_20_decode(cs20[i], &b, &ch) != 0)
            continue;
        attr = (uint8_t)b;
        if (flags && known && known[i]) {
            attr = (uint8_t)(attr | 0x10u);
            if (flags[i] & BCM_WL_CHAN_PASSIVE)
                attr = (uint8_t)(attr | 0x04u);
            if (flags[i] & BCM_WL_CHAN_RADAR)
                attr = (uint8_t)(attr | 0x08u);
        }
        out[w++] = (uint8_t)ch;
        out[w++] = attr;
    }
    return w;
}
