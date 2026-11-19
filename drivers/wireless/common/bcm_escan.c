/* SPDX-License-Identifier: MIT */
/* See bcm_escan.h for contracts and behaviour references. */
#include "bcm_escan.h"

#include <string.h>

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
static uint16_t le16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | (unsigned)p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)be16(p) << 16 | (uint32_t)be16(p + 2); }

/* Offsets of the scan params fields for each version (natural alignment, as the
 * firmware structures): {ssid, bssid, bss_type, scan_type, nprobes, channel_num, end}.
 * v1 scan_type is a u8; v2..v4 a le32; v4 adds scan_type_ext before nprobes. */
typedef struct { uint32_t ssid, bssid, bss_type, scan_type, scan_type_size, nprobes, channel_num, end; } layout;
static const layout lay[5] = {
    {0, 0, 0, 0, 0, 0, 0, 0},
    {0, 36, 42, 43, 1, 44, 60, 64},
    {4, 40, 46, 48, 4, 52, 68, 72},
    {4, 40, 46, 48, 4, 52, 68, 72},
    {4, 40, 46, 48, 4, 56, 72, 76},
};

size_t bcm_escan_build(uint8_t *out, size_t cap, uint32_t scan_ver)
{
    return bcm_escan_build_id(out, cap, scan_ver, BCM_ESCAN_SYNC_ID);
}

size_t bcm_escan_build_id(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id)
{
    const layout *l;
    uint8_t *p;
    unsigned i;
    if (!out || scan_ver < 1u || scan_ver > 4u)
        return 0;
    l = &lay[scan_ver];
    if (8u + l->end > cap)
        return 0;
    memset(out, 0, 8u + l->end);
    put32(out, scan_ver);
    put16(out + 4, BCM_ESCAN_ACTION_START);
    put16(out + 6, sync_id);
    p = out + 8;
    if (scan_ver >= 2u) {
        put16(p, scan_ver);           /* version */
        put16(p + 2, l->end);         /* length = offsetof(channel_list), no tail */
    }
    /* brcmf_scan_param_set_defaults: broadcast BSSID, any BSS type, -1 times/probes */
    memset(p + l->bssid, 0xff, 6);
    p[l->bss_type] = BCM_BSSTYPE_ANY;
    for (i = 0; i < 4; i++)
        put32(p + l->nprobes + 4u * i, 0xffffffffu);
    /* no SSIDs -> passive; channel_num = (0 << 16) | 0 -> all channels */
    if (l->scan_type_size == 1u)
        p[l->scan_type] = BCM_SCANTYPE_PASSIVE;
    else
        put32(p + l->scan_type, BCM_SCANTYPE_PASSIVE);
    put32(p + l->channel_num, 0);
    return 8u + l->end;
}

size_t bcm_escan_build_active_id(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id)
{
    const layout *l;
    uint8_t *p;
    size_t n;
    if (!out || scan_ver < 1u || scan_ver > 4u)
        return 0;
    l = &lay[scan_ver];
    if (8u + l->end + BCM_SSID_LE_LEN > cap)
        return 0;
    n = bcm_escan_build_id(out, cap, scan_ver, sync_id);
    if (n != 8u + l->end)
        return 0;
    p = out + 8;
    /* the SSID array starts at roundup(offsetof(channel_list) + 0 * 2, 4) = end */
    memset(p + l->end, 0, BCM_SSID_LE_LEN);
    if (scan_ver >= 2u)
        put16(p + 2, l->end + BCM_SSID_LE_LEN);
    if (l->scan_type_size == 1u)
        p[l->scan_type] = BCM_SCANTYPE_ACTIVE;
    else
        put32(p + l->scan_type, BCM_SCANTYPE_ACTIVE);
    put32(p + l->channel_num, 1u << BCM_SCAN_NSSID_SHIFT);
    return 8u + l->end + BCM_SSID_LE_LEN;
}

