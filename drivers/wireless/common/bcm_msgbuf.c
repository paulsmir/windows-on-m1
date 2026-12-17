/* SPDX-License-Identifier: MIT */
/* See bcm_msgbuf.h for contracts and behaviour references. */
#include "bcm_msgbuf.h"

#include <string.h>

static const uint32_t ring_max_item[BCM_RING_COUNT] = {64u, 2048u, 64u, 1024u, 2048u};
static const uint32_t ring_item_v7[BCM_RING_COUNT] = {40u, 32u, 24u, 24u, 40u};
static const uint32_t ring_item_pre_v7[BCM_RING_COUNT] = {40u, 32u, 24u, 16u, 32u};

#define PAGE4K(x) (((x) + 0xfffu) & ~0xfffu)

int bcm_mb_make_layout(uint32_t version, bcm_mb_layout *out)
{
    uint32_t off = 0;
    unsigned i;
    if (version < BCM_SH_MIN_VERSION || version > BCM_SH_MAX_VERSION)
        return -1;
    for (i = 0; i < BCM_RING_COUNT; i++) {
        bcm_mb_ring *r = &out->ring[i];
        r->max_item = ring_max_item[i];
        r->item_size = version >= 7u ? ring_item_v7[i] : ring_item_pre_v7[i];
        r->w = r->r = 0;
        r->w_idx_addr = r->r_idx_addr = 0;
        r->buf_off = off;
        bcm_mb_ring_reset_phase(r);             /* 0.1.40.0: every common ring starts at phase 1 */
        r->hdr_mode = BCM_HDR_NONE;
        off = PAGE4K(off + r->max_item * r->item_size);
    }
    out->scratch_off = off;
    off = PAGE4K(off + BCM_MB_SCRATCH_LEN);
    out->ringupd_off = off;
    out->trap_off = off + BCM_MB_RINGUPD_LEN;   /* 0.1.57.0: same page, nothing moves */
    off = PAGE4K(out->trap_off + BCM_MB_TRAPBUF_LEN);
    out->ioctl_req_off = off;
    off = PAGE4K(off + BCM_MB_IOCTL_REQ_LEN);
    for (i = 0; i < BCM_MB_POSTED_IOCTL; i++) {
        out->ioctl_buf_off[i] = off;
        off += BCM_MB_CTRL_BUF_LEN;
    }
    for (i = 0; i < BCM_MB_POSTED_EVENT; i++) {
        out->event_buf_off[i] = off;
        off += BCM_MB_CTRL_BUF_LEN;
    }
    off = PAGE4K(off);
    out->idx_off = off;
    out->idx_host = 0;
    out->idx_len = 0;
    out->idx_h2d_w = out->idx_h2d_r = out->idx_d2h_w = out->idx_d2h_r = 0;
    out->idx_sz = out->max_sub = out->max_flow = out->h2d_w_base = out->h2d_r_base = 0;
    off += BCM_MB_IDX_LEN;
    out->total = PAGE4K(off);
    return 0;
}

int bcm_mb_set_dma_indices(bcm_mb_layout *l, uint32_t max_sub, uint32_t max_compl,
                           uint32_t idx_sz)
{
    unsigned i;
    uint32_t len;
    if ((idx_sz != 2u && idx_sz != 4u) || max_sub < BCM_RING_H2D_COUNT ||
        max_compl < BCM_RING_COUNT - BCM_RING_H2D_COUNT || max_sub > 0xffffu || max_compl > 0xffffu)
        return -1;
    len = (max_sub + max_compl) * idx_sz * 2u;
    if (len > BCM_MB_IDX_LEN)
        return -1;
    l->idx_h2d_w = 0;
    l->idx_h2d_r = max_sub * idx_sz;
    l->idx_d2h_w = 2u * max_sub * idx_sz;
    l->idx_d2h_r = l->idx_d2h_w + max_compl * idx_sz;
    for (i = 0; i < BCM_RING_COUNT; i++) {
        uint32_t k = i < BCM_RING_H2D_COUNT ? i : i - BCM_RING_H2D_COUNT;
        l->ring[i].w_idx_addr = (i < BCM_RING_H2D_COUNT ? l->idx_h2d_w : l->idx_d2h_w) + idx_sz * k;
        l->ring[i].r_idx_addr = (i < BCM_RING_H2D_COUNT ? l->idx_h2d_r : l->idx_d2h_r) + idx_sz * k;
    }
    l->idx_len = len;
    l->idx_host = 1;
    l->idx_sz = idx_sz;
    l->max_sub = max_sub;
    l->h2d_w_base = l->idx_h2d_w;
    l->h2d_r_base = l->idx_h2d_r;
    return 0;
}

void bcm_mb_set_tcm_indices(bcm_mb_layout *l, uint32_t h2d_w, uint32_t h2d_r, uint32_t d2h_w,
                            uint32_t d2h_r)
{
    unsigned i;
    for (i = 0; i < BCM_RING_COUNT; i++) {
        uint32_t k = i < BCM_RING_H2D_COUNT ? i : i - BCM_RING_H2D_COUNT;
        l->ring[i].w_idx_addr = (i < BCM_RING_H2D_COUNT ? h2d_w : d2h_w) + 4u * k;
        l->ring[i].r_idx_addr = (i < BCM_RING_H2D_COUNT ? h2d_r : d2h_r) + 4u * k;
    }
    l->idx_host = 0;
    l->idx_sz = 4u;
    l->max_sub = 0;           /* TCM blocks: bounded by max_flow only */
    l->h2d_w_base = h2d_w;
    l->h2d_r_base = h2d_r;
}

