/* SPDX-License-Identifier: MIT */
/* See bcm_join.h for contracts and behaviour references. */
#include "bcm_join.h"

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
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

size_t bcm_extjoin_build(uint8_t *out, size_t cap, uint32_t ver, const uint8_t *ssid, size_t ssid_len,
                         const uint8_t bssid[6], uint16_t chanspec)
{
    size_t base, n, ssid_off, scan_off, assoc_off, bssid_off;
    uint8_t *s, *a;
    if (!out || !ssid || ssid_len == 0 || ssid_len > BCM_SSID_MAX || ver > 1u)
        return 0;
    base = ver ? BCM_EXTJOIN1_BASE : BCM_EXTJOIN0_BASE;
    n = base + (chanspec ? 2u : 0u);
    if (n > cap)
        return 0;
    memset(out, 0, n);
    ssid_off = ver ? 4u : 0u;
    scan_off = ssid_off + 36u;
    assoc_off = scan_off + 20u;
    if (ver)
        put16(out, 1);                       /* ext_v1->version */
    put32(out + ssid_off, (uint32_t)ssid_len);
    memcpy(out + ssid_off + 4u, ssid, ssid_len);
    /* brcmf_joinscan_set_common_v0v1_params */
    s = out + scan_off;
    s[0] = 0;                                /* scan_type: default */
    if (chanspec) {
        put32(s + 4, BCM_JOIN_ACTIVE_MS / BCM_JOIN_PROBE_MS);
        put32(s + 8, BCM_JOIN_ACTIVE_MS);
        put32(s + 12, BCM_JOIN_PASSIVE_MS);
    } else {
        put32(s + 4, 0xffffffffu);
        put32(s + 8, 0xffffffffu);
        put32(s + 12, 0xffffffffu);
    }
    put32(s + 16, 0xffffffffu);              /* home_time */
    a = out + assoc_off;
    if (ver)
        put16(a, 1);                         /* assoc_le.version */
    bssid_off = ver ? 4u : 0u;
    if (bssid)
        memcpy(a + bssid_off, bssid, 6);
    else
        memset(a + bssid_off, 0xff, 6);
    if (chanspec) {
        put32(a + bssid_off + 8u, 1);        /* chanspec_num */
        put16(a + (ver ? BCM_ASSOC1_BASE : BCM_ASSOC0_BASE), chanspec);
    }
    return n;
}

size_t bcm_join_from_ext(uint8_t *out, size_t cap, uint32_t ver, const uint8_t *ext, size_t ext_len)
{
    size_t ebase, abase, assoc_off, num_off, alen, n;
    uint32_t num;
    if (!out || !ext || ver > 1u)
        return 0;
    ebase = ver ? BCM_EXTJOIN1_BASE : BCM_EXTJOIN0_BASE;
    abase = ver ? BCM_ASSOC1_BASE : BCM_ASSOC0_BASE;
    if (ext_len < ebase)
        return 0;
    assoc_off = ebase - abase;
    num_off = assoc_off + abase - 4u;
    num = le32(ext + num_off);
    if (num > (ext_len - ebase) / 2u)
        return 0;
    alen = abase + 2u * num;
    n = 36u + alen;
    if (n > cap)
        return 0;
    memcpy(out, ext + (ver ? 4u : 0u), 36u);
    memcpy(out + 36u, ext + assoc_off, alen);
    return n;
}

int bcm_join_version(int has_join_ver, uint32_t join_major, int has_wlc, uint32_t wlc_major, uint32_t wlc_minor)
{
    if (has_join_ver)
        return join_major <= 1u ? (int)join_major : -1;
    if (has_wlc && ((wlc_major == 14u && (wlc_minor == 2u || wlc_minor == 4u)) ||
                    (wlc_major == 16u && wlc_minor >= 1u) || wlc_major >= 17u))
        return 1;
    return 0;
}

