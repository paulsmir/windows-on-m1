/* SPDX-License-Identifier: MIT */
/* Host test of bcm_msgbuf.c: layout, ring index rules, message encodings. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_msgbuf.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }

/* W4: msgbuf.c data-path structs mirrored field for field (natural alignment, as the
 * kernel structs carry no __packed); offsetof() proves the encoder/decoder offsets. */
struct m_hdr { uint8_t msgtype, ifidx, flags, rsvd0; uint32_t request_id; };
struct m_addr { uint32_t low, high; };
struct m_compl { uint16_t status, flow_ring_id; };
struct m_tx_msghdr { struct m_hdr msg; uint8_t txhdr[14]; uint8_t flags, seg_cnt;
                     struct m_addr metadata_buf_addr, data_buf_addr;
                     uint16_t metadata_buf_len, data_len; uint32_t rsvd0; };
struct m_rx_bufpost { struct m_hdr msg; uint16_t metadata_buf_len, data_buf_len; uint32_t rsvd0;
                      struct m_addr metadata_buf_addr, data_buf_addr; };
struct m_tx_status { struct m_hdr msg; struct m_compl compl_hdr; uint16_t metadata_len, tx_status; };
struct m_rx_complete { struct m_hdr msg; struct m_compl compl_hdr; uint16_t metadata_len, data_len,
                       data_offset, flags; uint32_t rx_status_0, rx_status_1, rsvd0; };
struct m_flow_create { struct m_hdr msg; uint8_t da[6], sa[6]; uint8_t tid, if_flags;
                       uint16_t flow_ring_id; uint8_t tc, priority; uint16_t int_vector,
                       max_items, len_item; struct m_addr flow_ring_addr; };
struct m_flow_delete { struct m_hdr msg; uint16_t flow_ring_id, reason; uint32_t rsvd0[7]; };
struct m_flow_resp { struct m_hdr msg; struct m_compl compl_hdr; uint32_t rsvd0[3]; };

static void test_w4_codecs(void)
{
    uint8_t s[64], eth[14];
    bcm_mb_completion c;
    unsigned i;
    /* sizes as the doc table (W4_DATAPATH.md 2) */
    assert(sizeof(struct m_tx_msghdr) == 48 && sizeof(struct m_rx_bufpost) == 32);
    assert(sizeof(struct m_tx_status) == 16 && sizeof(struct m_rx_complete) == 32);
    assert(sizeof(struct m_flow_create) == 40 && sizeof(struct m_flow_delete) == 40);
    assert(sizeof(struct m_flow_resp) == 24);

    for (i = 0; i < 14; i++)
        eth[i] = (uint8_t)(0xa0 + i);
    memset(s, 0x5a, sizeof(s));
    bcm_mb_encode_tx_post(s, BCM_FLOWRING_ITEMSIZE, 0, 41, 6, eth, 0x123456789abcull, 1486);
    assert(s[offsetof(struct m_tx_msghdr, msg.msgtype)] == 0x0f && s[1] == 0);
    assert(rd32(s + offsetof(struct m_tx_msghdr, msg.request_id)) == 42);      /* pktid + 1 */
    assert(memcmp(s + offsetof(struct m_tx_msghdr, txhdr), eth, 14) == 0);
    assert(s[offsetof(struct m_tx_msghdr, flags)] == (0x01 | 6 << 5));
    assert(s[offsetof(struct m_tx_msghdr, seg_cnt)] == 1);
    assert(rd32(s + offsetof(struct m_tx_msghdr, data_buf_addr.low)) == 0x56789abcu);
    assert(rd32(s + offsetof(struct m_tx_msghdr, data_buf_addr.high)) == 0x1234u);
    assert(rd16(s + offsetof(struct m_tx_msghdr, data_len)) == 1486);
    assert(rd32(s + offsetof(struct m_tx_msghdr, metadata_buf_addr.low)) == 0);
    assert(rd16(s + offsetof(struct m_tx_msghdr, metadata_buf_len)) == 0);
    assert(s[48] == 0x5a);                                                       /* item bound */
    bcm_mb_encode_tx_post(s, 48, 1, 7, 9, eth, 0, 0);                            /* prio masked to 3 bits */
    assert(s[22] == (0x01 | 1 << 5) && s[1] == 1);

    memset(s, 0x5a, sizeof(s));
    bcm_mb_encode_rxbuf_post(s, 32, 2047, 0xfedc00001000ull, 2048);
    assert(s[0] == 0x11 && rd32(s + offsetof(struct m_rx_bufpost, msg.request_id)) == 2047);
    assert(rd16(s + offsetof(struct m_rx_bufpost, data_buf_len)) == 2048);
    assert(rd32(s + offsetof(struct m_rx_bufpost, data_buf_addr.low)) == 0x1000u);
    assert(rd32(s + offsetof(struct m_rx_bufpost, data_buf_addr.high)) == 0xfedcu);
    assert(rd16(s + offsetof(struct m_rx_bufpost, metadata_buf_len)) == 0 && s[32] == 0x5a);

    memset(s, 0x5a, sizeof(s));
    bcm_mb_encode_flow_create(s, 40, 0, 3, eth, eth + 6, 2, 0x80001000ull);
    assert(s[0] == 0x03 && rd32(s + 4) == 0);
    assert(memcmp(s + offsetof(struct m_flow_create, da), eth, 6) == 0);
    assert(memcmp(s + offsetof(struct m_flow_create, sa), eth + 6, 6) == 0);
    assert(s[offsetof(struct m_flow_create, tid)] == 2 && s[offsetof(struct m_flow_create, if_flags)] == 0);
    assert(rd16(s + offsetof(struct m_flow_create, flow_ring_id)) == 5);        /* flowid + 2 */
    assert(rd16(s + offsetof(struct m_flow_create, max_items)) == 512);
    assert(rd16(s + offsetof(struct m_flow_create, len_item)) == 48);
    assert(rd32(s + offsetof(struct m_flow_create, flow_ring_addr.low)) == 0x80001000u);
    assert(rd16(s + offsetof(struct m_flow_create, int_vector)) == 0 && s[40] == 0x5a);

    memset(s, 0x5a, sizeof(s));
    bcm_mb_encode_flow_delete(s, 40, 0, 3);
    assert(s[0] == 0x05 && rd16(s + offsetof(struct m_flow_delete, flow_ring_id)) == 5);
    assert(rd16(s + offsetof(struct m_flow_delete, reason)) == 0 && s[39] == 0 && s[40] == 0x5a);

    /* completions */
    memset(s, 0, sizeof(s));
    s[0] = 0x10; s[1] = 0; s[4] = 42;                                           /* request_id = pktid + 1 */
    s[offsetof(struct m_tx_status, compl_hdr.flow_ring_id)] = 5;
    s[offsetof(struct m_tx_status, tx_status)] = 3;
    bcm_mb_decode(s, &c);
    assert(c.msgtype == 0x10 && c.request_id == 42 && c.flow_ring_id == 5 && c.tx_status == 3 && c.status == 0);
    memset(s, 0, sizeof(s));
    s[0] = 0x12; s[4] = 0x34; s[5] = 0x02;
    s[offsetof(struct m_rx_complete, data_len)] = 0xdc; s[offsetof(struct m_rx_complete, data_len) + 1] = 0x05;
    s[offsetof(struct m_rx_complete, data_offset)] = 4;
    s[offsetof(struct m_rx_complete, flags)] = 0x01;
    bcm_mb_decode(s, &c);
    assert(c.request_id == 0x234 && c.data_len == 1500 && c.data_offset == 4 && c.flags == 1 && c.tx_status == 0);
    memset(s, 0, sizeof(s));
    s[0] = 0x04; s[offsetof(struct m_flow_resp, compl_hdr.status)] = 0xfe; s[9] = 0xff;
    s[offsetof(struct m_flow_resp, compl_hdr.flow_ring_id)] = 6;
    bcm_mb_decode(s, &c);
    assert(c.status == -2 && c.flow_ring_id == 6);
    s[0] = 0x06; s[8] = 0; s[9] = 0;
    bcm_mb_decode(s, &c);
    assert(c.status == 0 && c.flow_ring_id == 6 && c.data_len == 0);
}

static void test_w4_flowring_geometry(void)
{
    bcm_mb_layout l;
    bcm_mb_ring f;
    assert(bcm_mb_make_layout(7, &l) == 0);
    assert(bcm_mb_flowring_init(&l, 0, 0, &f) == -1);            /* no index mode yet */
    /* EXP2516: max_flow 40, max_sub 43, max_compl 6, 4-byte DMA indices */
    assert(bcm_mb_set_dma_indices(&l, 43, 6, 4) == 0);
    bcm_mb_set_max_flow(&l, 40);
    assert(bcm_mb_flowring_init(&l, 0, 0x1000, &f) == 0);
    /* flowring 0 = slot 2, after CTRL_SUBMIT (0) and RXPOST_SUBMIT (1) */
    assert(l.ring[BCM_RING_CTRL_SUBMIT].w_idx_addr == 0 && l.ring[BCM_RING_RXPOST_SUBMIT].w_idx_addr == 4);
    assert(f.w_idx_addr == 8 && f.r_idx_addr == 43 * 4 + 8);
    assert(f.max_item == 512 && f.item_size == 48 && f.buf_off == 0x1000 && f.w == 0 && f.r == 0);
    assert(bcm_mb_flowring_init(&l, 39, 0, &f) == 0 && f.w_idx_addr == 41 * 4);
    assert(bcm_mb_flowring_init(&l, 40, 0, &f) == -1);            /* beyond max_flow */
    bcm_mb_set_max_flow(&l, 41);
    assert(bcm_mb_flowring_init(&l, 40, 0, &f) == 0);             /* slot 42 < 43 */
    bcm_mb_set_max_flow(&l, 42);
    assert(bcm_mb_flowring_init(&l, 41, 0, &f) == -1);            /* slot 43 outside the block */
    /* the D2H blocks follow the H2D ones and do not overlap flowring slots */
    assert(l.idx_d2h_w == 2 * 43 * 4);
    /* TCM indices: 4 bytes per slot from the TCM block pointers */
    bcm_mb_set_tcm_indices(&l, 0x1000, 0x2000, 0x3000, 0x4000);
    bcm_mb_set_max_flow(&l, 40);
    assert(bcm_mb_flowring_init(&l, 3, 0, &f) == 0 && f.w_idx_addr == 0x1000 + 4 * 5 && f.r_idx_addr == 0x2000 + 20);
}

/* 0.1.57.0 helper: the 0.1.56.0 detector inputs (no host trap word) */
static uint32_t bcm_fwhealth_tick5(bcm_fwhealth *h, uint32_t trap_addr, uint32_t fwhalt, uint32_t now_ms)
{
    return bcm_fwhealth_tick(h, trap_addr, fwhalt, 0, 0, now_ms);
}