size_t bcm_escan_build_list(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id, int active,
                            const uint16_t *cs, size_t n)
{
    const layout *l;
    uint8_t *p;
    size_t base, ro, total, i;
    if (!out || scan_ver < 1u || scan_ver > 4u || n > 0xffffu || (n && !cs))
        return 0;
    l = &lay[scan_ver];
    ro = (2u * n + 3u) & ~(size_t)3u;
    total = 8u + l->end + ro + (active ? BCM_SSID_LE_LEN : 0u);
    if (total > cap)
        return 0;
    base = bcm_escan_build_id(out, cap, scan_ver, sync_id);
    if (base != 8u + l->end)
        return 0;
    p = out + 8;
    memset(p + l->end, 0, ro + (active ? BCM_SSID_LE_LEN : 0u));
    for (i = 0; i < n; i++)
        put16(p + l->end + 2u * i, cs[i]);
    if (scan_ver >= 2u)
        put16(p + 2, (uint16_t)(l->end + ro + (active ? BCM_SSID_LE_LEN : 0u)));
    if (active) {
        if (l->scan_type_size == 1u)
            p[l->scan_type] = BCM_SCANTYPE_ACTIVE;
        else
            put32(p + l->scan_type, BCM_SCANTYPE_ACTIVE);
    }
    put32(p + l->channel_num, (uint32_t)((active ? 1u : 0u) << BCM_SCAN_NSSID_SHIFT) | (uint32_t)n);
    return total;
}

size_t bcm_escan_build_list_ssids(uint8_t *out, size_t cap, uint32_t scan_ver, uint16_t sync_id, int active,
                                  const uint16_t *cs, size_t n, const uint8_t (*ssid)[32],
                                  const uint8_t *ssid_len, size_t nssid)
{
    const layout *l;
    uint8_t *p;
    size_t base, i;
    if (!active || nssid == 0u)
        return bcm_escan_build_list(out, cap, scan_ver, sync_id, active, cs, n);
    if (nssid > BCM_SCAN_SSID_MAX || !ssid || !ssid_len || scan_ver < 1u || scan_ver > 4u)
        return 0;
    for (i = 0; i < nssid; i++)
        if (ssid_len[i] > 32u)
            return 0;
    base = bcm_escan_build_list(out, cap, scan_ver, sync_id, 1, cs, n);
    if (!base || base + nssid * BCM_SSID_LE_LEN > cap)
        return 0;
    l = &lay[scan_ver];
    p = out + 8;
    for (i = 0; i < nssid; i++) {
        uint8_t *e = out + base + i * BCM_SSID_LE_LEN;
        memset(e, 0, BCM_SSID_LE_LEN);
        put32(e, ssid_len[i]);
        memcpy(e + 4, ssid[i], ssid_len[i]);
    }
    if (scan_ver >= 2u)
        put16(p + 2, (uint16_t)(base - 8u + nssid * BCM_SSID_LE_LEN));
    put32(p + l->channel_num, (uint32_t)((1u + nssid) << BCM_SCAN_NSSID_SHIFT) | (uint32_t)n);
    return base + nssid * BCM_SSID_LE_LEN;
}

size_t bcm_event_mask_build(uint8_t *out, size_t cap, int ext, const uint32_t *events, size_t n)
{
    size_t hdr = ext ? 4u : 0u, i;
    if (!out || hdr + BCM_WCC_EVENT_MASK_LEN > cap || (n && !events))
        return 0;
    memset(out, 0, hdr + BCM_WCC_EVENT_MASK_LEN);
    if (ext) {
        out[0] = BCM_EVENTMSGS_VER;
        out[1] = BCM_EVENTMSGS_SET_MASK;
        out[2] = BCM_WCC_EVENT_MASK_LEN;
        out[3] = 0;
    }
    for (i = 0; i < n; i++) {
        if (events[i] >= 8u * BCM_WCC_EVENT_MASK_LEN)
            return 0;
        out[hdr + events[i] / 8u] |= (uint8_t)(1u << (events[i] % 8u));
    }
    return hdr + BCM_WCC_EVENT_MASK_LEN;
}

int bcm_event_parse(const uint8_t *buf, size_t len, bcm_event *ev)
{
    if (!buf || !ev || len < BCM_EVENT_HDR_LEN)
        return BCM_EVPARSE_SHORT;
    if (buf[19] != 0x00 || buf[20] != 0x10 || buf[21] != 0x18 || be16(buf + 22) != 1u)
        return BCM_EVPARSE_OUI;
    ev->ethertype = be16(buf + 12);
    ev->flags = be16(buf + 26);
    ev->event_type = be32(buf + 28);
    ev->status = be32(buf + 32);
    ev->reason = be32(buf + 36);
    ev->datalen = be32(buf + 44);
    if (ev->datalen > len - BCM_EVENT_HDR_LEN)
        return BCM_EVPARSE_DATALEN;
    ev->data = buf + BCM_EVENT_HDR_LEN;
    ev->addr = buf + 48;
    return 0;
}

