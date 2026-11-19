/* SPDX-License-Identifier: MIT */
/*
 * U-FW bench probe (TEST builds only, WLAN_SAE_TEST): the firmware's own WPA3-SAE supplicant
 * driven by the driver for one attempt, password typed by the operator into the console tool
 * (drivers/wireless/windows/tools/saetest).  Shared by the miniport, the tool and the host test.
 * Behaviour reference (ported, not copied; ISC licence, Broadcom + Asahi Linux):
 *   cfg80211.c  brcmf_cfg80211_connect FWSUP_SAE order, brcmf_set_wsec (BRCMF_C_SET_WSEC_PMK),
 *               brcmf_set_auth_type (SAE = 3), brcmf_is_linkup (PSK_SUP FWSUP_COMPLETED);
 *   fwil_types.h struct brcmf_wsec_pmk_le {le16 key_len; le16 flags; u8 key[256]; le16 opt_len};
 *   wcc/core.c  brcmf_wcc_set_sae_pwd -> brcmf_set_wsec(..., BRCMF_WSEC_PASSPHRASE).
 * Nothing here ever holds a password beyond the caller's buffers; every helper that touches one
 * writes only into the caller's output buffer.
 */
#ifndef BCM_SAE_H
#define BCM_SAE_H

#include "bcm_types.h"

#define BCM_C_SET_WSEC_PMK      268u
#define BCM_WSEC_PASSPHRASE     1u
#define BCM_WSEC_PMK_KEY_MAX    256u
#define BCM_WSEC_PMK_LEN        262u    /* sizeof(struct brcmf_wsec_pmk_le) without opt_tlvs */
#define BCM_WPA3_AUTH_SAE_PSK   0x40000u
#define BCM_AUTH_SAE            3u
#define BCM_FWSUP_COMPLETED     6u      /* BRCMF_E_STATUS_FWSUP_COMPLETED */

/* the private IOCTL (METHOD_BUFFERED, read+write access; the control device admits only
 * SYSTEM and Administrators): one request in, one result out, exact sizes */
#define BCM_SAE_MAGIC_REQ       0x31454153u     /* "SAE1" */
#define BCM_SAE_MAGIC_RES       0x52454153u     /* "SAER" */
#define BCM_SAE_VERSION         1u
#define BCM_SAE_PASS_MIN        8u
#define BCM_SAE_PASS_MAX        63u
#define BCM_SAE_HOLD_MAX        30u

typedef struct bcm_sae_req {
    uint32_t magic, version;
    uint32_t ssid_len;          /* 1..32 */
    uint32_t pass_len;          /* 8..63, printable ASCII */
    uint32_t auth;              /* "auth" iovar: 3 (SAE, brcmf_set_auth_type) or 0 (open) */
    uint32_t hold_s;            /* seconds to hold a completed link before the disassociation */
    uint8_t ssid[32];
    uint8_t pass[64];
} bcm_sae_req;

/* step codes (bcm_sae_res.step): where the attempt stopped; 0 = every iovar accepted */
enum {
    BCM_SAE_STEP_NONE = 0,
    BCM_SAE_STEP_WPA_AUTH = 1, BCM_SAE_STEP_AUTH = 2, BCM_SAE_STEP_WSEC = 3, BCM_SAE_STEP_MFP = 4,
    BCM_SAE_STEP_SUP_WPA = 5, BCM_SAE_STEP_WPAIE = 6, BCM_SAE_STEP_PMK = 7, BCM_SAE_STEP_JOIN = 8,
    BCM_SAE_STEP_JOINVER = 9, BCM_SAE_STEP_BUILD = 10,
    BCM_SAE_STEPS = 8           /* fw[] slots 1..8 = the iovars above */
};

/* refusal codes before any firmware access (bcm_sae_res.reject) */
enum {
    BCM_SAE_OK = 0,
    BCM_SAE_REJ_SIZE = 0x01, BCM_SAE_REJ_MAGIC = 0x02, BCM_SAE_REJ_SSID = 0x03, BCM_SAE_REJ_PASS_LEN = 0x04,
    BCM_SAE_REJ_PASS_CHAR = 0x05, BCM_SAE_REJ_AUTH = 0x06, BCM_SAE_REJ_HOLD = 0x07,
    BCM_SAE_REJ_CONNECTED = 0x21, BCM_SAE_REJ_RADIO = 0x22, BCM_SAE_REJ_COUNTRY = 0x23, BCM_SAE_REJ_BUSY = 0x24,
    BCM_SAE_REJ_TIMEOUT = 0x25
};