size_t bcm_wsec_key_build(uint8_t *out, size_t cap, uint32_t index, const uint8_t *key, size_t len,
                          uint32_t algo, uint32_t flags, const uint8_t ea[6], uint32_t rxiv_hi,
                          uint16_t rxiv_lo, uint32_t iv_initialized)
{
    if (!out || cap < BCM_WSEC_KEY_LEN || len > BCM_WSEC_KEY_MAX || (len && !key))
        return 0;
    memset(out, 0, BCM_WSEC_KEY_LEN);
    put32(out + 0, index);
    put32(out + 4, (uint32_t)len);
    if (len)
        memcpy(out + 8, key, len);
    put32(out + 112, algo);
    put32(out + 116, flags);
    put32(out + 132, iv_initialized);
    put32(out + 140, rxiv_hi);
    put16(out + 144, rxiv_lo);
    if (ea)
        memcpy(out + 156, ea, 6);
    return BCM_WSEC_KEY_LEN;
}

void bcm_rsc_split(const uint8_t *rsc, size_t len, uint32_t *hi, uint16_t *lo)
{
    uint32_t h = 0;
    uint16_t l = 0;
    if (rsc && len >= 6u) {
        l = (uint16_t)((unsigned)rsc[0] | (unsigned)rsc[1] << 8);
        h = le32(rsc + 2);
    }
    if (hi)
        *hi = h;
    if (lo)
        *lo = l;
}

size_t bcm_rsn_ie_psk_ccmp(uint8_t *out, size_t cap)
{
    static const uint8_t ie[22] = {0x30, 20, 1, 0,
                                   0x00, 0x0f, 0xac, 4,          /* group CCMP */
                                   1, 0, 0x00, 0x0f, 0xac, 4,    /* pairwise CCMP */
                                   1, 0, 0x00, 0x0f, 0xac, 2,    /* AKM PSK */
                                   0, 0};                        /* capabilities: no MFP */
    if (!out || cap < sizeof(ie))
        return 0;
    memcpy(out, ie, sizeof(ie));
    return sizeof(ie);
}

size_t bcm_rsn_ie_psk_ccmp_mfp(uint8_t *out, size_t cap, uint32_t rsn_caps)
{
    static const uint8_t gm[4] = {0x00, 0x0f, 0xac, 6};      /* BIP-CMAC-128 */
    if (!(rsn_caps & BCM_RSN_CAP_MFPC))
        return bcm_rsn_ie_psk_ccmp(out, cap);
    if (!out || cap < 28u || bcm_rsn_ie_psk_ccmp(out, cap) != 22u)
        return 0;
    out[1] = 26;
    out[20] = (uint8_t)(rsn_caps & (BCM_RSN_CAP_MFPC | BCM_RSN_CAP_MFPR));
    out[21] = 0;
    out[22] = 0;                                              /* PMKID count 0 */
    out[23] = 0;
    memcpy(out + 24, gm, sizeof(gm));
    return 28u;
}

int bcm_rsn_gmgmt_ok(const uint8_t *ie, size_t len)
{
    size_t off, end, cnt;
    if (!ie || len < 2u || ie[0] != 0x30u || (size_t)ie[1] + 2u > len)
        return -1;
    end = (size_t)ie[1] + 2u;
    off = 2u + 2u + 4u;                       /* version, group cipher */
    if (off + 2u > end)
        return 1;                             /* nothing after: defaults */
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 4u * cnt;
    if (off + 2u > end)
        return off > end ? -1 : 1;
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 4u * cnt;
    if (off + 2u > end)
        return off > end ? -1 : 1;
    off += 2u;                                /* RSN capabilities */
    if (off + 2u > end)
        return 1;                             /* no PMKID count: no group management suite */
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 16u * cnt;
    if (off > end)
        return -1;
    if (off == end)
        return 1;                             /* absent: the default BIP-CMAC-128 */
    if (off + 4u > end)
        return -1;
    return ie[off] == 0x00u && ie[off + 1] == 0x0fu && ie[off + 2] == 0xacu && ie[off + 3] == 6u ? 1 : 0;
}