void bcm_mb_set_max_flow(bcm_mb_layout *l, uint32_t max_flow)
{
    l->max_flow = max_flow;
}

int bcm_mb_flowring_init(const bcm_mb_layout *l, uint32_t flowid, uint32_t buf_off, bcm_mb_ring *out)
{
    return bcm_mb_flowring_init_n(l, flowid, buf_off, BCM_FLOWRING_MAX_ITEM, out);
}

uint32_t bcm_flow_max_items_key(uint32_t raw)
{
    return raw == 256u ? 256u : raw == BCM_FLOWRING_CAP_ITEM ? BCM_FLOWRING_CAP_ITEM : BCM_FLOWRING_MAX_ITEM;
}

int bcm_mb_flowring_init_n(const bcm_mb_layout *l, uint32_t flowid, uint32_t buf_off, uint32_t max_items,
                           bcm_mb_ring *out)
{
    uint32_t slot = BCM_FLOWRING_IDSTART + flowid;
    if (!l->idx_sz || flowid >= l->max_flow || (l->max_sub && slot >= l->max_sub))
        return -1;
    if (max_items == 0 || max_items > BCM_FLOWRING_CAP_ITEM)
        return -1;                              /* the host slot is sized for BCM_FLOWRING_CAP_ITEM */
    out->max_item = max_items;
    out->item_size = BCM_FLOWRING_ITEMSIZE;
    out->w = out->r = 0;
    bcm_mb_ring_reset_phase(out);               /* 0.1.40.0: a (re)created flowring starts at 1 */
    out->w_idx_addr = l->h2d_w_base + l->idx_sz * slot;
    out->r_idx_addr = l->h2d_r_base + l->idx_sz * slot;
    out->buf_off = buf_off;
    return 0;
}

/* One slot stays free so that w == r always means empty (commonring.c). */
uint32_t bcm_mb_ring_space(const bcm_mb_ring *ring)
{
    if (ring->w >= ring->r)
        return ring->max_item - (ring->w - ring->r) - 1u;
    return ring->r - ring->w - 1u;
}

uint32_t bcm_mb_ring_write_slot(const bcm_mb_ring *ring)
{
    return ring->buf_off + ring->w * ring->item_size;
}

void bcm_mb_ring_commit(bcm_mb_ring *ring, uint32_t n)
{
    ring->w = (ring->w + n) % ring->max_item;
}

uint32_t bcm_mb_ring_avail(const bcm_mb_ring *ring)
{
    if (ring->w >= ring->r)
        return ring->w - ring->r;
    return ring->max_item - ring->r + ring->w;
}

uint32_t bcm_mb_ring_read_slot(const bcm_mb_ring *ring)
{
    return ring->buf_off + ring->r * ring->item_size;
}

void bcm_mb_ring_consume(bcm_mb_ring *ring, uint32_t n)
{
    ring->r = (ring->r + n) % ring->max_item;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)(v & 0xffffu));
    put16(p + 2, (uint16_t)(v >> 16));
}
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static void clear(uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        p[i] = 0;
}

/* struct msgbuf_rx_ioctl_resp_or_event: hdr(8) host_buf_len(2) rsvd(6) addr(8) rsvd(16) */
void bcm_mb_encode_buf_post(uint8_t *slot, uint32_t item_size, int event, uint32_t pktid,
                            uint64_t addr, uint16_t len)
{
    clear(slot, item_size);
    slot[0] = (uint8_t)(event ? BCM_MSG_EVENT_BUF_POST : BCM_MSG_IOCTLRESP_BUF_POST);
    put32(slot + 4, pktid);
    put16(slot + 8, len);
    put32(slot + 16, (uint32_t)(addr & 0xffffffffu));
    put32(slot + 20, (uint32_t)(addr >> 32));
}

/* struct msgbuf_ioctl_req_hdr: hdr(8) cmd(4) trans_id(2) in_len(2) out_len(2) rsvd(6)
 * req_buf_addr(8) rsvd(8) */
void bcm_mb_encode_ioctl(uint8_t *slot, uint32_t item_size, uint32_t cmd, uint16_t trans_id,
                         uint16_t in_len, uint16_t out_len, uint64_t req_addr)
{
    clear(slot, item_size);
    slot[0] = BCM_MSG_IOCTLPTR_REQ;
    put32(slot + 4, BCM_IOCTL_REQ_PKTID);
    put32(slot + 8, cmd);
    put16(slot + 12, trans_id);
    put16(slot + 14, in_len);
    put16(slot + 16, out_len);
    put32(slot + 24, (uint32_t)(req_addr & 0xffffffffu));
    put32(slot + 28, (uint32_t)(req_addr >> 32));
}

static void put_addr(uint8_t *p, uint64_t a)
{
    put32(p, (uint32_t)(a & 0xffffffffu));
    put32(p + 4, (uint32_t)(a >> 32));
}

/* struct msgbuf_tx_msghdr: hdr(8) txhdr(14) flags(1) seg_cnt(1) metadata_buf_addr(8)
 * data_buf_addr(8) metadata_buf_len(2) data_len(2) rsvd(4) = 48 */
