/* SPDX-License-Identifier: MIT */
/* Host test of the W4 common pieces: flowring table, pktid maps, RX post accounting,
 * frame converters.  Addresses below are synthetic test values. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_flow.h"
#include "../bcm_frame.h"
#include "../bcm_msgbuf.h"
#include "../bcm_pktid.h"

static const uint8_t AP[6] = {0x02, 0, 0, 0, 0, 0x01};
static const uint8_t ME[6] = {0x02, 0, 0, 0, 0, 0x02};
static const uint8_t DST[6] = {0x02, 0, 0, 0, 0, 0x03};

static void test_flow(void)
{
    bcm_flow_table t;
    uint16_t a, b, c, d;
    unsigned p;
    bcm_flow_init(&t, 99);
    assert(t.n == BCM_FLOW_MAX);
    bcm_flow_init(&t, 4);
    /* prio2fifo as brcmfmac flowring.c */
    static const uint8_t want[8] = {0, 1, 1, 0, 2, 2, 3, 3};
    assert(memcmp(bcm_prio2fifo, want, 8) == 0);
    assert(bcm_flow_lookup(&t, 0, 0) == BCM_FLOW_INVALID);
    a = bcm_flow_create(&t, 0, 0, AP);
    assert(a == 0 && t.f[0].state == BCM_FLOW_CREATING && t.f[0].fifo == 0 && memcmp(t.f[0].da, AP, 6) == 0);
    /* station keying: prio 3 shares FIFO 0 with prio 0 -> same flow, no second create */
    assert(bcm_flow_lookup(&t, 3, 0) == a && bcm_flow_create(&t, 3, 0, AP) == BCM_FLOW_INVALID);
    b = bcm_flow_create(&t, 1, 0, AP);
    assert(b == 1 && bcm_flow_lookup(&t, 2, 0) == b && t.f[1].fifo == 1);
    assert(bcm_flow_create(&t, 8, 0, AP) == BCM_FLOW_INVALID && bcm_flow_lookup(&t, 8, 0) == BCM_FLOW_INVALID);
    assert(!bcm_flow_is_open(&t, a));
    assert(bcm_flow_create_done(&t, a, 0) == 0 && bcm_flow_is_open(&t, a));
    assert(bcm_flow_create_done(&t, a, 0) == -1 && t.bad_resp == 1);     /* duplicate completion */
    assert(bcm_flow_create_done(&t, b, -3) == 1 && t.f[b].state == BCM_FLOW_FREE && t.create_fail == 1);
    assert(bcm_flow_lookup(&t, 1, 0) == BCM_FLOW_INVALID);
    /* fill: FIFOs 1,2,3 -> slots 1,2,3, then full */
    b = bcm_flow_create(&t, 1, 0, AP);
    c = bcm_flow_create(&t, 4, 0, AP);
    d = bcm_flow_create(&t, 6, 0, AP);
    assert(b == 1 && c == 2 && d == 3);
    assert(bcm_flow_create(&t, 0, 1, AP) == BCM_FLOW_INVALID && t.full == 1);  /* ifidx 1, table full */
    /* delete paths */
    assert(bcm_flow_delete_done(&t, a, 0) == -1);                          /* not CLOSING */
    assert(bcm_flow_delete_begin(&t, a) == 0 && t.f[a].state == BCM_FLOW_CLOSING && !bcm_flow_is_open(&t, a));
    assert(bcm_flow_lookup(&t, 0, 0) == a);                                /* still owns the key */
    assert(bcm_flow_delete_done(&t, a, 0) == 0 && t.f[a].state == BCM_FLOW_FREE);
    assert(bcm_flow_delete_begin(&t, b) == 0 && bcm_flow_delete_done(&t, b, 5) == 1);
    assert(t.f[b].state == BCM_FLOW_LEAKED && t.delete_fail == 1);
    assert(bcm_flow_lookup(&t, 1, 0) == BCM_FLOW_INVALID);                 /* key released */
    a = bcm_flow_create(&t, 1, 0, AP);
    assert(a == 0);                                                         /* never the leaked slot */
    assert(bcm_flow_create(&t, 0, 0, AP) == BCM_FLOW_INVALID);              /* slots 0,2,3 used, 1 leaked */
    assert(bcm_flow_delete_begin(&t, 7) == -1 && bcm_flow_delete_begin(&t, b) == -1);
    /* ring id mapping */
    assert(bcm_flow_from_ring_id(&t, 2) == 0 && bcm_flow_from_ring_id(&t, 5) == 3);
    assert(bcm_flow_from_ring_id(&t, 1) == BCM_FLOW_INVALID && bcm_flow_from_ring_id(&t, 6) == BCM_FLOW_INVALID);
    for (p = 0; p < 8; p++)
        (void)bcm_flow_lookup(&t, (uint8_t)p, 0);
}

