/* SPDX-License-Identifier: MIT */
/*
 * W5 association primitives, OS-independent and host-tested.  Behaviour reference (ported,
 * not copied; ISC licence, Broadcom + Asahi Linux / Daniel Berlin for the versioned join):
 *   join_param.c  brcmf_get_struct_for_connect_v0/v1, brcmf_joinscan_set_common_v0v1_params,
 *                 brcmf_get_join_from_ext_join_v0/v1 (BRCMF_C_SET_SSID fallback);
 *   feature.c     join_ver / wlc_ver -> join version;
 *   fwil_types.h  brcmf_ssid_le, brcmf_join_scan_params_le, brcmf_assoc_params[_v1]_le,
 *                 brcmf_ext_join_params[_v1]_le, brcmf_join_params[_v1], brcmf_wsec_key_le;
 *   cfg80211.c    brcmf_is_linkup / brcmf_is_linkdown / brcmf_is_nonetwork (in that order),
 *                 brcmf_get_assoc_ies (assoc_info), send_key_to_dongle (pend_8021x drain),
 *                 brcmf_set_key_mgmt (RSN MFPR/MFPC).
 */
#ifndef BCM_JOIN_H
#define BCM_JOIN_H

#include "bcm_types.h"

#define BCM_SSID_MAX            32u
#define BCM_ASSOC0_BASE         12u   /* offsetof(brcmf_assoc_params_le, chanspec_list) */
#define BCM_ASSOC1_BASE         16u   /* offsetof(brcmf_assoc_params_v1_le, chanspec_list) */
#define BCM_EXTJOIN0_BASE       68u   /* ssid 36 + join scan 20 + assoc 12 */
#define BCM_EXTJOIN1_BASE       76u   /* version/pad 4 + ssid 36 + scan 20 + assoc v1 16 */
#define BCM_JOIN0_BASE          48u   /* ssid 36 + assoc 12 */
#define BCM_JOIN1_BASE          52u   /* ssid 36 + assoc v1 16 */
#define BCM_JOIN_ACTIVE_MS      320u  /* BRCMF_SCAN_JOIN_ACTIVE_DWELL_TIME_MS */
#define BCM_JOIN_PASSIVE_MS     400u
#define BCM_JOIN_PROBE_MS       20u

#define BCM_WSEC_KEY_LEN        164u  /* sizeof(struct brcmf_wsec_key_le) */
#define BCM_WSEC_KEY_MAX        32u   /* WLAN_MAX_KEY_LEN */
#define BCM_CRYPTO_ALGO_AES_CCM 4u
#define BCM_KEY_PRIMARY         (1u << 1)   /* BRCMF_PRIMARY_KEY */

/* firmware event codes (fweh.h) */
#define BCM_E_SET_SSID          0u
#define BCM_E_AUTH              3u
#define BCM_E_DEAUTH            5u
#define BCM_E_DEAUTH_IND        6u
#define BCM_E_ASSOC             7u
#define BCM_E_REASSOC           9u
#define BCM_E_DISASSOC_IND      12u
#define BCM_E_LINK              16u
#define BCM_EVENT_MSG_LINK      0x01u
/* 0.1.18.0: roam-related events (fweh.h), traced only */
#define BCM_E_ROAM              19u
#define BCM_E_PRUNE             23u
#define BCM_E_BCNLOST_MSG       31u
#define BCM_E_ROAM_PREP         32u
#define BCM_E_ROAM_START        37u
#define BCM_E_PSK_SUP           46u
/* brcmf_dongle_roam with roamoff 1 (OS-controlled roaming, cfg80211.c / cfg80211.h / defs.h) */
#define BCM_ROAMOFF_BCN_TIMEOUT 4u    /* BRCMF_DEFAULT_BCN_TIMEOUT_ROAM_OFF */
#define BCM_ROAM_TRIGGER_LEVEL  (-75) /* WL_ROAM_TRIGGER_LEVEL */
#define BCM_ROAM_DELTA          20    /* WL_ROAM_DELTA */
#define BCM_BAND_ALL            3u    /* BRCM_BAND_ALL */
#define BCM_C_SET_ROAM_TRIGGER  55u
#define BCM_C_SET_ROAM_DELTA    57u
#define BCM_E_STATUS_NO_NETWORKS 3u

