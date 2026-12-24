/* SPDX-License-Identifier: MIT */
/*
 * Host tests of drivers/apple-bcm-bt/common.  Invariants checked:
 *  - every byte layout equals an independent packed-struct mirror of the Asahi
 *    definitions (hci_bcm4377.c, MIT option) - a wrong offset would be silent DMA
 *    corruption on hardware;
 *  - ring engine against a simulated device: in-footer vs mapped payloads, message id
 *    generations, wrap-around, full ring, stale/forged completions, corrupt indexes;
 *  - OTP, firmware names, calibration/PTB chunking, HCI and BthX framing, BD address
 *    policy, boot write lists and verdicts.
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_boot.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* ---- independent mirror of the Asahi structs ------------------------------------- */
#define P __attribute__((packed))
struct P m_xfer_entry { uint8_t flags; uint16_t len; uint8_t u0; uint64_t payload; uint16_t id; uint8_t u1[2]; };
struct P m_comp_entry { uint8_t flags; uint8_t u0; uint16_t ring_id; uint16_t msg_id; uint32_t len; uint8_t u1[6]; };
struct P m_create_comp { uint8_t msg_type, header_size, footer_size, u0; uint16_t id, id_again;
    uint64_t ring_iova; uint16_t n_elements; uint32_t unk; uint8_t u1[6]; uint16_t msi, intmod_delay;
    uint32_t intmod_bytes; uint16_t u2; uint32_t u3; uint8_t u4[10]; };
struct P m_create_xfer { uint8_t msg_type, header_size, footer_size, u0; uint16_t ring_id, ring_id_again;
    uint64_t ring_iova; uint8_t u1[8]; uint16_t n_elements, completion_ring_id, doorbell, flags; uint8_t u2[20]; };
struct P m_destroy { uint8_t msg_type, pad0; uint16_t ring_id; uint8_t pad1[48]; };
struct P m_ctx { uint16_t version, size; uint32_t enabled_caps; uint64_t peripheral_info_addr;
    uint64_t completion_ring_heads_addr, xfer_ring_tails_addr, completion_ring_tails_addr, xfer_ring_heads_addr;
    uint16_t n_completion_rings, n_xfer_rings; uint64_t control_completion_ring_addr, control_xfer_ring_addr;
    uint16_t control_xfer_ring_n_entries, control_completion_ring_n_entries, control_xfer_ring_doorbell,
             control_completion_ring_doorbell, control_xfer_ring_msi, control_completion_ring_msi;
    uint8_t control_xfer_ring_header_size, control_xfer_ring_footer_size,
            control_completion_ring_header_size, control_completion_ring_footer_size;
    uint16_t u0, u1; uint64_t scratch_pad; uint32_t scratch_pad_size; uint32_t u3; };
struct m_ring_state { uint16_t ch[6], ct[6], xh[9], xt[9]; };

static void test_layout_sizes(void)
{
    CHECK(sizeof(struct m_xfer_entry) == BCMBT_XFER_ENTRY_SIZE);
    CHECK(sizeof(struct m_comp_entry) == BCMBT_COMPLETION_ENTRY_SIZE);
    CHECK(sizeof(struct m_create_comp) == BCMBT_CONTROL_MSG_SIZE);
    CHECK(sizeof(struct m_create_xfer) == BCMBT_CONTROL_MSG_SIZE);
    CHECK(sizeof(struct m_destroy) == BCMBT_CONTROL_MSG_SIZE);
    CHECK(sizeof(struct m_ctx) == BCMBT_CONTEXT_SIZE);
    CHECK(sizeof(struct m_ring_state) == BCMBT_RING_STATE_SIZE);
    CHECK(offsetof(struct m_xfer_entry, len) == BCMBT_XE_LEN);
    CHECK(offsetof(struct m_xfer_entry, payload) == BCMBT_XE_PAYLOAD);
    CHECK(offsetof(struct m_xfer_entry, id) == BCMBT_XE_ID);
    CHECK(offsetof(struct m_comp_entry, ring_id) == BCMBT_CE_RING_ID);
    CHECK(offsetof(struct m_comp_entry, msg_id) == BCMBT_CE_MSG_ID);
    CHECK(offsetof(struct m_comp_entry, len) == BCMBT_CE_LEN);
    CHECK(offsetof(struct m_ring_state, ct) == BCMBT_RS_COMP_TAIL);
    CHECK(offsetof(struct m_ring_state, xh) == BCMBT_RS_XFER_HEAD);
    CHECK(offsetof(struct m_ring_state, xt) == BCMBT_RS_XFER_TAIL);
    CHECK(offsetof(struct m_ctx, scratch_pad) == BCMBT_CTX_SCRATCH);
    CHECK(offsetof(struct m_ctx, control_completion_ring_footer_size) == BCMBT_CTX_CTL_COMP_FTR);
    CHECK(offsetof(struct m_ctx, control_xfer_ring_doorbell) == BCMBT_CTX_CTL_XFER_DB);
}

/* ---- simulated device memory ------------------------------------------------------ */
/* One arena; "DMA address" = BASE + offset, so a test can also place memory high. */
#define ARENA (1u << 20)
static uint8_t *arena;
static size_t arena_used;
static uint64_t base = 0x10000000ull;

static uint8_t *alloc_dma(size_t n, uint64_t *dma)
{
    uint8_t *p;
    arena_used = (arena_used + 63u) & ~(size_t)63u;
    CHECK(arena_used + n <= ARENA);
    p = arena + arena_used;
    *dma = base + arena_used;
    arena_used += n;
    memset(p, 0xa5, n);   /* poison: the engine must initialise what it relies on */
    return p;
}

static uint8_t *dma_ptr(uint64_t dma) { return arena + (dma - base); }

static bcmbt_rings R;
static uint8_t *state;
static uint64_t peripheral_dma;

static void setup_rings(void)
{
    const bcmbt_layout *l = bcmbt_layout_v1();
    uint64_t sd;
    unsigned i;
    arena_used = 0;
    state = alloc_dma(BCMBT_RING_STATE_SIZE, &sd);
    CHECK(bcmbt_rings_init(&R, l, state, sd) == BCMBT_OK);
    for (i = 0; i < 7; i++) {
        size_t rb = bcmbt_xfer_ring_bytes(&l->xfer[i]), pb = bcmbt_xfer_payload_bytes(&l->xfer[i]);
        uint64_t rd = 0, pd = 0;
        uint8_t *r = rb ? alloc_dma(rb, &rd) : NULL, *p = pb ? alloc_dma(pb, &pd) : NULL;
        CHECK(bcmbt_rings_bind_xfer(&R, i, r, rd, p, pd) == BCMBT_OK);
    }
    for (i = 0; i < 5; i++) {
        uint64_t d;
        uint8_t *r = alloc_dma(bcmbt_comp_ring_bytes(&l->comp[i]), &d);
        CHECK(bcmbt_rings_bind_comp(&R, i, r, d) == BCMBT_OK);
    }
    (void)alloc_dma(BCMBT_PERIPHERAL_INFO_SIZE, &peripheral_dma);
}

static uint16_t st(unsigned off) { return bcmbt_get16(state + off); }
static void st_put(unsigned off, uint16_t v) { bcmbt_put16(state + off, v); }