void bcm_mb_encode_tx_post(uint8_t *slot, uint32_t item_size, uint8_t ifidx, uint32_t pktid,
                           uint8_t prio, const uint8_t eth_hdr[14], uint64_t data_addr,
                           uint16_t data_len)
{
    unsigned i;
    clear(slot, item_size);
    slot[0] = BCM_MSG_TX_POST;
    slot[1] = ifidx;
    put32(slot + 4, pktid + 1u);
    for (i = 0; i < BCM_ETH_HLEN; i++)
        slot[8 + i] = eth_hdr[i];
    slot[22] = (uint8_t)(BCM_PKT_FLAGS_FRAME_802_3 | (uint8_t)((prio & 7u) << BCM_PKT_FLAGS_PRIO_SHIFT));
    slot[23] = 1;
    put_addr(slot + 32, data_addr);
    put16(slot + 42, data_len);
}

/* struct msgbuf_rx_bufpost: hdr(8) metadata_buf_len(2) data_buf_len(2) rsvd(4)
 * metadata_buf_addr(8) data_buf_addr(8) = 32 */
void bcm_mb_encode_rxbuf_post(uint8_t *slot, uint32_t item_size, uint32_t pktid,
                              uint64_t addr, uint16_t len)
{
    clear(slot, item_size);
    slot[0] = BCM_MSG_RXBUF_POST;
    put32(slot + 4, pktid);
    put16(slot + 10, len);
    put_addr(slot + 24, addr);
}

/* struct msgbuf_tx_flowring_create_req: hdr(8) da(6) sa(6) tid(1) if_flags(1)
 * flow_ring_id(2) tc(1) priority(1) int_vector(2) max_items(2) len_item(2)
 * flow_ring_addr(8) = 40 */
void bcm_mb_encode_flow_create(uint8_t *slot, uint32_t item_size, uint8_t ifidx,
                               uint16_t flowid, const uint8_t da[6], const uint8_t sa[6],
                               uint8_t tid, uint64_t ring_addr)
{
    bcm_mb_encode_flow_create_n(slot, item_size, ifidx, flowid, da, sa, tid, ring_addr,
                                (uint16_t)BCM_FLOWRING_MAX_ITEM);
}

void bcm_mb_encode_flow_create_n(uint8_t *slot, uint32_t item_size, uint8_t ifidx,
                                 uint16_t flowid, const uint8_t da[6], const uint8_t sa[6],
                                 uint8_t tid, uint64_t ring_addr, uint16_t max_items)
{
    unsigned i;
    clear(slot, item_size);
    slot[0] = BCM_MSG_FLOW_RING_CREATE;
    slot[1] = ifidx;
    for (i = 0; i < 6; i++) {
        slot[8 + i] = da[i];
        slot[14 + i] = sa[i];
    }
    slot[20] = tid;
    put16(slot + 22, (uint16_t)(flowid + BCM_FLOWRING_IDSTART));
    put16(slot + 28, max_items);
    put16(slot + 30, BCM_FLOWRING_ITEMSIZE);
    put_addr(slot + 32, ring_addr);
}

/* struct msgbuf_tx_flowring_delete_req: hdr(8) flow_ring_id(2) reason(2) rsvd(28) = 40 */
void bcm_mb_encode_flow_delete(uint8_t *slot, uint32_t item_size, uint8_t ifidx, uint16_t flowid)
{
    clear(slot, item_size);
    slot[0] = BCM_MSG_FLOW_RING_DELETE;
    slot[1] = ifidx;
    put16(slot + 8, (uint16_t)(flowid + BCM_FLOWRING_IDSTART));
}

/* Completions: hdr(8) status(2) flow_ring_id(2) then per type (msgbuf.c structs). */
void bcm_mb_decode(const uint8_t *item, bcm_mb_completion *out)
{
    out->msgtype = item[0];
    out->ifidx = item[1];
    out->request_id = get32(item + 4);
    out->status = (int16_t)get16(item + 8);
    out->resp_len = out->trans_id = out->event_len = 0;
    out->flow_ring_id = out->tx_status = out->data_len = out->data_offset = out->flags = 0;
    out->cmd = 0;
    out->mb_data = 0;
    if (out->msgtype == BCM_MSG_D2H_MAILBOX_DATA) {
        out->mb_data = get32(item + 12);
    } else if (out->msgtype == BCM_MSG_IOCTL_CMPLT) {
        out->resp_len = get16(item + 12);
        out->trans_id = get16(item + 14);
        out->cmd = get32(item + 16);
    } else if (out->msgtype == BCM_MSG_WL_EVENT) {
        out->event_len = get16(item + 12);
    } else if (out->msgtype == BCM_MSG_TX_STATUS) {
        out->flow_ring_id = get16(item + 10);
        out->tx_status = get16(item + 14);
    } else if (out->msgtype == BCM_MSG_RX_CMPLT) {
        out->flow_ring_id = get16(item + 10);
        out->data_len = get16(item + 14);
        out->data_offset = get16(item + 16);
        out->flags = get16(item + 18);
    } else if (out->msgtype == BCM_MSG_FLOW_RING_CREATE_CMPLT ||
               out->msgtype == BCM_MSG_FLOW_RING_DELETE_CMPLT ||
               out->msgtype == BCM_MSG_RING_STATUS) {   /* msgbuf_ring_status: same place */
        out->flow_ring_id = get16(item + 10);
    }
}

void bcm_mb_encode_h2d_mb_data(uint8_t *slot, uint32_t item_size, uint32_t data)
{
    memset(slot, 0, item_size);
    slot[0] = (uint8_t)BCM_MSG_H2D_MAILBOX_DATA;
    slot[1] = 0xffu;                    /* ifidx -1 */
    put32(slot + 8, data);
}