/* ext join (the "join" iovar payload) for version 0 or 1: SSID, BSSID (NULL = broadcast),
 * one chanspec (0 = none: default dwell, chanspec_num 0).  Returns the length or 0. */
size_t bcm_extjoin_build(uint8_t *out, size_t cap, uint32_t ver, const uint8_t *ssid, size_t ssid_len,
                         const uint8_t bssid[6], uint16_t chanspec);
/* BRCMF_C_SET_SSID params {ssid, assoc} copied from an ext join of the same version.
 * Note: brcmfmac's v1 fallback copies only the v0 assoc size; this copies the v1 struct. */
size_t bcm_join_from_ext(uint8_t *out, size_t cap, uint32_t ver, const uint8_t *ext, size_t ext_len);
/* has_join_ver: the join_ver iovar answered (major = its join_ver_major); otherwise
 * has_wlc: wlc_ver answered with wlc major/minor.  Returns 0 / 1, or -1 for an unknown
 * join_ver major (refuse; never guess a layout). */
int bcm_join_version(int has_join_ver, uint32_t join_major, int has_wlc, uint32_t wlc_major, uint32_t wlc_minor);

/* struct brcmf_wsec_key_le.  key NULL / len 0 = delete.  ea NULL = zero (group / default
 * key).  Returns BCM_WSEC_KEY_LEN or 0.  The caller zeroes out after the ioctl. */
size_t bcm_wsec_key_build(uint8_t *out, size_t cap, uint32_t index, const uint8_t *key, size_t len,
                          uint32_t algo, uint32_t flags, const uint8_t ea[6], uint32_t rxiv_hi,
                          uint16_t rxiv_lo, uint32_t iv_initialized);
/* WDI receive sequence count (little-endian PN bytes, >= 6) -> rxiv {hi = PN[47:16], lo =
 * PN[15:0]}; anything shorter -> 0/0. */
void bcm_rsc_split(const uint8_t *rsc, size_t len, uint32_t *hi, uint16_t *lo);

/* RSN IE for WPA2-PSK, group CCMP, pairwise CCMP, capabilities 0 (no MFP).  22 bytes or 0. */
size_t bcm_rsn_ie_psk_ccmp(uint8_t *out, size_t cap);
/* 0.1.70.3 (P3 PMF): RSN capabilities bits */
#define BCM_RSN_CAP_MFPR 0x40u
#define BCM_RSN_CAP_MFPC 0x80u
/* the PSK/CCMP RSN IE with RSN capabilities rsn_caps; with MFPC also PMKID count 0 and the
 * group management cipher 00-0F-AC:6 (BIP-CMAC-128): 28 bytes; rsn_caps 0 = the 22-byte IE of
 * bcm_rsn_ie_psk_ccmp.  0 when cap is too small. */
size_t bcm_rsn_ie_psk_ccmp_mfp(uint8_t *out, size_t cap, uint32_t rsn_caps);
/* the AP's group management cipher: 1 = absent (the default BIP-CMAC-128) or BIP-CMAC-128,
 * 0 = another suite, -1 = malformed / truncated */
int bcm_rsn_gmgmt_ok(const uint8_t *ie, size_t len);
/* PMF plan for one BSS (WIFI-PMF-DESIGN.md): ap_class from bcm_rsn_mfp (2 required, 1 capable,
 * 0 none, -1 malformed), host = Windows' MFPEnabled.  Returns 0 (fw_mfp = the "mfp" iovar,
 * rsn_caps = our RSN capabilities) or the refusal 0x12 (the AP requires PMF, Windows did not
 * enable it). */