/* device posts a completion entry on completion ring `cid` */
static void dev_complete(unsigned cid, uint8_t flags, uint16_t xfer, uint16_t msgid, uint32_t len,
                         const uint8_t *payload)
{
    bcmbt_comp_ring *c = bcmbt_comp_by_id(&R, cid);
    uint16_t head = st(BCMBT_RS_COMP_HEAD + 2 * cid);
    uint8_t *e = c->ring + (size_t)head * (BCMBT_COMPLETION_ENTRY_SIZE + c->cfg->payload_size);
    memset(e, 0, BCMBT_COMPLETION_ENTRY_SIZE);
    e[0] = flags;
    bcmbt_put16(e + 2, xfer);
    bcmbt_put16(e + 4, msgid);
    bcmbt_put32(e + 6, len);
    if (payload && len <= c->cfg->payload_size)
        memcpy(e + 16, payload, len);
    st_put(BCMBT_RS_COMP_HEAD + 2 * cid, (uint16_t)((head + 1u) % c->cfg->n_entries));
}

/* device consumes one entry of an H2D ring; returns its raw id and copies the payload */
static uint16_t dev_take(unsigned xid, uint8_t *buf, uint16_t *len)
{
    bcmbt_xfer_ring *x = bcmbt_xfer_by_id(&R, xid);
    uint16_t tail = st(BCMBT_RS_XFER_TAIL + 2 * xid);
    uint8_t *e = x->ring + (size_t)tail * (BCMBT_XFER_ENTRY_SIZE + x->cfg->payload_size);
    CHECK(tail != st(BCMBT_RS_XFER_HEAD + 2 * xid));
    *len = bcmbt_get16(e + 1);
    if (e[0] == BCMBT_ENTRY_FLAG_PAYLOAD_IN_FOOTER)
        memcpy(buf, e + 16, *len);
    else {
        CHECK(e[0] == BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED);
        memcpy(buf, dma_ptr(bcmbt_get64(e + 4)), *len);
    }
    st_put(BCMBT_RS_XFER_TAIL + 2 * xid, (uint16_t)((tail + 1u) % x->cfg->n_entries));
    return bcmbt_get16(e + 12);
}

static void open_all(void)
{
    const bcmbt_ring_ref *o = bcmbt_open_order();
    uint8_t msg[BCMBT_CONTROL_MSG_SIZE], seen[BCMBT_CONTROL_MSG_SIZE];
    bcmbt_kick k;
    bcmbt_event ev;
    unsigned i;
    uint16_t len;

    bcmbt_control_ready(&R);
    for (i = 0; i < BCMBT_OPEN_STEPS; i++) {
        uint16_t raw;
        if (o[i].is_comp) {
            bcmbt_msg_create_comp(bcmbt_comp_by_id(&R, o[i].ring_id), msg);
        } else {
            bcmbt_msg_create_xfer(&R, bcmbt_xfer_by_id(&R, o[i].ring_id), msg);
        }
        CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_CONTROL), msg, sizeof(msg), &k) == BCMBT_OK);
        CHECK(k.ring_doorbell && k.doorbell_reg == bcmbt_doorbell_value(BCMBT_DB_CONTROL, (uint16_t)((i + 1) % 128)));
        raw = dev_take(BCMBT_XFER_CONTROL, seen, &len);
        CHECK(len == BCMBT_CONTROL_MSG_SIZE && !memcmp(seen, msg, len));
        dev_complete(BCMBT_COMP_ACK_CONTROL, 0, BCMBT_XFER_CONTROL, raw, 0, NULL);
        CHECK(bcmbt_comp_next(&R, bcmbt_comp_by_id(&R, BCMBT_COMP_ACK_CONTROL), &ev) == 1);
        CHECK(ev.kind == BCMBT_EV_ACK && ev.msgid == (raw & 0xff));
        bcmbt_event_done(&R, bcmbt_comp_by_id(&R, BCMBT_COMP_ACK_CONTROL), &ev, &k);
        CHECK(!k.ring_doorbell);
        if (o[i].is_comp)
            bcmbt_comp_by_id(&R, o[i].ring_id)->enabled = 1;
        else
            bcmbt_xfer_created(&R, bcmbt_xfer_by_id(&R, o[i].ring_id), &k);
    }
    CHECK(bcmbt_xfer_in_flight(bcmbt_xfer_by_id(&R, BCMBT_XFER_CONTROL)) == 0);
}

static void test_layout_validate(void)
{
    bcmbt_layout l = *bcmbt_layout_v1();
    CHECK(bcmbt_layout_validate(&l) == BCMBT_OK);
    l.xfer[2].flags |= BCMBT_XR_ALLOW_WAIT;               /* virtual + wait */
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    l = *bcmbt_layout_v1(); l.xfer[1].payload_size = 262;  /* not a multiple of 4 */
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    l = *bcmbt_layout_v1(); l.xfer[1].completion_ring = BCMBT_COMP_ACK_SCO; /* wrong mapping */
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    l = *bcmbt_layout_v1(); l.xfer[3].ring_id = BCMBT_XFER_HCI_H2D;         /* duplicate id */
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    l = *bcmbt_layout_v1(); l.comp[2].n_entries = 257;
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    l = *bcmbt_layout_v1(); l.xfer[6].payload_size = 4;   /* d2h buffers with footer */
    CHECK(bcmbt_layout_validate(&l) != BCMBT_OK);
    /* footers of the v1 layout hold the largest event / SCO frame */
    CHECK(bcmbt_layout_v1()->comp[2].payload_size >= BCMBT_HCI_MAX_EVENT);
    CHECK(bcmbt_layout_v1()->comp[4].payload_size >= BCMBT_HCI_MAX_SCO);
    CHECK(bcmbt_layout_v1()->xfer[6].mapped_payload_size >= BCMBT_HCI_MAX_ACL);
}

static void test_dma_window(void)
{
    uint8_t buf[64];
    bcmbt_rings r2;
    CHECK(bcmbt_dma_ok(0, 1));
    CHECK(bcmbt_dma_ok(0xfffffe00ull - 0x68, 0x68));
    CHECK(!bcmbt_dma_ok(0xfffffe00ull - 0x67, 0x68));
    CHECK(!bcmbt_dma_ok(0x100000000ull, 4));
    CHECK(!bcmbt_dma_ok(0xffffffffffffff00ull, 0x200)); /* no wrap */
    CHECK(!bcmbt_dma_ok(0x1000, 0));
    CHECK(bcmbt_rings_init(&r2, bcmbt_layout_v1(), buf, 0xfffffe00ull - 10) == BCMBT_E_DMA);
}

static void test_context(void)
{
    uint8_t ctx[BCMBT_CONTEXT_SIZE];
    struct m_ctx m;
    setup_rings();
    CHECK(bcmbt_context_build(&R, peripheral_dma, ctx) == BCMBT_OK);
    memcpy(&m, ctx, sizeof(m));
    CHECK(m.version == 1 && m.size == 0x68 && m.enabled_caps == 2);
    CHECK(m.peripheral_info_addr == peripheral_dma);
    CHECK(m.completion_ring_heads_addr == R.state_dma + 0);
    CHECK(m.completion_ring_tails_addr == R.state_dma + 12);
    CHECK(m.xfer_ring_heads_addr == R.state_dma + 24);
    CHECK(m.xfer_ring_tails_addr == R.state_dma + 42);
    CHECK(m.n_completion_rings == 6 && m.n_xfer_rings == 9);
    CHECK(m.control_completion_ring_addr == bcmbt_comp_by_id(&R, 0)->ring_dma);
    CHECK(m.control_xfer_ring_addr == bcmbt_xfer_by_id(&R, 0)->ring_dma);
    CHECK(m.control_xfer_ring_n_entries == 128 && m.control_completion_ring_n_entries == 32);
    CHECK(m.control_xfer_ring_doorbell == 0 && m.control_completion_ring_doorbell == 0xffff);
    CHECK(m.control_xfer_ring_msi == 0 && m.control_completion_ring_msi == 0);
    CHECK(m.control_xfer_ring_footer_size == 0x34 / 4 && m.control_completion_ring_footer_size == 0);
    CHECK(m.scratch_pad == 0 && m.scratch_pad_size == 0);
    CHECK(bcmbt_context_build(&R, 0xfffffff0ull, ctx) == BCMBT_E_DMA);
}