/* 0.1.57.0: HostTrapBuf - the macOS host trap buffer (dext createFirmwarePCIeIPC: a 0x208-byte
 * host DMA buffer at shared +0x58/+0x5c, host_cap 0x20000 under flags2 bit 0) */
static void test_hosttrap(void)
{
    bcm_mb_layout l;
    uint32_t key, f2, used, cap;
    bcm_fwhealth h;
    static const uint32_t tv[4] = {0u, 0xffffffffu, 0x517eb8u, 0x400u};
    static const uint32_t wv[3] = {0u, 0x30000009u, 0x80200000u};
    uint32_t use, len, code, total = 0;
    /* the buffer sits after the ring-update area in its page: no other offset moves */
    assert(bcm_mb_make_layout(7, &l) == 0);
    assert(l.trap_off == l.ringupd_off + BCM_MB_RINGUPD_LEN);
    assert((l.trap_off & 63u) == 0);
    assert(l.trap_off + BCM_MB_TRAPBUF_LEN <= l.ioctl_req_off);
    assert(l.ioctl_req_off == ((l.ringupd_off + BCM_MB_RINGUPD_LEN + 0xfffu) & ~0xfffu));
    /* gate: key and the firmware's flags2 bit 0, both required; refusal is reported */
    for (key = 0; key < 3; key++)
        for (f2 = 0; f2 < 4; f2++) {
            uint32_t flags2 = f2 == 3 ? 0x4C15A083u : f2;   /* bench value has bit 0 */
            cap = bcm_hosttrap_plan(key, flags2, &used);
            if (key == 1 && (flags2 & 1u)) {
                assert(used == 1 && cap == BCM_HOSTCAP_EXT_TRAP);
            } else {
                assert(cap == 0);
                assert(used == (key == 1 ? 2u : 0u));        /* 2 = asked, refused by the flags */
            }
        }
    assert(BCM_HOSTCAP_EXT_TRAP == 0x20000u && BCM_MB_TRAPBUF_LEN == 0x208u);
    /* word decode */
    /* 0.1.61.0 (EXP2697: the firmware wrote 0x30000009 at the trap): the word is the D2H
     * mailbox-data value - bit 28 FWHALT (the dext's handleMBData -> handleFWTrap), bit 29
     * extended trap data (REC D2H_DEV_EXT_TRAP_DATA), bit 30 (the dext's parseTrapMiniDump
     * skips the record), bits 21-23 the dext's fatal-error / coex indications, bit 31 its
     * trap-before-FLR acknowledgement; the record follows (u16 length at +6, TLVs from +8) */
    assert(bcm_hosttrap_word_flags(0) == 0);
    assert(bcm_hosttrap_word_flags(0x30000009u) == 3u);           /* EXP2697 */
    assert(bcm_hosttrap_word_flags(0x10000000u) == 1u);
    assert(bcm_hosttrap_word_flags(0x20000000u) == 2u);
    assert(bcm_hosttrap_word_flags(0x40000000u) == 4u);
    assert(bcm_hosttrap_word_flags(0x00200000u) == 8u);
    assert(bcm_hosttrap_word_flags(0x00800000u) == 8u);
    assert(bcm_hosttrap_word_flags(0x80000000u) == 16u);
    assert(bcm_hosttrap_word_flags(0xffffffffu) == 31u);
    /* detector with the third source, exhaustive over 1..4 ticks of trap x fwhalt x word, for
     * use 0 and 1: the word's bit 28 (FWHALT) counts at once, only when use is 1 */
    for (use = 0; use < 2; use++)
        for (len = 1; len <= 4; len++) {
            uint32_t ncodes = 1, i;
            for (i = 0; i < len; i++)
                ncodes *= 24u;
            for (code = 0; code < ncodes; code++) {
                uint32_t t[4], f[4], w[4], c = code, k, ek = 99, es = 0, reports = 0;
                for (i = 0; i < len; i++) {
                    t[i] = tv[c % 4u];
                    f[i] = (c / 4u) % 2u;
                    w[i] = wv[(c / 8u) % 3u];
                    c /= 24u;
                }
                for (k = 0; k < len && ek == 99; k++) {
                    uint32_t valid = t[k] != 0 && t[k] != 0xffffffffu, src = 0;
                    if (valid && k > 0 && t[k - 1] == t[k])
                        src |= BCM_FWH_TRAP_ADDR;
                    if (f[k])
                        src |= BCM_FWH_FWHALT;
                    if (use && (w[k] & 0x10000000u))   /* 0.1.61.0: FWHALT bit */
                        src |= BCM_FWH_HOSTWORD;
                    if (src) {
                        ek = k;
                        es = src;
                    }
                }
                memset(&h, 0, sizeof(h));
                for (k = 0; k < len; k++) {
                    uint32_t r = bcm_fwhealth_tick(&h, t[k], f[k], w[k], use, 1000u * k);
                    if (r) {
                        reports++;
                        assert(k == ek && r == es && h.source == es);
                        assert(h.hostword == (use ? w[k] : 0u));
                    }
                    assert(h.dead == (k >= ek ? 1u : 0u));
                }
                assert(reports == (ek != 99 ? 1u : 0u));
                total++;
            }
        }
    assert(total == 2u * (24u + 576u + 13824u + 331776u));
}

/* 0.1.57.0: a host DMA buffer the firmware may write at any time is freed only when the
 * firmware cannot run or cannot master: chip reset, bus master off, or never started.
 * Exhaustive over the stop-path model (dev_gone, probe, d3final at D0Exit, fw_started, a
 * D0Exit before the release or not): the release adds bus-master-off exactly when needed. */
static void test_release_order(void)
{
    uint32_t gone, pr, d3f, fws, dx, n = 0;
    static const uint32_t probes[2] = {0x00010007u, 0xffffffffu};
    for (gone = 0; gone < 2; gone++)
        for (pr = 0; pr < 2; pr++)
            for (d3f = 0; d3f < 2; d3f++)
                for (fws = 0; fws < 2; fws++)
                    for (dx = 0; dx < 2; dx++) {
                        bcm_stop_plan p;
                        int need, safe;
                        /* ReleaseHardware: without a D0Exit the stop runs there, as final */
                        bcm_stop_plan_make(&p, (int)gone, probes[pr], dx ? (int)d3f : 1, (int)fws);
                        need = bcm_release_needs_bme_off(&p, (int)fws);
                        safe = !fws || p.reset || p.bme_off || need;
                        assert(safe);
                        assert(need == (fws && !p.reset && !p.bme_off));
                        if (!dx || d3f)
                            assert(!need);        /* final stops already reset or cut DMA */
                        n++;
                    }
    assert(n == 32);
}

/* 0.1.55.0: firmware trap detection and the bounded recovery decision (EXP2686/EXP2689:
 * shared trap address 0x517eb8 appeared, FWHALT never sent, the miniport kept "succeeding") */
static void test_fwhealth(void)
{
    bcm_fwhealth h;
    bcm_fwr_budget b;
    const uint64_t s = 10000000ull;                 /* 1 s in 100 ns */
    memset(&h, 0, sizeof(h));
    assert(bcm_fwhealth_tick5(&h, 0, 0, 100) == 0);
    assert(bcm_fwhealth_tick5(&h, 0xffffffffu, 0, 200) == 0);   /* all-ones = gone path, not a trap */
    assert(bcm_fwhealth_tick5(&h, 0xffffffffu, 0, 300) == 0);
    assert(!h.dead);
    assert(bcm_fwhealth_tick5(&h, 0x517eb8u, 0, 39506) == 0);   /* first sight: candidate only */
    assert(!h.dead);
    assert(bcm_fwhealth_tick5(&h, 0x517eb8u, 0, 40506) == BCM_FWH_TRAP_ADDR);
    assert(h.dead && h.trap_addr == 0x517eb8u && h.at_ms == 40506 && h.source == BCM_FWH_TRAP_ADDR);
    assert(bcm_fwhealth_tick5(&h, 0x517eb8u, 0, 41506) == 0);   /* reported exactly once */
    assert(bcm_fwhealth_tick5(&h, 0x517eb8u, 1, 42506) == 0);
    memset(&h, 0, sizeof(h));                                   /* a transient read never counts */
    assert(bcm_fwhealth_tick5(&h, 0x1234u, 0, 1) == 0);
    assert(bcm_fwhealth_tick5(&h, 0, 0, 2) == 0);
    assert(bcm_fwhealth_tick5(&h, 0x1234u, 0, 3) == 0);
    assert(bcm_fwhealth_tick5(&h, 0x5678u, 0, 4) == 0);          /* changed value restarts the debounce */
    assert(!h.dead);
    memset(&h, 0, sizeof(h));
    assert(bcm_fwhealth_tick5(&h, 0, 1, 500) == BCM_FWH_FWHALT);  /* FWHALT alone, at once */
    assert(h.trap_addr == 0);
    memset(&h, 0, sizeof(h));
    assert(bcm_fwhealth_tick5(&h, 0x400u, 2, 600) == BCM_FWH_FWHALT && h.trap_addr == 0x400u);
    /* recovery: report-only key never touches the budget */
    memset(&b, 0, sizeof(b));
    assert(bcm_fwrecover_plan(1, 3, 1800 * s, &b, 100 * s, 1) == BCM_FWR_REPORT_ONLY);
    assert(b.restarts == 0);
    /* three restarts inside the window, then give up */
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 100 * s, 1) == BCM_FWR_RESTART && b.restarts == 1 && b.first_t == 100 * s);
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 160 * s, 1) == BCM_FWR_RESTART && b.restarts == 2);
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 220 * s, 1) == BCM_FWR_RESTART && b.restarts == 3);
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 280 * s, 1) == BCM_FWR_GIVE_UP && b.restarts == 3);
    /* a trap after the window is a new incident */
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 2000 * s, 1) == BCM_FWR_RESTART && b.restarts == 1 && b.first_t == 2000 * s);
    /* a clock behind the record (new boot whose volatile key survived) restarts the count */
    b.restarts = 3; b.first_t = 5000 * s;
    assert(bcm_fwrecover_plan(0, 3, 1800 * s, &b, 10 * s, 1) == BCM_FWR_RESTART && b.restarts == 1);
    /* max 0 = never restart */
    memset(&b, 0, sizeof(b));
    assert(bcm_fwrecover_plan(0, 0, 1800 * s, &b, 10 * s, 1) == BCM_FWR_GIVE_UP);
    /* trap record window inside TCM only */
    assert(bcm_fw_trap_record_ok(0x517eb8u, 0x800000u, 0x60u));
    assert(!bcm_fw_trap_record_ok(0x7fffd0u, 0x800000u, 0x60u));
    assert(!bcm_fw_trap_record_ok(0xffffffffu, 0x800000u, 0x60u));
    assert(!bcm_fw_trap_record_ok(0x517eb9u, 0x800000u, 0x60u));   /* unaligned */
}