static unsigned drained;
static void drain_cb(void *arg, void *ctx, uint64_t addr, uint32_t len)
{
    (void)arg; (void)ctx; (void)addr; (void)len;
    drained++;
}

static void test_pktid(void)
{
    bcm_pktid_entry e[4];
    bcm_pktid_map m;
    uint32_t id[5], len;
    uint64_t addr;
    void *ctx;
    int x = 1, y = 2;
    assert(bcm_pktid_init(&m, e, 0) == -1);
    assert(bcm_pktid_init(&m, e, 4) == 0);
    assert(bcm_pktid_alloc(&m, &x, 0x1000, 2048, &id[0]) == 0 && id[0] == 0);
    assert(bcm_pktid_alloc(&m, &y, 0x2000, 100, &id[1]) == 0 && id[1] == 1);
    assert(bcm_pktid_alloc(&m, NULL, 0x3000, 1, &id[2]) == 0);
    assert(bcm_pktid_alloc(&m, NULL, 0x4000, 1, &id[3]) == 0);
    assert(bcm_pktid_alloc(&m, NULL, 0, 0, &id[4]) == -1 && m.alloc_fail == 1);
    assert(m.in_use == 4 && m.high_water == 4);
    assert(bcm_pktid_take(&m, 1, &ctx, &addr, &len) == 0 && ctx == &y && addr == 0x2000 && len == 100);
    assert(bcm_pktid_take(&m, 1, &ctx, &addr, &len) == -2 && m.not_in_use == 1);   /* duplicate */
    assert(bcm_pktid_take(&m, 4, NULL, NULL, NULL) == -1 && m.bad_id == 1);
    assert(bcm_pktid_take(&m, 0xffffffffu, NULL, NULL, NULL) == -1 && m.bad_id == 2);
    assert(bcm_pktid_take(&m, 0, &ctx, NULL, NULL) == 0 && ctx == &x);
    /* FIFO reuse: freed 1 then 0 -> next allocations 1 then 0 */
    assert(bcm_pktid_alloc(&m, NULL, 0, 0, &id[4]) == 0 && id[4] == 1);
    assert(bcm_pktid_alloc(&m, NULL, 0, 0, &id[4]) == 0 && id[4] == 0);
    assert(m.in_use == 4);
    /* TX wire id is id + 1 (bcm_mb_encode_tx_post); a TX_STATUS request_id 0 is invalid */
    {
        uint8_t s[48], eth[14] = {0};
        bcm_mb_completion c;
        bcm_mb_encode_tx_post(s, 48, 0, 3, 0, eth, 0, 0);
        bcm_mb_decode(s, &c);
        assert(c.request_id - 1u == 3);
    }
    assert(bcm_pktid_drain(&m, drain_cb, NULL) == 4 && drained == 4 && m.in_use == 0);
    assert(bcm_pktid_alloc(&m, NULL, 0, 0, &id[0]) == 0);
}

static void test_rxpost(void)
{
    bcm_rxpost r;
    bcm_rxpost_init(&r, 575, BCM_RXBUFPOST_THRESHOLD);
    assert(bcm_rxpost_need(&r) == 575);
    bcm_rxpost_posted(&r, 575);
    assert(bcm_rxpost_need(&r) == 0);
    bcm_rxpost_completed(&r, 31);
    assert(bcm_rxpost_need(&r) == 0);                     /* 544 > 575 - 32 */
    bcm_rxpost_completed(&r, 1);
    assert(bcm_rxpost_need(&r) == 32);                    /* 543 <= 543 */
    bcm_rxpost_posted(&r, 10);                            /* a partial post (no pktids) */
    assert(bcm_rxpost_need(&r) == 0);                     /* 553 > 543 */
    bcm_rxpost_completed(&r, 600);
    assert(r.posted == 0 && r.underflow == 47 && bcm_rxpost_need(&r) == 575);
    bcm_rxpost_init(&r, 8, 32);
    assert(r.threshold == 8 && bcm_rxpost_need(&r) == 8);
}