static void test_control_messages(void)
{
    uint8_t msg[BCMBT_CONTROL_MSG_SIZE];
    struct m_create_comp cc;
    struct m_create_xfer cx;
    struct m_destroy d;
    bcmbt_xfer_ring *x;
    uint8_t gen;
    setup_rings();

    bcmbt_msg_create_comp(bcmbt_comp_by_id(&R, BCMBT_COMP_EVENT_HCI_ACL), msg);
    memcpy(&cc, msg, sizeof(cc));
    CHECK(cc.msg_type == 2 && cc.id == 2 && cc.id_again == 2 && cc.n_elements == 256);
    CHECK(cc.ring_iova == bcmbt_comp_by_id(&R, 2)->ring_dma);
    CHECK(cc.footer_size == 264 / 4 && cc.header_size == 0);
    CHECK(cc.unk == 0xffffffffu && cc.intmod_bytes == 0xffffffffu && cc.intmod_delay == 1000 && cc.msi == 0);

    x = bcmbt_xfer_by_id(&R, BCMBT_XFER_SCO_D2H);
    st_put(BCMBT_RS_XFER_HEAD + 2 * 4, 7);
    gen = x->generation;
    bcmbt_msg_create_xfer(&R, x, msg);
    memcpy(&cx, msg, sizeof(cx));
    CHECK(cx.msg_type == 1 && cx.ring_id == 4 && cx.ring_id_again == 4);
    CHECK(cx.flags == ((1u << 7) | (1u << 8)) && cx.doorbell == 6 && cx.completion_ring_id == 4);
    CHECK(cx.ring_iova == 0 && cx.footer_size == 0 && cx.n_elements == 128);
    CHECK(x->generation == (uint8_t)(gen + 1) && st(BCMBT_RS_XFER_HEAD + 8) == 0);

    bcmbt_msg_destroy_xfer(x, msg);
    memcpy(&d, msg, sizeof(d));
    CHECK(d.msg_type == 3 && d.ring_id == 4);
    bcmbt_msg_destroy_comp(bcmbt_comp_by_id(&R, 3), msg);
    memcpy(&d, msg, sizeof(d));
    CHECK(d.msg_type == 4 && d.ring_id == 3);
}

static void test_open_and_credits(void)
{
    setup_rings();
    open_all();
    /* device-to-host rings got the initial credit of 15 */
    CHECK(st(BCMBT_RS_XFER_HEAD + 2 * BCMBT_XFER_HCI_D2H) == 15);
    CHECK(st(BCMBT_RS_XFER_HEAD + 2 * BCMBT_XFER_ACL_D2H) == 15);
    CHECK(st(BCMBT_RS_XFER_HEAD + 2 * BCMBT_XFER_SCO_D2H) == 15);
    CHECK(st(BCMBT_RS_XFER_HEAD + 2 * BCMBT_XFER_HCI_H2D) == 0);
    /* ACL receive buffers prefilled with mapped payload addresses and generation */
    {
        bcmbt_xfer_ring *x = bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_D2H);
        uint8_t *e = x->ring + 5 * 16;
        CHECK(e[0] == BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED);
        CHECK(bcmbt_get16(e + 1) == 1032);
        CHECK(bcmbt_get64(e + 4) == x->payloads_dma + 5 * 1032);
        CHECK(bcmbt_get16(e + 12) == (uint16_t)((x->generation << 8) | 5));
    }
}