void bcm_escan_result_shape(const uint8_t *data, size_t datalen, bcm_escan_shape *sh)
{
    if (!sh)
        return;
    memset(sh, 0, sizeof(*sh));
    if (!data)
        return;
    if (datalen >= 4u) {
        sh->buflen = le32(data);
        sh->have = 1;
    }
    if (datalen >= 12u) {
        sh->bss_count = le16(data + 10);
        sh->have = 2;
    }
    if (datalen >= BCM_ESCAN_RESULT_FIXED + 8u) {
        sh->bilen = le32(data + BCM_ESCAN_RESULT_FIXED + 4);
        sh->have = 3;
    }
}

int bcm_escan_result_parse(const uint8_t *data, size_t datalen, bcm_bss *out)
{
    uint32_t buflen, bilen;
    const uint8_t *bi;
    uint16_t bnd;
    if (!data || !out || datalen < BCM_ESCAN_RESULT_FIXED + BCM_BSS_INFO_LEN)
        return BCM_RESPARSE_SHORT;
    buflen = le32(data);
    if (buflen > datalen || buflen < BCM_ESCAN_RESULT_FIXED + BCM_BSS_INFO_LEN)
        return BCM_RESPARSE_BUFLEN;
    if (le16(data + 10) != 1u)
        return BCM_RESPARSE_COUNT;
    bi = data + BCM_ESCAN_RESULT_FIXED;
    bilen = le32(bi + 4);
    if (bilen != buflen - BCM_ESCAN_RESULT_FIXED)
        return BCM_RESPARSE_BILEN;
    memcpy(out->bssid, bi + 8, 6);
    out->ssid_len = bi[18] > 32u ? 32u : bi[18];
    memset(out->ssid, 0, sizeof(out->ssid));
    memcpy(out->ssid, bi + 19, out->ssid_len);
    out->beacon_period = le16(bi + 14);
    out->capability = le16(bi + 16);
    out->ie_off = le16(bi + 116);
    out->ie_len = le32(bi + 120);
    /* an IE range outside the record is not an error for the scan count (rev 17
     * behaviour unchanged); it only means no IEs can be passed on */
    out->ie_valid = !(out->ie_off < BCM_BSS_INFO_LEN || out->ie_off > bilen || out->ie_len > bilen - out->ie_off);
    if (!out->ie_valid)
        out->ie_off = out->ie_len = 0;
    out->chanspec = le16(bi + 72);
    out->rssi = (int16_t)le16(bi + 78);
    out->channel = bi[88] ? bi[88] : (uint8_t)(out->chanspec & 0xffu);
    bnd = (uint16_t)(out->chanspec & 0xc000u);
    out->band = bnd == 0x0000u ? BCM_BAND_2G : bnd == 0xc000u ? BCM_BAND_5G
              : bnd == 0x4000u ? BCM_BAND_6G : BCM_BAND_OTHER;
    return 0;
}

size_t bcm_bss_beacon_frame(const uint8_t *data, size_t datalen, const bcm_bss *bss, uint8_t *out,
                            size_t cap, int form)
{
    int with_header = form == BCM_BEACON_FULL;
    size_t hdr = with_header ? 24u : 0u, n;
    const uint8_t *bi;
    if (!data || !bss || !out || !bss->ie_valid || form < BCM_BEACON_BODY || form > BCM_BEACON_IES ||
        datalen < BCM_ESCAN_RESULT_FIXED + (size_t)bss->ie_off + bss->ie_len)
        return 0;
    bi = data + BCM_ESCAN_RESULT_FIXED;
    if (form == BCM_BEACON_IES) {
        if (bss->ie_len > cap)
            return 0;
        memcpy(out, bi + bss->ie_off, bss->ie_len);
        return bss->ie_len;
    }
    n = hdr + 12u + bss->ie_len;
    if (n > cap)
        return 0;
    memset(out, 0, hdr + 12u);
    if (with_header) {
        out[0] = 0x80;                      /* type management, subtype beacon */
        memset(out + 4, 0xff, 6);           /* DA broadcast */
        memcpy(out + 10, bss->bssid, 6);    /* SA */
        memcpy(out + 16, bss->bssid, 6);    /* BSSID */
    }
    put16(out + hdr + 8, bss->beacon_period);
    put16(out + hdr + 10, bss->capability);
    memcpy(out + hdr + 12, bi + bss->ie_off, bss->ie_len);
    return n;
}