/* verdicts (bcm_sae_res.verdict) */
enum {
    BCM_SAE_V_NONE = 0,
    BCM_SAE_V_PASS = 1,         /* SET_SSID 0, PSK_SUP 6 and the firmware reports the peer authorized */
    BCM_SAE_V_FW_DONE = 2,      /* SET_SSID 0 and PSK_SUP 6, sta_info not AUTHORIZED / unreadable */
    BCM_SAE_V_REFUSED = 3,      /* an iovar refused (step, fw[step]) */
    BCM_SAE_V_ASSOC_FAIL = 4,   /* SET_SSID status != 0 (SAE commit/confirm or association failed) */
    BCM_SAE_V_SUP_FAIL = 5,     /* PSK_SUP status != 6 (4-way in the firmware failed) */
    BCM_SAE_V_DROPPED = 6,      /* deauth / disassoc / link down before completion */
    BCM_SAE_V_TIMEOUT = 7,      /* no outcome event within the wait */
    BCM_SAE_V_REJECTED = 8      /* refused before any firmware access (reject) */
};

#define BCM_SAE_NONE 0xffffffffu

typedef struct bcm_sae_res {
    uint32_t magic, version;
    uint32_t reject, step, verdict;
    int32_t fw[BCM_SAE_STEPS + 1];      /* firmware status per iovar step (index = step), 0 = OK */
    uint32_t assoc_status, assoc_ms;    /* BRCMF_E_SET_SSID status / ms after the join, NONE = none */
    uint32_t sup_status, sup_ms;        /* BRCMF_E_PSK_SUP status / ms */
    uint32_t drop_event;                /* first drop: event type << 16 | status, NONE = none */
    uint32_t events;                    /* firmware events seen during the attempt */
    uint32_t sta_flags; int32_t sta_fw; /* sta_info flags of the peer after completion */
    uint32_t held_s;                    /* seconds the completed link held (no drop event) */
    uint32_t sta_flags_end;             /* sta_info flags at the end of the hold */
    int32_t disassoc_fw, clear_fw;      /* BRCMF_C_DISASSOC / SET_WSEC_PMK clear status */
    uint32_t total_ms;
} bcm_sae_res;

/* outcome tracker fed from the firmware event stream (no addresses kept) */
typedef struct bcm_sae_track {
    uint32_t assoc_status, assoc_ms, sup_status, sup_ms, drop_event, events;
} bcm_sae_track;

#ifdef __cplusplus
extern "C" {
#endif
/* 0 when the request is well formed, else a BCM_SAE_REJ_* code */
uint32_t bcm_sae_req_check(const void *buf, size_t len);
/* struct brcmf_wsec_pmk_le for a passphrase: BCM_WSEC_PMK_LEN bytes, 0 on bad arguments.
 * key == NULL with len 0 builds the clear request (brcmf_set_pmk(ifp, NULL, 0)). */
size_t bcm_wsec_pmk_build(uint8_t *out, size_t cap, const uint8_t *key, size_t len, uint16_t flags);
void bcm_sae_track_init(bcm_sae_track *t);
/* one firmware event; returns 1 when the attempt has an outcome (done waiting) */
int bcm_sae_track_event(bcm_sae_track *t, uint32_t type, uint32_t status, uint32_t ms);
/* verdict from the tracker plus the sta_info read (sta_ok: read succeeded) */
uint32_t bcm_sae_verdict(const bcm_sae_track *t, uint32_t step, int sta_ok, uint32_t sta_flags);
#ifdef __cplusplus
}
#endif

#define BCM_SAE_STA_AUTHO       0x20u   /* BRCMF_STA_AUTHO (fwil_types.h), = bcm_join.h BCM_STA_AUTHO */

#endif