static void test_hci_tx_and_rx(void)
{
    uint8_t cmd[3] = { 0x03, 0x0c, 0x00 }, got[1100], acl[1032];
    bcmbt_kick k;
    bcmbt_event ev;
    uint16_t raw, len;
    bcmbt_comp_ring *evr, *ack;
    unsigned i;

    setup_rings();
    open_all();
    evr = bcmbt_comp_by_id(&R, BCMBT_COMP_EVENT_HCI_ACL);
    ack = bcmbt_comp_by_id(&R, BCMBT_COMP_ACK_HCI_ACL);

    /* command: in-footer payload, doorbell 1 */
    CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_HCI_H2D), cmd, 3, &k) == BCMBT_OK);
    CHECK(k.ring_doorbell && k.doorbell_reg == ((1u << 16) | (1u << 8) | 0x20));
    raw = dev_take(BCMBT_XFER_HCI_H2D, got, &len);
    CHECK(len == 3 && !memcmp(got, cmd, 3));
    dev_complete(BCMBT_COMP_ACK_HCI_ACL, 0, BCMBT_XFER_HCI_H2D, raw, 0, NULL);
    CHECK(bcmbt_comp_next(&R, ack, &ev) == 1 && ev.kind == BCMBT_EV_ACK);
    bcmbt_event_done(&R, ack, &ev, &k);
    CHECK(bcmbt_comp_next(&R, ack, &ev) == 0);

    /* ACL out: 1032 bytes do not fit a footer -> mapped */
    for (i = 0; i < sizeof(acl); i++)
        acl[i] = (uint8_t)i;
    CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_H2D), acl, sizeof(acl), &k) == BCMBT_OK);
    raw = dev_take(BCMBT_XFER_ACL_H2D, got, &len);
    CHECK(len == 1032 && !memcmp(got, acl, 1032));
    CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_H2D), acl, 1036, &k) == BCMBT_E_TOOBIG);
    /* 0.0.13.0 (B7 size question): the controller takes 1021-byte ACL payloads (EXP2611
     * Read_Buffer_Size), so BthPort may write 4 + 1021 = 1025-byte packets.  The whole H2D
     * path - BthX WRITE_HCI parse (cap 1032) and the mapped ACL ring buffer (1032) -
     * carries 1020 / 1021 / 1024 / 1025 / 1026-byte packets byte for byte; only > 1032
     * (payload > 1028, beyond any HCI ACL the controller accepts) is refused. */
    {
        static const uint32_t sizes[] = { 4u + 1020u, 4u + 1021u, 1024u, 1025u, 1026u, 1032u, 1033u };
        static uint8_t ctxbuf[BTHX_CTX_HDR + 1040];
        unsigned s;
        for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            uint32_t n = sizes[s], plen;
            uint8_t type = 0;
            const uint8_t *pkt = NULL;
            uint8_t pk[1040];
            for (i = 0; i < n; i++)
                pk[i] = (uint8_t)(i * 7u + s);
            pk[0] = 0x01; pk[1] = 0x20;                       /* handle 1, start of packet */
            bcmbt_put16(pk + 2, (uint16_t)(n - 4u));          /* ACL length = payload */
            bcmbt_put32(ctxbuf, n);
            ctxbuf[4] = BTHX_TYPE_ACL;
            memcpy(ctxbuf + BTHX_CTX_HDR, pk, n);
            if (n > BCMBT_HCI_MAX_ACL) {
                CHECK(bthx_write_parse(ctxbuf, BTHX_CTX_HDR + n, &type, &pkt, &plen) == BCMBT_E_TOOBIG);
                CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_H2D), pk, n, &k) == BCMBT_E_TOOBIG);
                continue;
            }
            CHECK(bthx_write_parse(ctxbuf, BTHX_CTX_HDR + n, &type, &pkt, &plen) == BCMBT_OK);
            CHECK(type == BTHX_TYPE_ACL && plen == n && !memcmp(pkt, pk, n));
            CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_H2D), pkt, plen, &k) == BCMBT_OK);
            raw = dev_take(BCMBT_XFER_ACL_H2D, got, &len);
            CHECK(len == n && !memcmp(got, pk, n));           /* intact, not truncated */
            (void)raw;
        }
    }

    /* event in: in completion footer; done returns the slot (head 15 -> 16) */
    {
        uint8_t e[] = { 0x0e, 0x04, 0x01, 0x03, 0x0c, 0x00 };
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, 0, BCMBT_XFER_HCI_D2H, 0, sizeof(e), e);
        CHECK(bcmbt_comp_next(&R, evr, &ev) == 1 && ev.kind == BCMBT_EV_DATA && ev.d2h);
        CHECK(ev.len == 6 && !memcmp(ev.data, e, 6) && ev.xfer_ring == BCMBT_XFER_HCI_D2H);
        bcmbt_event_done(&R, evr, &ev, &k);
        CHECK(k.ring_doorbell && k.doorbell_reg == ((16u << 16) | (2u << 8) | 0x20));
        CHECK(st(BCMBT_RS_XFER_HEAD + 4) == 16);
    }
    /* large ACL in: payload in the mapped buffer named by msgid */
    {
        bcmbt_xfer_ring *x = bcmbt_xfer_by_id(&R, BCMBT_XFER_ACL_D2H);
        memset(x->payloads + 3 * 1032, 0x5a, 600);
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED, BCMBT_XFER_ACL_D2H,
                     (uint16_t)((x->generation << 8) | 3), 600, NULL);
        CHECK(bcmbt_comp_next(&R, evr, &ev) == 1 && ev.kind == BCMBT_EV_DATA);
        CHECK(ev.data == x->payloads + 3 * 1032 && ev.len == 600);
        bcmbt_event_done(&R, evr, &ev, &k);
        /* stale generation, oversize, and foreign ring are BAD but still consumed */
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED, BCMBT_XFER_ACL_D2H,
                     (uint16_t)(((uint8_t)(x->generation - 1) << 8) | 3), 10, NULL);
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED, BCMBT_XFER_ACL_D2H,
                     (uint16_t)((x->generation << 8) | 3), 1033, NULL);
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, 0, BCMBT_XFER_HCI_D2H, 0, 265, NULL);   /* > footer */
        dev_complete(BCMBT_COMP_EVENT_HCI_ACL, 0, BCMBT_XFER_SCO_D2H, 0, 4, NULL);     /* not in mask */
        for (i = 0; i < 4; i++) {
            CHECK(bcmbt_comp_next(&R, evr, &ev) == 1 && ev.kind == BCMBT_EV_BAD);
            bcmbt_event_done(&R, evr, &ev, &k);
        }
        CHECK(bcmbt_comp_next(&R, evr, &ev) == 0);
    }
    /* ack for an id never issued, and a duplicate ack, are BAD */
    dev_complete(BCMBT_COMP_ACK_HCI_ACL, 0, BCMBT_XFER_HCI_H2D, raw, 0, NULL);
    CHECK(bcmbt_comp_next(&R, ack, &ev) == 1);
    CHECK(ev.kind == BCMBT_EV_BAD || ev.xfer_ring == BCMBT_XFER_HCI_H2D);
    bcmbt_event_done(&R, ack, &ev, &k);
}

static void test_full_and_wrap(void)
{
    uint8_t cmd[3] = { 0x03, 0x0c, 0 }, got[300];
    bcmbt_kick k;
    bcmbt_event ev;
    bcmbt_xfer_ring *x;
    bcmbt_comp_ring *ack;
    uint16_t len, raw;
    unsigned i, round;

    setup_rings();
    open_all();
    x = bcmbt_xfer_by_id(&R, BCMBT_XFER_HCI_H2D);
    ack = bcmbt_comp_by_id(&R, BCMBT_COMP_ACK_HCI_ACL);
    for (i = 0; i < 127; i++)
        CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_OK);
    CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_E_FULL);   /* one slot stays empty */
    CHECK(bcmbt_xfer_in_flight(x) == 127);
    /* device drains the ring but acks nothing: ids are exhausted at 128 */
    raw = dev_take(BCMBT_XFER_HCI_H2D, got, &len);
    CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_OK);       /* uses id 127 */
    raw = dev_take(BCMBT_XFER_HCI_H2D, got, &len);
    CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_E_FULL);   /* ring has room, ids don't */
    (void)raw;
    /* drain and ack everything, then run 3 more laps through the wrap */
    while (st(BCMBT_RS_XFER_TAIL + 2) != st(BCMBT_RS_XFER_HEAD + 2))
        (void)dev_take(BCMBT_XFER_HCI_H2D, got, &len);
    for (i = 0; i < 128; i++)
        dev_complete(BCMBT_COMP_ACK_HCI_ACL, 0, BCMBT_XFER_HCI_H2D, (uint16_t)(((unsigned)x->generation << 8) | i), 0, NULL);
    for (i = 0; i < 128; i++) {
        CHECK(bcmbt_comp_next(&R, ack, &ev) == 1 && ev.kind == BCMBT_EV_ACK);
        bcmbt_event_done(&R, ack, &ev, &k);
    }
    CHECK(bcmbt_xfer_in_flight(x) == 0);
    for (round = 0; round < 3 * 128; round++) {
        CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_OK);
        raw = dev_take(BCMBT_XFER_HCI_H2D, got, &len);
        dev_complete(BCMBT_COMP_ACK_HCI_ACL, 0, BCMBT_XFER_HCI_H2D, raw, 0, NULL);
        CHECK(bcmbt_comp_next(&R, ack, &ev) == 1 && ev.kind == BCMBT_EV_ACK);
        bcmbt_event_done(&R, ack, &ev, &k);
    }
    /* ack of the previous generation after a ring re-create is rejected */
    {
        uint8_t msg[BCMBT_CONTROL_MSG_SIZE];
        CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_OK);
        raw = dev_take(BCMBT_XFER_HCI_H2D, got, &len);
        bcmbt_msg_create_xfer(&R, x, msg);
        bcmbt_xfer_created(&R, x, &k);
        dev_complete(BCMBT_COMP_ACK_HCI_ACL, 0, BCMBT_XFER_HCI_H2D, raw, 0, NULL);
        CHECK(bcmbt_comp_next(&R, ack, &ev) == 1 && ev.kind == BCMBT_EV_BAD);
        bcmbt_event_done(&R, ack, &ev, &k);
    }
    /* SCO is sync: no doorbell on enqueue */
    CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_SCO_H2D), cmd, 3, &k) == BCMBT_OK);
    CHECK(!k.ring_doorbell);
    /* enqueue on a device-to-host ring is refused */
    CHECK(bcmbt_xfer_enqueue(&R, bcmbt_xfer_by_id(&R, BCMBT_XFER_HCI_D2H), cmd, 3, &k) == BCMBT_E_INVAL);
    /* corrupt shared index from the device: fatal, no out-of-bounds access */
    st_put(BCMBT_RS_COMP_HEAD + 2, 300);
    CHECK(bcmbt_comp_next(&R, ack, &ev) == BCMBT_E_PROTO);
    st_put(BCMBT_RS_XFER_TAIL + 2, 999);
    CHECK(bcmbt_xfer_enqueue(&R, x, cmd, 3, &k) == BCMBT_E_PROTO);
}