uint32_t bcm_mfp_plan(int ap_class, int host_enabled, uint32_t *fw_mfp, uint32_t *rsn_caps);
/* 0.1.70.3 (review): the AP's AKM suites from its RSN IE: bit n = 00-0F-AC:n (n < 31), bit 31 =
 * any other OUI or n >= 31; 0 = no RSN IE or malformed (unknown).  bcm_akm_plan: 0 when a suite
 * we can do (PSK, 2) is offered or the list is unknown, else the refusal 0x15 (e.g. a
 * PSK-SHA256-only network: no firmware attempt). */
uint32_t bcm_rsn_akm_mask(const uint8_t *ie, size_t len);
uint32_t bcm_akm_plan(uint32_t akm_mask);
/* MFP of an RSN IE (element id 0x30 included): 0 none, 1 capable (MFPC), 2 required (MFPR),
 * -1 malformed / truncated before the capabilities. */
int bcm_rsn_mfp(const uint8_t *ie, size_t len);

enum { BCM_LINK_OTHER = 0, BCM_LINK_UP = 1, BCM_LINK_DOWN = 2, BCM_LINK_NONET = 3 };
/* brcmfmac order: linkup (SET_SSID status 0), linkdown (DEAUTH, DEAUTH_IND, DISASSOC_IND,
 * LINK without the LINK flag), nonetwork (LINK + NO_NETWORKS, SET_SSID status != 0). */
uint32_t bcm_link_class(uint32_t event, uint32_t status, uint32_t flags);

/* assoc_info {le32 req_len, le32 resp_len}: 0 with both <= max, else -1. */
int bcm_assoc_info_parse(const uint8_t *buf, size_t len, uint32_t max, uint32_t *req_len, uint32_t *resp_len);

/* EAPOL TX drain (brcmfmac pend_8021x_cnt): posts of EtherType 0x888E and their completions. */
typedef struct bcm_eapol_pend {
    uint32_t pending, posted, done, underflow;
    uint32_t resets;                 /* 0.1.24.0: clears that dropped a non-zero pending count */
} bcm_eapol_pend;
void bcm_eapol_init(bcm_eapol_pend *p);
/* 0.1.24.0: pending = 0 (drain timeout, flow delete), as brcmfmac core.c / flowring delete.
 * The caller clears its per-slot EAPOL marks so a late TX_STATUS is a no-op. */
void bcm_eapol_reset(bcm_eapol_pend *p);
/* returns 1 when the post was EAPOL (the caller tags the packet so its TX status calls done) */
int bcm_eapol_on_post(bcm_eapol_pend *p, uint16_t ethertype);
void bcm_eapol_on_done(bcm_eapol_pend *p, int was_eapol);

/* Beacon / probe response as reported to Windows, in the WlanBeaconHeader form (0 body,
 * 1 with the 24-byte MAC header, 2 IEs only): capability (fixed field at body offset 10)
 * and the IE span after the 12 fixed bytes.  0, or -1 when too short / unknown form.
 * Form 2 carries no fixed fields: returns 1 with the whole blob as IEs and a derived
 * capability ESS (bit 0) | Privacy (bit 4) when an RSN IE is present -- a labelled
 * reconstruction for the association-request body, not a firmware value. */
int bcm_beacon_fixed(const uint8_t *frame, size_t len, int form, uint16_t *capability,
                     const uint8_t **ies, size_t *ies_len);
/* First IE with this id (whole element incl. header) or NULL; malformed tail stops the walk. */
const uint8_t *bcm_ie_find(const uint8_t *ies, size_t len, uint8_t id);
/* Highest PHY the association response IEs show: 10 HE (ext 35), 8 VHT (191), 7 HT (45),
 * else 4 OFDM for 5 GHz / 6 ERP for 2.4 GHz (WDI_PHY_TYPE values). */
