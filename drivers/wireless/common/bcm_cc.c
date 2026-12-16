/* SPDX-License-Identifier: MIT */
/* 0.1.72.0 automatic regulatory country (802.11d); see bcm_cc.h and WIFI-AUTO-COUNTRY.md. */
#include "bcm_cc.h"

static int bcm_cc_az(char c)
{
    return c >= 'A' && c <= 'Z';
}

static int bcm_cc_valid(const char cc[2])
{
    return cc && bcm_cc_az(cc[0]) && bcm_cc_az(cc[1]);
}

static int bcm_cc_eq(const char a[2], const char b[2])
{
    return a[0] == b[0] && a[1] == b[1];
}

uint32_t bcm_cc_mode_parse(const uint16_t *w, size_t nch, char iso[2])
{
    if (iso)
        iso[0] = iso[1] = 0;
    if (!w)
        return BCM_CCM_AUTO;                 /* property absent: the new default */
    while (nch && w[nch - 1] == 0)
        nch--;
    if (nch == 0 || (nch == 1 && w[0] == '0'))
        return BCM_CCM_AUTO;                 /* "" / "0": the old INF default */
    if (nch == 4 && w[0] == 'A' && w[1] == 'U' && w[2] == 'T' && w[3] == 'O')
        return BCM_CCM_AUTO;
    if (nch == 3 && w[0] == 'O' && w[1] == 'F' && w[2] == 'F')
        return BCM_CCM_OFF;
    if (nch != 2 || !iso || w[0] < 'A' || w[0] > 'Z' || w[1] < 'A' || w[1] > 'Z')
        return BCM_CCM_BAD;
    iso[0] = (char)w[0];
    iso[1] = (char)w[1];
    return BCM_CCM_USER;
}

int bcm_cc_ie_country(const uint8_t *ies, size_t len, char cc[2])
{
    size_t off = 0;
    if (!ies)
        return BCM_CCIE_NONE;
    while (off + 2u <= len) {
        size_t l = ies[off + 1];
        const uint8_t *d = ies + off + 2u;
        if (off + 2u + l > len)
            return BCM_CCIE_NONE;            /* a malformed tail ends the walk */
        if (ies[off] == 7u) {
            /* cfg80211 regulatory_hint_country_ie: even length, >= IEEE80211_COUNTRY_IE_MIN_LEN */
            if (l < 6u || (l & 1u))
                return BCM_CCIE_BAD;
            if (d[0] == 'X' && d[1] == 'X')
                return BCM_CCIE_WORLD;
            if (!bcm_cc_az((char)d[0]) || !bcm_cc_az((char)d[1]))
                return BCM_CCIE_BAD;
            if (cc) {
                cc[0] = (char)d[0];
                cc[1] = (char)d[1];
            }
            return BCM_CCIE_OK;
        }
        off += 2u + l;
    }
    return BCM_CCIE_NONE;
}

void bcm_cc_votes_reset(bcm_cc_votes *v)
{
    uint8_t *p = (uint8_t *)v;
    size_t i;
    for (i = 0; i < sizeof(*v); i++)
        p[i] = 0;
}

int bcm_cc_votes_add(bcm_cc_votes *v, const uint8_t bssid[6], int ie_result, const char cc[2])
{
    uint32_t i, k;
    if (!v || !bssid)
        return 0;
    if (ie_result == BCM_CCIE_NONE) {
        v->none++;
        return 0;
    }
    if (ie_result == BCM_CCIE_WORLD) {
        v->world++;
        return 0;
    }
    if (ie_result != BCM_CCIE_OK || !bcm_cc_valid(cc)) {
        v->malformed++;
        return 0;
    }
    for (i = 0; i < v->nbss; i++) {
        for (k = 0; k < 6u && v->bssid[i][k] == bssid[k]; k++)
            ;
        if (k == 6u) {
            v->dup++;                         /* one vote per BSSID; the first code is kept */
            return 0;
        }
    }
    for (k = 0; k < v->ncc && !bcm_cc_eq(v->cc[k], cc); k++)
        ;
    if (v->nbss >= BCM_CC_VOTE_BSS_MAX || (k == v->ncc && v->ncc >= BCM_CC_VOTE_CC_MAX)) {
        v->full++;
        return 0;
    }
    if (k == v->ncc) {
        v->cc[k][0] = cc[0];
        v->cc[k][1] = cc[1];
        v->count[k] = 0;
        v->ncc++;
    }
    for (i = 0; i < 6u; i++)
        v->bssid[v->nbss][i] = bssid[i];
    v->nbss++;
    v->count[k]++;
    return 1;
}