static size_t mk80211(uint8_t *f, int qos, const uint8_t *snap_oui, uint16_t type, size_t payload)
{
    size_t h = qos ? 26 : 24, i;
    memset(f, 0, 64);
    f[0] = qos ? 0x88 : 0x08;
    f[1] = 0x01;                     /* ToDS */
    memcpy(f + 4, AP, 6);
    memcpy(f + 10, ME, 6);
    memcpy(f + 16, DST, 6);
    if (qos)
        f[24] = 6;                   /* TID 6 */
    if (snap_oui) {
        f[h] = 0xaa; f[h + 1] = 0xaa; f[h + 2] = 0x03;
        memcpy(f + h + 3, snap_oui, 3);
        f[h + 6] = (uint8_t)(type >> 8); f[h + 7] = (uint8_t)type;
        h += 8;
    }
    for (i = 0; i < payload; i++)
        f[h + i] = (uint8_t)i;
    return h + payload;
}

static void test_frame(void)
{
    static const uint8_t rfc1042[3] = {0, 0, 0}, tunnel[3] = {0, 0, 0xf8}, other[3] = {0, 0x10, 0x18};
    uint8_t f[2200], buf[256];
    bcm_tx_frame t;
    size_t n, off, len;
    /* non-QoS RFC 1042 IPv4 */
    n = mk80211(f, 0, rfc1042, 0x0800, 40);
    assert(bcm_frame_classify(f, n) == BCM_FC_80211_DATA && bcm_frame_has_snap(f, n));
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0);
    assert(memcmp(t.eth, DST, 6) == 0 && memcmp(t.eth + 6, ME, 6) == 0 && t.eth[12] == 0x08 && t.eth[13] == 0);
    assert(t.payload_off == 32 && t.payload_len == 40 && t.prio == 0 && t.snap == 1 && f[t.payload_off + 5] == 5);
    /* QoS EAPOL: prio from TID, header 26 */
    n = mk80211(f, 1, rfc1042, BCM_ETHERTYPE_EAPOL, 99);
    assert(bcm_frame_classify(f, n) == BCM_FC_80211_QOS);
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.prio == 6 && t.payload_off == 34 && t.ethertype == 0x888e);
    /* QoS + Order: HT control adds 4 */
    memmove(f + 30, f + 26, n - 26);
    memset(f + 26, 0, 4);
    n += 4;
    f[1] |= 0x80;
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.payload_off == 38 && t.snap == 1 && t.payload_len == 99);
    /* bridge tunnel stripped; RFC 1042 IPX/AARP kept as 802.3 length frames */
    n = mk80211(f, 0, tunnel, BCM_ETHERTYPE_IPX, 20);
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.snap == 1 && t.ethertype == 0x8137 && t.payload_off == 32);
    n = mk80211(f, 0, rfc1042, BCM_ETHERTYPE_AARP, 20);
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.snap == 0 && t.payload_off == 24);
    assert(t.eth[12] == 0 && t.eth[13] == 28);                           /* LLC 8 + 20 */
    n = mk80211(f, 0, other, 0x1234, 20);                                 /* SNAP, other OUI */
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.snap == 0 && t.eth[13] == 28);
    n = mk80211(f, 0, NULL, 0, 10);                                       /* no LLC/SNAP */
    assert(!bcm_frame_has_snap(f, n));
    assert(bcm_frame_tx_from_80211(f, n, &t) == 0 && t.snap == 0 && t.payload_off == 24 && t.payload_len == 10);
    /* rejections */
    n = mk80211(f, 0, rfc1042, 0x0800, 40);
    assert(bcm_frame_tx_from_80211(f, 23, &t) == BCM_FRAME_ESHORT);
    f[1] = 0x02;
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_EDS);           /* FromDS */
    f[1] = 0x03;
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_EDS);           /* 4-address */
    f[1] = 0x41;
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_EPROTECTED);
    f[1] = 0x01; f[0] = 0x48;                                             /* null data */
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_ENOTDATA);
    f[0] = 0x80;                                                          /* beacon */
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_ENOTDATA && bcm_frame_classify(f, n) != BCM_FC_80211_DATA);
    n = mk80211(f, 0, rfc1042, 0x0800, 2048 - 14 + 1);
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_ETOOBIG);
    n = mk80211(f, 0, NULL, 0, 1501);
    assert(bcm_frame_tx_from_80211(f, n, &t) == BCM_FRAME_ETOOBIG);
    /* an Ethernet frame on the TX queue classifies as Ethernet */
    memcpy(f, DST, 6); memcpy(f + 6, ME, 6); f[12] = 0x08; f[13] = 0x00;
    assert(bcm_frame_classify(f, 60) == BCM_FC_ETHERNET && bcm_frame_classify(f, 13) == BCM_FC_UNKNOWN);

    /* RX: Ethernet II -> FromDS data + RFC 1042, in place, ending at the same byte */
    memset(buf, 0xee, sizeof(buf));
    off = 64;
    memcpy(buf + off, ME, 6); memcpy(buf + off + 6, DST, 6); buf[off + 12] = 0x86; buf[off + 13] = 0xdd;
    memset(buf + off + 14, 0x77, 50);
    assert(bcm_frame_rx_rewrite(buf, sizeof(buf), off, 64, AP, &off, &len) == 0);
    assert(off == 64 + 14 - 32 && len == 50 + 32);
    assert(buf[off] == 0x08 && buf[off + 1] == 0x02);
    assert(memcmp(buf + off + 4, ME, 6) == 0 && memcmp(buf + off + 10, AP, 6) == 0 && memcmp(buf + off + 16, DST, 6) == 0);
    assert(buf[off + 24] == 0xaa && buf[off + 27] == 0 && buf[off + 29] == 0 && buf[off + 30] == 0x86 && buf[off + 31] == 0xdd);
    assert(buf[off + 32] == 0x77 && buf[off + len - 1] == 0x77 && buf[off - 1] == 0xee);
    /* round trip through the TX converter after flipping to ToDS */
    {
        uint8_t g[128];
        memcpy(g, buf + off, len);
        g[1] = 0x01;
        assert(bcm_frame_tx_from_80211(g, len, &t) == 0 && t.ethertype == 0x86dd && t.payload_len == 50);
    }
    /* IPX from Ethernet -> bridge tunnel; 802.3 length frame -> no SNAP, 24-byte header */
    {
        uint8_t eth[14], h[32];
        memcpy(eth, ME, 6); memcpy(eth + 6, DST, 6); eth[12] = 0x81; eth[13] = 0x37;
        assert(bcm_frame_rx_80211_hdr(eth, AP, h, sizeof(h)) == 32 && h[29] == 0xf8);
        assert(bcm_frame_rx_80211_hdr(eth, AP, h, 31) == 0);
        eth[12] = 0x00; eth[13] = 0x40;
        assert(bcm_frame_rx_80211_hdr(eth, AP, h, sizeof(h)) == 24);
    }
    /* headroom and bounds */
    assert(bcm_frame_rx_rewrite(buf, sizeof(buf), 17, 64, AP, &off, &len) == -1);  /* 17 + 14 < 32 */
    assert(bcm_frame_rx_rewrite(buf, sizeof(buf), BCM_FRAME_RX_HEADROOM, 64, AP, &off, &len) == 0 && off == 0);
    assert(bcm_frame_rx_rewrite(buf, sizeof(buf), 200, 64, AP, &off, &len) == -1);  /* beyond buf */
    assert(bcm_frame_rx_rewrite(buf, sizeof(buf), 64, 13, AP, &off, &len) == -1);
}