/* 0.1.56.0: exhaustive check of the trap detector against its specification over every
 * input sequence of length 1..5 drawn from {0, all-ones, A, B} x {fwhalt 0, 1}: it reports
 * at most once, exactly at the first tick k where fwhalt != 0 or the trap address equals
 * the previous tick's and is neither 0 nor all-ones; the source bits and address match. */
static void test_fwhealth_exhaustive(void)
{
    static const uint32_t tv[4] = {0u, 0xffffffffu, 0x517eb8u, 0x400u};
    uint32_t len, code, total = 0;
    for (len = 1; len <= 5; len++) {
        uint32_t ncodes = 1, i;
        for (i = 0; i < len; i++)
            ncodes *= 8u;
        for (code = 0; code < ncodes; code++) {
            bcm_fwhealth h;
            uint32_t t[5], f[5], c = code, k, expect_k = 99, expect_src = 0, reports = 0;
            for (i = 0; i < len; i++) {
                t[i] = tv[c % 4u];
                f[i] = (c / 4u) % 2u;
                c /= 8u;
            }
            for (k = 0; k < len && expect_k == 99; k++) {
                uint32_t valid = t[k] != 0 && t[k] != 0xffffffffu, src = 0;
                if (valid && k > 0 && t[k - 1] == t[k])
                    src |= BCM_FWH_TRAP_ADDR;
                if (f[k])
                    src |= BCM_FWH_FWHALT;
                if (src) {
                    expect_k = k;
                    expect_src = src;
                }
            }
            memset(&h, 0, sizeof(h));
            for (k = 0; k < len; k++) {
                uint32_t r = bcm_fwhealth_tick5(&h, t[k], f[k], 1000u * k);
                if (r) {
                    reports++;
                    assert(k == expect_k);
                    assert(r == expect_src && h.source == expect_src);
                    assert(h.at_ms == 1000u * k);
                    assert(h.trap_addr == ((t[k] != 0 && t[k] != 0xffffffffu) ? t[k] : 0u));
                }
                assert(h.dead == (k >= expect_k ? 1u : 0u));
            }
            assert(reports == (expect_k != 99 ? 1u : 0u));
            total++;
        }
    }
    assert(total == 8u + 64u + 512u + 4096u + 32768u);
}

/* 0.1.56.0: exhaustive check of the recovery plan over report_only {0,1} x max {0..4} x
 * restarts {0..5} x first_t {0, 100 s, 2000 s} x now {50 s, 100 s, 1000 s, 1901 s, 3000 s}
 * against its specification */
static void test_fwrecover_exhaustive(void)
{
    const uint64_t s = 10000000ull, W = 1800ull * s;
    static const uint64_t ft[3] = {0ull, 100ull, 2000ull}, nw[5] = {50ull, 100ull, 1000ull, 1901ull, 3000ull};
    uint32_t ro, mx, rs, i, j, so, wo, total = 0;
    for (so = 0; so < 2; so++)
    for (wo = 0; wo < 2; wo++)
    for (ro = 0; ro < 2; ro++)
        for (mx = 0; mx <= 4; mx++)
            for (rs = 0; rs <= 5; rs++)
                for (i = 0; i < 3; i++)
                    for (j = 0; j < 5; j++) {
                        bcm_fwr_budget b, e;
                        uint64_t now = nw[j] * s;
                        uint32_t a, ea;
                        b.restarts = rs;
                        b.first_t = ft[i] * s;
                        e = b;
                        if (ro) {
                            ea = BCM_FWR_REPORT_ONLY;
                        } else if (!so) {
                            ea = BCM_FWR_GIVE_UP;          /* 0.1.58.0 (W1): no budget store, never restart */
                        } else {
                            if (e.restarts && (now < e.first_t || now - e.first_t > W))
                                e.restarts = 0;
                            if (e.restarts >= mx) {
                                ea = BCM_FWR_GIVE_UP;
                            } else {
                                if (e.restarts == 0)
                                    e.first_t = now;
                                e.restarts++;
                                ea = BCM_FWR_RESTART;
                            }
                        }
                        a = bcm_fwrecover_plan(ro, mx, W, &b, now, so);
                        assert(a == ea && b.restarts == e.restarts && b.first_t == e.first_t);
                        /* 0.1.58.0 (W1): a budget that could not be written never restarts */
                        assert(bcm_fwrecover_commit(a, wo) == (a == BCM_FWR_RESTART && !wo ? BCM_FWR_GIVE_UP : a));
                        if (!so || (a == BCM_FWR_RESTART && !wo))
                            assert(bcm_fwrecover_commit(a, wo) != BCM_FWR_RESTART);
                        if (a == BCM_FWR_RESTART)
                            assert(b.restarts >= 1 && b.restarts <= mx);
                        if (ro)
                            assert(b.restarts == rs);           /* report-only never spends budget */
                        total++;
                    }
    assert(total == 2u * 2u * 2u * 5u * 6u * 3u * 5u);
}

/* 0.1.68.0 (WIFI-RESET-CONTRACT): recovery with one owner.
 * (1) ioctl time-outs: BCM_IOCTL_FAULT_RUN in a row is a firmware fault (source IOCTL, through
 *     the same FwHealth -> FwDead -> planner path as a trap); a success resets the run.
 * (2) the reset at a final stop, chosen by RecoverStopReset for the healthy AND the recovery
 *     path: 0 (default, and any unknown value) = chip watchdog as validated since 0.1.52.0;
 *     1 = FLR of function 0 through the reset interface, or nothing when it offers no FLR;
 *     2 = no reset.  No reset of any kind when the stop plan does not ask for one.
 * (3) per start: the first fault plans the recovery once, later faults change nothing, the
 *     stop reports its path (recovery iff a fault happened since the start), a start clears. */
static void test_recover_machine(void)
{
    uint32_t run = 0, i, k, f, r;
    bcm_fwhealth h;
    /* (1) */
    assert(BCM_IOCTL_FAULT_RUN == 3u && BCM_FWH_IOCTL == 8u);
    assert(bcm_ioctl_timeout_step(&run, 1) == 0 && run == 1);
    assert(bcm_ioctl_timeout_step(&run, 0) == 0 && run == 0);              /* success resets */
    for (i = 1; i <= 5; i++)
        assert(bcm_ioctl_timeout_step(&run, 1) == (i == 3u ? 1 : 0));      /* fires once, at 3 */
    memset(&h, 0, sizeof h);
    assert(bcm_fwhealth_fault(&h, BCM_FWH_IOCTL, 1234) == 1 && h.dead && h.source == BCM_FWH_IOCTL && h.at_ms == 1234);
    assert(bcm_fwhealth_fault(&h, BCM_FWH_TRAP_ADDR, 99) == 0 && h.source == BCM_FWH_IOCTL);   /* first wins */
    /* (2) every key x FLR offered x plan asks for a reset */
    for (k = 0; k < 6; k++)
        for (f = 0; f < 2; f++)
            for (r = 0; r < 2; r++) {
                uint32_t want, got = bcm_stop_reset_choose(k, f, r);
                if (!r) want = BCM_STOPRST_NOT_NEEDED;
                else if (k == 1u) want = f ? BCM_STOPRST_FLR : BCM_STOPRST_FLR_UNAVAILABLE;
                else if (k == 2u) want = BCM_STOPRST_NONE;
                else want = BCM_STOPRST_WATCHDOG;                       /* 0 and unknown values */
                assert(got == want);
            }
    /* (3) exhaustive over event strings up to length 7 (fault trap / fault ioctl / fault
     * injected / stop / start), every key and FLR offer and stop-plan value */
    {
        static const uint32_t evs[5] = {BCM_RCV_E_FAULT_TRAP, BCM_RCV_E_FAULT_IOCTL, BCM_RCV_E_FAULT_INJECT,
                                        BCM_RCV_E_STOP, BCM_RCV_E_START};
        uint32_t len, code, total = 0;
        for (k = 0; k < 4; k++)
            for (f = 0; f < 2; f++)
                for (r = 0; r < 2; r++)
                    for (len = 1; len <= 7; len++) {
                        uint32_t n = 1;
                        for (i = 0; i < len; i++)
                            n *= 5u;
                        for (code = 0; code < n; code++) {
                            bcm_rcv m;
                            uint32_t c = code, faulted = 0, src = 0, stopped = 0;
                            bcm_rcv_init(&m);
                            for (i = 0; i < len; i++) {
                                uint32_t ev = evs[c % 5u], a;
                                c /= 5u;
                                a = bcm_rcv_event(&m, ev, k, f, r);
                                switch (ev) {
                                case BCM_RCV_E_FAULT_TRAP:
                                case BCM_RCV_E_FAULT_IOCTL:
                                case BCM_RCV_E_FAULT_INJECT:
                                    if (!faulted && !stopped) {
                                        faulted = 1;
                                        src = ev;
                                        assert(a == BCM_RCV_A_PLAN);
                                    } else {
                                        assert(a == 0);
                                    }
                                    break;
                                case BCM_RCV_E_STOP:
                                    if (!stopped) {
                                        stopped = 1;
                                        assert(BCM_RCV_A_STOP_RESET(a) == bcm_stop_reset_choose(k, f, r));
                                        assert(BCM_RCV_A_STOP_PATH(a) == (faulted ? 1u : 0u));
                                        assert(a & BCM_RCV_A_STOP);
                                    } else {
                                        assert(a == 0);                              /* one stop per start */
                                    }
                                    break;
                                case BCM_RCV_E_START:
                                    faulted = stopped = src = 0;
                                    assert(a == 0);
                                    break;
                                default:
                                    assert(0);
                                }
                                assert(m.faulted == faulted && m.stopped == stopped && m.source == src);
                            }
                            total++;
                        }
                    }
        assert(total == 16u * (5u + 25u + 125u + 625u + 3125u + 15625u + 78125u));
    }
}

/* 0.1.69.0 (EXP2707 soak observations): what the AP link was, and when TX statuses failed.
 * Chanspec class (no channel number): band, width, DFS.  TX-status bursts: a live-tick
 * second with >= BCM_TXBURST_MIN non-zero statuses is a burst; the record keeps when (ms
 * since the association), how many, the per-code counts of that second (DHD wlfc codes:
 * 1 D11 suppress, 2 peer in PS, 3 tossed by the firmware, 4 no ACK after retries) and
 * whether a scan was running. */