uint32_t bcm_rssi_to_quality(int32_t rssi)
{
    int32_t q = 2 * (rssi + 100);
    return (uint32_t)(q < 0 ? 0 : q > 100 ? 100 : q);
}

size_t bcm_scan_abort_build(uint8_t *out, size_t cap, uint32_t scan_ver)
{
    const layout *l;
    size_t len;
    unsigned i;
    if (!out || scan_ver < 1u || scan_ver > 4u)
        return 0;
    l = &lay[scan_ver];
    /* offsetof(params, channel_list) + sizeof(u16) for every version (scan_param.c v2..v4;
     * v1 the same: without the u16 the firmware answers BCME_BUFTOOSHORT, EXP2523) */
    len = l->end + 2u;
    if (len > cap)
        return 0;
    memset(out, 0, len);
    if (scan_ver >= 2u) {
        put16(out, scan_ver);
        put16(out + 2, (uint32_t)len);
    }
    memset(out + l->bssid, 0xff, 6);
    out[l->bss_type] = BCM_BSSTYPE_ANY;
    for (i = 0; i < 4; i++)
        put32(out + l->nprobes + 4u * i, 0xffffffffu);
    put32(out + l->channel_num, 1);
    put16(out + l->end, 0xffffu);
    return len;
}

void bcm_scan_sm_init(bcm_scan_sm *sm)
{
    memset(sm, 0, sizeof(*sm));
    sm->idle_last_id = 0xffffffffu;
}

uint16_t bcm_scan_sm_arm(bcm_scan_sm *sm)
{
    if (sm->cur)
        bcm_scan_sm_disarm(sm);
    sm->seq = (uint16_t)((sm->seq + 1u) & 0x7fffu);
    sm->cur = (uint16_t)(0x8000u | sm->seq);
    return sm->cur;
}

void bcm_scan_sm_disarm(bcm_scan_sm *sm)
{
    if (!sm->cur)
        return;
    sm->recent[sm->ri % BCM_SCAN_RECENT] = sm->cur;
    sm->ri++;
    sm->cur = 0;
}

uint16_t bcm_scan_sm_abort(bcm_scan_sm *sm)
{
    uint16_t id = sm->cur;
    if (!id)
        return 0;
    sm->host_aborts++;
    bcm_scan_sm_disarm(sm);
    return id;
}

void bcm_scan_sm_note_abort(bcm_scan_sm *sm, uint64_t ts)
{
    sm->abort_ts = ts;
    sm->abort_pending = 1;
    sm->abort_notes++;
}

int bcm_scan_sm_take_abort(bcm_scan_sm *sm, uint64_t now, uint64_t *since)
{
    if (!sm->abort_pending)
        return 0;
    sm->abort_pending = 0;
    sm->abort_taken++;
    *since = now >= sm->abort_ts ? now - sm->abort_ts : 0;
    return 1;
}

uint32_t bcm_scan_sm_take_abort_ms(bcm_scan_sm *sm, int64_t now, int64_t freq)
{
    uint64_t since, ms;
    if (!bcm_scan_sm_take_abort(sm, now < 0 ? 0u : (uint64_t)now, &since))
        return 0xffffffffu;
    if (freq <= 0)
        return 0xffffffffu;
    ms = since / (uint64_t)freq * 1000u + (since % (uint64_t)freq) * 1000u / (uint64_t)freq;
    return ms >= 0xffffffffu ? 0xfffffffeu : (uint32_t)ms;
}

int bcm_scan_sm_event(bcm_scan_sm *sm, uint32_t status, const uint8_t *data, size_t datalen,
                      uint32_t *id)
{
    uint32_t k, sid = 0xffffffffu;
    if (data && datalen >= BCM_ESCAN_SYNC_OFF + 2u)
        sid = le16(data + BCM_ESCAN_SYNC_OFF);
    if (id)
        *id = sid;
    if (!sm->cur) {
        if (status == BCM_E_STATUS_PARTIAL)
            sm->idle_partial++;
        else
            sm->idle_final++;
        sm->idle_last_status = status;
        sm->idle_last_id = sid;
        return BCM_SCAN_EV_IDLE;
    }
    if (sid == 0xffffffffu) {
        sm->noid++;
    } else if (sid != sm->cur) {
        for (k = 0; k < BCM_SCAN_RECENT; k++) {
            if (sm->recent[k] && sm->recent[k] == sid) {
                sm->stale++;
                return BCM_SCAN_EV_STALE;
            }
        }
        sm->unknown++;
    }
    if (status == BCM_E_STATUS_PARTIAL)
        return BCM_SCAN_EV_PARTIAL;
    if (status == BCM_E_STATUS_ABORT)
        sm->abort_ends++;
    return BCM_SCAN_EV_END;
}