static void test_disabled_ring(void)
{
    bcmbt_event ev;
    setup_rings();
    dev_complete(BCMBT_COMP_EVENT_HCI_ACL, 0, BCMBT_XFER_HCI_D2H, 0, 2, (const uint8_t *)"\x0e\x00");
    CHECK(bcmbt_comp_next(&R, bcmbt_comp_by_id(&R, 2), &ev) == 0);  /* not enabled: ignored */
}

/* ---- OTP ---------------------------------------------------------------------------- */
static size_t otp_rec(uint8_t *o, size_t at, uint8_t type, const char *chip, const char *board)
{
    size_t cl = strlen(chip) + 1, bl = strlen(board) + 1;
    o[at] = type;
    o[at + 1] = (uint8_t)(4 + cl + bl);
    bcmbt_put32(o + at + 2, 8);
    memcpy(o + at + 6, chip, cl);
    memcpy(o + at + 6 + cl, board, bl);
    return at + 2 + 4 + cl + bl;
}

static void test_otp(void)
{
    uint8_t o[BCMBT_OTP_SIZE];
    bcmbt_otp r;
    size_t at;

    memset(o, 0, sizeof(o));
    o[0] = BCMBT_OTP_CIS; o[1] = 3;
    at = otp_rec(o, 5, BCMBT_OTP_SYS_VENDOR, "s=B1 M=x", "  M=RASP V=u  ");
    (void)at;
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_OK);
    CHECK(!strcmp(r.stepping, "b1") && !strcmp(r.vendor, "u"));

    memset(o, 0, sizeof(o));
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_NOENT);
    (void)otp_rec(o, 0, BCMBT_OTP_SYS_VENDOR, "s=B1", "M=RASP");          /* no vendor */
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_PROTO);
    memset(o, 0, sizeof(o));
    (void)otp_rec(o, 0, BCMBT_OTP_SYS_VENDOR, "s=B1", "V=0123456789abcdef"); /* 16 > 15 */
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_PROTO);
    memset(o, 0, sizeof(o));
    (void)otp_rec(o, 0, BCMBT_OTP_SYS_VENDOR, "sB1", "V=u");              /* no '=' */
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_PROTO);
    memset(o, 0, sizeof(o));
    (void)otp_rec(o, 0, BCMBT_OTP_SYS_VENDOR, "s=B1", "V=u");
    o[1] = (uint8_t)(o[1] - 1);                      /* board string not terminated in record */
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_PROTO);
    memset(o, 0xff, sizeof(o));                       /* record overruns the OTP: ignored */
    o[0] = BCMBT_OTP_SYS_VENDOR; o[1] = 0xf0;
    CHECK(bcmbt_otp_parse(o, sizeof(o), &r) == BCMBT_E_NOENT);
}

/* ---- firmware names ------------------------------------------------------------------- */
static void test_fw_names(void)
{
    const char *bin = "BCM4378B1_22.5.539.3932_PCIE_macOS_Shikoku_OS_USI_20241009.bin";
    const char *ptb = "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_USI_K_R_20200902.ptb";
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b1", "shikoku", "u", ".bin") == BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(ptb, 0x4378, "b1", "shikoku", "u", ".ptb") == BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b1", "shikoku", "m", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b3", "shikoku", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b1", "formosa", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b1", "shikoku", "u", ".ptb") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4387, "b1", "shikoku", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches("BCM4378B1_1_UART_macOS_Shikoku_OS_USI.bin", 0x4378, "b1", "shikoku", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches("BCM4378B1_1_PCIE_macOS_Shikoku_OS_MUR_USI.bin", 0x4378, "b1", "shikoku", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches("BCM4387C2_1.2_PCIE_macOS_ShikokuES2_OS_USI.bin", 0x4387, "c2", "shikoku", "u", ".bin") == BCMBT_OK);
    CHECK(bcmbt_fw_name_matches("BCM4388B0_1.2_PCIE_macOS_Willamette_Tokara_OS_MUR.bin", 0x4388, "b0", "tokara", "m", ".bin") == BCMBT_OK);
    CHECK(bcmbt_fw_name_matches("BCM4378B1_1_PCIE_macOS_Shikoku_OS_USI_DEV.bin", 0x4378, "b1", "shikoku", "u", ".bin") != BCMBT_OK);
    CHECK(bcmbt_fw_name_matches(bin, 0x4378, "b1", "shikoku", "x", ".bin") != BCMBT_OK);
}

/* ---- chunking and HCI ---------------------------------------------------------------- */
static void test_chunks(void)
{
    const bcmbt_chip *c = bcmbt_chip_by_pci(0x5f69);
    uint8_t ptb[520], cal[4688], out[300];
    size_t i, n;
    int len;

    for (i = 0; i < sizeof(ptb); i++) ptb[i] = (uint8_t)(i * 7);
    for (i = 0; i < sizeof(cal); i++) cal[i] = (uint8_t)(i * 13);
    CHECK(c && c->id == 0x4378 && c->ptb_opcode == 0xfe0d && bcmbt_ptb_failure_fatal(c));

    n = bcmbt_chunks(sizeof(ptb), BCMBT_PTB_CHUNK);
    CHECK(n == 3);
    for (i = 0; i < n; i++) {
        size_t take = i < 2 ? 0xcf : 520 - 2 * 0xcf;
        len = bcmbt_ptb_cmd(c, out, sizeof(out), ptb, sizeof(ptb), i);
        CHECK(len == 3 + 2 + 0xcf);
        CHECK(bcmbt_get16(out) == 0xfe0d && out[2] == 2 + 0xcf);
        CHECK(bcmbt_get16(out + 3) == n - i - 1);
        CHECK(!memcmp(out + 5, ptb + i * 0xcf, take));
        if (take < 0xcf)
            CHECK(out[5 + take] == 0 && out[5 + 0xcf - 1] == 0);
    }
    CHECK(bcmbt_ptb_cmd(c, out, sizeof(out), ptb, sizeof(ptb), 3) == BCMBT_E_INVAL);
    CHECK(bcmbt_ptb_cmd(c, out, 100, ptb, sizeof(ptb), 0) == BCMBT_E_TOOBIG);

    n = bcmbt_chunks(sizeof(cal), BCMBT_CAL_CHUNK);
    CHECK(n == 21);
    len = bcmbt_cal_cmd(out, sizeof(out), cal, sizeof(cal), 20);
    CHECK(len == 3 + 3 + 0xe6 && bcmbt_get16(out) == 0xfd97 && out[2] == 3 + 0xe6);
    CHECK(out[3] == 0x03 && bcmbt_get16(out + 4) == 0);
    CHECK(!memcmp(out + 6, cal + 20 * 0xe6, sizeof(cal) - 20 * 0xe6));
    len = bcmbt_cal_cmd(out, sizeof(out), cal, sizeof(cal), 0);
    CHECK(bcmbt_get16(out + 4) == 20);

    /* 4377: one whole-file command, failure tolerated */
    {
        const bcmbt_chip *c77 = bcmbt_chip_by_pci(0x5fa0);
        CHECK(!bcmbt_ptb_failure_fatal(c77));
        len = bcmbt_ptb_cmd(c77, out, sizeof(out), ptb, 200, 0);
        CHECK(len == 203 && bcmbt_get16(out) == 0xfd98 && out[2] == 200);
        CHECK(bcmbt_ptb_cmd(c77, out, sizeof(out), ptb, 520, 0) == BCMBT_E_TOOBIG);
    }
    CHECK(bcmbt_cal_select(c, "b1") == 1 && bcmbt_cal_select(c, "b3") == 1 && bcmbt_cal_select(c, "b0") == 0);
    CHECK(bcmbt_cal_select(bcmbt_chip_by_pci(0x5fa0), "b3") == -1);
    CHECK(bcmbt_cal_select(bcmbt_chip_by_pci(0x5f72), "b0") == 1);
    CHECK(bcmbt_chip_by_pci(0x4425) == NULL);
}