uint32_t bcm_phy_from_ies(const uint8_t *ies, size_t len, int band_5g);
/* WDI frame bodies (no MAC header; Learn "does not include the 802.11 MAC header"):
 * request = capability, listen interval, IEs; response = capability, status 0, AID, IEs.
 * Fixed fields the firmware does not report are documented by the caller.  Returns the
 * length or 0. */
/* The PHY reported to Windows never exceeds what the capabilities advertise
 * (AppleBcmWlan: 2.4 GHz up to HT 7, 5/6 GHz up to VHT 8; no HE claimed). */
uint32_t bcm_phy_clamp(uint32_t phy, int band_5g);
size_t bcm_assoc_req_body(uint8_t *out, size_t cap, uint16_t capability, uint16_t listen,
                          const uint8_t *ies, size_t ies_len);
size_t bcm_assoc_resp_body(uint8_t *out, size_t cap, uint16_t capability, uint16_t aid,
                           const uint8_t *ies, size_t ies_len);

/* WDI cipher key -> wsec_key plan.  ccmp: the key is CCMP; key_type 1 pairwise / 2 group
 * (WDI_CIPHER_KEY_TYPE); has_peer: PeerMacAddress present; key_id: CipherKeyID (group).
 * Flags as brcmf_cfg80211_add_key (0.1.22.0): `if (!ext_key) key->flags = BRCMF_PRIMARY_KEY`.
 * Pairwise: index 0, flags 0, needs the peer (ext key).  Group: index = key_id (1..3), flags
 * PRIMARY_KEY, no peer.  Key length must be 16.  0 = plan filled, -1 = refuse. */
/* 0.1.70.3: algo_ok = the key's cipher fits its type (CCMP for 1 pairwise / 2 group, BIP for
 * 3 IGTK); IGTK: key id 4 or 5 -> index = id, PRIMARY (brcmf_cfg80211_add_key non-pairwise path,
 * algo AES_CCM for AES-CMAC); 4 BIGTK is refused */
int bcm_key_plan(int algo_ok, uint32_t key_type, int has_peer, uint32_t key_id, size_t key_len,
                 uint32_t *index, uint32_t *flags);

/* RX gate (0.1.12.0): associated -> deliver; between link-up and the association result
 * (early_open) hold up to hold_max frames; otherwise drop.  Held frames are indicated only
 * once bcm_rx_may_indicate (Associated) is true. */
enum { BCM_RX_DROP = 0, BCM_RX_HOLD = 1, BCM_RX_DELIVER = 2 };
uint32_t bcm_rx_gate(int associated, int early_open, uint32_t pending, uint32_t hold_max);
int bcm_rx_may_indicate(int associated);

/* 0.1.17.0 (EXP2545).  EAPOL-Key class of a frame that starts at the 802.1X header
 * (version, type 3 = Key, length, descriptor, key information).  Key-information bits
 * (IEEE 802.11-2020 12.7.2): Pairwise 0x0008, Ack 0x0080, MIC 0x0100, Secure 0x0200.
 * Pairwise: Ack without MIC = M1, Ack with MIC = M3, MIC without Ack = M4 when Secure is set
 * or the key data is empty (16-byte MIC layout, length at offset 97), otherwise M2.
 * Group: Ack = G1, else G2.  Classification only: no byte of the frame is kept. */
enum { BCM_EK_NONE = 0, BCM_EK_M1 = 1, BCM_EK_M2 = 2, BCM_EK_M3 = 3, BCM_EK_M4 = 4,
       BCM_EK_G1 = 5, BCM_EK_G2 = 6, BCM_EK_OTHER = 7 };
uint32_t bcm_eapol_key_class(const uint8_t *p, size_t len);

/* M4 hold: the pairwise key must not reach the firmware between message 3 and the post of
 * message 4 (the firmware encrypts every unicast frame once the pairwise key is set, and
 * the msgbuf TX post has no per-frame exemption in brcmfmac).  M1/M3 re-arm, M4 posts
 * release; a group class (G1) ends the pairwise phase. */