static void test_txburst_and_chanclass(void)
{
    uint32_t band, width, dfs, k;
    uint32_t prev[16], now[16];
    bcm_txburst b;
    /* chanspec class: d11ac encoding */
    assert(bcm_chanspec_class(0x1006u, &band, &width, &dfs) == 1 && band == 2 && width == 20 && dfs == 0);  /* 2G ch 6 */
    assert(bcm_chanspec_class(0xe02au, &band, &width, &dfs) == 1 && band == 5 && width == 80 && dfs == 0);  /* 5G 36-48 */
    assert(bcm_chanspec_class(0xe03au, &band, &width, &dfs) == 1 && band == 5 && width == 80 && dfs == 1);  /* 5G 52-64 */
    {
        /* 0.1.70.1: the mandatory LINK_INFO of LINK_STATE_CHANGE for one link */
        bcm_link_info li;
        bcm_link_info_fill(&li, 0xe06au, 100u, 2u, -62);          /* 5G 80 MHz, DFS block 100-112 */
        assert(li.link_id == 0 && li.channel == 100u && li.band_id == 2u && li.rssi == -62 && li.bandwidth_mhz == 80u);
        bcm_link_info_fill(&li, 0x1006u, 6u, 1u, -40);            /* 2G 20 MHz */
        assert(li.bandwidth_mhz == 20u && li.rssi == -40 && li.channel == 6u);
        bcm_link_info_fill(&li, 0xd82eu, 46u, 2u, -70);           /* 5G 40 MHz */
        assert(li.bandwidth_mhz == 40u);
        bcm_link_info_fill(&li, 0u, 0u, 0u, 0);                   /* no chanspec: 20, never 0 */
        assert(li.bandwidth_mhz == 20u && li.link_id == 0);
        bcm_link_info_fill(&li, 0x12345u, 1u, 1u, -1);            /* out of range */
        assert(li.bandwidth_mhz == 20u);
    }
    assert(bcm_chanspec_class(0xd024u, &band, &width, &dfs) == 1 && band == 5 && width == 20 && dfs == 0);  /* 36 */
    assert(bcm_chanspec_class(0xd034u, &band, &width, &dfs) == 1 && band == 5 && width == 20 && dfs == 1);  /* 52 */
    assert(bcm_chanspec_class(0xd090u, &band, &width, &dfs) == 1 && dfs == 1);                             /* 144 */
    assert(bcm_chanspec_class(0xd095u, &band, &width, &dfs) == 1 && dfs == 0);                             /* 149 */
    assert(bcm_chanspec_class(0xd826u, &band, &width, &dfs) == 1 && width == 40 && dfs == 0);               /* 36/40 */
    assert(bcm_chanspec_class(0xe832u, &band, &width, &dfs) == 1 && width == 160 && dfs == 1);              /* 36-64 */
    assert(bcm_chanspec_class(0x5005u, &band, &width, &dfs) == 1 && band == 6 && dfs == 0);
    assert(bcm_chanspec_class(0xffffffffu, &band, &width, &dfs) == 0 && band == 0);
    assert(bcm_chanspec_class(0x3806u, &band, &width, &dfs) == 0);                                          /* bad width */
    assert(bcm_chanspec_pack(5, 80, 1) == (5u | 80u << 8 | 1u << 24));
    /* bursts */
    assert(BCM_TXBURST_MIN == 10u);
    memset(&b, 0, sizeof b);
    memset(prev, 0, sizeof prev);
    memset(now, 0, sizeof now);
    now[4] = 3;
    assert(bcm_txburst_tick(&b, 3, now, prev, 5000, 0) == 0 && b.bursts == 0);       /* steady: not a burst */
    memcpy(prev, now, sizeof prev);
    now[4] += 40; now[1] += 12;
    assert(bcm_txburst_tick(&b, 52, now, prev, 600000, 1) == 1);
    assert(b.bursts == 1 && b.first[0] == 600000u && b.first[1] == 52u && b.first[2] == 1u);
    assert(b.first[3 + 4] == 40u && b.first[3 + 1] == 12u && b.first[3 + 2] == 0u);
    assert(memcmp(b.first, b.last, sizeof b.first) == 0);
    memcpy(prev, now, sizeof prev);
    now[3] += 15;
    assert(bcm_txburst_tick(&b, 15, now, prev, 900000, 0) == 1 && b.bursts == 2);
    assert(b.first[0] == 600000u && b.last[0] == 900000u && b.last[3 + 3] == 15u && b.last[2] == 0u);
    for (k = 0; k < BCM_TXBURST_WORDS; k++)
        (void)b.last[k];
    bcm_txburst_reset(&b);
    assert(b.bursts == 0 && b.first[1] == 0u);
    /* review N1 (0.1.69.1): counters that went backwards (a restart under a stale mark) must
     * never read as a burst of ~4e9 - every delta is clamped at 0 */
    assert(bcm_delta_u32(5u, 7u) == 0u && bcm_delta_u32(7u, 5u) == 2u && bcm_delta_u32(0u, 0xffffffffu) == 0u);
    memset(prev, 0, sizeof prev);
    memset(now, 0, sizeof now);
    prev[4] = 500;                                   /* the old start's histogram */
    now[4] = 3;                                      /* the new start's histogram */
    assert(bcm_txburst_tick(&b, bcm_delta_u32(3u, 507u), now, prev, 1000, 0) == 0 && b.bursts == 0);
    now[4] = 20; now[1] = 600;
    assert(bcm_txburst_tick(&b, 17, now, prev, 2000, 0) == 1);
    assert(b.first[3 + 4] == 0u && b.first[3 + 1] == 600u);   /* the code that went back reads 0 */
}

/* 0.1.71.0 (EXP2970 radio off -> on never reconnects): the SET_RADIO_STATE plan and the software
 * radio state reported in WDI_INDICATION_RADIO_STATUS - what the radio IS after the task */
static void test_radio_state(void)
{
    assert(bcm_radio_action(1, 1) == BCM_RADIO_KEEP);
    assert(bcm_radio_action(0, 0) == BCM_RADIO_KEEP);
    assert(bcm_radio_action(1, 0) == BCM_RADIO_UP);
    assert(bcm_radio_action(0, 1) == BCM_RADIO_DOWN);
    assert(bcm_radio_action(7, 0) == BCM_RADIO_UP);         /* any non-zero = on */
    /* success: the requested state; failure: the state the radio stayed in */
    assert(bcm_radio_reported(0, 1, 1) == 0);
    assert(bcm_radio_reported(1, 0, 1) == 1);
    assert(bcm_radio_reported(0, 1, 0) == 1);
    assert(bcm_radio_reported(1, 0, 0) == 0);
    assert(bcm_radio_reported(1, 1, 1) == 1 && bcm_radio_reported(1, 1, 0) == 1);
    assert(bcm_radio_reported(0, 0, 1) == 0 && bcm_radio_reported(0, 0, 0) == 0);
    assert(bcm_radio_reported(5, 0, 1) == 1);
    /* D0 entry: the radio follows the host's last software state; RADIO_STATUS only when the host
     * would otherwise hold a state the radio is not in (last = what was last indicated:
     * BCM_RADIO_NONE before any indication, the host then assumes the capability's "on") */
    assert(bcm_radio_d0_up(1) == 1 && bcm_radio_d0_up(0) == 0);
    assert(bcm_radio_d0_indicate(1, BCM_RADIO_NONE) == 0);      /* boot, radio up: as before */
    assert(bcm_radio_d0_indicate(0, BCM_RADIO_NONE) == 1);      /* boot, radio failed: say off */
    assert(bcm_radio_d0_indicate(1, 1) == 0 && bcm_radio_d0_indicate(0, 0) == 0);
    assert(bcm_radio_d0_indicate(1, 0) == 1);                   /* off reported, now up: say on */
    assert(bcm_radio_d0_indicate(0, 1) == 1);                   /* on reported, now down: say off */
    /* 0.1.71.1 (EXP2975: five SET_RADIO_STATE per WinRT Off): one ring entry per task */
    {
        bcm_radio_ring r;
        uint32_t i;
        memset(&r, 0xa5, sizeof(r));
        bcm_radio_ring_init(&r);
        assert(r.seq == 0);
        for (i = 0; i < BCM_RADIO_RING_N; i++)
            assert(r.e[i][0] == 0xffffffffu && r.e[i][1] == 0xffffffffu && r.e[i][2] == 0xffffffffu);
        bcm_radio_ring_push(&r, 0xffff, 0x1234, 0, 1, 0, BCM_RADIO_DOWN, 1, 7, 1000);
        assert(r.seq == 1);
        assert(r.e[0][0] == (0xffffu << 16 | 0x1234u));
        assert(r.e[0][1] == (0u | 1u << 1 | 0u << 2 | BCM_RADIO_DOWN << 4 | 1u << 6 | 7u << 16));
        assert(r.e[0][2] == 1000);
        bcm_radio_ring_push(&r, 0, 0x10005, 1, 0, 0, BCM_RADIO_UP, 0, 0x12345, 2000);   /* txid / resets truncated */
        assert(r.e[1][0] == 0x0005u && r.e[1][1] == (1u | BCM_RADIO_UP << 4 | 0x2345u << 16));
        for (i = 0; i < 2 * BCM_RADIO_RING_N; i++)
            bcm_radio_ring_push(&r, 1, i, 1, 1, 1, BCM_RADIO_KEEP, 1, i, i);
        assert(r.seq == 2 + 2 * BCM_RADIO_RING_N);
        assert(r.e[(r.seq - 1) % BCM_RADIO_RING_N][2] == 2 * BCM_RADIO_RING_N - 1);   /* newest wins */
    }
}