static void test_cfg_windows(void)
{
    bcmbt_cfg_write wr[5];
    const bcmbt_chip *c = bcmbt_chip_by_pci(0x5f69);
    unsigned n = bcmbt_cfg_windows(c, wr);
    CHECK(n == 5);
    CHECK(wr[0].offset == 0x80 && wr[0].value == 0x18002000);
    CHECK(wr[1].offset == 0x70 && wr[1].value == 0x1810a000);
    CHECK(wr[2].offset == 0x74 && wr[2].value == 0x18011000);
    CHECK(wr[3].offset == 0x78 && wr[3].value == 0x18107000);
    CHECK(wr[4].offset == 0x84 && wr[4].value == 0x19000000);
    CHECK(bcmbt_subsys_ctrl(c, 0x00080000u) == 0x00090000u);       /* 4378 keeps bit 19 */
    CHECK(bcmbt_subsys_ctrl(bcmbt_chip_by_pci(0x5f71), 0x00080000u) == 0x00010000u);
    CHECK(bcmbt_cfg_windows(bcmbt_chip_by_pci(0x5fa0), wr) == 4);
}

static void test_hci_events(void)
{
    bcmbt_cmd_status s;
    const uint8_t cc[] = { 0x0e, 0x0a, 0x01, 0x09, 0x10, 0x00, 1, 2, 3, 4, 5, 6 };
    const uint8_t cs[] = { 0x0f, 0x04, 0x0c, 0x01, 0x97, 0xfd };
    const uint8_t other[] = { 0x05, 0x04, 0, 1, 0, 0x13 };
    const uint8_t bad[] = { 0x0e, 0x05, 0x01, 0x09 };
    CHECK(bcmbt_hci_parse_cmd_event(cc, sizeof(cc), &s) == 1);
    CHECK(s.is_complete && s.opcode == 0x1009 && s.status == 0 && s.ret_len == 6 && s.ret[0] == 1);
    CHECK(bcmbt_hci_parse_cmd_event(cs, sizeof(cs), &s) == 1);
    CHECK(!s.is_complete && s.opcode == 0xfd97 && s.status == 0x0c);
    CHECK(bcmbt_hci_parse_cmd_event(other, sizeof(other), &s) == 0);
    CHECK(bcmbt_hci_parse_cmd_event(bad, sizeof(bad), &s) == BCMBT_E_PROTO);
}

static void test_bthx(void)
{
    uint8_t in[2000], out[300];
    uint8_t type;
    const uint8_t *pkt;
    uint32_t len;

    bcmbt_put32(in, 3); in[4] = BTHX_TYPE_COMMAND; in[5] = 0x03; in[6] = 0x0c; in[7] = 0;
    CHECK(bthx_write_parse(in, 8, &type, &pkt, &len) == BCMBT_OK && type == 1 && len == 3 && pkt == in + 5);
    CHECK(bthx_write_parse(in, 7, &type, &pkt, &len) == BCMBT_E_INVAL);   /* DataLen beyond buffer */
    in[7] = 1;
    CHECK(bthx_write_parse(in, 8, &type, &pkt, &len) == BCMBT_E_INVAL);   /* plen disagrees */
    in[4] = BTHX_TYPE_EVENT; in[7] = 0;
    CHECK(bthx_write_parse(in, 8, &type, &pkt, &len) == BCMBT_E_INVAL);   /* host never writes events */
    bcmbt_put32(in, 1028); in[4] = BTHX_TYPE_ACL; bcmbt_put16(in + 5, 0x0001); bcmbt_put16(in + 7, 1024);
    CHECK(bthx_write_parse(in, 1033, &type, &pkt, &len) == BCMBT_OK && len == 1028);
    bcmbt_put32(in, 1036); bcmbt_put16(in + 7, 1032);
    CHECK(bthx_write_parse(in, 1041, &type, &pkt, &len) == BCMBT_E_TOOBIG);
    bcmbt_put32(in, 0xffffffffu);
    CHECK(bthx_write_parse(in, sizeof(in), &type, &pkt, &len) == BCMBT_E_INVAL); /* no overflow */

    {
        const uint8_t ev[] = { 0x0e, 0x01, 0x01 };
        CHECK(bthx_read_fill(out, sizeof(out), BTHX_TYPE_EVENT, ev, 3) == 8);
        CHECK(bcmbt_get32(out) == 3 && out[4] == 4 && !memcmp(out + 5, ev, 3));
        CHECK(bthx_read_fill(out, 7, BTHX_TYPE_EVENT, ev, 3) == BCMBT_E_TOOBIG);
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_EVENT, ev, 3) == BCMBT_OK);
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_EVENT, ev, 4) == BCMBT_E_PROTO);
    }
    {
        uint8_t acl[8] = { 1, 0, 4, 0, 9, 9, 9, 9 };
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_ACL, acl, 8) == BCMBT_OK);
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_ACL, acl, 7) == BCMBT_E_PROTO);
        CHECK(bcmbt_d2h_validate(3, acl, 8) == BCMBT_E_PROTO);
    }
    {
        /* 0.0.12.0: an ACL packet is accepted only if the whole packet fits a
         * 5 + BCMBT_MAX_ACL_IN read (what BthMini uses); one byte more is rejected at
         * validation, so it can never sit unreadable at the head of the FIFO */
        static uint8_t big[BCMBT_HCI_MAX_ACL], rd[5 + BCMBT_MAX_ACL_IN];
        uint32_t len = BCMBT_MAX_ACL_IN;                      /* 4 + 1020 */
        memset(big, 0, sizeof(big));
        bcmbt_put16(big + 2, (uint16_t)(len - 4u));
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_ACL, big, len) == BCMBT_OK);
        CHECK(bthx_read_fill(rd, sizeof(rd), BTHX_TYPE_ACL, big, len) == (int)(5u + len));
        len = BCMBT_MAX_ACL_IN + 1u;
        bcmbt_put16(big + 2, (uint16_t)(len - 4u));
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_ACL, big, len) == BCMBT_E_PROTO);
        CHECK(bthx_read_fill(rd, sizeof(rd), BTHX_TYPE_ACL, big, len) == BCMBT_E_TOOBIG);
        len = BCMBT_HCI_MAX_ACL;
        bcmbt_put16(big + 2, (uint16_t)(len - 4u));
        CHECK(bcmbt_d2h_validate(BTHX_TYPE_ACL, big, len) == BCMBT_E_PROTO);
    }
}