int bcm_mbdata_count(bcm_mbdata_counts *c, uint32_t data)
{
    const uint32_t known = BCM_D2H_DEV_D3_ACK | BCM_D2H_DEV_DS_ENTER_REQ | BCM_D2H_DEV_DS_EXIT_NOTE |
                           BCM_D2H_DEV_FWHALT;
    c->items++;
    if (!data)
        c->zero++;
    else
        c->last = data;               /* the last non-zero value */
    if (data & BCM_D2H_DEV_DS_ENTER_REQ)
        c->ds_enter++;
    if (data & BCM_D2H_DEV_DS_EXIT_NOTE)
        c->ds_exit++;
    if (data & BCM_D2H_DEV_D3_ACK)
        c->d3_ack++;
    if (data & BCM_D2H_DEV_FWHALT)
        c->fwhalt++;
    if (data & ~known)
        c->other++;
    return (data & BCM_D2H_DEV_DS_ENTER_REQ) ? 1 : 0;
}

void bcm_stall_init(bcm_stall *s)
{
    memset(s, 0, sizeof(*s));
}

int bcm_stall_tick(bcm_stall *s, uint32_t posted, uint32_t status)
{
    uint32_t out = posted - status;
    int over = posted >= status && out > BCM_STALL_MIN_OUT;
    if (!s->primed || status != s->last_status) {
        s->primed = 1;
        s->last_status = status;
        s->fired = 0;
        s->stuck = over ? 1u : 0u;
        return 0;
    }
    if (!over) {
        s->stuck = 0;
        return 0;
    }
    if (s->stuck < BCM_STALL_TICKS)
        s->stuck++;
    if (s->stuck >= BCM_STALL_TICKS && !s->fired) {
        s->fired = 1;
        s->episodes++;
        s->out_at_snap = out;
        return 1;
    }
    return 0;
}

uint32_t bcm_mb_host_cap(uint32_t flags)
{
    uint32_t cap = flags & BCM_SH_VERSION_MASK;
    if (flags & BCM_SH_HOSTRDY_DB1)
        cap |= BCM_HOSTCAP_H2D_ENABLE_HOSTRDY;
    if (flags & BCM_SH_DAR)
        cap |= BCM_HOSTCAP_H2D_DAR;
    cap |= BCM_HOSTCAP_DS_NO_OOB_DW;
    return cap;
}

void bcm_phase_begin(bcm_phase *p)
{
    uint32_t scan = p->scan + 1u;
    memset(p, 0, sizeof(*p));
    p->scan = scan;
    p->armed = 1;
    p->last_chan = 0xffffffffu;
}

static void phase_store(bcm_phase *p, uint32_t kind, uint32_t arg, uint32_t ms, uint32_t r, uint32_t w)
{
    p->s[p->n][0] = (kind & 0xffu) << 24 | (arg & 0xffu) << 16 | (ms < 0xffffu ? ms : 0xffffu);
    p->s[p->n][1] = (r & 0xffffu) << 16 | (w & 0xffffu);
    p->n++;
}

int bcm_phase_add(bcm_phase *p, uint32_t kind, uint32_t arg, uint32_t ms, uint32_t r, uint32_t w)
{
    int bulk = kind == BCM_PH_PARTIAL || kind == BCM_PH_TXPOST;
    if (!p->armed)
        return -1;
    if (kind == BCM_PH_TXPOST)
        p->txposts++;
    if (kind == BCM_PH_PARTIAL) {
        if (arg == p->last_chan)
            return 1;
        p->last_chan = arg;
    }
    if (p->n >= (bulk ? BCM_PHASE_MAX - BCM_PHASE_RESERVE : BCM_PHASE_MAX)) {
        p->dropped++;
        return -1;
    }
    phase_store(p, kind, arg, ms, r, w);
    return 0;
}

void bcm_phase_complete(bcm_phase *p, uint32_t ms, uint32_t r, uint32_t w)
{
    if (p->armed != 1)
        return;
    (void)bcm_phase_add(p, BCM_PH_COMPLETE, 0, ms, r, w);
    p->armed = 2;
    p->r_done = r;
    p->t_done = ms;
}

int bcm_phase_poll(bcm_phase *p, uint32_t ms, uint32_t r, uint32_t w)
{
    if (p->armed != 2)
        return -1;
    if (r != p->r_done) {
        p->armed = 1;
        (void)bcm_phase_add(p, BCM_PH_MOVE, 0, ms, r, w);
        p->armed = 0;
        return 1;
    }
    if (ms - p->t_done >= BCM_PHASE_WAIT_MS) {
        p->armed = 1;
        (void)bcm_phase_add(p, BCM_PH_NOMOVE, 0, ms, r, w);
        p->armed = 0;
        return 2;
    }
    return 0;
}

void bcm_mb_ring_reset_phase(bcm_mb_ring *ring)
{
    ring->phase = 1u;
    ring->wraps = 0u;
    ring->phase_mismatch = 0u;
}

void bcm_mb_ring_commit_item(bcm_mb_ring *ring, uint8_t *base)
{
    uint8_t *item = base + ring->buf_off + ring->w * ring->item_size;
    if (ring->hdr_mode == BCM_HDR_BIT0)
        item[2] = (uint8_t)(item[2] | 0x01u);
    else if (ring->hdr_mode == BCM_HDR_PHASE)
        item[2] = (uint8_t)((item[2] & 0x7eu) | 0x01u | (ring->phase ? 0x80u : 0u));
    ring->w++;
    if (ring->w >= ring->max_item) {
        ring->w = 0;
        ring->phase ^= 1u;
        ring->wraps++;
    }
}