uint32_t bcm_rsn_akm_mask(const uint8_t *ie, size_t len)
{
    size_t off, end, cnt, i;
    uint32_t m = 0;
    if (!ie || len < 2u || ie[0] != 0x30u || (size_t)ie[1] + 2u > len)
        return 0;
    end = (size_t)ie[1] + 2u;
    off = 2u + 2u + 4u;                       /* version, group cipher */
    if (off + 2u > end)
        return 0;
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 4u * cnt;                     /* pairwise list */
    if (off + 2u > end)
        return 0;
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u;
    if (!cnt || off + 4u * cnt > end)
        return 0;
    for (i = 0; i < cnt; i++, off += 4u) {
        if (ie[off] == 0x00u && ie[off + 1] == 0x0fu && ie[off + 2] == 0xacu && ie[off + 3] < 31u)
            m |= 1u << ie[off + 3];
        else
            m |= 0x80000000u;
    }
    return m;
}

uint32_t bcm_akm_plan(uint32_t akm_mask)
{
    if (!akm_mask || (akm_mask & (1u << 2)))
        return 0;
    return 0x15u;
}

uint32_t bcm_mfp_plan(int ap_class, int host_enabled, uint32_t *fw_mfp, uint32_t *rsn_caps)
{
    *fw_mfp = 0;
    *rsn_caps = 0;
    if (ap_class == 2) {
        if (!host_enabled)
            return 0x12u;
        *fw_mfp = 2u;
        *rsn_caps = BCM_RSN_CAP_MFPC | BCM_RSN_CAP_MFPR;
        return 0;
    }
    if (ap_class == 1 && host_enabled) {
        *fw_mfp = 1u;
        *rsn_caps = BCM_RSN_CAP_MFPC;
    }
    return 0;
}

int bcm_rsn_mfp(const uint8_t *ie, size_t len)
{
    size_t off, end, cnt;
    if (!ie || len < 2u || ie[0] != 0x30u || (size_t)ie[1] + 2u > len)
        return -1;
    end = (size_t)ie[1] + 2u;
    off = 2u + 2u + 4u;                       /* version, group cipher */
    if (off + 2u > end)
        return -1;
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 4u * cnt;                     /* pairwise list */
    if (off + 2u > end)
        return -1;
    cnt = (size_t)ie[off] | (size_t)ie[off + 1] << 8;
    off += 2u + 4u * cnt;                     /* AKM list */
    if (off + 2u > end)
        return -1;
    if (ie[off] & 0x40u)                      /* MFPR */
        return 2;
    if (ie[off] & 0x80u)                      /* MFPC */
        return 1;
    return 0;
}

uint32_t bcm_link_class(uint32_t event, uint32_t status, uint32_t flags)
{
    if (event == BCM_E_SET_SSID && status == 0u)
        return BCM_LINK_UP;
    if (event == BCM_E_DEAUTH || event == BCM_E_DEAUTH_IND || event == BCM_E_DISASSOC_IND ||
        (event == BCM_E_LINK && !(flags & BCM_EVENT_MSG_LINK)))
        return BCM_LINK_DOWN;
    if ((event == BCM_E_LINK && status == BCM_E_STATUS_NO_NETWORKS) || (event == BCM_E_SET_SSID && status != 0u))
        return BCM_LINK_NONET;
    return BCM_LINK_OTHER;
}

int bcm_assoc_info_parse(const uint8_t *buf, size_t len, uint32_t max, uint32_t *req_len, uint32_t *resp_len)
{
    uint32_t rq, rs;
    if (!buf || len < 8u)
        return -1;
    rq = le32(buf);
    rs = le32(buf + 4);
    if (rq > max || rs > max)
        return -1;
    if (req_len)
        *req_len = rq;
    if (resp_len)
        *resp_len = rs;
    return 0;
}

int bcm_beacon_fixed(const uint8_t *frame, size_t len, int form, uint16_t *capability,
                     const uint8_t **ies, size_t *ies_len)
{
    size_t b = form == 1 ? 24u : 0u;
    if (!frame || form < 0 || form > 2)
        return -1;
    if (form == 2) {
        if (capability)
            *capability = (uint16_t)(0x0001u | (bcm_ie_find(frame, len, 0x30) ? 0x0010u : 0u));
        if (ies)
            *ies = frame;
        if (ies_len)
            *ies_len = len;
        return 1;
    }
    if (len < b + 12u)
        return -1;
    if (capability)
        *capability = (uint16_t)((unsigned)frame[b + 10] | (unsigned)frame[b + 11] << 8);
    if (ies)
        *ies = frame + b + 12u;
    if (ies_len)
        *ies_len = len - b - 12u;
    return 0;
}

