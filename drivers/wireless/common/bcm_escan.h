/* SPDX-License-Identifier: MIT */
/*
 * Broadcom passive escan request, firmware event header and escan result parsing,
 * OS-independent and host-tested.  Behaviour reference (ported, not copied): brcmfmac
 * scan_param.c (escan params v1..v4 for a request with no channels and no SSIDs:
 * passive, all channels), cfg80211.c brcmf_run_escan / brcmf_cfg80211_escan_handler
 * (result checks), fweh.h (struct brcmf_event: ethhdr + brcm_ethhdr + brcmf_event_msg_be),
 * fwil_types.h, brcmu_d11.h, ISC licence, Broadcom + Asahi Linux (Daniel Berlin for the
 * versioned scan parameters).
 */
#ifndef BCM_ESCAN_H
#define BCM_ESCAN_H

#include "bcm_types.h"

#define BCM_ESCAN_ACTION_START    1u      /* WL_ESCAN_ACTION_START */
#define BCM_ESCAN_SYNC_ID         0x1234u /* brcmf_run_escan */
#define BCM_SCANTYPE_PASSIVE      1u
#define BCM_SCANTYPE_ACTIVE       0u
#define BCM_SCAN_NSSID_SHIFT      16u     /* BRCMF_SCAN_PARAMS_NSSID_SHIFT */
#define BCM_SSID_LE_LEN           36u     /* struct brcmf_ssid_le {le32 len; u8 SSID[32]} */
#define BCM_BSSTYPE_ANY           2u
#define BCM_E_IF                  54u
#define BCM_E_ESCAN_RESULT        69u
#define BCM_E_STATUS_SUCCESS      0u
#define BCM_E_STATUS_ABORT        4u
#define BCM_E_STATUS_PARTIAL      8u
#define BCM_WCC_EVENT_MASK_LEN    27u     /* DIV_ROUND_UP(BRCMF_WCC_E_LAST 213, 8) */
#define BCM_EVENTMSGS_VER         1u
#define BCM_EVENTMSGS_SET_MASK    3u
#define BCM_FW_UNSUPPORTED        (-23)   /* -BRCMF_FW_UNSUPPORTED */
#define BCM_C_SET_INFRA           20u

#define BCM_EVENT_HDR_LEN         72u     /* 14 + 10 + 48 */
#define BCM_ESCAN_RESULT_FIXED    12u     /* WL_ESCAN_RESULTS_FIXED_SIZE */
#define BCM_BSS_INFO_LEN          132u    /* sizeof(struct brcmf_bss_info_le) */

enum { BCM_BAND_2G = 0, BCM_BAND_5G = 1, BCM_BAND_6G = 2, BCM_BAND_OTHER = 3 };

/* escan iovar payload (without "escan\0"): {le32 version, le16 action, le16 sync_id}
 * + scan params of scan_ver 1..4, passive, all channels, no SSID.  Returns the length
 * (brcmf_run_escan params_size) or 0 for an unknown version / no room. */
size_t bcm_escan_build(uint8_t *out, size_t cap, uint32_t scan_ver);
/* the same with an explicit sync_id (W2 rev 4: one unique id per scan) */
size_t bcm_escan_build_id(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id);

/* W3 (country applied only): the active form, as brcmfmac builds it for a cfg80211
 * request with no channels and one wildcard SSID: scan_type ACTIVE, channel_num =
 * 1 << NSSID_SHIFT, one zero-length brcmf_ssid_le after the (empty) channel list,
 * length = offsetof(channel_list) + 36.  Per-channel passive (DFS / CLM-passive) is
 * left to the firmware: brcmfmac has a single scan_type per request.  Returns the
 * length or 0. */
size_t bcm_escan_build_active_id(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id);

/* 0.1.28.0: the same request with an explicit chanspec list, as cfg80211 always passes
 * one to brcmfmac (brcmf_scan_param_get_prepped_struct_v1..v4): n chanspecs at
 * channel_list, then (active) one zero-length SSID at roundup(offsetof + 2n, 4);
 * channel_num = nssid << 16 | n; v2+ length = offsetof + roundup(2n, 4) + 36 * nssid.
 * n = 0 gives exactly bcm_escan_build_id / bcm_escan_build_active_id.  Returns the
 * length or 0 (unknown version, no room, n > 0xffff). */
size_t bcm_escan_build_list(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id, int active,
                            const uint16_t *cs, size_t n);