typedef struct bcm_hs {
    uint32_t last_rx, m4_posted;
} bcm_hs;
void bcm_hs_init(bcm_hs *h);
void bcm_hs_on_rx(bcm_hs *h, uint32_t cls);
void bcm_hs_on_tx(bcm_hs *h, uint32_t cls);
int bcm_hs_hold_pairwise(const bcm_hs *h);

/* Ordered handshake trace: the first BCM_KTRACE_MAX events after a connect (counts, classes,
 * codes and milliseconds only). */
enum { BCM_KT_LINK_UP = 1, BCM_KT_RX_EAPOL = 2, BCM_KT_TX_EAPOL = 3, BCM_KT_TX_EXEMPT = 4,
       BCM_KT_TX_STATUS = 5, BCM_KT_KEY = 6, BCM_KT_HOLD = 7, BCM_KT_DATA_TX = 8,
       BCM_KT_DATA_RX = 9, BCM_KT_LINK_DOWN = 10, BCM_KT_ASSOC_RESULT = 11,
       BCM_KT_FW_EVENT = 12, BCM_KT_CHANSPEC = 13 };
/* BCM_KT_KEY cls */
enum { BCM_KT_KEY_PAIRWISE = 1, BCM_KT_KEY_GROUP = 2, BCM_KT_KEY_DELETE = 3 };
#define BCM_KTRACE_MAX 64u
typedef struct bcm_ktrace_ent {
    uint8_t kind, cls;
    uint16_t aux;
    uint32_t ms;
} bcm_ktrace_ent;
typedef struct bcm_ktrace {
    uint32_t n, dropped;
    bcm_ktrace_ent e[BCM_KTRACE_MAX];
} bcm_ktrace;
void bcm_ktrace_init(bcm_ktrace *t);
void bcm_ktrace_add(bcm_ktrace *t, uint32_t kind, uint32_t cls, uint16_t aux, uint32_t ms);
/* kind of a built brcmf_wsec_key_le: BCM_KT_KEY_DELETE (len 0), _PAIRWISE (ea set), _GROUP;
 * 0 when too short */
uint32_t bcm_wsec_key_kind(const uint8_t *k, size_t len);
/* 0.1.18.0: BCM_KT_FW_EVENT aux = reason (8 bits) | status (7 bits) << 8 | 0x8000 when the
 * event's address is a BSS other than the joined one */
uint16_t bcm_fw_event_aux(uint32_t status, uint32_t reason, int bss_differs);
/* 1 when addr is non-zero and differs from joined; NULL / all-zero addr = 0 */
int bcm_bss_differs(const uint8_t *addr, const uint8_t joined[6]);
/* REASSOC, ROAM, ROAM_PREP, ROAM_START */
int bcm_event_is_roam(uint32_t ev);
/* 0.1.19.0: the BSS Transition bit (IEEE 802.11 Extended Capabilities, element 127, bit 19 =
 * capability octet 2 bit 3) of an IE list: 0 no element, 1 clear (or field too short), 2 set */
int bcm_extcap_btm(const uint8_t *ies, size_t len);

/* 0.1.20.0 (EXP2551): order in which to try the host's BSS entries.  Learn (OID_WDI_TASK_CONNECT):
 * "The host sorts the networks by RSSI, but the IHV component can use its own order"; only host
 * entries are used.  The order is brcmfmac's default join preference
 * (brcmf_c_set_joinpref_default: RSSI_DELTA +8 dB for 5 GHz, then RSSI), stable for ties.
 * band: BCM_JB_*.  Writes n indexes into order; returns n, or 0 when cap < n or n > 255. */