const uint8_t *bcm_ie_find(const uint8_t *ies, size_t len, uint8_t id)
{
    size_t off = 0;
    if (!ies)
        return NULL;
    while (off + 2u <= len) {
        size_t l = ies[off + 1];
        if (off + 2u + l > len)
            return NULL;
        if (ies[off] == id)
            return ies + off;
        off += 2u + l;
    }
    return NULL;
}

uint32_t bcm_phy_from_ies(const uint8_t *ies, size_t len, int band_5g)
{
    size_t off = 0;
    int he = 0;
    while (ies && off + 2u <= len) {
        size_t l = ies[off + 1];
        if (off + 2u + l > len)
            break;
        if (ies[off] == 255u && l >= 1u && ies[off + 2] == 35u)
            he = 1;
        off += 2u + l;
    }
    if (he)
        return 10u;
    if (bcm_ie_find(ies, len, 191u))
        return 8u;
    if (bcm_ie_find(ies, len, 45u))
        return 7u;
    return band_5g ? 4u : 6u;
}

uint32_t bcm_phy_clamp(uint32_t phy, int band_5g)
{
    uint32_t top = band_5g ? 8u : 7u;
    return phy > top ? top : phy;
}

size_t bcm_assoc_req_body(uint8_t *out, size_t cap, uint16_t capability, uint16_t listen,
                          const uint8_t *ies, size_t ies_len)
{
    if (!out || (ies_len && !ies) || 4u + ies_len > cap)
        return 0;
    put16(out, capability);
    put16(out + 2, listen);
    if (ies_len)
        memcpy(out + 4, ies, ies_len);
    return 4u + ies_len;
}

size_t bcm_assoc_resp_body(uint8_t *out, size_t cap, uint16_t capability, uint16_t aid,
                           const uint8_t *ies, size_t ies_len)
{
    if (!out || (ies_len && !ies) || 6u + ies_len > cap)
        return 0;
    put16(out, capability);
    put16(out + 2, 0);                        /* status: success (the link is up) */
    put16(out + 4, aid);
    if (ies_len)
        memcpy(out + 6, ies, ies_len);
    return 6u + ies_len;
}

int bcm_key_plan(int algo_ok, uint32_t key_type, int has_peer, uint32_t key_id, size_t key_len,
                 uint32_t *index, uint32_t *flags)
{
    if (!algo_ok || key_len != 16u || !index || !flags)
        return -1;
    if (key_type == 3u) {                     /* 0.1.70.3: IGTK (BIP-CMAC-128) */
        if (key_id != 4u && key_id != 5u)
            return -1;
        *index = key_id;
        *flags = BCM_KEY_PRIMARY;
        return 0;
    }
    if (key_type == 1u) {
        if (!has_peer)
            return -1;
        *index = 0;
        *flags = 0;                        /* ext (peer) key: no PRIMARY (brcmf_cfg80211_add_key) */
        return 0;
    }
    if (key_type == 2u) {
        if (key_id < 1u || key_id > 3u)
            return -1;
        *index = key_id;
        *flags = BCM_KEY_PRIMARY;          /* !ext_key -> BRCMF_PRIMARY_KEY */
        return 0;
    }
    return -1;
}

uint32_t bcm_rx_gate(int associated, int early_open, uint32_t pending, uint32_t hold_max)
{
    if (associated)
        return BCM_RX_DELIVER;
    if (early_open && pending < hold_max)
        return BCM_RX_HOLD;
    return BCM_RX_DROP;
}

int bcm_rx_may_indicate(int associated)
{
    return associated ? 1 : 0;
}

void bcm_eapol_init(bcm_eapol_pend *p)
{
    if (p)
        memset(p, 0, sizeof(*p));
}

int bcm_eapol_on_post(bcm_eapol_pend *p, uint16_t ethertype)
{
    if (!p || ethertype != 0x888eu)
        return 0;
    p->pending++;
    p->posted++;
    return 1;
}

void bcm_eapol_on_done(bcm_eapol_pend *p, int was_eapol)
{
    if (!p || !was_eapol)
        return;
    if (p->pending == 0u) {
        p->underflow++;
        return;
    }
    p->pending--;
    p->done++;
}