int bcm_mb_ring_check_phase(bcm_mb_ring *ring, const uint8_t *item)
{
    uint32_t got;
    if (ring->hdr_mode != BCM_HDR_PHASE)
        return 0;
    got = (item[2] & 0x80u) ? 1u : 0u;
    if (got == ring->phase)
        return 0;
    ring->phase_mismatch++;
    return 1;
}

void bcm_mb_ring_consume_checked(bcm_mb_ring *ring, uint32_t n)
{
    while (n--) {
        ring->r++;
        if (ring->r >= ring->max_item) {
            ring->r = 0;
            ring->phase ^= 1u;
            ring->wraps++;
        }
    }
}

uint32_t bcm_mb_host_cap_dialect(uint32_t cap, uint32_t phase_bits)
{
    if (phase_bits == 1u)
        return cap | 0x300u;
    if (phase_bits == 2u)
        return cap | 0x100u;
    return cap;
}

void bcm_rsnap_begin(bcm_rsnap *s, uint32_t home_chan, uint32_t keys)
{
    uint32_t scan = s->scan + 1u, stale = s->stale;
    memset(s, 0, sizeof(*s));
    s->scan = scan;
    s->stale = stale;
    s->keys = keys;
    s->home = home_chan;
}

void bcm_rsnap_pack(const bcm_mb_ring *ring, int open, uint32_t host_idx, uint32_t dev_idx,
                    uint32_t out[2])
{
    uint32_t mis, wr;
    if (!open || !ring) {
        out[0] = 0xffffffffu;
        out[1] = 0;
        return;
    }
    mis = ring->phase_mismatch > 0x3fffu ? 0x3fffu : ring->phase_mismatch;
    wr = ring->wraps > 0xffffu ? 0xffffu : ring->wraps;
    out[0] = (dev_idx & 0xffffu) << 16 | (host_idx & 0xffffu);
    out[1] = (ring->phase ? 0x80000000u : 0u) | 0x40000000u | mis << 16 | wr;
}

int bcm_rsnap_exit_due(const bcm_rsnap *s, uint32_t chan)
{
    if (!s->p[BCM_RS_START].valid || s->p[BCM_RS_EXIT].valid)
        return 0;
    return chan != 0u && chan != s->home;
}

void bcm_rsnap_store(bcm_rsnap *s, uint32_t scan, uint32_t point, uint32_t ms, uint32_t chan,
                     uint32_t txposted, const uint32_t e[BCM_RSNAP_RINGS][2])
{
    bcm_rsnap_point *p;
    if (point >= BCM_RSNAP_POINTS)
        return;
    if (scan != s->scan) {
        s->stale++;                             /* another scan's sample: never mixed in */
        return;
    }
    if (point != BCM_RS_START && !s->p[BCM_RS_START].valid)
        return;
    p = &s->p[point];
    if (p->valid)
        return;                                 /* first sight of each point only */
    p->valid = 1;
    p->ms = ms;
    p->chan = chan;
    s->tx[point] = txposted;
    memcpy(p->e, e, sizeof(p->e));
}

void bcm_rsnap_pack_gen(const bcm_mb_ring *ring, int open, uint32_t host_idx, uint32_t dev_idx,
                        uint32_t gen, uint32_t out[2])
{
    bcm_rsnap_pack(ring, open, host_idx, dev_idx, out);
    if (out[0] != 0xffffffffu)
        out[1] = (out[1] & ~(0x3fffu << 16)) | (gen & 0x3fffu) << 16;
}

uint32_t bcm_rsnap_frozen(const bcm_rsnap *s)
{
    const bcm_rsnap_point *a = &s->p[BCM_RS_AFTER];
    const bcm_rsnap_point *x = s->p[BCM_RS_EXIT].valid ? &s->p[BCM_RS_EXIT] : &s->p[BCM_RS_START];
    uint32_t i, mask = 0;
    if (!a->valid || !x->valid)
        return 0;
    for (i = 0; i < BCM_RSNAP_H2D; i++) {
        uint32_t ea = a->e[i][0], ex = x->e[i][0];
        if (i == 1u)
            continue;                           /* 0.1.54.0: RX post is posted ahead by design */
        if (ea == 0xffffffffu || ex == 0xffffffffu)
            continue;
        if (i >= 2u && ((a->e[i][1] ^ x->e[i][1]) & (0x3fffu << 16)))
            continue;                           /* 0.1.54.0: a different ring (re-created) */
        if ((ea >> 16) != (ea & 0xffffu) && (ea >> 16) == (ex >> 16))
            mask |= 1u << i;
    }
    return mask;
}

uint32_t bcm_mb_host_cap_extra(uint32_t cap, uint32_t sh_flags, uint32_t sh_flags2,
                               uint32_t key_pkt_txstatus, uint32_t key_ds_inband,
                               uint32_t *refused)
{
    uint32_t no = 0;
    if (key_pkt_txstatus == 1u) {
        if ((sh_flags & BCM_SH_VERSION_MASK) >= 7u && (sh_flags2 & BCM_SH2_PKT_TXSTATUS))
            cap |= BCM_HOSTCAP_PKT_TXSTATUS;
        else
            no |= BCM_HOSTCAP_PKT_TXSTATUS;
    }
    if (key_ds_inband == 1u) {
        if (sh_flags & BCM_SH_INBAND_DS)
            cap |= BCM_HOSTCAP_DS_NO_OOB_DW | BCM_HOSTCAP_DS_INBAND_DW;
        else
            no |= BCM_HOSTCAP_DS_INBAND_DW;
    }
    if (refused)
        *refused = no;
    return cap;
}