enum { BCM_JB_2G = 2, BCM_JB_5G = 5, BCM_JB_6G = 6 };
#define BCM_JOINPREF_5G_BOOST 8   /* BRCMF_JOIN_PREF_RSSI_BOOST, band WLC_BAND_5G */
size_t bcm_join_order(const int32_t *rssi, const uint32_t *band, size_t n, uint8_t *order, size_t cap);

/* 0.1.21.0 (EXP2553/2554): the key slots to clear at teardown.  peer_present 0 (every
 * current caller: after DISASSOC or a link-down event) = only the default/group slots 1..3;
 * the firmware drops the peer's pairwise key with the association and refuses a delete by
 * peer address (seen at every teardown); brcmf_link_down deletes no key at all.
 * BCM_KEY_SLOT_PEER = the pairwise (peer) key.  Returns the count, 0 when cap is short. */
#define BCM_KEY_SLOT_PEER 0x100u
size_t bcm_teardown_key_slots(int peer_present, uint32_t *slots, size_t cap);

/* 0.1.23.0: the RX hold of a connect attempt opens at its first successful association event
 * -- ASSOC / REASSOC status 0, LINK with the LINK flag, or SET_SSID status 0 (the old point).
 * The AP sends EAPOL 1 right after its association response, before the firmware's SET_SSID
 * (EXP2551: M1 at 94 ms, SET_SSID at 142 ms).  AUTH alone does not open it. */
int bcm_rx_hold_opens(uint32_t event, uint32_t status, uint32_t flags);

/* 0.1.33.0: brcmf_c_set_joinpref_default (common.c 81-101): two brcmf_join_pref_params
 * {type, len, rssi_gain, band} = {RSSI_DELTA 4, 2, BRCMF_JOIN_PREF_RSSI_BOOST 8,
 * WLC_BAND_5G 1}, {RSSI 1, 2, 0, 0}.  Returns 8, or 0 when cap is short. */
size_t bcm_join_pref_default(uint8_t *out, size_t cap);
/* 0.1.33.0 run-time variants: key 1 = apply (remembered), key 0 after an applied 1 =
 * restore the earlier setting once, else none */
enum { BCM_VAR_NONE = 0, BCM_VAR_APPLY = 1, BCM_VAR_RESTORE = 2 };
int bcm_var_step(uint32_t key, uint32_t *written);
/* 0.1.33.0: a firmware-initiated move while associated: 1 = a completed move (ROAM or
 * REASSOC with status 0), 2 = an attempt (ROAM_PREP / ROAM_START), 0 = other */
int bcm_fw_move_class(uint32_t ev, uint32_t status);

/* The key counter of one SET_ADD / SET_DELETE_CIPHER_KEYS element: a delete counts as a
 * delete whatever its result; an add counts as an add or an add failure. */
enum { BCM_KEYOUT_DEL = 0, BCM_KEYOUT_ADD = 1, BCM_KEYOUT_ADD_FAIL = 2 };
int bcm_key_outcome(int is_delete, int ok);

/* 0.1.60.0: port authorization with a host supplicant.  brcmfmac (cfg80211.c,
 * brcmf_cfg80211_change_station) sends SET_SCB_AUTHORIZE with the peer address when the
 * supplicant marks the port authorized (wpa_supplicant: WPA_COMPLETED) and
 * SET_SCB_DEAUTHORIZE when it is cleared; the macOS dext never does (its supplicant runs in
 * the firmware, sup_wpa 1).  WDI gives the miniport no "port authorized" signal, only the
 * keys (OID_WDI_SET_ADD_CIPHER_KEYS): authorize once both keys of the association are in. */