uint32_t bcm_eapol_key_class(const uint8_t *p, size_t len)
{
    unsigned ki;
    int ack, mic;
    if (!p || len < 7u)
        return BCM_EK_NONE;
    if (p[1] != 3u)
        return BCM_EK_OTHER;                       /* not EAPOL-Key */
    ki = (unsigned)p[5] << 8 | p[6];
    ack = (ki & 0x0080u) != 0;
    mic = (ki & 0x0100u) != 0;
    if (!(ki & 0x0008u))
        return ack ? BCM_EK_G1 : (mic ? BCM_EK_G2 : BCM_EK_OTHER);
    if (ack)
        return mic ? BCM_EK_M3 : BCM_EK_M1;
    if (!mic)
        return BCM_EK_OTHER;
    if (ki & 0x0200u)
        return BCM_EK_M4;
    if (len >= 99u && p[97] == 0 && p[98] == 0)
        return BCM_EK_M4;                          /* no key data: message 4 */
    return BCM_EK_M2;
}

void bcm_hs_init(bcm_hs *h)
{
    if (h)
        memset(h, 0, sizeof(*h));
}

void bcm_hs_on_rx(bcm_hs *h, uint32_t cls)
{
    if (!h || cls == BCM_EK_NONE || cls == BCM_EK_OTHER)
        return;
    h->last_rx = cls;
    if (cls == BCM_EK_M1 || cls == BCM_EK_M3)
        h->m4_posted = 0;
}

void bcm_hs_on_tx(bcm_hs *h, uint32_t cls)
{
    if (h && cls == BCM_EK_M4)
        h->m4_posted = 1;
}

int bcm_hs_hold_pairwise(const bcm_hs *h)
{
    return h && h->last_rx == BCM_EK_M3 && !h->m4_posted;
}

void bcm_ktrace_init(bcm_ktrace *t)
{
    if (t)
        memset(t, 0, sizeof(*t));
}

void bcm_ktrace_add(bcm_ktrace *t, uint32_t kind, uint32_t cls, uint16_t aux, uint32_t ms)
{
    bcm_ktrace_ent *e;
    if (!t)
        return;
    if (t->n >= BCM_KTRACE_MAX) {
        t->dropped++;
        return;
    }
    e = &t->e[t->n++];
    e->kind = (uint8_t)kind;
    e->cls = (uint8_t)cls;
    e->aux = aux;
    e->ms = ms;
}

uint32_t bcm_wsec_key_kind(const uint8_t *k, size_t len)
{
    size_t i;
    if (!k || len < BCM_WSEC_KEY_LEN)
        return 0;
    if (le32(k + 4) == 0u)
        return BCM_KT_KEY_DELETE;
    for (i = 156; i < 162; i++)
        if (k[i])
            return BCM_KT_KEY_PAIRWISE;
    return BCM_KT_KEY_GROUP;
}

uint16_t bcm_fw_event_aux(uint32_t status, uint32_t reason, int bss_differs)
{
    return (uint16_t)((reason & 0xffu) | ((status & 0x7fu) << 8) | (bss_differs ? 0x8000u : 0u));
}

int bcm_bss_differs(const uint8_t *addr, const uint8_t joined[6])
{
    static const uint8_t zero[6] = {0};
    if (!addr || !joined || !memcmp(addr, zero, 6))
        return 0;
    return memcmp(addr, joined, 6) != 0;
}

int bcm_event_is_roam(uint32_t ev)
{
    return ev == BCM_E_REASSOC || ev == BCM_E_ROAM || ev == BCM_E_ROAM_PREP || ev == BCM_E_ROAM_START;
}

int bcm_extcap_btm(const uint8_t *ies, size_t len)
{
    const uint8_t *e = ies ? bcm_ie_find(ies, len, 127u) : NULL;
    if (!e)
        return 0;
    if (e[1] < 3u)
        return 1;
    return (e[2 + 2] & 0x08u) ? 2 : 1;
}

