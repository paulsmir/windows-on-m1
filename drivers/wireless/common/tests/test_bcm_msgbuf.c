/* SPDX-License-Identifier: MIT */
/* Host test of bcm_msgbuf.c: layout, ring index rules, message encodings. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_msgbuf.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }

int main(void)
{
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

    printf("test_bcm_msgbuf: all tests passed\n");
    return 0;
}
