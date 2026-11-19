/* SPDX-License-Identifier: MIT */
/* U-FW bench probe helpers (TEST builds only); see bcm_sae.h. */
#include "bcm_sae.h"
#include "bcm_join.h"

static void wr16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

uint32_t bcm_sae_req_check(const void *buf, size_t len)
{
    const bcm_sae_req *r = (const bcm_sae_req *)buf;
    uint32_t i;
    if (!buf || len != sizeof(bcm_sae_req))
        return BCM_SAE_REJ_SIZE;
    if (r->magic != BCM_SAE_MAGIC_REQ || r->version != BCM_SAE_VERSION)
        return BCM_SAE_REJ_MAGIC;
    if (r->ssid_len < 1u || r->ssid_len > BCM_SSID_MAX)
        return BCM_SAE_REJ_SSID;
    for (i = r->ssid_len; i < sizeof(r->ssid); i++)
        if (r->ssid[i])
            return BCM_SAE_REJ_SSID;
    if (r->pass_len < BCM_SAE_PASS_MIN || r->pass_len > BCM_SAE_PASS_MAX)
        return BCM_SAE_REJ_PASS_LEN;
    for (i = 0; i < r->pass_len; i++)
        if (r->pass[i] < 0x20u || r->pass[i] > 0x7eu)
            return BCM_SAE_REJ_PASS_CHAR;
    for (; i < sizeof(r->pass); i++)
        if (r->pass[i])
            return BCM_SAE_REJ_PASS_CHAR;
    if (r->auth != BCM_AUTH_SAE && r->auth != 0u)
        return BCM_SAE_REJ_AUTH;
    if (r->hold_s > BCM_SAE_HOLD_MAX)
        return BCM_SAE_REJ_HOLD;
    return BCM_SAE_OK;
}

size_t bcm_wsec_pmk_build(uint8_t *out, size_t cap, const uint8_t *key, size_t len, uint16_t flags)
{
    size_t i;
    if (!out || cap < BCM_WSEC_PMK_LEN || len > BCM_WSEC_PMK_KEY_MAX || (len && !key))
        return 0;
    for (i = 0; i < BCM_WSEC_PMK_LEN; i++)
        out[i] = 0;
    wr16(out, (uint32_t)len);
    wr16(out + 2, flags);
    for (i = 0; i < len; i++)
        out[4 + i] = key[i];
    return BCM_WSEC_PMK_LEN;                 /* opt_len (offset 260) stays 0 */
}

void bcm_sae_track_init(bcm_sae_track *t)
{
    t->assoc_status = t->assoc_ms = BCM_SAE_NONE;
    t->sup_status = t->sup_ms = BCM_SAE_NONE;
    t->drop_event = BCM_SAE_NONE;
    t->events = 0;
}

static int bcm_sae_done(const bcm_sae_track *t)
{
    if (t->drop_event != BCM_SAE_NONE)
        return 1;
    if (t->assoc_status != BCM_SAE_NONE && t->assoc_status != 0u)
        return 1;
    if (t->sup_status != BCM_SAE_NONE && t->sup_status != BCM_FWSUP_COMPLETED &&
        t->sup_status != 4u && t->sup_status != 5u && t->sup_status != 8u)
        return 1;                            /* a failure state (not WAIT_M1/PREP_M2/WAIT_M3) */
    return t->assoc_status == 0u && t->sup_status == BCM_FWSUP_COMPLETED;
}

int bcm_sae_track_event(bcm_sae_track *t, uint32_t type, uint32_t status, uint32_t ms)
{
    int was = bcm_sae_done(t);
    if (t->events != 0xffffffffu)
        t->events++;
    if (type == BCM_E_SET_SSID && t->assoc_status == BCM_SAE_NONE) {
        t->assoc_status = status;
        t->assoc_ms = ms;
    } else if (type == BCM_E_PSK_SUP && (t->sup_status == BCM_SAE_NONE || t->sup_status == 4u ||
                                         t->sup_status == 5u || t->sup_status == 8u)) {
        t->sup_status = status;
        t->sup_ms = ms;
    } else if ((type == BCM_E_DEAUTH || type == BCM_E_DEAUTH_IND || type == BCM_E_DISASSOC_IND) &&
               t->drop_event == BCM_SAE_NONE) {
        t->drop_event = (type << 16) | (status & 0xffffu);
    }
    return was ? 1 : bcm_sae_done(t);
}

uint32_t bcm_sae_verdict(const bcm_sae_track *t, uint32_t step, int sta_ok, uint32_t sta_flags)
{
    if (step)
        return BCM_SAE_V_REFUSED;
    if (t->assoc_status == 0u && t->sup_status == BCM_FWSUP_COMPLETED)
        return sta_ok && (sta_flags & BCM_SAE_STA_AUTHO) ? BCM_SAE_V_PASS : BCM_SAE_V_FW_DONE;
    if (t->assoc_status != BCM_SAE_NONE && t->assoc_status != 0u)
        return BCM_SAE_V_ASSOC_FAIL;
    if (t->sup_status != BCM_SAE_NONE && t->sup_status != BCM_FWSUP_COMPLETED &&
        t->sup_status != 4u && t->sup_status != 5u && t->sup_status != 8u)
        return BCM_SAE_V_SUP_FAIL;
    if (t->drop_event != BCM_SAE_NONE)
        return BCM_SAE_V_DROPPED;
    return BCM_SAE_V_TIMEOUT;
}