#define BCM_C_SET_SCB_AUTHORIZE    121u   /* brcmfmac fwil.h */
#define BCM_C_SET_SCB_DEAUTHORIZE  122u
/* sta_info flags (brcmfmac fwil_types.h BRCMF_STA_*) */
#define BCM_STA_WME    0x00000002u
#define BCM_STA_AUTHE  0x00000008u
#define BCM_STA_ASSOC  0x00000010u
#define BCM_STA_AUTHO  0x00000020u
/* key = ScbAuthorize (1 = on); pairwise/group = installed for this association; sent = done */
int bcm_scb_auth_due(uint32_t key, uint32_t pairwise, uint32_t group, uint32_t sent);
int bcm_scb_deauth_due(uint32_t sent);
/* sta_info answer: ver (u16 @0), len (u16 @2), cap (u16 @4), padding, flags (u32 @8; struct
 * brcmf_sta_info_le is not packed).  Returns 1 with the fields when len >= 12, else 0. */
int bcm_sta_info_flags(const uint8_t *b, uint32_t n, uint32_t *flags, uint32_t *ver, uint32_t *len);

/* 0.1.63.0: production port authorization per association (EXP2700/EXP2701).  Events from
 * the miniport; actions back.  A secured association authorizes once both keys are in, an
 * open one at the association (brcmfmac: wpa_supplicant reaches COMPLETED at once).  One
 * retry; a second failure asks for the fallback (the scan-end ring re-create).  A rekey or a
 * result outside a pending send changes nothing; the deauthorize goes out at the
 * disassociation only after an accepted authorize.  The caller reports AUTH_OK only when the
 * ioctl succeeded and the peer's sta_info does not deny AUTHO. */
/* 0.1.64.0: AUTHO_LOST = the peer's sta_info shows AUTHO clear after an accepted authorize
 * (checked after every key install and every associated scan): one re-authorize; a failed
 * repair or a second loss asks for the fallback once; nothing more for the association. */
enum { BCM_SCBE_ASSOC_OPEN = 1u, BCM_SCBE_ASSOC_SECURE = 2u, BCM_SCBE_KEY_PTK = 3u, BCM_SCBE_KEY_GTK = 4u,
       BCM_SCBE_AUTH_OK = 5u, BCM_SCBE_AUTH_FAIL = 6u, BCM_SCBE_DISASSOC = 7u, BCM_SCBE_AUTHO_LOST = 8u };
enum { BCM_SCBA_SEND_AUTH = 1u, BCM_SCBA_SEND_DEAUTH = 2u, BCM_SCBA_FALLBACK = 4u };
typedef struct bcm_scb {
    uint32_t enabled, inassoc, secure, ptk, gtk, sends, pending, authorized, fallback, repairs, repairing;
    uint32_t clear_run;                  /* 0.1.66.0: clear AUTHO readings in a row */
} bcm_scb;
/* 0.1.66.0 (review W3): repairs per association, and the clear readings in a row that make a
 * loss (a single transient clear never uses a repair) */
#define BCM_SCB_MAX_REPAIRS     3u
#define BCM_SCB_AUTHO_DEBOUNCE  2u
void bcm_scb_init(bcm_scb *m, uint32_t enabled);
uint32_t bcm_scb_event(bcm_scb *m, uint32_t ev);
/* 0.1.66.0: one AUTHO observation (readable = sta_info answered, set = AUTHO bit) after an
 * accepted authorize: a set reading clears the run, an unreadable one changes nothing,
 * BCM_SCB_AUTHO_DEBOUNCE clear readings in a row raise AUTHO_LOST (its actions returned) */
uint32_t bcm_scb_autho(bcm_scb *m, uint32_t readable, uint32_t set);

/* 0.1.64.0: the connection classes the miniport accepts.  ADD A NEW AKM OR CIPHER ONLY HERE
 * (with its row in test_conn_class): anything not listed is BCM_CONN_REFUSED at the connect
 * and is never authorized early.  OPEN needs no RSN element of any kind (no PSK, no CCMP);
 * every RSN class is authorized only after its keys (bcm_scb_assoc_event). */
