/* SPDX-License-Identifier: MIT */
/* See bcm_msgbuf.h for contracts and behaviour references. */
#include "bcm_msgbuf.h"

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
        off = PAGE4K(off + r->max_item * r->item_size);
    }
    out->scratch_off = off;
    off = PAGE4K(off + BCM_MB_SCRATCH_LEN);
    out->ringupd_off = off;
    off = PAGE4K(off + BCM_MB_RINGUPD_LEN);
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

/* Completions: hdr(8) status(2) flow_ring_id(2) then per type (msgbuf.c structs). */
void bcm_mb_decode(const uint8_t *item, bcm_mb_completion *out)
{
    out->msgtype = item[0];
    out->ifidx = item[1];
    out->request_id = get32(item + 4);
    out->status = (int16_t)get16(item + 8);
    out->resp_len = out->trans_id = out->event_len = 0;
    out->cmd = 0;
    if (out->msgtype == BCM_MSG_IOCTL_CMPLT) {
        out->resp_len = get16(item + 12);
        out->trans_id = get16(item + 14);
        out->cmd = get32(item + 16);
    } else if (out->msgtype == BCM_MSG_WL_EVENT) {
        out->event_len = get16(item + 12);
    }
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