size_t bcm_join_order(const int32_t *rssi, const uint32_t *band, size_t n, uint8_t *order, size_t cap)
{
    size_t i, j;
    if (!rssi || !band || !order || n > cap || n > 255u)
        return 0;
    for (i = 0; i < n; i++) {
        uint8_t v = (uint8_t)i;
        int32_t sv = rssi[i] + (band[i] == BCM_JB_5G ? BCM_JOINPREF_5G_BOOST : 0);
        for (j = i; j > 0; j--) {
            uint8_t p = order[j - 1];
            int32_t sp = rssi[p] + (band[p] == BCM_JB_5G ? BCM_JOINPREF_5G_BOOST : 0);
            if (sp >= sv)
                break;                       /* stable: equal scores keep the host order */
            order[j] = p;
        }
        order[j] = v;
    }
    return n;
}

size_t bcm_teardown_key_slots(int peer_present, uint32_t *slots, size_t cap)
{
    size_t n = 0, need = peer_present ? 4u : 3u;
    uint32_t i;
    if (!slots || cap < need)
        return 0;
    if (peer_present)
        slots[n++] = BCM_KEY_SLOT_PEER;
    for (i = 1; i <= 3u; i++)
        slots[n++] = i;
    return n;
}

int bcm_rx_hold_opens(uint32_t event, uint32_t status, uint32_t flags)
{
    if (event == BCM_E_LINK)
        return (flags & BCM_EVENT_MSG_LINK) != 0;
    if (status != 0u)
        return 0;
    return event == BCM_E_ASSOC || event == BCM_E_REASSOC || event == BCM_E_SET_SSID;
}

void bcm_eapol_reset(bcm_eapol_pend *p)
{
    if (!p || p->pending == 0u)
        return;
    p->pending = 0;
    p->resets++;
}

size_t bcm_join_pref_default(uint8_t *out, size_t cap)
{
    static const uint8_t jp[8] = {4u, 2u, 8u, 1u, 1u, 2u, 0u, 0u};
    if (!out || cap < sizeof(jp))
        return 0;
    memcpy(out, jp, sizeof(jp));
    return sizeof(jp);
}

int bcm_var_step(uint32_t key, uint32_t *written)
{
    if (key == 1u) {
        *written = 1u;
        return BCM_VAR_APPLY;
    }
    if (*written) {
        *written = 0u;
        return BCM_VAR_RESTORE;
    }
    return BCM_VAR_NONE;
}

int bcm_fw_move_class(uint32_t ev, uint32_t status)
{
    if ((ev == BCM_E_ROAM || ev == BCM_E_REASSOC) && status == 0u)
        return 1;
    if (ev == BCM_E_ROAM_PREP || ev == BCM_E_ROAM_START)
        return 2;
    return 0;
}

int bcm_key_outcome(int is_delete, int ok)
{
    if (is_delete)
        return BCM_KEYOUT_DEL;
    return ok ? BCM_KEYOUT_ADD : BCM_KEYOUT_ADD_FAIL;
}

int bcm_scb_auth_due(uint32_t key, uint32_t pairwise, uint32_t group, uint32_t sent)
{
    return key == 1u && pairwise && group && !sent;
}

int bcm_scb_deauth_due(uint32_t sent)
{
    return sent ? 1 : 0;
}

int bcm_sta_info_flags(const uint8_t *b, uint32_t n, uint32_t *flags, uint32_t *ver, uint32_t *len)
{
    if (!b || n < 12u)
        return 0;
    *ver = (uint32_t)b[0] | (uint32_t)b[1] << 8;
    *len = (uint32_t)b[2] | (uint32_t)b[3] << 8;
    *flags = (uint32_t)b[8] | (uint32_t)b[9] << 8 | (uint32_t)b[10] << 16 | (uint32_t)b[11] << 24;
    return 1;
}

void bcm_scb_init(bcm_scb *m, uint32_t enabled)
{
    m->enabled = enabled ? 1u : 0u;
    m->inassoc = m->secure = m->ptk = m->gtk = m->sends = m->pending = m->authorized = m->fallback = 0;
    m->repairs = m->repairing = m->clear_run = 0;
}

