/* SPDX-License-Identifier: MIT */
/*
 * W3 regulatory: manual country (adapter property) -> firmware `country` iovar, the
 * read-back verdict that opens the transmit gate, and a census of the firmware's own
 * channel list.  OS-independent and host-tested.
 *
 * Behaviour reference (ported, not copied; ISC licence, Broadcom + Asahi Linux):
 *   brcmfmac cfg80211.c brcmf_translate_country_code (ISO3166 "trivial" map: abbrev =
 *   ccode = ISO alpha-2, rev 0), brcmf_cfg80211_reg_notifier (GET country, SET country;
 *   only A-Z codes), brcmf_construct_chaninfo ("chanspecs" list, then "per_chan_info"
 *   per 20 MHz chanspec: WL_CHAN_RADAR / WL_CHAN_PASSIVE -> NO_IR);
 *   fwil_types.h struct brcmf_fil_country_le, struct brcmf_chanspec_list;
 *   brcmu_d11.h d11ac chanspec layout; brcmu_wifi.h WL_CHAN_* bits.
 */
#ifndef BCM_REG_H
#define BCM_REG_H

#include "bcm_types.h"
#include "bcm_iovar.h"

#define BCM_COUNTRY_LEN          12u     /* sizeof(struct brcmf_fil_country_le) */

/* Gate states.  Only BCM_CC_APPLIED opens active scan and transmit paths. */
#define BCM_CC_NOT_SET           0u      /* property absent / "0" / empty: passive-only */
#define BCM_CC_APPLIED           1u      /* SET ok, GET reads back {ISO, 0, ISO} */
#define BCM_CC_BAD_CONFIG        2u      /* property is not two letters A-Z */
#define BCM_CC_SET_FAILED        3u      /* the firmware refused the SET (or no completion) */
#define BCM_CC_GET_FAILED        4u      /* the read-back did not complete */
#define BCM_CC_MISMATCH          5u      /* read-back differs from the configured code */

/* Parse the adapter property (REG_SZ, UTF-16 code units, nch without the terminator;
 * trailing NULs are ignored).  "" / "0" -> BCM_CC_NOT_SET; exactly two of 'A'..'Z' ->
 * BCM_CC_APPLIED with iso[0..1] set (meaning "configured", not yet applied); anything
 * else -> BCM_CC_BAD_CONFIG.  Lowercase is refused, not folded: the INF enum is uppercase. */
uint32_t bcm_country_config_parse(const uint16_t *w, size_t nch, char iso[2]);

/* SET payload for `country` (trivial map, brcmf_translate_country_code):
 * {abbrev = ISO,0,0; le32 rev = 0; ccode = ISO,0,0}.  Returns 12, or 0 when iso is not
 * two of 'A'..'Z' or cap < 12. */
size_t bcm_country_build(uint8_t *out, size_t cap, const char iso[2]);

/* Verdict after SET and GET.  set_ok / get_ok: the ioctl completed and the dongle
 * status was 0.  rb: parsed read-back (ignored unless get_ok). */
uint32_t bcm_country_verdict(const char iso[2], int set_ok, int get_ok, const bcm_country *rb);

/* d11ac chanspec (the 4378 io type) */
#define BCM_CHSPEC_CH_MASK       0x00ffu
#define BCM_CHSPEC_BW_MASK       0x3800u
#define BCM_CHSPEC_BW_20         0x1000u
#define BCM_CHSPEC_BND_MASK      0xc000u
#define BCM_CHSPEC_BND_2G        0x0000u
#define BCM_CHSPEC_BND_5G        0xc000u
#define BCM_CHSPEC_BND_6G        0x4000u
/* per_chan_info bits (brcmu_wifi.h) */
#define BCM_WL_CHAN_RADAR        (1u << 3)
#define BCM_WL_CHAN_PASSIVE      (1u << 5)

enum { BCM_RB_2G = 0, BCM_RB_5G = 1, BCM_RB_6G = 2, BCM_RB_N = 3 };

#define BCM_CHAN_MAX             64u     /* distinct 20 MHz channels kept */

/* Collect the distinct 20 MHz chanspecs of a `chanspecs` reply ({le32 count; le32
 * element[count]}, chanspec in the low 16 bits), in reply order.  Entries of other
 * widths or an unknown band are skipped.  *total = count field (clamped to what len
 * holds).  Returns the number written (<= cap), or 0 for a short / NULL buffer. */
size_t bcm_chanspecs_20(const uint8_t *buf, size_t len, uint16_t *cs20, size_t cap, uint32_t *total);

/* 20 MHz chanspec -> {band BCM_RB_*, channel}; -1 when not 20 MHz or unknown band. */
int bcm_chanspec_20_decode(uint16_t cs, uint32_t *band, uint32_t *ch);
/* channel + band -> 20 MHz chanspec (the per_chan_info query argument). */
uint16_t bcm_chanspec_20(uint32_t band, uint32_t ch);

typedef struct bcm_chan_census {
    uint32_t n[BCM_RB_N];        /* distinct 20 MHz channels per band */
    uint32_t passive[BCM_RB_N];  /* of those with WL_CHAN_PASSIVE (flags known) */
    uint32_t radar[BCM_RB_N];    /* of those with WL_CHAN_RADAR */
    uint32_t flags_known;        /* channels whose per_chan_info answered */
    uint32_t ch12_13;            /* 2.4 GHz channels 12 and 13 present (0..2) */
    uint32_t ch14;               /* 2.4 GHz channel 14 present */
    uint32_t dfs5;               /* 5 GHz channels 52..144 (U-NII-2A/2C) present */
    uint32_t unii3;              /* 5 GHz channels 149..165 (U-NII-3) present */
    uint32_t ch144;              /* 5 GHz channel 144 present */
} bcm_chan_census;

/* flags[i] = per_chan_info of cs20[i], valid when known[i] != 0 (known may be NULL). */
void bcm_chan_census_build(const uint16_t *cs20, const uint32_t *flags, const uint8_t *known,
                           size_t n, bcm_chan_census *c);

/* Compact receipt: two bytes per channel {channel, attr}; attr bits 0..1 band, bit 2
 * passive, bit 3 radar, bit 4 flags known.  Returns bytes written (2 * n, clamped). */
size_t bcm_chan_receipt(const uint16_t *cs20, const uint32_t *flags, const uint8_t *known,
                        size_t n, uint8_t *out, size_t cap);

#endif