/* 0.1.70.4 (P2 hidden SSID): as bcm_escan_build_list, plus up to BCM_SCAN_SSID_MAX directed SSIDs
 * after the broadcast entry when active (brcmf_escan_prep: n_ssids in the high half of
 * channel_num, brcmf_ssid_le {le32 len; u8 SSID[32]} entries).  nssid 0 or passive = the
 * bcm_escan_build_list bytes.  0 on a bad argument (len > 32, nssid > 4) or a short cap. */
#define BCM_SCAN_SSID_MAX 4u
size_t bcm_escan_build_list_ssids(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id, int active,
                                  const uint16_t *cs, size_t n, const uint8_t (*ssid)[32],
                                  const uint8_t *ssid_len, size_t nssid);

/* event_msgs_ext SET payload {u8 ver, u8 cmd, u8 len, u8 maxgetsize} + mask with the
 * given event bits; or the plain event_msgs mask when ext == 0.  Returns the length. */
size_t bcm_event_mask_build(uint8_t *out, size_t cap, int ext, const uint32_t *events, size_t n);
/* 0.1.41.0 (WIFI-T2-NEWER-DIALECT (e)): the macOS event set, every addEventBit site of
 * AppleBCMWLANCore::configureDefaultEvents (56 events, feature-flag-gated ones included), and
 * the macOS event_msgs_ext SET form (writeEventBitField): {ver 1, cmd 3, len 33, 0} and a
 * 64-byte mask body (events < 224).  Returns 68, or 0 on a bad argument / event. */
#define BCM_EVENT_MASK_MAC_N     56u
#define BCM_EVENT_MASK_MAC_LEN   33u
#define BCM_EVENT_MASK_MAC_BODY  64u
extern const uint32_t bcm_event_mask_mac[BCM_EVENT_MASK_MAC_N];
size_t bcm_event_mask_build_mac(uint8_t *out, size_t cap, const uint32_t *events, size_t n);

/* 0.1.45.0: the last BCM_EVLOG_N firmware event codes with a timestamp (ms), any time (scan
 * or not); codes and times only, never a payload.  snapshot: oldest first, returns count. */
#define BCM_EVLOG_N 32u
typedef struct bcm_evlog {
    uint32_t total, next;
    uint32_t e[BCM_EVLOG_N][2];
} bcm_evlog;
void bcm_evlog_push(bcm_evlog *l, uint32_t type, uint32_t ms);
uint32_t bcm_evlog_snapshot(const bcm_evlog *l, uint32_t out[BCM_EVLOG_N][2]);

/* 0.1.44.0 (WIFI-T2-ESCAN-PARAMS): what macOS puts into the escan request for an ordinary
 * scan (IO80211ScanRequest::getScanRequestForDriver + AppleBCMWLANScanAdapter::fillScanParams):
 * active_time 20 ms while associated / 40 otherwise, passive_time 110, home_time 45 (we send
 * -1 = firmware defaults, i.e. 40 active while associated); and scan flag LOW_PRIO 0x02 for a
 * request marked low priority.  bcm_escan_patch rewrites those fields of a request built by
 * bcm_escan_build_*: a time of 0 leaves the field; type_or is ORed into scan_type.
 * Returns 0, or -1 on a bad version / short buffer. */
#define BCM_ESCAN_MAC_ACTIVE_ASSOC  20u
#define BCM_ESCAN_MAC_ACTIVE        40u
#define BCM_ESCAN_MAC_PASSIVE       110u
#define BCM_ESCAN_MAC_HOME          45u
#define BCM_SCANFLAG_LOW_PRIO       0x02u
int bcm_escan_patch(uint8_t *req, size_t len, uint32_t scan_ver, uint32_t active_ms,
                    uint32_t passive_ms, uint32_t home_ms, uint32_t type_or);
/* offset of the fixed part's end (header 8 + params up to the channel list) for the receipt */
size_t bcm_escan_fixed_len(uint32_t scan_ver);

/* 0.1.42.0 (WIFI-T2-OFFCHANNEL-HOST): firmware scan timing / power iovars read (GET only) at
 * radio up.  Record per name: {value, status}; status 0 = value valid; a firmware error is
 * its negative status as u32 (e.g. -23 unsupported = 0xffffffe9) with value 0xffffffff;
 * BCM_SCANVAR_ST_BUS = the ioctl did not complete; BCM_SCANVAR_ST_SHORT = reply < 4 bytes. */