/* 0.1.76.0: a sender that always has 1500-byte packets, a radio that sends aggregates of up to 128 and reports each
 * at its end.  Returns the longest wait after the first 100 ms; *depth = most packets waiting */
static uint32_t txq_link(uint32_t mbit, int deep, uint32_t *depth)
{
    static bcm_txq q;
    static uint32_t fifo[4096];
    uint32_t head = 0, tail = 0, now = 1000, slot = 0, i, worst = 0, rounds;
    bcm_txq_reset(&q);
    *depth = 0;
    for (rounds = 0; rounds < 4000 && now < 3000000u; rounds++) {
        uint32_t n;
        while (q.pkts < BCM_TXQ_SLOTS - 1u && (deep ? bcm_txq_admit(&q, now) : q.pkts < BCM_TXQ_FLOOR)) {
            while (q.len[slot % BCM_TXQ_SLOTS])
                slot++;
            bcm_txq_post(&q, slot % BCM_TXQ_SLOTS, 1500, now);
            fifo[tail++ % 4096] = slot++ % BCM_TXQ_SLOTS;
        }
        if (q.pkts > *depth)
            *depth = q.pkts;
        n = tail - head < 128u ? tail - head : 128u;
        assert(n);                                            /* never stops for good */
        now += n * 1500u * 8u / mbit;
        for (i = 0; i < n; i++) {
            uint32_t s = fifo[head++ % 4096], w = now - q.at[s];
            if (now > 100000u && w > worst)
                worst = w;
            bcm_txq_done(&q, s, now);
        }
    }
    return worst;
}

