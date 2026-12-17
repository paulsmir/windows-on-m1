/* SPDX-License-Identifier: MIT */
/*
 * 0.1.72.0: automatic regulatory country (802.11d), OS-independent and host-tested.
 * Design: .local/handoff/wifi-bt/WIFI-AUTO-COUNTRY.md (sources and rules).
 *
 * Precedence: an explicit adapter property (two letters) > 802.11d consensus of the Country
 * elements seen in this scan's beacons / probe responses > the Country element of the AP
 * Windows asks us to join (cfg80211 sme.c: regulatory_hint_country_ie after a connect).
 * WDI/WiFiCx defines no OS -> driver country input, so there is no OS hint.
 * Until a country is applied and read back the bus gate stays closed: passive scans, no TX,
 * no association (W3).  Receiving is legal everywhere; the first transmission happens only
 * under a country the firmware has read back.
 *
 * Behaviour reference (ported, not copied; GPL/ISC sources read for behaviour only):
 *   net/wireless/reg.c regulatory_hint_country_ie (alpha2 = IE[0..1], even length,
 *   IEEE80211_COUNTRY_IE_MIN_LEN 6); sme.c (the hint is taken from the connected AP);
 *   reg.c regulatory_hint_disconnect / restore_regulatory_settings (back to the default
 *   when every interface is disconnected); brcmfmac cfg80211.c brcmf_cfg80211_reg_notifier
 *   (only A-Z codes reach the firmware, "00" ignored).
 */
#ifndef BCM_CC_H
#define BCM_CC_H

#include "bcm_types.h"

/* adapter property CountryCode -> mode */
#define BCM_CCM_AUTO        0u      /* "AUTO" (INF default), "0" and "" (legacy default) */
#define BCM_CCM_USER        1u      /* exactly two of 'A'..'Z' */
#define BCM_CCM_OFF         2u      /* "OFF": passive only, never derived */
#define BCM_CCM_BAD         3u      /* anything else: treated as OFF (never transmit) */
uint32_t bcm_cc_mode_parse(const uint16_t *w, size_t nch, char iso[2]);

/* Country element (id 7) in an IE run */
#define BCM_CCIE_OK         0
#define BCM_CCIE_NONE       1       /* no element */
#define BCM_CCIE_BAD        2       /* shorter than 6, odd length, or not two A-Z letters */
#define BCM_CCIE_WORLD      3       /* "XX" (non-country entity) - ignored */
int bcm_cc_ie_country(const uint8_t *ies, size_t len, char cc[2]);

/* per-scan votes: one per distinct BSSID (kept in memory for one scan, never recorded) */
#define BCM_CC_VOTE_BSS_MAX 64u
#define BCM_CC_VOTE_CC_MAX  8u
typedef struct bcm_cc_votes {
    uint8_t bssid[BCM_CC_VOTE_BSS_MAX][6];
    uint32_t nbss;
    char cc[BCM_CC_VOTE_CC_MAX][2];
    uint32_t count[BCM_CC_VOTE_CC_MAX];
    uint32_t ncc;
    uint32_t dup, full, malformed, world, none;
} bcm_cc_votes;
void bcm_cc_votes_reset(bcm_cc_votes *v);
/* ie_result = bcm_cc_ie_country's result; 1 counted, 0 not counted */
int bcm_cc_votes_add(bcm_cc_votes *v, const uint8_t bssid[6], int ie_result, const char cc[2]);

/* consensus over one scan's votes */
#define BCM_CCC_NONE        0u      /* no vote */
#define BCM_CCC_WEAK        1u      /* one BSS only: never enough by itself */
#define BCM_CCC_CONFLICT    2u      /* the leader is not 3x the rest */
#define BCM_CCC_AGREE       3u      /* >= 2 BSS for the leader and 3 x others <= leader */
uint32_t bcm_cc_consensus(const bcm_cc_votes *v, char out[2], uint32_t *top, uint32_t *others);

/* the automatic state (bus) */
#define BCM_CCS_NONE        0u      /* nothing applied: gate closed */
#define BCM_CCS_USER        1u
#define BCM_CCS_D11         2u      /* 802.11d consensus of a scan */
#define BCM_CCS_CONNECT     3u      /* the Country element of the AP being joined */
#define BCM_CC_SWITCH_SCANS 3u      /* consecutive agreeing scans before an applied auto code changes */
#define BCM_CC_REJECT_MAX   4u
typedef struct bcm_cc_auto {
    uint32_t mode;
    uint32_t source;
    char applied[2];
    char pending[2];
    uint32_t streak;
    char rejected[BCM_CC_REJECT_MAX][2];
    uint32_t nrej;
} bcm_cc_auto;
#define BCM_CCA_NONE        0u
#define BCM_CCA_APPLY       1u
void bcm_cc_auto_init(bcm_cc_auto *a, uint32_t mode, const char user[2]);
/* after a scan; associated: a link is up (an applied auto code never changes under it) */
uint32_t bcm_cc_after_scan(bcm_cc_auto *a, uint32_t consensus, const char cc[2], int associated, char out[2]);
/* before a join with nothing applied: the target AP's Country element */
uint32_t bcm_cc_at_connect(bcm_cc_auto *a, int ie_result, const char cc[2], char out[2]);
/* the outcome of an APPLY (firmware SET + read-back verdict) */
void bcm_cc_applied(bcm_cc_auto *a, const char cc[2], uint32_t source, int ok);
/* radio up / power-up: an automatic code is forgotten (the machine may have moved) */
int bcm_cc_auto_reset(bcm_cc_auto *a);

#endif