#define BCM_SCANVAR_N         8u
#define BCM_SCANVAR_ST_BUS    0xc0000000u
#define BCM_SCANVAR_ST_SHORT  0xc0000001u
extern const char *const bcm_scanvar_names[BCM_SCANVAR_N];
void bcm_scanvar_record(uint32_t out[2], int bus_ok, int32_t fw, int len_ok, uint32_t value);
/* ScanHomeAwayMs key: 0 = off; 1..BCM_SCAN_HOME_AWAY_MAX ms = SET before each associated
 * escan; larger values are refused (0) */
#define BCM_SCAN_HOME_AWAY_MAX 1000u
uint32_t bcm_scan_home_away_key(uint32_t raw);

typedef struct bcm_event {
    uint16_t ethertype;         /* recorded, not required (ETH_P_LINK_CTL not in the tree) */
    uint32_t event_type, status, reason, datalen;
    uint32_t flags;             /* brcmf_event_msg.flags (BRCMF_EVENT_MSG_LINK 0x01), W5 */
    const uint8_t *data;        /* datalen bytes after the 72-byte header */
    const uint8_t *addr;        /* brcmf_event_msg.addr (6 bytes at 48): compared, never kept */
} bcm_event;
/* 0 when buf holds a Broadcom event (OUI 00:10:18, usr_subtype 1) with data inside len.
 * Otherwise the negative rule that rejected it (one counter per rule in the bus). */
#define BCM_EVPARSE_SHORT  (-1)     /* NULL or len < 72-byte header */
#define BCM_EVPARSE_OUI    (-2)     /* not OUI 00:10:18 / usr_subtype 1 */
#define BCM_EVPARSE_DATALEN (-3)    /* datalen beyond len */
int bcm_event_parse(const uint8_t *buf, size_t len, bcm_event *ev);

typedef struct bcm_bss {
    uint8_t bssid[6];
    uint8_t ssid_len;
    uint8_t ssid[32];
    uint16_t chanspec;
    uint8_t channel;            /* ctl_ch, else chanspec channel */
    uint8_t band;               /* BCM_BAND_* from the D11AC chanspec band bits */
    int16_t rssi;
    uint16_t beacon_period;     /* TU */
    uint16_t capability;        /* 802.11 capability information */
    uint32_t ie_off, ie_len;    /* IE range inside the bss_info record */
    uint8_t ie_valid;           /* 0: range outside the record, ie_off/ie_len zeroed */
} bcm_bss;
/* One partial escan result as brcmf_cfg80211_escan_handler accepts it: buflen inside
 * datalen and >= the fixed result, bss_count == 1, bss length == buflen - 12. */
int bcm_escan_result_parse(const uint8_t *data, size_t datalen, bcm_bss *out);
#define BCM_RESPARSE_SHORT   (-1)   /* NULL or datalen < fixed result + bss_info */
#define BCM_RESPARSE_BUFLEN  (-2)   /* buflen beyond datalen or below fixed + bss_info */
#define BCM_RESPARSE_COUNT   (-3)   /* bss_count != 1 */
#define BCM_RESPARSE_BILEN   (-4)   /* bss_info length != buflen - 12 */

/* Non-identifying shape of an escan result for diagnostics (no BSSID/SSID): the header
 * words where present, else 0.  have = number of fields read (0..3). */
typedef struct bcm_escan_shape {
    uint32_t buflen, bss_count, bilen;
    unsigned have;
} bcm_escan_shape;
void bcm_escan_result_shape(const uint8_t *data, size_t datalen, bcm_escan_shape *sh);

/* W2: the WDI_TLV_BEACON_FRAME blob from one parsed escan result.  The WDI docs only say
 * "specifies the beacon frame", so the form is a Parameters switch (WlanBeaconHeader):
 *   BCM_BEACON_FULL 1: 24-byte management header (FC beacon, DA broadcast, SA = BSSID = the
 *                      BSS, seq 0) + timestamp 0 + beacon interval + capability + IEs;
 *   BCM_BEACON_BODY 0: the same without the header;
 *   BCM_BEACON_IES  2: the firmware's IEs only (bss_info ie_offset/ie_length span).
 * Returns the length, 0 if it does not fit, the IE range was invalid or form is unknown. */