int main(void)
{
    test_flow();
    test_pktid();
    test_rxpost();
    test_frame();
    /* W5 fallback switch WlanTxFormat: Ethernet II input (EXP2532 bench review) */
    {
        uint8_t ef[14 + 60];
        bcm_tx_frame et;
        memset(ef, 0, sizeof(ef));
        memcpy(ef, "\x02\xaa\xbb\xcc\xdd\xee\x02\x11\x22\x33\x44\x55", 12);
        ef[12] = 0x88; ef[13] = 0x8e;
        assert(bcm_frame_tx_from_eth(ef, sizeof(ef), &et) == 0);
        assert(memcmp(et.eth, ef, 14) == 0 && et.payload_off == 14 && et.payload_len == 60 && et.prio == 0 &&
               et.snap == 1 && et.ethertype == 0x888e);
        ef[12] = 0x00; ef[13] = 60;                    /* 802.3 length frame */
        assert(bcm_frame_tx_from_eth(ef, sizeof(ef), &et) == 0 && et.snap == 0 && et.ethertype == 0);
        assert(bcm_frame_tx_from_eth(ef, 13, &et) == BCM_FRAME_ESHORT);
        assert(bcm_frame_tx_from_eth(NULL, 20, &et) == BCM_FRAME_ESHORT);
    }
    /* 0.1.30.0 M1: class of a ring's first DA (never the address itself) */
    {
        const uint8_t ap[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
        const uint8_t gw[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x56};
        const uint8_t bc[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const uint8_t mc[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0x01};
        assert(bcm_flow_da_class(ap, ap) == BCM_DA_AP);
        assert(bcm_flow_da_class(gw, ap) == BCM_DA_OTHER);
        assert(bcm_flow_da_class(bc, ap) == BCM_DA_GROUP);
        assert(bcm_flow_da_class(mc, ap) == BCM_DA_GROUP);
    }

    /* 0.1.31.0 FlowPrioMap: the create tid per FIFO - AC mode the FIFO (brcmfmac), TID mode
     * the representative TID macOS sends (BE 0, BK 1, VI 5, VO 6) */
    {
        static const uint8_t tid[4] = {0, 1, 5, 6};
        uint8_t f;
        for (f = 0; f < 4; f++) {
            assert(bcm_flow_create_tid(f, 0) == f);
            assert(bcm_flow_create_tid(f, 1) == tid[f]);
        }
        assert(bcm_flow_create_tid(bcm_prio2fifo[0], 1) == 0);   /* BE ping: unchanged */
        assert(bcm_flow_create_tid(bcm_prio2fifo[5], 1) == 5);
        assert(bcm_flow_create_tid(bcm_prio2fifo[7], 1) == 6);
        assert(bcm_flow_create_tid(9, 1) == 9 && bcm_flow_create_tid(9, 0) == 9); /* out of range: as given */
    }

    /* 0.1.76.0: doorbell per batch (brcmfmac: 32, then 96), urgent frames at once; a sender blocked on the pool or
     * the ring goes on when a useful batch fits, and always when everything has come back */
    {
        uint32_t n, bells = 0, un = 0;
        assert(bcm_tx_bell_key(0xffffffffu) == 1 && bcm_tx_bell_key(0) == 1 && bcm_tx_bell_key(97) == 1);   /* as before */
        assert(bcm_tx_bell_key(1) == 1 && bcm_tx_bell_key(96) == 96);
        assert(bcm_tx_bell_due(1, 1, 0) && !bcm_tx_bell_due(32, 31, 0) && bcm_tx_bell_due(32, 32, 0));
        assert(bcm_tx_bell_due(32, 1, 1));
        for (n = 0; n < 255; n++)
            if (bcm_tx_bell_due(32, ++un, 0)) {
                bells++;
                un = 0;
            }
        assert(bells == 7 && un == 31);                       /* the end of the pass rings for the rest */
        {
            uint32_t batch, burst;                            /* no burst ends with a packet not told */
            for (batch = 1; batch <= BCM_TX_BELL_MAX; batch++)
                for (burst = 1; burst <= 600; burst++) {
                    uint32_t told = 0, posted = 0, u = 0;
                    while (posted < burst) {
                        posted++;
                        if (bcm_tx_bell_due(batch, ++u, 0)) {
                            told = posted;
                            u = 0;
                        }
                        assert(posted - told < batch);
                    }
                    if (u)                                    /* BcmTxFlush */
                        told = posted;
                    assert(told == burst);
                }
        }
        assert(!bcm_tx_room(0, 512, 511, 512) && !bcm_tx_room(31, 512, 511, 512) && bcm_tx_room(32, 512, 511, 512));
        assert(!bcm_tx_room(512, 512, 31, 512) && bcm_tx_room(512, 512, 32, 512));
        assert(bcm_tx_room(16, 16, 15, 16));                  /* small pool and ring: all back is enough */
    }

    /* 0.1.76.0: how much may wait.  Up to today's 255 packets always; more only while the measured rate empties it
     * within 20 ms and the radio is reporting */
    {
        static const uint32_t rate[] = {1, 6, 24, 54, 100, 150, 200, 300, 450, 600, 900};
        static bcm_txq q;
        uint32_t k, d0, d1, w0, w1, p, b, r, age;
        for (k = 0; k < sizeof(rate) / sizeof(rate[0]); k++) {
            w0 = txq_link(rate[k], 0, &d0);
            w1 = txq_link(rate[k], 1, &d1);
            assert(d0 == BCM_TXQ_FLOOR && d1 >= d0);
            assert(w1 <= (w0 > BCM_TXQ_WAIT_US ? w0 : BCM_TXQ_WAIT_US) + 128u * 1500u * 8u / rate[k]);
            if (rate[k] <= 100)
                assert(d1 == d0 && w1 == w0);                 /* a slow link: exactly as today */
            if (rate[k] >= 300)
                assert(d1 >= 400);
        }
        /* a radio that stops reporting gets nothing beyond today's depth */
        bcm_txq_reset(&q);
        for (p = 0; p < 300; p++)
            bcm_txq_post(&q, p, 1500, 1000);
        q.rate = 100000;
        q.last_us = 1000;
        assert(bcm_txq_admit(&q, 1000 + BCM_TXQ_WAIT_US) && !bcm_txq_admit(&q, 1001 + BCM_TXQ_WAIT_US));
        /* "room" must mean that the next packet is taken, or the sender spins */
        for (p = 0; p < BCM_TXQ_SLOTS; p++)
            for (b = 0; b < 800000; b += 40000)
                for (r = 0; r < 80000; r += 5000)
                    for (age = 0; age < 40000; age += 10000) {
                        q.pkts = p;
                        q.bytes = b;
                        q.rate = r;
                        q.last_us = 5;
                        if (bcm_txq_room(&q, 5 + age))
                            assert(bcm_txq_admit(&q, 5 + age));
                        if (!p)
                            assert(bcm_txq_room(&q, 5 + age));
                    }
        /* deleted rings: what never reports is forgotten, late reports and double ones change nothing */
        bcm_txq_reset(&q);
        for (p = 0; p < 255; p++)
            bcm_txq_post(&q, p, 1500, 10);
        assert(!bcm_txq_admit(&q, 20));
        bcm_txq_forget(&q);
        assert(q.pkts == 0 && q.bytes == 0 && bcm_txq_room(&q, 20));
        bcm_txq_done(&q, 3, 30);
        bcm_txq_done(&q, BCM_TXQ_SLOTS, 30);
        assert(q.pkts == 0 && q.bytes == 0);
        /* the microsecond clock wraps */
        bcm_txq_post(&q, 1, 1500, 0xfffffff0u);
        bcm_txq_done(&q, 1, 0x10u);
        assert(q.wait_max_us == 0x20u);
    }

    printf("test_bcm_w4: all tests passed\n");
    return 0;
}