/* 0.1.71.2 (EXP2977 A2 NO_VISIBLE_AP): per Windows scan, channel and count receipts only */
static void test_scan_receipts(void)
{
    /* 2.4 GHz ch 1 / 6 (20 MHz), 5 GHz ch 36 (non-DFS) and 100 (DFS), chanspecs as the bus builds */
    static const uint16_t cs[4] = {0x1001, 0x1006, 0xd024, 0xd064};
    bcm_scan_ring r;
    uint32_t i;
    assert(bcm_scan_passive_count(cs, 4, 1) == 1);            /* active: only the DFS channel */
    assert(bcm_scan_passive_count(cs, 4, 0) == 4);            /* passive scan: every channel */
    assert(bcm_scan_passive_count(cs, 0, 1) == 0xffffu);      /* "all channels" request: unknown */
    assert(bcm_scan_passive_count(NULL, 3, 1) == 0xffffu);
    assert(bcm_join_key(5, 100) == (5u << 8 | 100u) && bcm_join_key(2, 6) == 0x0206u);
    memset(&r, 0x5a, sizeof(r));
    bcm_scan_ring_init(&r);
    assert(r.seq == 0 && r.e[0][0] == 0xffffffffu && r.e[BCM_SCAN_RING_N - 1][4] == 0xffffffffu);
    bcm_scan_ring_push(&r, 1234, 0, 3, 40, 1, 4, 0x0564, 0x3);
    assert(r.seq == 1);
    assert(r.e[0][0] == 1234 && r.e[0][1] == 0);
    assert(r.e[0][2] == (3u << 16 | 40u) && r.e[0][3] == (1u << 16 | 4u));
    assert(r.e[0][4] == (0x0564u << 16 | 0x3u));
    bcm_scan_ring_push(&r, 2000, 0xfffffffeu, 0x12345, 0x23456, 0xffff, 0x10000, 0x10564, 0x10);
    assert(r.e[1][1] == 0xfffffffeu);
    assert(r.e[1][2] == 0xffffffffu);                          /* counts saturate at 0xffff */
    assert(r.e[1][3] == (0xffffu << 16 | 0xffffu));
    assert(r.e[1][4] == (0x0564u << 16 | 0x10u));
    for (i = 0; i < 2 * BCM_SCAN_RING_N; i++)
        bcm_scan_ring_push(&r, i, 0, 0, 0, 0, 0, 0, 0);
    assert(r.seq == 2 + 2 * BCM_SCAN_RING_N && r.e[(r.seq - 1) % BCM_SCAN_RING_N][0] == 2 * BCM_SCAN_RING_N - 1);
}