uint32_t bcm_cc_consensus(const bcm_cc_votes *v, char out[2], uint32_t *top, uint32_t *others)
{
    uint32_t k, best = 0, total = 0, lead = 0;
    if (top)
        *top = 0;
    if (others)
        *others = 0;
    if (out)
        out[0] = out[1] = 0;
    if (!v || !v->ncc)
        return BCM_CCC_NONE;
    for (k = 0; k < v->ncc; k++) {
        total += v->count[k];
        if (v->count[k] > best) {
            best = v->count[k];
            lead = k;
        }
    }
    if (top)
        *top = best;
    if (others)
        *others = total - best;
    if (out) {
        out[0] = v->cc[lead][0];
        out[1] = v->cc[lead][1];
    }
    if (total == 1u)
        return BCM_CCC_WEAK;
    if (best >= 2u && 3u * (total - best) <= best)
        return BCM_CCC_AGREE;
    return BCM_CCC_CONFLICT;
}

void bcm_cc_auto_init(bcm_cc_auto *a, uint32_t mode, const char user[2])
{
    uint8_t *p = (uint8_t *)a;
    size_t i;
    for (i = 0; i < sizeof(*a); i++)
        p[i] = 0;
    a->mode = mode;
    if (mode == BCM_CCM_USER && bcm_cc_valid(user)) {
        a->applied[0] = user[0];
        a->applied[1] = user[1];
        a->source = BCM_CCS_USER;
    }
}

static int bcm_cc_rejected(const bcm_cc_auto *a, const char cc[2])
{
    uint32_t i;
    for (i = 0; i < a->nrej; i++)
        if (bcm_cc_eq(a->rejected[i], cc))
            return 1;
    return 0;
}

uint32_t bcm_cc_after_scan(bcm_cc_auto *a, uint32_t consensus, const char cc[2], int associated, char out[2])
{
    if (a->mode != BCM_CCM_AUTO)
        return BCM_CCA_NONE;
    if (consensus != BCM_CCC_AGREE || !bcm_cc_valid(cc) || bcm_cc_rejected(a, cc)) {
        a->streak = 0;
        a->pending[0] = a->pending[1] = 0;
        return BCM_CCA_NONE;
    }
    if (a->source == BCM_CCS_NONE) {         /* nothing applied: the first agreement applies */
        out[0] = cc[0];
        out[1] = cc[1];
        return BCM_CCA_APPLY;
    }
    if (bcm_cc_eq(a->applied, cc) || associated) {
        a->streak = 0;                        /* never switch under a link */
        a->pending[0] = a->pending[1] = 0;
        return BCM_CCA_NONE;
    }
    if (a->streak && bcm_cc_eq(a->pending, cc)) {
        a->streak++;
    } else {
        a->pending[0] = cc[0];
        a->pending[1] = cc[1];
        a->streak = 1;
    }
    if (a->streak < BCM_CC_SWITCH_SCANS)
        return BCM_CCA_NONE;
    out[0] = cc[0];
    out[1] = cc[1];
    return BCM_CCA_APPLY;
}

uint32_t bcm_cc_at_connect(bcm_cc_auto *a, int ie_result, const char cc[2], char out[2])
{
    if (a->mode != BCM_CCM_AUTO || a->source != BCM_CCS_NONE)
        return BCM_CCA_NONE;
    if (ie_result != BCM_CCIE_OK || !bcm_cc_valid(cc) || bcm_cc_rejected(a, cc))
        return BCM_CCA_NONE;
    out[0] = cc[0];
    out[1] = cc[1];
    return BCM_CCA_APPLY;
}

void bcm_cc_applied(bcm_cc_auto *a, const char cc[2], uint32_t source, int ok)
{
    a->streak = 0;
    a->pending[0] = a->pending[1] = 0;
    if (!bcm_cc_valid(cc))
        return;
    if (ok) {
        a->applied[0] = cc[0];
        a->applied[1] = cc[1];
        a->source = source;
        return;
    }
    if (!bcm_cc_rejected(a, cc) && a->nrej < BCM_CC_REJECT_MAX) {
        a->rejected[a->nrej][0] = cc[0];
        a->rejected[a->nrej][1] = cc[1];
        a->nrej++;
    }
}

int bcm_cc_auto_reset(bcm_cc_auto *a)
{
    int had = a->source == BCM_CCS_D11 || a->source == BCM_CCS_CONNECT;
    if (a->mode != BCM_CCM_AUTO)
        return 0;
    a->source = BCM_CCS_NONE;
    a->applied[0] = a->applied[1] = 0;
    a->pending[0] = a->pending[1] = 0;
    a->streak = 0;
    a->nrej = 0;
    return had;
}