int bcm_mb_txstatus_tail(const uint8_t *item, uint32_t item_size, uint32_t *lo)
{
    uint32_t i;
    int nz = 0;
    if (lo)
        *lo = 0;
    if (!item || item_size < 24u)
        return 0;
    for (i = 16u; i < 24u; i++)
        if (item[i])
            nz = 1;
    if (lo)
        *lo = (uint32_t)item[16] | (uint32_t)item[17] << 8 | (uint32_t)item[18] << 16 | (uint32_t)item[19] << 24;
    return nz;
}

uint32_t bcm_rsnap_keys(uint32_t home_away_ms, uint32_t times_mac, uint32_t low_prio,
                        uint32_t assoc_mode, uint32_t escan_ver)
{
    return (home_away_ms & 0x7ffu) | (times_mac ? 1u << 12 : 0u) | (low_prio ? 1u << 13 : 0u) |
           (assoc_mode & 0xfu) << 16 | (escan_ver & 0xfu) << 24;
}

uint32_t bcm_rsnap_verdict(const bcm_rsnap *s)
{
    const uint32_t ring = 2u;
    const bcm_rsnap_point *ps = &s->p[BCM_RS_START], *px = &s->p[BCM_RS_EXIT];
    const bcm_rsnap_point *pf = &s->p[BCM_RS_FINAL], *pa = &s->p[BCM_RS_AFTER];
    uint32_t a_start, a_exit, a_after, r_exit, r_after, w_start, w_after, g_exit;
    int fin_same, aft_same;
    if (!ps->valid || !px->valid)
        return BCM_RSV_NA;
    a_exit = px->e[ring][0];
    if (a_exit == 0xffffffffu)
        return BCM_RSV_NA;
    g_exit = (px->e[ring][1] >> 16) & 0x3fffu;
    /* 0.1.54.0: the same ring at FINAL / AFTER (open, same generation, a real index) */
    fin_same = pf->valid && pf->e[ring][0] != 0xffffffffu && (pf->e[ring][0] >> 16) != 0xffffu &&
               ((pf->e[ring][1] >> 16) & 0x3fffu) == g_exit;
    aft_same = pa->valid && pa->e[ring][0] != 0xffffffffu && (pa->e[ring][0] >> 16) != 0xffffu &&
               ((pa->e[ring][1] >> 16) & 0x3fffu) == g_exit;
    if (pf->valid && !fin_same)
        return BCM_RSV_RECREATED;              /* closed / re-created between EXIT and FINAL */
    if (!aft_same) {
        if (fin_same) {
            uint32_t a_fin = pf->e[ring][0];
            if ((a_fin >> 16) == (a_exit >> 16) && (a_fin >> 16) != (a_fin & 0xffffu))
                return BCM_RSV_FROZEN_TO_FINAL;
            if ((a_fin >> 16) != (a_exit >> 16))
                return BCM_RSV_CLEAN;          /* fetched after EXIT, then re-created */
        }
        return pa->valid ? BCM_RSV_RECREATED : BCM_RSV_NA;
    }
    a_start = ps->e[ring][0];
    a_after = pa->e[ring][0];
    r_exit = a_exit >> 16;
    r_after = a_after >> 16;
    w_after = a_after & 0xffffu;
    w_start = a_start == 0xffffffffu ? 0xffffffffu : (a_start & 0xffffu);
    if (w_start == w_after && s->tx[BCM_RS_AFTER] == s->tx[BCM_RS_START])
        return BCM_RSV_IDLE;                  /* no TX through the scan */
    if (r_after != r_exit)
        return BCM_RSV_CLEAN;
    if (w_after != r_after)
        return BCM_RSV_FROZEN;
    return BCM_RSV_IDLE;                      /* posts all fetched before EXIT: no evidence */
}

int bcm_dev_gone(uint32_t flags_first, uint32_t flags_second)
{
    return flags_first == 0xffffffffu && flags_second == 0xffffffffu;
}

void bcm_stop_plan_make(bcm_stop_plan *p, int dev_gone, uint32_t probe, int d3final, int fw_started)
{
    p->alive = !dev_gone || probe != 0xffffffffu;
    p->recovered = dev_gone && p->alive;
    p->mask = p->alive && fw_started;
    p->reset = p->alive && fw_started && d3final;
    p->bme_off = d3final || !p->alive;
}

void bcm_storm_reset(bcm_storm *s)
{
    s->win_t0 = 0;
    s->win_n = 0;
    s->run = 0;
}

uint32_t bcm_storm_isr(bcm_storm *s, uint64_t now, int claimed)
{
    if (s->win_n == 0 || now - s->win_t0 >= BCM_STORM_WINDOW) {
        s->win_t0 = now;
        s->win_n = 0;
    }
    s->win_n++;
    s->run = claimed ? 0u : s->run + 1u;
    if (s->run >= BCM_STORM_RUN)
        return 1;
    if (s->win_n > BCM_STORM_RATE)
        return 2;
    return 0;
}

uint32_t bcm_isr_plan(int rings_up, uint32_t mailboxint)
{
    if (mailboxint == 0u || mailboxint == 0xffffffffu)
        return BCM_ISR_NONE;
    return rings_up ? BCM_ISR_CLAIM : BCM_ISR_EARLY;
}