uint32_t bcm_scb_event(bcm_scb *m, uint32_t ev)
{
    if (!m->enabled)
        return 0;
    switch (ev) {
    case BCM_SCBE_ASSOC_OPEN:
    case BCM_SCBE_ASSOC_SECURE:
        bcm_scb_init(m, 1);
        m->inassoc = 1;
        m->secure = ev == BCM_SCBE_ASSOC_SECURE;
        if (m->secure)
            return 0;
        m->sends = 1;
        m->pending = 1;
        return BCM_SCBA_SEND_AUTH;
    case BCM_SCBE_KEY_PTK:
    case BCM_SCBE_KEY_GTK:
        if (ev == BCM_SCBE_KEY_PTK)
            m->ptk = 1;
        else
            m->gtk = 1;
        if (m->inassoc && m->secure && m->ptk && m->gtk && m->sends == 0 && !m->authorized && !m->fallback) {
            m->sends = 1;
            m->pending = 1;
            return BCM_SCBA_SEND_AUTH;
        }
        return 0;
    case BCM_SCBE_AUTH_OK:
        if (m->pending) {
            m->pending = 0;
            m->repairing = 0;
            m->authorized = 1;
        }
        return 0;
    case BCM_SCBE_AUTH_FAIL:
        if (!m->pending)
            return 0;
        if (m->repairing) {
            m->pending = 0;
            m->repairing = 0;
            m->fallback = 1;
            return BCM_SCBA_FALLBACK;
        }
        if (m->sends < 2u) {
            m->sends++;
            return BCM_SCBA_SEND_AUTH;
        }
        m->pending = 0;
        m->fallback = 1;
        return BCM_SCBA_FALLBACK;
    case BCM_SCBE_AUTHO_LOST:
        if (!m->authorized || m->pending || m->fallback)
            return 0;
        if (m->repairs < BCM_SCB_MAX_REPAIRS) {
            m->repairs++;
            m->repairing = 1;
            m->pending = 1;
            return BCM_SCBA_SEND_AUTH;
        }
        m->fallback = 1;
        return BCM_SCBA_FALLBACK;
    case BCM_SCBE_DISASSOC: {
        uint32_t a = m->authorized ? BCM_SCBA_SEND_DEAUTH : 0u;
        bcm_scb_init(m, 1);
        return a;
    }
    default:
        return 0;
    }
}

uint32_t bcm_auth_mask(const uint32_t *v, uint32_t n)
{
    uint32_t m = 0, i;
    for (i = 0; v && i < n; i++)
        m |= v[i] < 31u ? 1u << v[i] : 0x80000000u;
    return m;
}

uint32_t bcm_cipher_mask16(const uint32_t *v, uint32_t n)
{
    uint32_t m = 0, i;
    for (i = 0; v && i < n; i++)
        m |= v[i] < 15u ? 1u << v[i] : 0x8000u;
    return m;
}

uint32_t bcm_conn_class(uint32_t psk, uint32_t open, uint32_t uc_ccmp, uint32_t uc_none, uint32_t mc_ccmp,
                        uint32_t mc_none)
{
    if (psk && uc_ccmp && mc_ccmp)
        return BCM_CONN_PSK;
    if (open && uc_none && mc_none && !psk && !uc_ccmp && !mc_ccmp)
        return BCM_CONN_OPEN;
    return BCM_CONN_REFUSED;
}

uint32_t bcm_scb_assoc_event(uint32_t conn_class)
{
    return conn_class == BCM_CONN_OPEN ? BCM_SCBE_ASSOC_OPEN : BCM_SCBE_ASSOC_SECURE;
}

uint32_t bcm_roam_engine_allowed(uint32_t scb_enabled, uint32_t want)
{
    return want && !scb_enabled ? 1u : 0u;
}