#define BCM_BEACON_BODY 0
#define BCM_BEACON_FULL 1
#define BCM_BEACON_IES  2
size_t bcm_bss_beacon_frame(const uint8_t *data, size_t datalen, const bcm_bss *bss, uint8_t *out,
                            size_t cap, int form);

/* Scan abort payload for BRCMF_C_SCAN (cmd 50), as brcmf_notify_escan_complete's
 * fw_abort: the scan params of version scan_ver built for no request (defaults,
 * channel_num 1, channel_list[0] = 0xffff).  length = offsetof(channel_list) + 2 for every
 * version (v1 too, EXP2523); v2..v4 also set .length.  Returns the length or 0. */
#define BCM_C_SCAN 50u
size_t bcm_scan_abort_build(uint8_t *out, size_t cap, uint32_t scan_ver);

/* Link quality 0..100 from RSSI (dBm): 2 x (RSSI + 100), clamped. */
uint32_t bcm_rssi_to_quality(int32_t rssi);

/* W2 rev 4 (EXP2524): escan ownership by sync_id.
 * brcmfmac sends a constant 0x1234 and never compares it; it guards a running scan
 * against an aborted scan's late events by dropping ESCAN_RESULT status ABORT and by
 * rejecting events while no scan is armed (brcmf_cfg80211_escan_handler).  Here every
 * scan gets its own id (0x8000 | seq), and an event carrying the id of an earlier scan
 * (one of the last BCM_SCAN_RECENT) is dropped instead of ending or feeding the current
 * one.  An event without an id (data shorter than the escan_result header) or with an
 * id never issued is accepted and counted: the rule can only drop provably stale events.
 * Events while idle are counted, never acted on (as brcmfmac's "scan not ready"). */
#define BCM_SCAN_RECENT 4u
#define BCM_ESCAN_SYNC_OFF 8u   /* brcmf_escan_result_le.sync_id */
typedef struct bcm_scan_sm {
    uint16_t seq, cur;                  /* cur = id of the armed scan, 0 when idle */
    uint16_t recent[BCM_SCAN_RECENT];   /* ids of earlier scans */
    uint32_t ri;
    uint32_t stale, unknown, noid, abort_ends, host_aborts;
    /* abort -> next scan timing (rev 6): set by bcm_scan_sm_note_abort, consumed by the next
     * bcm_scan_sm_take_abort; counters prove both sides ran */
    uint64_t abort_ts;
    uint32_t abort_pending, abort_notes, abort_taken;
    uint32_t idle_final, idle_partial, idle_last_status;
    uint32_t idle_last_id;              /* 0xffffffff when the idle event had no id */
} bcm_scan_sm;
enum { BCM_SCAN_EV_IDLE = 0, BCM_SCAN_EV_STALE, BCM_SCAN_EV_PARTIAL, BCM_SCAN_EV_END };
void bcm_scan_sm_init(bcm_scan_sm *sm);
uint16_t bcm_scan_sm_arm(bcm_scan_sm *sm);       /* new unique id, armed */
void bcm_scan_sm_disarm(bcm_scan_sm *sm);        /* the armed id becomes an earlier id */
/* W2 rev 5: host-side abort as brcmf_notify_escan_complete(fw_abort): the request is
 * dropped (disarmed) BEFORE the firmware abort is sent, so the aborted scan's late events
 * are idle-counted or, once the next scan is armed, dropped as stale.  Returns the aborted
 * id, 0 when nothing was armed. */
uint16_t bcm_scan_sm_abort(bcm_scan_sm *sm);
/* record that a firmware abort was sent at ts (any monotonic tick) */
void bcm_scan_sm_note_abort(bcm_scan_sm *sm, uint64_t ts);
/* at the next escan start: ticks since the last noted abort in *since (consumed); 0 when
 * no abort is pending */
int bcm_scan_sm_take_abort(bcm_scan_sm *sm, uint64_t now, uint64_t *since);
/* the ring [9] value: ms since the last noted abort, consumed; 0xffffffff when none is
 * pending or freq is 0; clamped to 0xfffffffe so a real value never equals "none" */
uint32_t bcm_scan_sm_take_abort_ms(bcm_scan_sm *sm, int64_t now, int64_t freq);
/* one ESCAN_RESULT: what to do with it; *id = its sync_id or 0xffffffff without one */
int bcm_scan_sm_event(bcm_scan_sm *sm, uint32_t status, const uint8_t *data, size_t datalen,
                      uint32_t *id);

#endif