int main(void)
{
    test_scan_receipts();
    test_radio_state();
    test_txburst_and_chanclass();
    test_recover_machine();
    test_fwhealth();
    test_fwhealth_exhaustive();
    test_fwrecover_exhaustive();
    test_hosttrap();
    test_release_order();
    test_w4_codecs();
    test_w4_flowring_geometry();
    bcm_mb_layout l;
    assert(bcm_mb_make_layout(4, &l) != 0);
    assert(bcm_mb_make_layout(8, &l) != 0);

    /* version 7 geometry (brcmf_ring_itemsize) */
    assert(bcm_mb_make_layout(7, &l) == 0);
    assert(l.ring[BCM_RING_CTRL_SUBMIT].max_item == 64 && l.ring[BCM_RING_CTRL_SUBMIT].item_size == 40);
    assert(l.ring[BCM_RING_RXPOST_SUBMIT].max_item == 2048 && l.ring[BCM_RING_RXPOST_SUBMIT].item_size == 32);
    assert(l.ring[BCM_RING_CTRL_COMPLETE].max_item == 64 && l.ring[BCM_RING_CTRL_COMPLETE].item_size == 24);
    assert(l.ring[BCM_RING_TX_COMPLETE].item_size == 24 && l.ring[BCM_RING_RX_COMPLETE].item_size == 40);
    /* every region 4 KiB aligned and disjoint */
    for (unsigned i = 0; i < BCM_RING_COUNT; i++) {
        assert((l.ring[i].buf_off & 0xfffu) == 0);
        if (i)
            assert(l.ring[i].buf_off >= l.ring[i - 1].buf_off + l.ring[i - 1].max_item * l.ring[i - 1].item_size);
    }
    assert(l.scratch_off >= l.ring[4].buf_off + 2048u * 40u);
    assert(l.ioctl_buf_off[0] >= l.ioctl_req_off + BCM_MB_IOCTL_REQ_LEN);
    assert(l.event_buf_off[3] + BCM_MB_CTRL_BUF_LEN <= l.total && (l.total & 0xfffu) == 0);
    assert(l.total <= 512u * 1024u);
    /* pre-v7 completion sizes */
    bcm_mb_layout l6;
    assert(bcm_mb_make_layout(6, &l6) == 0);
    assert(l6.ring[BCM_RING_TX_COMPLETE].item_size == 16 && l6.ring[BCM_RING_RX_COMPLETE].item_size == 32);

    /* TCM indices: 4 bytes per ring, H2D then D2H */
    bcm_mb_set_tcm_indices(&l, 0x1000, 0x2000, 0x3000, 0x4000);
    assert(l.ring[0].w_idx_addr == 0x1000 && l.ring[1].w_idx_addr == 0x1004);
    assert(l.ring[1].r_idx_addr == 0x2004);
    assert(l.ring[2].w_idx_addr == 0x3000 && l.ring[4].r_idx_addr == 0x4008);

    /* Host-memory (DMA) indices, brcmf_pcie_init_ringbuffers with dma_idx_sz != 0:
     * idxbuf = h2d_w[max_sub] | h2d_r[max_sub] | d2h_w[max_compl] | d2h_r[max_compl],
     * slot stride = index size, common rings first in each block; the four block
     * addresses go to ring info +20/+28/+36/+44.  Offsets are inside the idx region. */
    {
        bcm_mb_layout d;
        assert(bcm_mb_make_layout(7, &d) == 0);
        assert((d.idx_off & 0xfffu) == 0 && d.idx_off >= d.event_buf_off[3] + BCM_MB_CTRL_BUF_LEN);
        assert(d.idx_off + BCM_MB_IDX_LEN <= d.total);
        assert(d.idx_host == 0);
        assert(bcm_mb_set_dma_indices(&d, 42, 3, 4) == 0);
        assert(d.idx_host == 1 && d.idx_len == (42u + 3u) * 4u * 2u);
        assert(d.idx_h2d_w == 0 && d.idx_h2d_r == 42u * 4u);
        assert(d.idx_d2h_w == 2u * 42u * 4u && d.idx_d2h_r == 2u * 42u * 4u + 3u * 4u);
        assert(d.ring[0].w_idx_addr == 0 && d.ring[1].w_idx_addr == 4);
        assert(d.ring[0].r_idx_addr == 168 && d.ring[1].r_idx_addr == 172);
        assert(d.ring[2].w_idx_addr == 336 && d.ring[4].w_idx_addr == 344);
        assert(d.ring[2].r_idx_addr == 348 && d.ring[4].r_idx_addr == 356);
        /* 2-byte indices */
        assert(bcm_mb_set_dma_indices(&d, 42, 3, 2) == 0 && d.ring[1].r_idx_addr == 86u);
        /* refusals: bad width, too few common rings, flowrings beyond the region */
        assert(bcm_mb_set_dma_indices(&d, 42, 3, 3) != 0);
        assert(bcm_mb_set_dma_indices(&d, 1, 3, 4) != 0);
        assert(bcm_mb_set_dma_indices(&d, 42, 2, 4) != 0);
        assert(bcm_mb_set_dma_indices(&d, 2000, 3, 4) != 0);
        assert(BCM_RI_H2D_W_IDX_HOSTADDR == 20u && BCM_RI_H2D_R_IDX_HOSTADDR == 28u);
        assert(BCM_RI_D2H_W_IDX_HOSTADDR == 36u && BCM_RI_D2H_R_IDX_HOSTADDR == 44u);
        /* brcmfmac max_flowrings limit 512 (+ 2 common H2D rings) fits */
        assert(bcm_mb_set_dma_indices(&d, 514, 3, 4) == 0);
    }

    /* H2D space keeps one slot free; wrap */
    bcm_mb_ring *cs = &l.ring[BCM_RING_CTRL_SUBMIT];
    assert(bcm_mb_ring_space(cs) == 63);
    assert(bcm_mb_ring_write_slot(cs) == cs->buf_off);
    bcm_mb_ring_commit(cs, 3);
    assert(cs->w == 3 && bcm_mb_ring_space(cs) == 60);
    assert(bcm_mb_ring_write_slot(cs) == cs->buf_off + 3u * 40u);
    cs->r = 3;
    cs->w = 63;
    bcm_mb_ring_commit(cs, 1);
    assert(cs->w == 0 && bcm_mb_ring_space(cs) == 2);

    /* D2H avail and wrap */
    bcm_mb_ring *cc = &l.ring[BCM_RING_CTRL_COMPLETE];
    assert(bcm_mb_ring_avail(cc) == 0);
    cc->w = 5;
    assert(bcm_mb_ring_avail(cc) == 5 && bcm_mb_ring_read_slot(cc) == cc->buf_off);
    bcm_mb_ring_consume(cc, 5);
    cc->w = 2;
    assert(bcm_mb_ring_avail(cc) == 61);

    /* messages */
    uint8_t s[40];
    memset(s, 0xaa, sizeof(s));
    bcm_mb_encode_buf_post(s, 40, 0, 7, 0x123456000ULL, 8192);
    assert(s[0] == BCM_MSG_IOCTLRESP_BUF_POST && rd32(s + 4) == 7 && rd16(s + 8) == 8192);
    assert(rd32(s + 16) == 0x23456000u && rd32(s + 20) == 0x1u && s[39] == 0 && s[10] == 0);
    bcm_mb_encode_buf_post(s, 40, 1, 9, 0x2000, 8192);
    assert(s[0] == BCM_MSG_EVENT_BUF_POST && rd32(s + 4) == 9);
    bcm_mb_encode_ioctl(s, 40, BCM_C_GET_VAR, 1, 4, 256, 0x3f000000ULL);
    assert(s[0] == BCM_MSG_IOCTLPTR_REQ && rd32(s + 4) == BCM_IOCTL_REQ_PKTID);
    assert(rd32(s + 8) == 262 && rd16(s + 12) == 1 && rd16(s + 14) == 4 && rd16(s + 16) == 256);
    assert(rd32(s + 24) == 0x3f000000u && rd32(s + 28) == 0 && s[18] == 0);

    uint8_t c[24] = {BCM_MSG_IOCTL_CMPLT, 0, 0, 0, 7, 0, 0, 0, 0xfe, 0xff, 0, 0, 0x30, 0, 1, 0, 6, 1, 0, 0};
    bcm_mb_completion d;
    bcm_mb_decode(c, &d);
    assert(d.msgtype == BCM_MSG_IOCTL_CMPLT && d.request_id == 7 && d.status == -2);
    assert(d.resp_len == 0x30 && d.trans_id == 1 && d.cmd == 262);
    c[0] = BCM_MSG_WL_EVENT;
    c[12] = 0x80;
    bcm_mb_decode(c, &d);
    assert(d.msgtype == BCM_MSG_WL_EVENT && d.event_len == 0x80 && d.resp_len == 0);

    /* host capability word */
    assert(bcm_mb_host_cap(0x7u) == (0x7u | BCM_HOSTCAP_DS_NO_OOB_DW));
    assert(bcm_mb_host_cap(0x7u | BCM_SH_HOSTRDY_DB1 | BCM_SH_DAR) ==
           (0x7u | BCM_HOSTCAP_H2D_ENABLE_HOSTRDY | BCM_HOSTCAP_H2D_DAR | BCM_HOSTCAP_DS_NO_OOB_DW));

    /* W5 stall: D2H_MAILBOX_DATA (msgbuf.c msgbuf_d2h_mailbox_data: common hdr 8,
     * completion hdr 4, data at 12) and the H2D reply (msgbuf_h2d_mailbox_data: data at 8) */
    {
        struct m_d2h_mb { struct m_hdr msg; struct m_compl compl; uint32_t data; uint32_t rsvd0[2]; };
        struct m_h2d_mb { struct m_hdr msg; uint32_t data; uint32_t rsvd0[7]; };
        uint8_t m[40];
        bcm_mbdata_counts mc;
        assert(offsetof(struct m_d2h_mb, data) == 12 && offsetof(struct m_h2d_mb, data) == 8);
        assert(sizeof(struct m_h2d_mb) == 40);
        memset(m, 0, sizeof(m));
        m[0] = BCM_MSG_D2H_MAILBOX_DATA;
        m[12] = 0x02;
        m[15] = 0x10;                      /* DS_ENTER_REQ | FWHALT */
        bcm_mb_decode(m, &d);
        assert(d.msgtype == BCM_MSG_D2H_MAILBOX_DATA && d.mb_data == 0x10000002u);
        c[0] = BCM_MSG_WL_EVENT;
        bcm_mb_decode(c, &d);
        assert(d.mb_data == 0);            /* only the mailbox message carries it */
        memset(m, 0xaa, sizeof(m));
        bcm_mb_encode_h2d_mb_data(m, 40, BCM_H2D_HOST_DS_ACK);
        assert(m[0] == BCM_MSG_H2D_MAILBOX_DATA && m[1] == 0xff && m[2] == 0 && rd32(m + 4) == 0);
        assert(rd32(m + 8) == 2u && m[3] == 0 && m[39] == 0);
        /* classes: brcmf_pcie_handle_mb_data tests each bit independently */
        memset(&mc, 0, sizeof(mc));
        assert(bcm_mbdata_count(&mc, 0x10000002u) == 1);   /* DS_ENTER_REQ needs the ACK */
        assert(bcm_mbdata_count(&mc, BCM_D2H_DEV_DS_EXIT_NOTE) == 0);
        assert(bcm_mbdata_count(&mc, BCM_D2H_DEV_D3_ACK) == 0);
        assert(bcm_mbdata_count(&mc, 0x40u) == 0);
        assert(bcm_mbdata_count(&mc, 0) == 0);
        assert(mc.items == 5 && mc.ds_enter == 1 && mc.ds_exit == 1 && mc.d3_ack == 1);
        assert(mc.fwhalt == 1 && mc.other == 1 && mc.zero == 1 && mc.last == 0x40u);
    }

    /* W5 stall detector: posted - statuses > BCM_STALL_MIN_OUT with no new status for
     * BCM_STALL_TICKS ticks (1 s each) -> one snapshot per episode; a status re-arms it */
    {
        bcm_stall st;
        bcm_stall_init(&st);
        assert(bcm_stall_tick(&st, 100, 100) == 0);
        assert(bcm_stall_tick(&st, 105, 100) == 0);          /* 5 out: below the bar */
        assert(bcm_stall_tick(&st, 120, 100) == 0);          /* 20 out: tick 1 */
        assert(bcm_stall_tick(&st, 130, 100) == 0);          /* tick 2 (1 s, no status) */
        assert(bcm_stall_tick(&st, 135, 100) == 1);          /* tick 3 (2 s): snap */
        assert(st.episodes == 1 && st.out_at_snap == 35);
        assert(bcm_stall_tick(&st, 140, 100) == 0);          /* same episode: once */
        assert(bcm_stall_tick(&st, 140, 140) == 0);          /* drained: re-armed */
        assert(bcm_stall_tick(&st, 160, 141) == 0);          /* a status this tick: tick 1 */
        assert(bcm_stall_tick(&st, 160, 141) == 0);
        assert(bcm_stall_tick(&st, 160, 141) == 1 && st.episodes == 2);
        assert(bcm_stall_tick(&st, 10, 0) == 0);             /* counters reset (new connect) */
        assert(bcm_stall_tick(&st, 10, 0) == 0);
        assert(bcm_stall_tick(&st, 10, 0) == 1 && st.episodes == 3);
    }

    /* 0.1.30.0 M1: phase record of the last associated scan (bounded, fixed size) */
    {
        bcm_phase ph;
        uint32_t i;
        memset(&ph, 0, sizeof ph);
        assert(bcm_phase_add(&ph, BCM_PH_TXPOST, 0, 1, 5, 6) == -1);     /* not armed */
        bcm_phase_begin(&ph);
        assert(ph.armed == 1 && ph.scan == 1 && ph.n == 0);
        assert(bcm_phase_add(&ph, BCM_PH_IOCTL, 0, 0, 10, 12) == 0);
        assert(ph.s[0][0] == (BCM_PH_IOCTL << 24) && ph.s[0][1] == (10u << 16 | 12u));
        assert(bcm_phase_add(&ph, BCM_PH_PARTIAL, 1, 40, 10, 12) == 0);
        assert(bcm_phase_add(&ph, BCM_PH_PARTIAL, 1, 45, 10, 12) == 1);  /* same channel: skipped */
        assert(bcm_phase_add(&ph, BCM_PH_PARTIAL, 6, 90, 10, 12) == 0);
        assert(ph.n == 3 && ph.dropped == 0);
        assert(ph.s[2][0] == (BCM_PH_PARTIAL << 24 | 6u << 16 | 90u));
        assert(bcm_phase_add(&ph, BCM_PH_TXPOST, 0, 0x12345, 10, 13) == 0);
        assert((ph.s[3][0] & 0xffffu) == 0xffffu);                      /* ms saturates */
        /* posts fill up to the reserve; FINAL/COMPLETE/MOVE still fit */
        for (i = 0; i < 100; i++)
            (void)bcm_phase_add(&ph, BCM_PH_TXPOST, 0, 100 + i, 10, 14);
        assert(ph.n == BCM_PHASE_MAX - BCM_PHASE_RESERVE && ph.txposts == 101);
        assert(ph.dropped == 101 - (BCM_PHASE_MAX - BCM_PHASE_RESERVE - 3));
        assert(bcm_phase_add(&ph, BCM_PH_FINAL, 0, 3000, 10, 14) == 0);
        bcm_phase_complete(&ph, 3010, 10, 14);
        assert(ph.armed == 2 && ph.r_done == 10 && ph.t_done == 3010);
        assert(bcm_phase_poll(&ph, 3500, 10, 15) == 0);                  /* r unchanged */
        assert(bcm_phase_poll(&ph, 3600, 11, 15) == 1 && ph.armed == 0); /* first move */
        assert(ph.s[ph.n - 1][0] == (BCM_PH_MOVE << 24 | 3600u) && ph.s[ph.n - 1][1] == (11u << 16 | 15u));
        assert(bcm_phase_poll(&ph, 9000, 12, 15) == -1);                 /* closed */
        /* a new scan starts a fresh record; no move within 1 s -> NOMOVE */
        bcm_phase_begin(&ph);
        assert(ph.scan == 2 && ph.n == 0 && ph.dropped == 0 && ph.txposts == 0);
        bcm_phase_complete(&ph, 200, 7, 9);
        assert(bcm_phase_poll(&ph, 1199, 7, 9) == 0);
        assert(bcm_phase_poll(&ph, 1200, 7, 9) == 2 && ph.armed == 0);
        assert(ph.s[ph.n - 1][0] == (BCM_PH_NOMOVE << 24 | 1200u));
        /* complete without an armed record is ignored */
        memset(&ph, 0, sizeof ph);
        bcm_phase_complete(&ph, 5, 1, 1);
        assert(ph.armed == 0 && ph.n == 0);
    }

    /* 0.1.30.0: RING_STATUS carries the ring id like the flowring completions */
    {
        uint8_t it[32];
        bcm_mb_completion d;
        memset(it, 0, sizeof it);
        it[0] = BCM_MSG_RING_STATUS;
        it[8] = 0xfe; it[9] = 0xff;      /* status -2 */
        it[10] = 3; it[11] = 0;          /* ring id 3 */
        bcm_mb_decode(it, &d);
        assert(d.status == -2 && d.flow_ring_id == 3);
    }

    /* 0.1.40.0 dialect: H2D item header flags per ring (byte 2): mode 0 untouched, mode 1 bit 0
     * only, mode 2 bit 0 | phase << 7; the phase starts at 1 and flips exactly at each wrap of
     * w; a D2H ring checks the phase of each item read and flips at each wrap of r */
    {
        uint8_t buf[4 * 16];
        bcm_mb_ring r;
        uint32_t i;
        memset(&r, 0, sizeof r);
        r.max_item = 4; r.item_size = 16; r.buf_off = 0;
        bcm_mb_ring_reset_phase(&r);
        assert(r.phase == 1);
        /* mode 0: byte 2 untouched */
        memset(buf, 0xee, sizeof buf);
        bcm_mb_ring_commit_item(&r, buf);
        assert(buf[2] == 0xee && r.w == 1 && r.phase == 1);
        /* mode 2 over three full passes: 0x81 x4, 0x01 x4, 0x81 x4 */
        memset(&r, 0, sizeof r);
        r.max_item = 4; r.item_size = 16;
        bcm_mb_ring_reset_phase(&r);
        r.hdr_mode = BCM_HDR_PHASE;
        for (i = 0; i < 12; i++) {
            uint32_t slot = r.w;
            uint8_t want = (uint8_t)((i / 4u) % 2u == 0u ? 0x81u : 0x01u);
            buf[slot * 16u + 2u] = 0;
            bcm_mb_ring_commit_item(&r, buf);
            assert(buf[slot * 16u + 2u] == want);
        }
        assert(r.w == 0 && r.phase == 0 && r.wraps == 3);   /* three wraps: 1 -> 0 -> 1 -> 0 */
        /* mode 1: bit 0 only, phase still tracked but not stamped */
        memset(&r, 0, sizeof r);
        r.max_item = 4; r.item_size = 16;
        bcm_mb_ring_reset_phase(&r);
        r.hdr_mode = BCM_HDR_BIT0;
        for (i = 0; i < 6; i++) {
            uint32_t slot = r.w;
            buf[slot * 16u + 2u] = 0x40;
            bcm_mb_ring_commit_item(&r, buf);
            assert(buf[slot * 16u + 2u] == 0x41);
        }
        /* a recreated ring (flowring re-init) starts at phase 1 again */
        bcm_mb_ring_reset_phase(&r);
        assert(r.phase == 1 && r.wraps == 0);
        /* D2H: expected phase 1 on the first pass, 0 after the read index wraps */
        memset(&r, 0, sizeof r);
        r.max_item = 2; r.item_size = 16;
        bcm_mb_ring_reset_phase(&r);
        r.hdr_mode = BCM_HDR_PHASE;
        buf[2] = 0x80; buf[18] = 0x80;
        assert(bcm_mb_ring_check_phase(&r, buf) == 0); bcm_mb_ring_consume_checked(&r, 1);
        assert(bcm_mb_ring_check_phase(&r, buf + 16) == 0); bcm_mb_ring_consume_checked(&r, 1);
        assert(r.r == 0 && r.phase == 0);
        assert(bcm_mb_ring_check_phase(&r, buf) == 1 && r.phase_mismatch == 1);   /* still 0x80: stale */
        buf[2] = 0x00;
        assert(bcm_mb_ring_check_phase(&r, buf) == 0);
        r.hdr_mode = BCM_HDR_NONE;
        assert(bcm_mb_ring_check_phase(&r, buf + 16) == 0);   /* mode 0: never checked */
        /* host_cap: PhaseBits 1 = VALID_PHASE | TRAP_ON_BADPHASE, 2 = VALID_PHASE only */
        assert(bcm_mb_host_cap_dialect(0x1407u, 0) == 0x1407u);
        assert(bcm_mb_host_cap_dialect(0x1407u, 1) == (0x1407u | 0x300u));
        assert(bcm_mb_host_cap_dialect(0x1407u, 2) == (0x1407u | 0x100u));
    }

    /* 0.1.41.0: per-ring scan snapshot - pack, first off-home result, first sight, frozen */
    {
        static bcm_rsnap rs;
        bcm_mb_ring rg;
        uint32_t e[BCM_RSNAP_RINGS][2], i;
        memset(&rs, 0, sizeof(rs));
        memset(&rg, 0, sizeof(rg));
        rg.max_item = 8;
        bcm_mb_ring_reset_phase(&rg);
        rg.w = 5; rg.wraps = 3; rg.phase = 0; rg.phase_mismatch = 2;
        bcm_rsnap_pack(&rg, 1, rg.w, 4, e[0]);
        assert(e[0][0] == (4u << 16 | 5u));
        assert(e[0][1] == (0x40000000u | 2u << 16 | 3u));
        rg.phase = 1;
        bcm_rsnap_pack(&rg, 1, rg.w, 4, e[0]);
        assert(e[0][1] & 0x80000000u);
        bcm_rsnap_pack(&rg, 0, rg.w, 4, e[0]);
        assert(e[0][0] == 0xffffffffu && e[0][1] == 0);

        bcm_rsnap_begin(&rs, 36, 0);
        assert(rs.scan == 1 && rs.home == 36);
        assert(!bcm_rsnap_exit_due(&rs, 1));         /* no START yet */
        for (i = 0; i < BCM_RSNAP_RINGS; i++) { e[i][0] = 0xffffffffu; e[i][1] = 0; }
        e[0][0] = 10u << 16 | 10u;                   /* ctrl submit idle */
        e[2][0] = 20u << 16 | 20u;                   /* flowring 0 idle */
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_EXIT, 1, 1, 0, e);  /* before START: ignored */
        assert(!rs.p[BCM_RS_EXIT].valid);
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_START, 0, 0, 0, e);
        assert(!bcm_rsnap_exit_due(&rs, 36));        /* home channel result */
        assert(!bcm_rsnap_exit_due(&rs, 0));
        assert(bcm_rsnap_exit_due(&rs, 1));
        e[2][0] = 22u << 16 | 22u;
        e[7][0] = 30u << 16 | 30u;                   /* D2H TX complete at EXIT */
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_EXIT, 50, 1, 0, e);
        assert(!bcm_rsnap_exit_due(&rs, 6));         /* EXIT taken once */
        e[2][0] = 99u << 16 | 99u;
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_EXIT, 60, 6, 0, e); /* first sight only */
        assert(rs.p[BCM_RS_EXIT].ms == 50 && rs.p[BCM_RS_EXIT].e[2][0] == (22u << 16 | 22u));
        assert(bcm_rsnap_frozen(&rs) == 0);          /* no AFTER yet */
        e[0][0] = 11u << 16 | 12u;                   /* ctrl submit moving, still pending */
        e[2][0] = 22u << 16 | 25u;                   /* flowring 0: r stuck since EXIT, 3 pending */
        e[7][0] = 30u << 16 | 31u;                   /* D2H TX complete: never in the frozen mask */
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_AFTER, 1500, 0, 0, e);
        assert(bcm_rsnap_frozen(&rs) == (1u << 2));
        e[2][0] = 22u << 16 | 22u;                   /* nothing pending: not frozen */
        memset(&rs.p[BCM_RS_AFTER], 0, sizeof(rs.p[BCM_RS_AFTER]));
        bcm_rsnap_store(&rs, rs.scan, BCM_RS_AFTER, 1500, 0, 0, e);
        assert(bcm_rsnap_frozen(&rs) == 0);
        bcm_rsnap_begin(&rs, 1, 0);                     /* the next scan: fresh, counter kept */
        assert(rs.scan == 2 && !rs.p[BCM_RS_START].valid);
        /* 0.1.43.0 review finding 1: scan 2 began before scan 1's poller stored its AFTER */
        bcm_rsnap_store(&rs, 2, BCM_RS_START, 0, 1, 0, e);
        bcm_rsnap_store(&rs, 1, BCM_RS_AFTER, 1700, 0, 0, e);       /* late AFTER of scan 1 */
        assert(!rs.p[BCM_RS_AFTER].valid && rs.stale == 1);
        bcm_rsnap_store(&rs, 2, BCM_RS_AFTER, 900, 0, 0, e);        /* scan 2's own AFTER */
        assert(rs.p[BCM_RS_AFTER].valid && rs.p[BCM_RS_AFTER].ms == 900);
        bcm_rsnap_begin(&rs, 1, 0);
        assert(rs.scan == 3 && rs.stale == 1);                   /* the stale count survives */
    }

    /* 0.1.41.0: host_cap extra bits follow the macOS gates; v7 TX status tail */
    {
        uint32_t no = 0xffu, lo = 1;
        uint8_t it[24];
        assert(bcm_mb_host_cap_extra(0x1007u, 0x7u, 0x100u, 0, 0, &no) == 0x1007u && no == 0);
        assert(bcm_mb_host_cap_extra(0x1007u, 0x7u, 0x100u, 1, 0, &no) == (0x1007u | BCM_HOSTCAP_PKT_TXSTATUS) && no == 0);
        assert(bcm_mb_host_cap_extra(0x1006u, 0x6u, 0x100u, 1, 0, &no) == 0x1006u && no == BCM_HOSTCAP_PKT_TXSTATUS);
        assert(bcm_mb_host_cap_extra(0x1007u, 0x7u, 0x0u, 1, 0, &no) == 0x1007u && no == BCM_HOSTCAP_PKT_TXSTATUS);
        assert(bcm_mb_host_cap_extra(0x7u, 0x40000007u, 0, 0, 1, &no) == (0x7u | 0x3000u) && no == 0);
        assert(bcm_mb_host_cap_extra(0x1007u, 0x7u, 0, 0, 1, &no) == 0x1007u && no == BCM_HOSTCAP_DS_INBAND_DW);
        assert(bcm_mb_host_cap_extra(0x1007u, 0x7u, 0, 2, 2, &no) == 0x1007u && no == 0);  /* only 1 acts */
        memset(it, 0, sizeof(it));
        assert(bcm_mb_txstatus_tail(it, 24, &lo) == 0 && lo == 0);
        it[23] = 1;
        assert(bcm_mb_txstatus_tail(it, 24, &lo) == 1 && lo == 0);
        it[16] = 0x78; it[19] = 0x12;
        assert(bcm_mb_txstatus_tail(it, 24, &lo) == 1 && lo == 0x12000078u);
        assert(bcm_mb_txstatus_tail(it, 16, &lo) == 0 && lo == 0);   /* pre-v7 item: no tail */
    }

    /* 0.1.45.0: keys word, TX counters per point, verdict on ring 2 */
    {
        static bcm_rsnap v;
        uint32_t e[BCM_RSNAP_RINGS][2], i;
        assert(bcm_rsnap_keys(110, 1, 0, 2, 1) == (110u | 1u << 12 | 2u << 16 | 1u << 24));
        assert(bcm_rsnap_keys(1000, 0, 1, 0, 1) == (1000u | 1u << 13 | 1u << 24));
        for (i = 0; i < BCM_RSNAP_RINGS; i++) { e[i][0] = 0xffffffffu; e[i][1] = 0; }
        memset(&v, 0, sizeof(v));
        bcm_rsnap_begin(&v, 36, 0x1234);
        assert(v.keys == 0x1234 && bcm_rsnap_verdict(&v) == BCM_RSV_NA);
        e[2][0] = 10u << 16 | 12u;                                   /* START r 10 w 12 */
        bcm_rsnap_store(&v, v.scan, BCM_RS_START, 0, 36, 100, e);
        e[2][0] = 12u << 16 | 14u;                                   /* EXIT r 12 w 14 */
        bcm_rsnap_store(&v, v.scan, BCM_RS_EXIT, 30, 1, 102, e);
        e[2][0] = 12u << 16 | 20u;                                   /* AFTER r 12 w 20: frozen */
        bcm_rsnap_store(&v, v.scan, BCM_RS_AFTER, 900, 0, 108, e);
        assert(v.tx[BCM_RS_START] == 100 && v.tx[BCM_RS_AFTER] == 108);
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_FROZEN);
        v.p[BCM_RS_AFTER].e[2][0] = 19u << 16 | 20u;                /* r moved after EXIT */
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_CLEAN);
        v.p[BCM_RS_AFTER].e[2][0] = 12u << 16 | 12u;                /* idle frozen ring: w = START */
        v.p[BCM_RS_START].e[2][0] = 12u << 16 | 12u;
        v.tx[BCM_RS_AFTER] = v.tx[BCM_RS_START];
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_IDLE);               /* never "clean" */
        v.p[BCM_RS_EXIT].e[2][0] = 0xffffffffu;                      /* ring closed at EXIT */
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_NA);
    }

    /* 0.1.46.0: device gone only on two all-ones reads of the shared flags */
    {
        assert(bcm_dev_gone(0xffffffffu, 0xffffffffu) == 1);
        assert(bcm_dev_gone(0xffffffffu, 0x00010007u) == 0);    /* one glitch is not gone */
        assert(bcm_dev_gone(0x00010007u, 0xffffffffu) == 0);
        assert(bcm_dev_gone(0x00010007u, 0x00010007u) == 0);
        assert(bcm_dev_gone(0, 0) == 0);
    }

    /* 0.1.48.0: stop plan - the EXP2633 sequence (gone, memory space back, disable) */
    {
        bcm_stop_plan sp;
        bcm_stop_plan_make(&sp, 1, 0x00010007u, 1, 1);     /* gone, flags readable again, D3Final */
        assert(sp.alive && sp.recovered && sp.mask && sp.reset && sp.bme_off);
        bcm_stop_plan_make(&sp, 1, 0xffffffffu, 1, 1);     /* still gone at the disable */
        assert(!sp.alive && !sp.mask && !sp.reset && sp.bme_off);
        bcm_stop_plan_make(&sp, 1, 0xffffffffu, 0, 1);     /* still gone at a restart: DMA off too */
        assert(!sp.mask && !sp.reset && sp.bme_off);
        bcm_stop_plan_make(&sp, 0, 0xffffffffu, 0, 1);     /* normal restart (probe not used) */
        assert(sp.alive && !sp.recovered && sp.mask && !sp.reset && !sp.bme_off);
        bcm_stop_plan_make(&sp, 0, 0, 1, 1);               /* normal disable */
        assert(sp.mask && sp.reset && sp.bme_off);
        bcm_stop_plan_make(&sp, 0, 0, 1, 0);               /* firmware never started */
        assert(!sp.mask && !sp.reset && sp.bme_off);
    }

    /* 0.1.49.0: storm detector - unclaimed run, claimed rate, normal traffic untouched */
    {
        bcm_storm st;
        uint32_t i, r = 0;
        uint64_t t = 1000;
        bcm_storm_reset(&st);
        for (i = 0; i < BCM_STORM_RUN - 1u; i++)
            assert(bcm_storm_isr(&st, t += 10000, 0) == 0);    /* 63 unclaimed, 1 ms apart */
        assert(bcm_storm_isr(&st, t += 10000, 1) == 0);        /* a claim breaks the run */
        for (i = 0; i < BCM_STORM_RUN - 1u; i++)
            assert(bcm_storm_isr(&st, t += 10000, 0) == 0);
        assert(bcm_storm_isr(&st, t += 10000, 0) == 1);        /* 64 in a row: unclaimed storm */
        bcm_storm_reset(&st);
        for (i = 0; i < 20000u; i++)                            /* 20 000/s claimed: normal */
            assert(bcm_storm_isr(&st, t += 500, 1) == 0);
        bcm_storm_reset(&st);
        for (i = 0; i < BCM_STORM_RATE + 1u && !r; i++)        /* 62 000/s claimed (EXP2633 rate) */
            r = bcm_storm_isr(&st, t += 161, 1);
        assert(r == 2 && i == BCM_STORM_RATE + 1u);
        bcm_storm_reset(&st);                                   /* a mixed storm trips by run first */
        for (i = 0, r = 0; i < 100u && !r; i++)
            r = bcm_storm_isr(&st, t += 161, 0);
        assert(r == 1 && i == BCM_STORM_RUN);
    }

    /* 0.1.51.0: ISR plan - a set MAILBOXINT bit is always claimed and cleared */
    {
        assert(bcm_isr_plan(1, 0) == BCM_ISR_NONE);
        assert(bcm_isr_plan(0, 0) == BCM_ISR_NONE);
        assert(bcm_isr_plan(1, 0xffffffffu) == BCM_ISR_NONE);       /* gone: not a source */
        assert(bcm_isr_plan(1, 0x00010000u) == BCM_ISR_CLAIM);
        assert(bcm_isr_plan(0, 0x00010000u) == BCM_ISR_EARLY);      /* start window: ack + mask here */
        assert(bcm_isr_plan(0, 0x80000000u) == BCM_ISR_EARLY);      /* an unknown bit too */
        assert(bcm_isr_plan(1, 0x00000300u) == BCM_ISR_CLAIM);      /* FN0 bits: the DPC acks them */
    }

    /* 0.1.54.0: verdicts from the EXP2658-2663 records; ring generation; RX post never frozen */
    {
        static bcm_rsnap v;
        uint32_t e[BCM_RSNAP_RINGS][2], i;
        bcm_mb_ring fr;
        uint32_t out[2];
#define GEN(g) ((uint32_t)(g) << 16 | 0x40000000u)
        memset(&fr, 0, sizeof(fr));
        fr.max_item = 512;
        fr.w = 7;
        bcm_rsnap_pack_gen(&fr, 1, 7, 3, 5, out);
        assert(out[0] == (3u << 16 | 7u) && ((out[1] >> 16) & 0x3fffu) == 5 && (out[1] & 0x40000000u));
        bcm_rsnap_pack_gen(&fr, 0, 7, 3, 5, out);
        assert(out[0] == 0xffffffffu && out[1] == 0);
        for (i = 0; i < BCM_RSNAP_RINGS; i++) { e[i][0] = 0xffffffffu; e[i][1] = 0; }

        /* scan 1: START d356/h356, EXIT d356/h358 (gen 1), StallRecover mid-scan, FINAL d0/h25
         * (gen 2), AFTER d0/h111 (gen 2, NOMOVE) - formerly read 1, must read RECREATED */
        memset(&v, 0, sizeof(v));
        bcm_rsnap_begin(&v, 100, 0);
        e[2][0] = 356u << 16 | 356u; e[2][1] = GEN(1);
        bcm_rsnap_store(&v, v.scan, BCM_RS_START, 0, 100, 1000, e);
        e[2][0] = 356u << 16 | 358u;
        bcm_rsnap_store(&v, v.scan, BCM_RS_EXIT, 30, 1, 1002, e);
        e[2][0] = 0u << 16 | 25u; e[2][1] = GEN(2);
        bcm_rsnap_store(&v, v.scan, BCM_RS_FINAL, 2800, 0, 1052, e);
        e[2][0] = 0u << 16 | 111u;
        bcm_rsnap_store(&v, v.scan, BCM_RS_AFTER, 3800, 0, 1138, e);
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_RECREATED);
        assert(!(bcm_rsnap_frozen(&v) & (1u << 2)));     /* different rings: never "frozen" */

        /* K2: START d200/h200, EXIT d203/h205, FINAL d203/h346 (141 pending, same gen), AFTER
         * on the ring the recovery deleted (reads 65535) - formerly 0, must be FROZEN_TO_FINAL */
        memset(&v, 0, sizeof(v));
        bcm_rsnap_begin(&v, 100, 0);
        e[2][0] = 200u << 16 | 200u; e[2][1] = GEN(3);
        bcm_rsnap_store(&v, v.scan, BCM_RS_START, 0, 100, 2000, e);
        e[2][0] = 203u << 16 | 205u;
        bcm_rsnap_store(&v, v.scan, BCM_RS_EXIT, 40, 1, 2005, e);
        e[2][0] = 203u << 16 | 346u;
        bcm_rsnap_store(&v, v.scan, BCM_RS_FINAL, 2370, 0, 2146, e);
        e[2][0] = 0xffffu << 16 | 0xffffu;
        bcm_rsnap_store(&v, v.scan, BCM_RS_AFTER, 3300, 0, 2200, e);
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_FROZEN_TO_FINAL);
        v.p[BCM_RS_AFTER].e[2][0] = 0xffffffffu;           /* slot closed at AFTER: same verdict */
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_FROZEN_TO_FINAL);
        v.p[BCM_RS_AFTER].valid = 0;                        /* no AFTER at all: same */
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_FROZEN_TO_FINAL);

        /* scans 1-3 style without a mid-scan recovery: same ring, r fixed -> FROZEN */
        memset(&v, 0, sizeof(v));
        bcm_rsnap_begin(&v, 100, 0);
        e[2][0] = 356u << 16 | 356u; e[2][1] = GEN(4);
        e[1][0] = 1920u << 16 | 137u;                       /* RX post: buffers posted ahead */
        bcm_rsnap_store(&v, v.scan, BCM_RS_START, 0, 100, 3000, e);
        bcm_rsnap_store(&v, v.scan, BCM_RS_EXIT, 30, 1, 3002, e);
        e[2][0] = 356u << 16 | 406u;
        bcm_rsnap_store(&v, v.scan, BCM_RS_FINAL, 2800, 0, 3052, e);
        bcm_rsnap_store(&v, v.scan, BCM_RS_AFTER, 3800, 0, 3060, e);
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_FROZEN);
        assert(bcm_rsnap_frozen(&v) == (1u << 2));        /* ring 1 never flagged */

        /* K4 (home only): ring moves -> CLEAN */
        v.p[BCM_RS_AFTER].e[2][0] = 406u << 16 | 406u;
        v.p[BCM_RS_FINAL].e[2][0] = 380u << 16 | 406u;
        assert(bcm_rsnap_verdict(&v) == BCM_RSV_CLEAN);
