/* SPDX-License-Identifier: MIT */
/* See bcm_frame.h for contracts and behaviour references. */
#include "bcm_frame.h"

#define FC1_TODS      0x01u
#define FC1_FROMDS    0x02u
#define FC1_PROTECTED 0x40u
#define FC1_ORDER     0x80u

static void cp(uint8_t *d, const uint8_t *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        d[i] = s[i];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((unsigned)p[0] << 8 | p[1]);
}

/* data frame header length (24, +2 QoS, +4 HT control with QoS+Order), 0 if not data */
static size_t data_hdrlen(const uint8_t *f, size_t len)
{
    size_t h = 24;
    if (len < 24 || ((f[0] >> 2) & 3u) != 2u || (f[0] & 3u) != 0u)
        return 0;
    if ((f[1] & (FC1_TODS | FC1_FROMDS)) == (FC1_TODS | FC1_FROMDS))
        h += 6;
    if (f[0] & 0x80u) {        /* QoS subtype bit */
        h += 2;
        if (f[1] & FC1_ORDER)
            h += 4;
    }
    return h;
}

static int snap_kind(const uint8_t *llc, size_t avail, uint16_t *type)
{
    if (avail < 8 || llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03)
        return 0;
    *type = be16(llc + 6);
    if (llc[3] == 0 && llc[4] == 0 && llc[5] == 0)
        return (*type == BCM_ETHERTYPE_IPX || *type == BCM_ETHERTYPE_AARP) ? 0 : 1;
    if (llc[3] == 0 && llc[4] == 0 && llc[5] == 0xf8)
        return 1;
    return 0;
}

int bcm_frame_tx_from_eth(const uint8_t *f, size_t len, bcm_tx_frame *out)
{
    uint16_t t;
    if (!f || !out || len < 14u)
        return BCM_FRAME_ESHORT;
    if (len - 14u > BCM_FRAME_TX_MAX_PAYLOAD)
        return BCM_FRAME_ETOOBIG;
    cp(out->eth, f, 14);
    t = (uint16_t)(((unsigned)f[12] << 8) | f[13]);
    out->snap = t >= 0x0600u ? 1u : 0u;
    out->ethertype = t >= 0x0600u ? t : 0u;
    out->prio = 0;
    out->payload_off = 14u;
    out->payload_len = (uint32_t)(len - 14u);
    return 0;
}

int bcm_frame_tx_from_80211(const uint8_t *f, size_t len, bcm_tx_frame *out)
{
    size_t h;
    uint16_t type = 0;
    if (!f || !out || len < 24)
        return BCM_FRAME_ESHORT;
    h = data_hdrlen(f, len);
    if (!h || (f[0] & 0x40u))   /* not data, or a null-data subtype */
        return BCM_FRAME_ENOTDATA;
    if ((f[1] & (FC1_TODS | FC1_FROMDS)) != FC1_TODS)
        return BCM_FRAME_EDS;
    if (f[1] & FC1_PROTECTED)
        return BCM_FRAME_EPROTECTED;
    if (len < h)
        return BCM_FRAME_ESHORT;
    cp(out->eth, f + 16, 6);            /* DA = addr3 */
    cp(out->eth + 6, f + 10, 6);        /* SA = addr2 */
    out->prio = 0;
    if (f[0] & 0x80u)
        out->prio = (uint8_t)(f[24] & 7u);
    if (snap_kind(f + h, len - h, &type)) {
        out->snap = 1;
        out->ethertype = type;
        out->eth[12] = (uint8_t)(type >> 8);
        out->eth[13] = (uint8_t)type;
        out->payload_off = (uint32_t)(h + 8);
    } else {
        size_t l = len - h;
        if (l > 1500u)
            return BCM_FRAME_ETOOBIG;
        out->snap = 0;
        out->ethertype = 0;
        out->eth[12] = (uint8_t)(l >> 8);
        out->eth[13] = (uint8_t)l;
        out->payload_off = (uint32_t)h;
    }
    out->payload_len = (uint32_t)(len - out->payload_off);
    if (out->payload_len > BCM_FRAME_TX_MAX_PAYLOAD)
        return BCM_FRAME_ETOOBIG;
    return 0;
}

size_t bcm_frame_rx_80211_hdr(const uint8_t eth[14], const uint8_t bssid[6], uint8_t *out, size_t cap)
{
    uint16_t type = be16(eth + 12);
    size_t n = type >= 0x0600u ? 32u : 24u;
    size_t i;
    if (!out || cap < n)
        return 0;
    for (i = 0; i < n; i++)
        out[i] = 0;
    out[0] = 0x08;                      /* data */
    out[1] = FC1_FROMDS;
    cp(out + 4, eth, 6);                /* addr1 = DA */
    cp(out + 10, bssid, 6);             /* addr2 = BSSID */
    cp(out + 16, eth + 6, 6);           /* addr3 = SA */
    if (n == 32u) {
        out[24] = 0xaa;
        out[25] = 0xaa;
        out[26] = 0x03;
        out[29] = (type == BCM_ETHERTYPE_IPX || type == BCM_ETHERTYPE_AARP) ? 0xf8 : 0x00;
        out[30] = eth[12];
        out[31] = eth[13];
    }
    return n;
}

int bcm_frame_rx_rewrite(uint8_t *buf, size_t buflen, size_t eth_off, size_t frame_len,
                         const uint8_t bssid[6], size_t *new_off, size_t *new_len)
{
    uint8_t eth[14], hdr[32];
    size_t n, payload_off;
    if (!buf || frame_len < 14 || eth_off > buflen || frame_len > buflen - eth_off)
        return -1;
    cp(eth, buf + eth_off, 14);
    n = bcm_frame_rx_80211_hdr(eth, bssid, hdr, sizeof(hdr));
    payload_off = eth_off + 14;
    if (n == 0 || payload_off < n)
        return -1;
    cp(buf + payload_off - n, hdr, n);
    *new_off = payload_off - n;
    *new_len = frame_len - 14 + n;
    return 0;
}

int bcm_frame_classify(const uint8_t *f, size_t len)
{
    if (!f || len < 14)
        return BCM_FC_UNKNOWN;
    if (len >= 24 && (f[0] == 0x08 || f[0] == 0x88) && (f[1] & (FC1_TODS | FC1_FROMDS)) == FC1_TODS)
        return f[0] == 0x88 ? BCM_FC_80211_QOS : BCM_FC_80211_DATA;
    if (be16(f + 12) >= 0x0600u)
        return BCM_FC_ETHERNET;
    return BCM_FC_UNKNOWN;
}

int bcm_frame_has_snap(const uint8_t *f, size_t len)
{
    size_t h = f ? data_hdrlen(f, len) : 0;
    if (!h || len < h + 8)
        return 0;
    return f[h] == 0xaa && f[h + 1] == 0xaa && f[h + 2] == 0x03;
}