uint32_t bcm_fwhealth_tick(bcm_fwhealth *h, uint32_t trap_addr, uint32_t fwhalt, uint32_t hostword,
                           uint32_t use, uint32_t now_ms)
{
    uint32_t src = 0, valid = trap_addr != 0 && trap_addr != 0xffffffffu;
    if (h->dead)
        return 0;
    if (valid && h->cand == trap_addr)
        src |= BCM_FWH_TRAP_ADDR;
    h->cand = valid ? trap_addr : 0;
    if (fwhalt != 0)
        src |= BCM_FWH_FWHALT;
    if (use && (hostword & BCM_HOSTTRAP_FWHALT))
        src |= BCM_FWH_HOSTWORD;
    if (!src)
        return 0;
    h->dead = 1;
    h->hostword = use ? hostword : 0;
    h->source = src;
    h->trap_addr = valid ? trap_addr : 0;
    h->at_ms = now_ms;
    return src;
}

int bcm_fw_trap_record_ok(uint32_t trap_addr, uint32_t tcm_len, uint32_t len)
{
    if (trap_addr == 0 || trap_addr == 0xffffffffu || (trap_addr & 3u) != 0)
        return 0;
    return trap_addr < tcm_len && len <= tcm_len - trap_addr;
}

uint32_t bcm_fwrecover_plan(uint32_t report_only, uint32_t max, uint64_t window, bcm_fwr_budget *b, uint64_t now,
                            uint32_t store_ok)
{
    if (report_only)
        return BCM_FWR_REPORT_ONLY;
    if (!store_ok)
        return BCM_FWR_GIVE_UP;                  /* W1: no persisted budget, never restart */
    if (b->restarts && (now < b->first_t || now - b->first_t > window))
        b->restarts = 0;                         /* an earlier boot or an old incident */
    if (b->restarts >= max)
        return BCM_FWR_GIVE_UP;
    if (b->restarts == 0)
        b->first_t = now;
    b->restarts++;
    return BCM_FWR_RESTART;
}

uint32_t bcm_hosttrap_plan(uint32_t key, uint32_t flags2, uint32_t *used)
{
    if (key != 1u) {
        *used = 0;
        return 0;
    }
    if (!(flags2 & 1u)) {
        *used = 2;
        return 0;
    }
    *used = 1;
    return BCM_HOSTCAP_EXT_TRAP;
}

uint32_t bcm_hosttrap_word_flags(uint32_t word)
{
    return ((word >> 28) & 1u) | (((word >> 29) & 1u) << 1) | (((word >> 30) & 1u) << 2) |
           ((word & 0x00e00000u) ? 8u : 0u) | (((word >> 31) & 1u) << 4);
}

int bcm_release_needs_bme_off(const bcm_stop_plan *p, int fw_started)
{
    return fw_started && !p->reset && !p->bme_off;
}

uint32_t bcm_fwrecover_commit(uint32_t action, uint32_t write_ok)
{
    return action == BCM_FWR_RESTART && !write_ok ? BCM_FWR_GIVE_UP : action;
}

uint32_t bcm_fwhealth_fault(bcm_fwhealth *h, uint32_t source, uint32_t at_ms)
{
    if (h->dead)
        return 0;
    h->dead = 1;
    h->source = source;
    h->at_ms = at_ms;
    return 1;
}

uint32_t bcm_ioctl_timeout_step(uint32_t *run, uint32_t timed_out)
{
    if (!timed_out) {
        *run = 0;
        return 0;
    }
    if (*run < 0xffffffffu)
        (*run)++;
    return *run == BCM_IOCTL_FAULT_RUN ? 1u : 0u;
}

uint32_t bcm_stop_reset_choose(uint32_t key, uint32_t iface_flr, uint32_t plan_reset)
{
    if (!plan_reset)
        return BCM_STOPRST_NOT_NEEDED;
    if (key == 1u)
        return iface_flr ? BCM_STOPRST_FLR : BCM_STOPRST_FLR_UNAVAILABLE;
    if (key == 2u)
        return BCM_STOPRST_NONE;
    return BCM_STOPRST_WATCHDOG;
}

void bcm_rcv_init(bcm_rcv *m)
{
    m->faulted = m->stopped = m->source = 0;
}

uint32_t bcm_rcv_event(bcm_rcv *m, uint32_t ev, uint32_t key, uint32_t iface_flr, uint32_t plan_reset)
{
    switch (ev) {
    case BCM_RCV_E_FAULT_TRAP:
    case BCM_RCV_E_FAULT_IOCTL:
    case BCM_RCV_E_FAULT_INJECT:
        if (m->faulted || m->stopped)
            return 0;
        m->faulted = 1;
        m->source = ev;
        return BCM_RCV_A_PLAN;
    case BCM_RCV_E_STOP:
        if (m->stopped)
            return 0;
        m->stopped = 1;
        return BCM_RCV_A_STOP | (m->faulted ? 1u : 0u) << 4 | bcm_stop_reset_choose(key, iface_flr, plan_reset) << 8;
    case BCM_RCV_E_START:
        bcm_rcv_init(m);
        return 0;
    default:
        return 0;
    }
}

uint32_t bcm_chanspec_class(uint32_t cs, uint32_t *band, uint32_t *width, uint32_t *dfs)
{
    uint32_t bw, ch, n, lo, i;
    *band = *width = *dfs = 0;
    if (cs > 0xffffu)
        return 0;
    switch (cs & 0x3800u) {
    case 0x1000u: bw = 20; break;
    case 0x1800u: bw = 40; break;
    case 0x2000u: bw = 80; break;
    case 0x2800u: bw = 160; break;
    default: return 0;
    }
    switch (cs & 0xc000u) {
    case 0x0000u: *band = 2; break;
    case 0xc000u: *band = 5; break;
    case 0x4000u: *band = 6; break;
    default: return 0;
    }
    *width = bw;
    ch = cs & 0xffu;
    n = bw / 20u;
    if (*band == 5 && ch >= 2u * (n - 1u)) {
        lo = ch - 2u * (n - 1u);
        for (i = 0; i < n; i++)
            if (lo + 4u * i >= 52u && lo + 4u * i <= 144u)
                *dfs = 1;
    }
    return 1;
}