#undef GEN
    }

    /* 0.1.54.0: FlowCreateMaxItems - 256 (macOS) or the default 512; never above the buffer */
    {
        uint8_t c[40];
        bcm_mb_layout l2;
        bcm_mb_ring f2;
        uint8_t eth[12] = {0};
        assert(bcm_flow_max_items_key(0) == 512 && bcm_flow_max_items_key(256) == 256);
        assert(bcm_flow_max_items_key(128) == 512 && bcm_flow_max_items_key(1024) == 512);
        /* 0.1.62.0: 768 = macOS PlatformConfig wlan.tx.ring.size -> setTxRingSize */
        assert(bcm_flow_max_items_key(768) == 768 && bcm_flow_max_items_key(767) == 512);
        assert(BCM_FLOWRING_CAP_ITEM == 768u);
        bcm_mb_encode_flow_create_n(c, 40, 0, 3, eth, eth + 6, 0, 0x1000ull, 256);
        assert(c[28] == 0x00 && c[29] == 0x01);
        bcm_mb_encode_flow_create(c, 40, 0, 3, eth, eth + 6, 0, 0x1000ull);
        assert(c[28] == 0x00 && c[29] == 0x02);
        memset(&l2, 0, sizeof(l2));
        l2.idx_sz = 4; l2.max_flow = 8;
        assert(bcm_mb_flowring_init_n(&l2, 0, 0, 256, &f2) == 0 && f2.max_item == 256);
        assert(bcm_mb_flowring_init_n(&l2, 0, 0, 1024, &f2) == -1);
        assert(bcm_mb_flowring_init_n(&l2, 0, 0, 768, &f2) == 0 && f2.max_item == 768);
        assert(bcm_mb_flowring_init_n(&l2, 0, 0, 769, &f2) == -1);
        assert(bcm_mb_flowring_init(&l2, 0, 0, &f2) == 0 && f2.max_item == 512);
    }

    printf("test_bcm_msgbuf: all tests passed\n");
    return 0;
}