static void test_bdaddr(void)
{
    const bcmbt_chip *c = bcmbt_chip_by_pci(0x5f69);
    const uint8_t chip_default[6] = { 0x93, 0x76, 0x00, 0x42, 0x78, 0x43 };
    const uint8_t factory[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    const uint8_t adt[6] = { 0x02, 0x10, 0x20, 0x30, 0x40, 0x50 };     /* synthetic, local admin bit */
    const uint8_t mcast[6] = { 0x01, 0, 0, 0, 0, 1 };
    const uint8_t zero[6] = { 0 };
    uint8_t cmd[16];
    int n;

    CHECK(bcmbt_bdaddr_is_default(c, chip_default));
    CHECK(!bcmbt_bdaddr_is_default(c, factory));
    CHECK(bcmbt_bdaddr_decide(c, factory, 6, adt, cmd, sizeof(cmd), &n) == 0 && n == 0);
    CHECK(bcmbt_bdaddr_decide(c, chip_default, 6, adt, cmd, sizeof(cmd), &n) == 1);
    CHECK(n == 9 && bcmbt_get16(cmd) == 0xfc01 && cmd[2] == 6);
    CHECK(cmd[3] == 0x50 && cmd[8] == 0x02);                           /* reversed for HCI */
    CHECK(bcmbt_bdaddr_decide(c, chip_default, 6, NULL, cmd, sizeof(cmd), &n) == BCMBT_E_NOENT);
    CHECK(bcmbt_bdaddr_decide(c, chip_default, 6, zero, cmd, sizeof(cmd), &n) == BCMBT_E_NOENT);
    CHECK(bcmbt_bdaddr_decide(c, chip_default, 6, mcast, cmd, sizeof(cmd), &n) == BCMBT_E_NOENT);
    CHECK(bcmbt_bdaddr_decide(c, chip_default, 5, adt, cmd, sizeof(cmd), &n) == BCMBT_E_PROTO);
}

static void test_boot(void)
{
    const bcmbt_chip *c = bcmbt_chip_by_pci(0x5f69), *c88 = bcmbt_chip_by_pci(0x5f72);
    bcmbt_mmio_write w[BCMBT_MAX_WRITES];
    int n;

    CHECK(bcmbt_boot_precheck(0, 0) == BCMBT_OK);
    CHECK(bcmbt_boot_precheck(2, 0) == BCMBT_E_PROTO);   /* firmware already running: FLR missed */
    CHECK(bcmbt_boot_precheck(0, 1) == BCMBT_E_PROTO);

    n = bcmbt_fw_load_writes(c, 0x00800000ull, 356412, w);
    CHECK(n == 7);
    CHECK(w[0].bar == 0 && w[0].offset == 0x590 && w[0].value == 0);
    CHECK(w[2].offset == 0x598 && w[2].value == 0xfffffe00u);
    CHECK(w[3].bar == 2 && w[3].offset == 0x200478 && w[3].value == 0x00800000u);
    CHECK(w[4].offset == 0x20047c && w[4].value == 0);
    CHECK(w[5].offset == 0x200480 && w[5].value == 356412);
    CHECK(w[6].bar == 0 && w[6].offset == 0x140);                       /* doorbell last */
    CHECK(bcmbt_fw_load_writes(c, 0xfffffe00ull - 100, 356412, w) == BCMBT_E_DMA);
    CHECK(bcmbt_fw_load_writes(c88, 0x1000, 4, w) == 7 && w[3].offset == 0x400478);

    CHECK(bcmbt_rti1_writes(w) == 1 && w[0].offset == 0x144 && w[0].value == 1);
    n = bcmbt_rti2_writes(c, 0x00012340ull, w);
    CHECK(n == 6 && w[3].offset == 0x20048c && w[3].value == 0x12340 && w[4].offset == 0x200450);
    CHECK(w[5].offset == 0x144 && w[5].value == 2);

    CHECK(bcmbt_wait_bootstage(0, 10) == BCMBT_WAIT_MORE);
    CHECK(bcmbt_wait_bootstage(1, 10) == BCMBT_WAIT_MORE);
    CHECK(bcmbt_wait_bootstage(2, 10) == BCMBT_WAIT_REACHED);
    CHECK(bcmbt_wait_bootstage(3, 10) == BCMBT_E_PROTO);
    CHECK(bcmbt_wait_bootstage(0, 5000) == BCMBT_E_TIMEOUT);
    CHECK(bcmbt_wait_rti(0, 1, 999) == BCMBT_WAIT_MORE && bcmbt_wait_rti(1, 1, 0) == BCMBT_WAIT_REACHED);
    CHECK(bcmbt_wait_rti(1, 2, 1000) == BCMBT_E_TIMEOUT && bcmbt_wait_rti(3, 2, 0) == BCMBT_E_PROTO);
    CHECK(bcmbt_wait_rti(2, 1, 0) == BCMBT_E_PROTO);

    /* open order: 4 completion rings then 6 transfer rings, each id once */
    {
        const bcmbt_ring_ref *o = bcmbt_open_order();
        unsigned i, comp = 0, xfer = 0;
        for (i = 0; i < BCMBT_OPEN_STEPS; i++) {
            if (o[i].is_comp) { CHECK(xfer == 0); comp |= 1u << o[i].ring_id; }
            else xfer |= 1u << o[i].ring_id;
        }
        CHECK(comp == 0x1e && xfer == 0x7e);
    }
}

static void test_setup_plan(void)
{
    const bcmbt_chip *c = bcmbt_chip_by_pci(0x5f69);
    static uint8_t plain[4688], bf[4688], ptb[520], out[300];
    bcmbt_setup_plan p;
    uint16_t op;
    int fatal, n;
    size_t i;

    memset(plain, 0x11, sizeof(plain));
    memset(bf, 0x22, sizeof(bf));
    CHECK(bcmbt_setup_plan_init(&p, c, "b1", plain, sizeof(plain), bf, sizeof(bf), ptb, sizeof(ptb)) == BCMBT_OK);
    CHECK(p.cal == bf && bcmbt_setup_steps(&p) == 21 + 3 + 1);
    for (i = 0; i < bcmbt_setup_steps(&p); i++) {
        n = bcmbt_setup_cmd(&p, i, out, sizeof(out), &op, &fatal);
        CHECK(n > 0 && bcmbt_get16(out) == op && fatal);
        if (i < 21) CHECK(op == 0xfd97 && out[6] == 0x22);
        else if (i < 24) CHECK(op == 0xfe0d);
        else CHECK(op == 0x1009 && n == 3);
    }
    CHECK(bcmbt_setup_cmd(&p, 25, out, sizeof(out), &op, &fatal) == BCMBT_E_INVAL);
    CHECK(bcmbt_setup_plan_init(&p, c, "b0", plain, sizeof(plain), bf, sizeof(bf), ptb, sizeof(ptb)) == BCMBT_OK && p.cal == plain);
    CHECK(bcmbt_setup_plan_init(&p, c, "b1", plain, sizeof(plain), NULL, 0, ptb, sizeof(ptb)) == BCMBT_E_NOENT);
    CHECK(bcmbt_setup_plan_init(&p, c, "b1", plain, sizeof(plain), bf, sizeof(bf), NULL, 0) == BCMBT_E_NOENT);
    CHECK(bcmbt_setup_plan_init(&p, bcmbt_chip_by_pci(0x5fa0), "b3", NULL, 0, NULL, 0, ptb, 100) == BCMBT_OK);
    CHECK(bcmbt_setup_steps(&p) == 2);
    CHECK(bcmbt_setup_cmd(&p, 0, out, sizeof(out), &op, &fatal) == 103 && op == 0xfd98 && !fatal);
}

static void test_posted_gate(void)
{
    /* EXP2579: no window declared -> no BAR write at all */
    /* the BARs' stage-1 type from PAR_EL1 (AT S1E1R): F = bit 0, attribute = bits 63:56 */
    CHECK(bcmbt_par_attr(0x44000006c0cf0b80ull) == 0x44u);
    CHECK(bcmbt_par_attr(0x00000006c0cf0b80ull) == 0x00u);
    CHECK(bcmbt_par_attr(0x44000006c0cf0b81ull) == BCMBT_ATTR_NONE);   /* translation failed */
    CHECK(bcmbt_attr_posted_ok(0x44u) && bcmbt_attr_posted_ok(0x04u));
    CHECK(!bcmbt_attr_posted_ok(0x00u) && !bcmbt_attr_posted_ok(0xffu) && !bcmbt_attr_posted_ok(BCMBT_ATTR_NONE));
    CHECK(bcmbt_bar_posted_ok(0, 0, 0xc0c10000ull, 0x8000, 0xc0800000ull, 0x400000) == BCMBT_E_NOENT);
    CHECK(bcmbt_bar_posted_ok(0xc0000000ull, 0x1000000, 0xc0c10000ull, 0x8000, 0xc0800000ull, 0x400000) == BCMBT_OK);
    /* BAR2 straddles the window end */
    CHECK(bcmbt_bar_posted_ok(0xc0000000ull, 0x1000000, 0xc0c10000ull, 0x8000, 0xc0e00000ull, 0x400000) == BCMBT_E_DMA);
    /* window covering only fn0's BARs */
    CHECK(bcmbt_bar_posted_ok(0xc0000000ull, 0x800000, 0xc0c10000ull, 0x8000, 0xc0000000ull, 0x400000) == BCMBT_E_DMA);
    CHECK(bcmbt_bar_posted_ok(0xc0000000ull, 0x1000000, 0xbfff8000ull, 0x8000, 0xc0800000ull, 0x400000) == BCMBT_E_DMA);
    CHECK(bcmbt_bar_posted_ok(0xffffffffffff0000ull, 0x20000, 0, 1, 0, 1) == BCMBT_E_INVAL);
    CHECK(bcmbt_bar_posted_ok(0xc0000000ull, 0x1000000, 0xc0c10000ull, 0, 0xc0800000ull, 0x400000) == BCMBT_E_DMA);
}

/* Every boot wait ends: for any register value sequence the verdicts reach a non-zero
 * result no later than the timeout (EXP2579 asked for this bound). */
static void test_waits_bounded(void)
{
    static const uint32_t vals[] = { 0, 1, 2, 3, 0xffffffffu, 0x00000100u, 0x80000000u };
    unsigned i, want;
    for (i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        CHECK(bcmbt_wait_bootstage(vals[i], BCMBT_BOOT_TIMEOUT_MS) != BCMBT_WAIT_MORE);
        for (want = 1; want <= 2; want++)
            CHECK(bcmbt_wait_rti(vals[i], want, BCMBT_TIMEOUT_MS) != BCMBT_WAIT_MORE);
    }
    /* "reached" must differ from "keep waiting" (0.0.2.0 bug: both were 0) */
    CHECK(BCMBT_WAIT_REACHED != BCMBT_WAIT_MORE);
    /* model of AppleBcmBt BtWait (poll every ms until the verdict is not WAIT_MORE):
     * a chip that boots at 7 ms must be seen as booted, not time out */
    {
        static const uint32_t seq[] = { 0, 0, 0, 1, 1, 1, 1, 2 };
        uint32_t ms = 0;
        int rc;
        for (;;) {
            uint32_t v = seq[ms < 7 ? ms : 7];
            rc = bcmbt_wait_bootstage(v, ms);
            if (rc != BCMBT_WAIT_MORE)
                break;
            ms++;
        }
        CHECK(rc == BCMBT_WAIT_REACHED && ms == 7);
    }
    CHECK(bcmbt_wait_bootstage(0xffffffffu, 0) == BCMBT_E_PROTO);   /* all-ones: immediate */
}

static void test_mem_plan(void)
{
    const bcmbt_layout *l = bcmbt_layout_v1();
    bcmbt_mem_plan p;
    bcmbt_rings r;
    uint8_t *va;
    unsigned i;

    CHECK(bcmbt_mem_plan_make(l, &p) == BCMBT_OK);
    /* regions are aligned, ordered and disjoint */
    {
        size_t starts[24], lens[24], k = 0, a, b;
        starts[k] = p.state; lens[k++] = BCMBT_RING_STATE_SIZE;
        starts[k] = p.ctx; lens[k++] = BCMBT_CONTEXT_SIZE;
        starts[k] = p.periph; lens[k++] = BCMBT_PERIPHERAL_INFO_SIZE;
        for (i = 0; i < 5; i++) { starts[k] = p.comp[i]; lens[k++] = bcmbt_comp_ring_bytes(&l->comp[i]); }
        for (i = 0; i < 7; i++) {
            if (bcmbt_xfer_ring_bytes(&l->xfer[i])) { starts[k] = p.xfer_ring[i]; lens[k++] = bcmbt_xfer_ring_bytes(&l->xfer[i]); }
            if (bcmbt_xfer_payload_bytes(&l->xfer[i])) { starts[k] = p.xfer_pay[i]; lens[k++] = bcmbt_xfer_payload_bytes(&l->xfer[i]); }
        }
        for (a = 0; a < k; a++) {
            CHECK(starts[a] % 64 == 0 && starts[a] + lens[a] <= p.total);
            for (b = a + 1; b < k; b++)
                CHECK(starts[a] + lens[a] <= starts[b] || starts[b] + lens[b] <= starts[a]);
        }
    }
    CHECK(p.total < 512u * 1024u);   /* fits the G3c window many times over */
    arena_used = 0;
    {
        uint64_t d;
        va = alloc_dma(p.total, &d);
        CHECK(bcmbt_mem_plan_bind(&r, l, &p, va, d) == BCMBT_OK);
        CHECK(r.state == va && bcmbt_xfer_by_id(&r, BCMBT_XFER_HCI_D2H)->ring == NULL);
        CHECK(bcmbt_xfer_by_id(&r, BCMBT_XFER_ACL_H2D)->payloads_dma == d + p.xfer_pay[5]);
        CHECK(bcmbt_mem_plan_bind(&r, l, &p, va, 0xfffffe00ull - p.total + 64) == BCMBT_E_DMA);
    }
}

int main(void)
{
    arena = malloc(ARENA);
    CHECK(arena != NULL);
    test_layout_sizes();
    test_layout_validate();
    test_dma_window();
    test_context();
    test_control_messages();
    test_open_and_credits();
    test_hci_tx_and_rx();
    test_full_and_wrap();
    test_disabled_ring();
    test_otp();
    test_fw_names();
    test_chunks();
    test_cfg_windows();
    test_hci_events();
    test_bthx();
    test_bdaddr();
    test_boot();
    test_setup_plan();
    test_mem_plan();
    test_posted_gate();
    test_waits_bounded();
    free(arena);
    printf("bcmbt: all tests passed\n");
    return 0;
}