enum { BCM_CONN_REFUSED = 0u, BCM_CONN_OPEN = 1u, BCM_CONN_PSK = 2u };
/* 0.1.70.2: what Windows asked for in TASK_CONNECT.  Auth: bit = the WDI_AUTH_ALGO value
 * (0..30), bit 31 = any value >= 31 (the IHV range).  Cipher (16 bits): bit = the
 * WDI_CIPHER_ALGO value (0..14), bit 15 = any value >= 15 (USE_GROUP 0x100, WEP 0x101, IHV).
 * Receipt WlanConnCipherMask = unicast | multicast << 16. */
uint32_t bcm_auth_mask(const uint32_t *v, uint32_t n);
uint32_t bcm_cipher_mask16(const uint32_t *v, uint32_t n);
uint32_t bcm_conn_class(uint32_t psk, uint32_t open, uint32_t uc_ccmp, uint32_t uc_none, uint32_t mc_ccmp,
                        uint32_t mc_none);
/* the association event for a class: ASSOC_OPEN only for BCM_CONN_OPEN, otherwise SECURE */
uint32_t bcm_scb_assoc_event(uint32_t conn_class);
/* 0.1.64.0 (review S1): a firmware roam would change the peer without the machine (new peer
 * unauthorized, stale BSSID): the roam engine runs only while authorization is off */
uint32_t bcm_roam_engine_allowed(uint32_t scb_enabled, uint32_t want);
/* 0.1.65.0: distinct BSSIDs among n packed 6-byte addresses (the connect list), counts only */
uint32_t bcm_bss_distinct(const uint8_t *macs, uint32_t n);

/* Night queue (1), link quality.  brcmf_sta_info_le (fwil_types.h 828-) in its natural
 * layout: ver 0, len 2, flags 8, then for ver >= 3 tx_pkts 52, tx_failures 56, rx_ucast 60,
 * rx_mcast 64, tx_rate 68, rx_rate 72 (kbps: brcmfmac divides by 100 for 100 kbit/s
 * units), decrypt ok 76 / fail 80; ver >= 4 tx_tot 84, rx_tot 88, tx_mcast 92, rssi[4] 144.
 * A field is used only when ver allows it and len covers it.  rssi = mean of the non-zero
 * chains (brcmf_cfg80211_get_station). */
typedef struct bcm_sta_info {
    uint32_t ver, assoc, stats, has_rssi;
    uint32_t tx_pkts, tx_failures, rx_ucast, rx_mcast, tx_kbps, rx_kbps, decrypt_ok, decrypt_fail;
    uint32_t tx_tot, rx_tot, tx_mcast;
    int32_t rssi;
} bcm_sta_info;
int bcm_sta_info_parse(const uint8_t *b, size_t len, bcm_sta_info *o);
/* NDIS_STATUS_WDI_INDICATION_LINK_STATE_CHANGE (Learn): on a link speed change or a link
 * quality change of more than a threshold (5; 1 only for the low-latency hint, not
 * offered).  Speed hysteresis (ours): a change of >= 10 %; 0 = unknown, ignored.  Returns
 * 1 when an indication is due (and records the values), else 0. */
typedef struct bcm_linkq {
    uint32_t primed, q, tx, rx, indicated;
} bcm_linkq;
void bcm_linkq_reset(bcm_linkq *l);
int bcm_linkq_update(bcm_linkq *l, uint32_t q, uint32_t tx_kbps, uint32_t rx_kbps);

/* W6 R1 (W6_IMPLEMENTATION_PLAN.md): O2 acts on a firmware move to another BSS at most
 * BCM_O2_MAX times per BCM_O2_WINDOW_MS (a loop bound if Windows rejoins the BSS the
 * firmware leaves again).  1 = act now (recorded), 0 = suppressed (counted). */
#define BCM_O2_MAX       3u
#define BCM_O2_WINDOW_MS 300000u
typedef struct bcm_o2 {
    uint32_t at[BCM_O2_MAX], next, allowed, suppressed;
} bcm_o2;
int bcm_o2_allow(bcm_o2 *o, uint32_t now_ms);

#endif