static uint32_t sta_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int bcm_sta_info_parse(const uint8_t *b, size_t len, bcm_sta_info *o)
{
    size_t have;
    memset(o, 0, sizeof(*o));
    if (!b || len < 52u)
        return -1;
    o->ver = (uint32_t)b[0] | (uint32_t)b[1] << 8;
    have = (size_t)((uint32_t)b[2] | (uint32_t)b[3] << 8);
    if (have > len)
        have = len;
    o->assoc = (sta_le32(b + 8) & 0x10u) ? 1u : 0u;
    o->stats = 0;
    if (o->ver >= 3u && have >= 84u) {
        o->stats = 1;
        o->tx_pkts = sta_le32(b + 52);
        o->tx_failures = sta_le32(b + 56);
        o->rx_ucast = sta_le32(b + 60);
        o->rx_mcast = sta_le32(b + 64);
        o->tx_kbps = sta_le32(b + 68);
        o->rx_kbps = sta_le32(b + 72);
        o->decrypt_ok = sta_le32(b + 76);
        o->decrypt_fail = sta_le32(b + 80);
    }
    if (o->ver >= 4u && have >= 96u) {
        o->tx_tot = sta_le32(b + 84);
        o->rx_tot = sta_le32(b + 88);
        o->tx_mcast = sta_le32(b + 92);
    }
    if (o->ver >= 4u && have >= 148u) {
        int32_t sum = 0, n = 0;
        unsigned i;
        for (i = 0; i < 4u; i++) {
            int32_t r = (int32_t)(int8_t)b[144u + i];
            if (r != 0) {
                sum += r;
                n++;
            }
        }
        if (n) {
            o->has_rssi = 1;
            o->rssi = sum / n;
        }
    }
    return 0;
}

void bcm_linkq_reset(bcm_linkq *l)
{
    memset(l, 0, sizeof(*l));
}

static int speed_moved(uint32_t was, uint32_t now)
{
    uint32_t d;
    if (now == 0u || now == was)
        return 0;
    if (was == 0u)
        return 1;
    d = now > was ? now - was : was - now;
    return (uint64_t)d * 10u >= (uint64_t)was;
}

int bcm_linkq_update(bcm_linkq *l, uint32_t q, uint32_t tx_kbps, uint32_t rx_kbps)
{
    int due;
    uint32_t dq = q > l->q ? q - l->q : l->q - q;
    /* 0.1.66.0 (review W1): never indicate a speed of 0.  0.1.67.0 (review R1): an unknown
     * direction takes the other one's speed (sta_info may keep rx_rate 0 on an idle link);
     * both unknown (now and before) = no indication */
    if (!rx_kbps && !l->rx)
        rx_kbps = tx_kbps ? tx_kbps : l->tx;
    if (!tx_kbps && !l->tx)
        tx_kbps = rx_kbps ? rx_kbps : l->rx;
    if (!(tx_kbps ? tx_kbps : l->tx) || !(rx_kbps ? rx_kbps : l->rx))
        return 0;
    due = !l->primed || dq > 5u || speed_moved(l->tx, tx_kbps) || speed_moved(l->rx, rx_kbps);
    if (!due)
        return 0;
    l->primed = 1;
    l->q = q;
    if (tx_kbps)
        l->tx = tx_kbps;
    if (rx_kbps)
        l->rx = rx_kbps;
    l->indicated++;
    return 1;
}

uint32_t bcm_bss_distinct(const uint8_t *macs, uint32_t n)
{
    uint32_t i, j, d = 0;
    if (!macs)
        return 0;
    for (i = 0; i < n; i++) {
        for (j = 0; j < i; j++)
            if (memcmp(macs + 6u * i, macs + 6u * j, 6) == 0)
                break;
        if (j == i)
            d++;
    }
    return d;
}

uint32_t bcm_scb_autho(bcm_scb *m, uint32_t readable, uint32_t set)
{
    if (!m->enabled || !m->authorized || !readable)
        return 0;
    if (set) {
        m->clear_run = 0;
        return 0;
    }
    if (++m->clear_run < BCM_SCB_AUTHO_DEBOUNCE)
        return 0;
    m->clear_run = 0;
    return bcm_scb_event(m, BCM_SCBE_AUTHO_LOST);
}

int bcm_o2_allow(bcm_o2 *o, uint32_t now_ms)
{
    uint32_t i, recent = 0;
    for (i = 0; i < BCM_O2_MAX; i++)
        if (o->at[i] && now_ms - o->at[i] < BCM_O2_WINDOW_MS)
            recent++;
    if (recent >= BCM_O2_MAX) {
        o->suppressed++;
        return 0;
    }
    o->at[o->next] = now_ms ? now_ms : 1u;
    o->next = (o->next + 1u) % BCM_O2_MAX;
    o->allowed++;
    return 1;
}