const uint32_t bcm_event_mask_mac[BCM_EVENT_MASK_MAC_N] = {
    0, 3, 4, 6, 7, 8, 9, 10, 12, 13, 14, 16, 17, 19, 23, 26, 32, 33, 37, 41, 46, 47, 52, 54, 60, 69,
    70, 75, 80, 83, 103, 104, 109, 126, 150, 152, 171, 172, 180, 183, 186, 187, 188, 189, 190, 191,
    193, 197, 199, 200, 201, 203, 207, 209, 212, 220};

size_t bcm_event_mask_build_mac(uint8_t *out, size_t cap, const uint32_t *events, size_t n)
{
    size_t i;
    if (!out || cap < 4u + BCM_EVENT_MASK_MAC_BODY || (n && !events))
        return 0;
    memset(out, 0, 4u + BCM_EVENT_MASK_MAC_BODY);
    out[0] = BCM_EVENTMSGS_VER;
    out[1] = BCM_EVENTMSGS_SET_MASK;
    out[2] = BCM_EVENT_MASK_MAC_LEN;
    for (i = 0; i < n; i++) {
        if (events[i] >= 8u * 28u)
            return 0;
        out[4u + events[i] / 8u] |= (uint8_t)(1u << (events[i] % 8u));
    }
    return 4u + BCM_EVENT_MASK_MAC_BODY;
}

const char *const bcm_scanvar_names[BCM_SCANVAR_N] = {
    "scan_home_away_time", "scan_home_time", "scan_assoc_time", "scan_unassoc_time",
    "scan_passive_time", "scan_nprobes", "scan_ps", "ocl_enable"};

void bcm_scanvar_record(uint32_t out[2], int bus_ok, int32_t fw, int len_ok, uint32_t value)
{
    out[0] = 0xffffffffu;
    if (!bus_ok)
        out[1] = BCM_SCANVAR_ST_BUS;
    else if (fw != 0)
        out[1] = (uint32_t)fw;
    else if (!len_ok)
        out[1] = BCM_SCANVAR_ST_SHORT;
    else {
        out[0] = value;
        out[1] = 0;
    }
}

uint32_t bcm_scan_home_away_key(uint32_t raw)
{
    return raw <= BCM_SCAN_HOME_AWAY_MAX ? raw : 0u;
}

size_t bcm_escan_fixed_len(uint32_t scan_ver)
{
    if (scan_ver < 1u || scan_ver > 4u)
        return 0;
    return 8u + lay[scan_ver].end;
}

int bcm_escan_patch(uint8_t *req, size_t len, uint32_t scan_ver, uint32_t active_ms,
                    uint32_t passive_ms, uint32_t home_ms, uint32_t type_or)
{
    const layout *l;
    uint8_t *p;
    if (!req || scan_ver < 1u || scan_ver > 4u)
        return -1;
    l = &lay[scan_ver];
    if (len < 8u + l->end)
        return -1;
    p = req + 8;
    if (active_ms)
        put32(p + l->nprobes + 4u, active_ms);
    if (passive_ms)
        put32(p + l->nprobes + 8u, passive_ms);
    if (home_ms)
        put32(p + l->nprobes + 12u, home_ms);
    if (type_or) {
        if (l->scan_type_size == 1u)
            p[l->scan_type] = (uint8_t)(p[l->scan_type] | (type_or & 0xffu));
        else
            put32(p + l->scan_type, le32(p + l->scan_type) | type_or);
    }
    return 0;
}

void bcm_evlog_push(bcm_evlog *l, uint32_t type, uint32_t ms)
{
    l->e[l->next][0] = type;
    l->e[l->next][1] = ms;
    l->next = (l->next + 1u) % BCM_EVLOG_N;
    l->total++;
}

uint32_t bcm_evlog_snapshot(const bcm_evlog *l, uint32_t out[BCM_EVLOG_N][2])
{
    uint32_t n = l->total < BCM_EVLOG_N ? l->total : BCM_EVLOG_N, i;
    uint32_t first = l->total < BCM_EVLOG_N ? 0u : l->next;
    for (i = 0; i < n; i++) {
        out[i][0] = l->e[(first + i) % BCM_EVLOG_N][0];
        out[i][1] = l->e[(first + i) % BCM_EVLOG_N][1];
    }
    return n;
}

