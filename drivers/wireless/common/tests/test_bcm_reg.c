/* SPDX-License-Identifier: MIT */
/* Host test of bcm_reg.c: W3 manual country, read-back verdict, chanspec census. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_reg.h"

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t cfg(const char *s, char iso[2])
{
    uint16_t w[8];
    size_t n = strlen(s), i;
    for (i = 0; i < n; i++)
        w[i] = (uint16_t)(unsigned char)s[i];
    w[n] = 0;
    return bcm_country_config_parse(w, n + 1, iso); /* REG_SZ length includes the NUL */
}

static bcm_country rb(const char *a, int32_t rev, const char *c)
{
    uint8_t b[12] = {0};
    bcm_country r;
    memcpy(b, a, strlen(a));
    wr32(b + 4, (uint32_t)rev);
    memcpy(b + 8, c, strlen(c));
    assert(bcm_country_parse(b, 12, &r) == 0);
    return r;
}

/* chanspecs reply from (band, ch, bw) triples */
static size_t reply(uint8_t *b, const uint16_t *cs, size_t n)
{
    size_t i;
    wr32(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        wr32(b + 4 + 4 * i, cs[i]);
    return 4 + 4 * n;
}

int main(void)
{
    char iso[2];
    uint8_t b[1536];
    bcm_country r;
    uint16_t cs[BCM_CHAN_MAX], in[96];
    uint32_t total, band, ch, flags[BCM_CHAN_MAX];
    uint8_t known[BCM_CHAN_MAX];
    bcm_chan_census c;
    size_t n, i, k;

    /* config: "Not set" forms -> passive-only */
    assert(bcm_country_config_parse(NULL, 0, iso) == BCM_CC_NOT_SET);
    assert(cfg("", iso) == BCM_CC_NOT_SET);
    assert(cfg("0", iso) == BCM_CC_NOT_SET);
    /* the user's value */
    assert(cfg("FR", iso) == BCM_CC_APPLIED && iso[0] == 'F' && iso[1] == 'R');
    /* refused: lowercase, digits (CLM aggregates X0/X2/X3), length, non-ASCII */
    assert(cfg("fr", iso) == BCM_CC_BAD_CONFIG && iso[0] == 0);
    assert(cfg("X3", iso) == BCM_CC_BAD_CONFIG);
    assert(cfg("FRA", iso) == BCM_CC_BAD_CONFIG);
    assert(cfg("F", iso) == BCM_CC_BAD_CONFIG);
    assert(cfg("#a", iso) == BCM_CC_BAD_CONFIG);
    {
        uint16_t w[3] = {'F', 0x0130, 0};
        assert(bcm_country_config_parse(w, 3, iso) == BCM_CC_BAD_CONFIG);
    }

    /* SET payload: trivial map {FR\0\0, 0, FR\0\0} */
    memset(b, 0xa5, sizeof(b));
    assert(bcm_country_build(b, sizeof(b), "FR") == 12);
    {
        static const uint8_t want[12] = {'F', 'R', 0, 0, 0, 0, 0, 0, 'F', 'R', 0, 0};
        assert(memcmp(b, want, 12) == 0);
    }
    assert(bcm_country_build(b, 11, "FR") == 0);
    assert(bcm_country_build(b, sizeof(b), "fr") == 0);
    assert(bcm_country_build(b, sizeof(b), NULL) == 0);
    /* with the iovar name, as the bus sends it */
    {
        uint8_t p[12];
        assert(bcm_country_build(p, sizeof(p), "FR") == 12);
        assert(bcm_iovar_build(b, sizeof(b), "country", p, 12) == 8 + 12);
    }

    /* verdict: applied only on an exact read-back */
    r = rb("FR", 0, "FR");
    assert(bcm_country_verdict("FR", 1, 1, &r) == BCM_CC_APPLIED);
    assert(bcm_country_verdict("FR", 0, 1, &r) == BCM_CC_SET_FAILED);    /* firmware refused */
    assert(bcm_country_verdict("FR", 1, 0, &r) == BCM_CC_GET_FAILED);    /* no read-back */
    assert(bcm_country_verdict("FR", 1, 1, NULL) == BCM_CC_GET_FAILED);
    r = rb("US", 0, "US");                                              /* SET ignored */
    assert(bcm_country_verdict("FR", 1, 1, &r) == BCM_CC_MISMATCH);
    r = rb("FR", 3, "FR");                                              /* other regrev */
    assert(bcm_country_verdict("FR", 1, 1, &r) == BCM_CC_MISMATCH);
    r = rb("FR", 0, "EU");                                              /* other ccode */
    assert(bcm_country_verdict("FR", 1, 1, &r) == BCM_CC_MISMATCH);
    r = rb("FRX", 0, "FR");                                             /* trailing junk */
    assert(bcm_country_verdict("FR", 1, 1, &r) == BCM_CC_MISMATCH);
    r = rb("FR", 0, "FR");
    assert(bcm_country_verdict("fr", 1, 1, &r) == BCM_CC_BAD_CONFIG);

    /* chanspec encode/decode (brcmu_d11.h d11ac) */
    assert(bcm_chanspec_20(BCM_RB_2G, 1) == 0x1001);
    assert(bcm_chanspec_20(BCM_RB_5G, 36) == 0xd024);
    assert(bcm_chanspec_20(BCM_RB_6G, 1) == 0x5001);
    assert(bcm_chanspec_20(3, 1) == 0 && bcm_chanspec_20(BCM_RB_2G, 0) == 0);
    assert(bcm_chanspec_20_decode(0xd024, &band, &ch) == 0 && band == BCM_RB_5G && ch == 36);
    assert(bcm_chanspec_20_decode(0xd826, &band, &ch) == -1);   /* 40 MHz */
    assert(bcm_chanspec_20_decode(0x9024, &band, &ch) == -1);   /* 4G band */
    assert(bcm_chanspec_20_decode(0xd000, &band, &ch) == -1);   /* channel 0 */

    /* a US-like list: 2.4 GHz 1..11, 5 GHz 36..165 incl. 144; 40/80 MHz duplicates */
    k = 0;
    for (i = 1; i <= 11; i++)
        in[k++] = bcm_chanspec_20(BCM_RB_2G, (uint32_t)i);
    {
        static const uint8_t us5[] = {36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124,
                                      128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
        for (i = 0; i < sizeof(us5); i++)
            in[k++] = bcm_chanspec_20(BCM_RB_5G, us5[i]);
    }
    in[k++] = 0xd826;       /* 40 MHz: skipped */
    in[k++] = 0xe02a;       /* 80 MHz: skipped */
    in[k++] = 0x1001;       /* duplicate: skipped */
    n = bcm_chanspecs_20(b, reply(b, in, k), cs, BCM_CHAN_MAX, &total);
    assert(total == k && n == 36);
    for (i = 0; i < n; i++) {
        uint32_t bb, cc;
        assert(bcm_chanspec_20_decode(cs[i], &bb, &cc) == 0);
        flags[i] = (bb == BCM_RB_5G && cc >= 52 && cc <= 144) ? (BCM_WL_CHAN_RADAR | BCM_WL_CHAN_PASSIVE) : 0;
        known[i] = 1;
    }
    known[0] = 0;           /* one per_chan_info failed */
    bcm_chan_census_build(cs, flags, known, n, &c);
    assert(c.n[BCM_RB_2G] == 11 && c.n[BCM_RB_5G] == 25 && c.n[BCM_RB_6G] == 0);
    assert(c.flags_known == 35 && c.radar[BCM_RB_5G] == 16 && c.passive[BCM_RB_5G] == 16);
    assert(c.ch12_13 == 0 && c.ch14 == 0 && c.dfs5 == 16 && c.unii3 == 5 && c.ch144 == 1);
    {
        uint8_t rcp[2 * BCM_CHAN_MAX];
        size_t w = bcm_chan_receipt(cs, flags, known, n, rcp, sizeof(rcp));
        assert(w == 72);
        assert(rcp[0] == 1 && rcp[1] == 0x00);                    /* ch 1, 2G, flags unknown */
        assert(rcp[2] == 2 && rcp[3] == 0x10);                    /* ch 2, 2G, known, active */
        assert(rcp[2 * 15] == 52 && rcp[2 * 15 + 1] == (0x01 | 0x10 | 0x04 | 0x08));
        assert(bcm_chan_receipt(cs, flags, known, n, rcp, 5) == 4);  /* clamped, whole pairs */
    }

    /* an ETSI-like list: 1..13, 36..140 (no 144, no U-NII-3) */
    k = 0;
    for (i = 1; i <= 13; i++)
        in[k++] = bcm_chanspec_20(BCM_RB_2G, (uint32_t)i);
    {
        static const uint8_t eu5[] = {36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124,
                                      128, 132, 136, 140};
        for (i = 0; i < sizeof(eu5); i++)
            in[k++] = bcm_chanspec_20(BCM_RB_5G, eu5[i]);
    }
    n = bcm_chanspecs_20(b, reply(b, in, k), cs, BCM_CHAN_MAX, &total);
    bcm_chan_census_build(cs, NULL, NULL, n, &c);
    assert(c.n[BCM_RB_2G] == 13 && c.n[BCM_RB_5G] == 19 && c.ch12_13 == 2 && c.unii3 == 0 &&
           c.ch144 == 0 && c.dfs5 == 15 && c.flags_known == 0);

    /* count larger than the reply: clamped; short / NULL buffers */
    wr32(b, 1000);
    wr32(b + 4, 0x1001);
    n = bcm_chanspecs_20(b, 8, cs, BCM_CHAN_MAX, &total);
    assert(total == 1 && n == 1);
    assert(bcm_chanspecs_20(b, 3, cs, BCM_CHAN_MAX, &total) == 0 && total == 0);
    assert(bcm_chanspecs_20(NULL, 8, cs, BCM_CHAN_MAX, &total) == 0);
    /* cap: never more than cap channels */
    k = 0;
    for (i = 1; i <= 80; i++)
        in[k++] = bcm_chanspec_20(BCM_RB_6G, (uint32_t)i);
    n = bcm_chanspecs_20(b, reply(b, in, k), cs, BCM_CHAN_MAX, &total);
    assert(total == 80 && n == BCM_CHAN_MAX);

    printf("test_bcm_reg: ok\n");
    return 0;
}