uint32_t bcm_chanspec_pack(uint32_t band, uint32_t width, uint32_t dfs)
{
    return (band & 0xffu) | (width & 0xffffu) << 8 | (dfs & 0xffu) << 24;
}

void bcm_link_info_fill(bcm_link_info *o, uint32_t chanspec, uint32_t channel, uint32_t band_id, int32_t rssi)
{
    uint32_t band = 0, width = 0, dfs = 0;
    memset(o, 0, sizeof(*o));
    o->link_id = 0;                       /* one link, no MLO */
    o->channel = channel;
    o->band_id = band_id;
    o->rssi = rssi;
    o->bandwidth_mhz = bcm_chanspec_class(chanspec, &band, &width, &dfs) && width ? width : 20u;
}

uint32_t bcm_delta_u32(uint32_t now, uint32_t prev)
{
    return now >= prev ? now - prev : 0u;
}

void bcm_txburst_reset(bcm_txburst *b)
{
    memset(b, 0, sizeof(*b));
}

uint32_t bcm_txburst_tick(bcm_txburst *b, uint32_t nz, const uint32_t hist_now[16], const uint32_t hist_prev[16],
                          uint32_t ms_since_assoc, uint32_t scan_active)
{
    uint32_t rec[BCM_TXBURST_WORDS], k;
    if (nz < BCM_TXBURST_MIN)
        return 0;
    rec[0] = ms_since_assoc;
    rec[1] = nz;
    rec[2] = scan_active ? 1u : 0u;
    for (k = 0; k < 16u; k++)
        rec[3 + k] = bcm_delta_u32(hist_now[k], hist_prev[k]);   /* review N1: never negative */
    if (b->bursts == 0)
        memcpy(b->first, rec, sizeof rec);
    memcpy(b->last, rec, sizeof rec);
    b->bursts++;
    return 1;
}

uint32_t bcm_radio_action(uint32_t want_on, uint32_t is_on)
{
    if ((want_on != 0u) == (is_on != 0u))
        return BCM_RADIO_KEEP;
    return want_on ? BCM_RADIO_UP : BCM_RADIO_DOWN;
}

uint32_t bcm_radio_reported(uint32_t want_on, uint32_t was_on, int ok)
{
    return ok ? (want_on != 0u ? 1u : 0u) : (was_on != 0u ? 1u : 0u);
}

uint32_t bcm_radio_d0_up(uint32_t host_on)
{
    return host_on != 0u ? 1u : 0u;
}

uint32_t bcm_radio_d0_indicate(uint32_t is_on, uint32_t last_reported)
{
    uint32_t on = is_on != 0u ? 1u : 0u;
    if (last_reported == BCM_RADIO_NONE)
        return on ? 0u : 1u;             /* the host assumes the capability's software state on */
    return (last_reported != 0u ? 1u : 0u) != on ? 1u : 0u;
}

void bcm_radio_ring_init(bcm_radio_ring *r)
{
    memset(r, 0xff, sizeof(*r));
    r->seq = 0;
}

void bcm_radio_ring_push(bcm_radio_ring *r, uint32_t port, uint32_t txid, uint32_t asked, uint32_t was,
                         uint32_t now, uint32_t op, uint32_t ok, uint32_t resets, uint32_t ms)
{
    uint32_t *e = r->e[r->seq % BCM_RADIO_RING_N];
    e[0] = (port & 0xffffu) << 16 | (txid & 0xffffu);
    e[1] = (asked ? 1u : 0u) | (was ? 2u : 0u) | (now ? 4u : 0u) | (op & 3u) << 4 | (ok ? 0x40u : 0u) |
           (resets & 0xffffu) << 16;
    e[2] = ms;
    r->seq++;
}

void bcm_scan_ring_init(bcm_scan_ring *r)
{
    memset(r, 0xff, sizeof(*r));
    r->seq = 0;
}

static uint32_t bcm_sat16(uint32_t v)
{
    return v > 0xffffu ? 0xffffu : v;
}

void bcm_scan_ring_push(bcm_scan_ring *r, uint32_t ms, uint32_t final, uint32_t join_bss, uint32_t bss,
                        uint32_t passive, uint32_t nch, uint32_t join_key, uint32_t flags)
{
    uint32_t *e = r->e[r->seq % BCM_SCAN_RING_N];
    e[0] = ms;
    e[1] = final;
    e[2] = bcm_sat16(join_bss) << 16 | bcm_sat16(bss);
    e[3] = bcm_sat16(passive) << 16 | bcm_sat16(nch);
    e[4] = (join_key & 0xffffu) << 16 | (flags & 0xffffu);
    r->seq++;
}

uint32_t bcm_scan_passive_count(const uint16_t *cs, size_t n, int active)
{
    size_t i;
    uint32_t c = 0, band, width, dfs;
    if (!cs || !n)
        return 0xffffu;
    if (!active)
        return bcm_sat16((uint32_t)n);
    for (i = 0; i < n; i++)
        if (bcm_chanspec_class(cs[i], &band, &width, &dfs) && dfs)
            c++;
    return c;
}

uint32_t bcm_join_key(uint32_t band, uint32_t channel)
{
    return (band & 0xffu) << 8 | (channel & 0xffu);
}
