/* SPDX-License-Identifier: MIT */
/*
 * Broadcom PCIe "msgbuf" host protocol, OS-independent and host-tested: the shared-area
 * fields the host reads from TCM, the five common rings, and the control messages the
 * bring-up needs (ioctl request, ioctl-response / event buffer posts, completions).
 *
 * Behaviour reference (ported, not copied): brcmfmac pcie.c (shared area, ring info,
 * ring memory descriptors, mailbox bits) and msgbuf.c / commonring.c (message layout,
 * ring index rules), ISC licence, Broadcom + Asahi Linux.
 */
#ifndef BCM_MSGBUF_H
#define BCM_MSGBUF_H

#include "bcm_types.h"

/* Shared area (offsets from the shared-area address in TCM) */
#define BCM_SH_FLAGS             0u
#define BCM_SH_CONSOLE_ADDR      20u
#define BCM_SH_MAX_RXBUFPOST     34u  /* u16 */
#define BCM_SH_RX_DATAOFFSET     36u
#define BCM_SH_HTOD_MB_DATA_ADDR 40u
#define BCM_SH_DTOH_MB_DATA_ADDR 44u
#define BCM_SH_RING_INFO_ADDR    48u
#define BCM_SH_DMA_SCRATCH_LEN   52u
#define BCM_SH_DMA_SCRATCH_ADDR  56u
#define BCM_SH_DMA_RINGUPD_LEN   64u
#define BCM_SH_DMA_RINGUPD_ADDR  68u
#define BCM_SH_FLAGS2            80u
#define BCM_SH_HOST_CAP          84u
#define BCM_SH_FLAGS3            108u
#define BCM_SH_HOST_CAP2         112u

#define BCM_SH_VERSION_MASK      0x00ffu
#define BCM_SH_MIN_VERSION       5u
#define BCM_SH_MAX_VERSION       7u
#define BCM_SH_DMA_INDEX         0x10000u
#define BCM_SH_DMA_2B_IDX        0x100000u
#define BCM_SH_USE_MAILBOX       0x2000000u
#define BCM_SH_HOSTRDY_DB1       0x10000000u
#define BCM_SH_DAR               0x80000000u

#define BCM_HOSTCAP_H2D_ENABLE_HOSTRDY 0x400u
#define BCM_HOSTCAP_DS_NO_OOB_DW       0x1000u
#define BCM_HOSTCAP_H2D_DAR            0x10000u

/* Ring info (at the ring-info address) */
#define BCM_RI_RINGMEM          0u
#define BCM_RI_H2D_W_IDX_PTR    4u
#define BCM_RI_H2D_R_IDX_PTR    8u
#define BCM_RI_D2H_W_IDX_PTR    12u
#define BCM_RI_D2H_R_IDX_PTR    16u
#define BCM_RI_H2D_W_IDX_HOSTADDR 20u /* u64 host address of the H2D write-index block */
#define BCM_RI_H2D_R_IDX_HOSTADDR 28u
#define BCM_RI_D2H_W_IDX_HOSTADDR 36u
#define BCM_RI_D2H_R_IDX_HOSTADDR 44u
#define BCM_RI_MAX_FLOWRINGS    52u  /* u16, after four 8-byte host addresses */
#define BCM_RI_MAX_SUBMISSION   54u
#define BCM_RI_MAX_COMPLETION   56u
/* Ring memory descriptor (one per common ring, 16 bytes) */
#define BCM_RM_MAX_ITEM         4u   /* u16 */
#define BCM_RM_LEN_ITEMS        6u   /* u16 */
#define BCM_RM_BASE_ADDR        8u   /* u64 */
#define BCM_RM_SIZE             16u

/* Mailbox / doorbell registers in the PCIe2 core (offsets in the BAR0 PCIe2 view) */
#define BCM_PCIE2_H2D_MAILBOX_0     0x140u
#define BCM_PCIE2_H2D_MAILBOX_1     0x144u
#define BCM_PCIE2_64_H2D_MAILBOX_0  0xa20u
#define BCM_PCIE2_64_H2D_MAILBOX_1  0xa24u
#define BCM_MB_INT_FN0              0x0300u
#define BCM_MB_INT_D2H_DB           0x00ff0000u
#define BCM_MB_64_INT_D2H_DB        0x0000ffffu

/* Common rings */
enum bcm_mb_ring_id {
    BCM_RING_CTRL_SUBMIT = 0,   /* H2D */
    BCM_RING_RXPOST_SUBMIT = 1, /* H2D */
    BCM_RING_CTRL_COMPLETE = 2, /* D2H */
    BCM_RING_TX_COMPLETE = 3,   /* D2H */
    BCM_RING_RX_COMPLETE = 4,   /* D2H */
    BCM_RING_COUNT = 5,
};
#define BCM_RING_H2D_COUNT 2u

typedef struct bcm_mb_ring {
    uint32_t max_item, item_size;
    uint32_t w, r;              /* host copies of the indices */
    uint32_t w_idx_addr, r_idx_addr; /* TCM addresses of the device-visible indices */
    uint32_t buf_off;           /* offset of the ring memory inside the host DMA buffer */
    /* 0.1.40.0 dialect (macOS driver, WIFI-T2-NEWER-DIALECT (a)): the ring's phase starts at
     * 1 and flips at each wrap (H2D: of w, D2H: of r); hdr_mode says what an H2D item's
     * header flags byte (offset 2) carries, or whether a D2H item's phase is checked */
    uint32_t phase, wraps, hdr_mode, phase_mismatch;
} bcm_mb_ring;
enum { BCM_HDR_NONE = 0, BCM_HDR_BIT0 = 1, BCM_HDR_PHASE = 2 };

/* Host DMA buffer layout: rings, scratch, ring-update, ioctl request, posted buffers. */
#define BCM_MB_CTRL_BUF_LEN      8192u  /* BRCMF_MSGBUF_MAX_CTL_PKT_SIZE */
#define BCM_MB_IOCTL_REQ_LEN     1518u  /* BRCMF_TX_IOCTL_MAX_MSG_SIZE */
#define BCM_MB_SCRATCH_LEN       8u
#define BCM_MB_RINGUPD_LEN       1024u
#define BCM_MB_TRAPBUF_LEN       0x208u  /* 0.1.57.0: host trap buffer (dext, flags2 bit 0 case) */
#define BCM_MB_POSTED_IOCTL      4u
#define BCM_MB_POSTED_EVENT      8u   /* BRCMF_MSGBUF_MAX_EVENTBUF_POST */
#define BCM_MB_IDX_LEN           8192u  /* host index region: (514 + 3) rings x 4 B x 2 fits */
typedef struct bcm_mb_layout {
    bcm_mb_ring ring[BCM_RING_COUNT];
    uint32_t scratch_off, ringupd_off, ioctl_req_off;
    uint32_t trap_off;          /* 0.1.57.0: BCM_MB_TRAPBUF_LEN after the ring-update area, same page */
    uint32_t ioctl_buf_off[BCM_MB_POSTED_IOCTL];
    uint32_t event_buf_off[BCM_MB_POSTED_EVENT];
    uint32_t idx_off;           /* host index region (BCM_MB_IDX_LEN bytes) */
    uint32_t idx_host;          /* 1: ring w/r_idx_addr are offsets inside the idx region */
    uint32_t idx_len;           /* bytes used: (max_sub + max_compl) * idx_sz * 2 */
    uint32_t idx_h2d_w, idx_h2d_r, idx_d2h_w, idx_d2h_r; /* block offsets in the region */
    uint32_t total;             /* bytes, 4 KiB multiple */
    /* W4: where the H2D index slots continue for the flowrings (brcmf_pcie_init_ringbuffers:
     * flowring i uses slot BCM_FLOWRING_IDSTART + i of the H2D w/r blocks) */
    uint32_t idx_sz, max_sub, max_flow;
    uint32_t h2d_w_base, h2d_r_base;
} bcm_mb_layout;

/* Ring geometry for the shared-area version (item sizes changed at version 7). */
int bcm_mb_make_layout(uint32_t version, bcm_mb_layout *out);
/* TCM index addresses for TCM-resident indices (4 bytes per ring, H2D then D2H). */
void bcm_mb_set_tcm_indices(bcm_mb_layout *l, uint32_t h2d_w, uint32_t h2d_r, uint32_t d2h_w,
                            uint32_t d2h_r);

/* Host-memory indices (shared flag DMA_INDEX; brcmf_pcie_init_ringbuffers with
 * dma_idx_sz != 0): blocks h2d_w[max_sub], h2d_r[max_sub], d2h_w[max_compl],
 * d2h_r[max_compl] of idx_sz-byte slots; the common rings take the first slots of each
 * block.  The index value itself is 16 bits (brcmf_pcie_read_idx / write_idx).
 * Returns -1 for idx_sz not 2/4, fewer than 2 H2D or 3 D2H rings, or a region overflow. */
int bcm_mb_set_dma_indices(bcm_mb_layout *l, uint32_t max_sub, uint32_t max_compl,
                           uint32_t idx_sz);

/* H2D ring: free slots given the device's read index. */
/* W4: a TX flowring's geometry (512 x 48 at buf_off of the data buffer) and its index
 * slots; -1 when flowid is outside max_flow or its slot outside the H2D block. */
int bcm_mb_flowring_init(const bcm_mb_layout *l, uint32_t flowid, uint32_t buf_off, bcm_mb_ring *out);
/* 0.1.54.0: the same with an explicit ring size (key FlowCreateMaxItems: 512 default,
 * 256 = the macOS fallback when its platform config has no ring size; 0.1.62.0: 768 = the
 * macOS per-board PlatformConfig wlan.tx.ring.size on this machine, which Core::fetchAndUpdateRingParameters
 * hands to BusInterfacePCIe::setTxRingSize); bcm_flow_max_items_key maps the raw key value */
int bcm_mb_flowring_init_n(const bcm_mb_layout *l, uint32_t flowid, uint32_t buf_off, uint32_t max_items,
                           bcm_mb_ring *out);
uint32_t bcm_flow_max_items_key(uint32_t raw);
void bcm_mb_set_max_flow(bcm_mb_layout *l, uint32_t max_flow);
uint32_t bcm_mb_ring_space(const bcm_mb_ring *ring);
/* Byte offset (in the host buffer) of the next write slot; advance with commit. */
uint32_t bcm_mb_ring_write_slot(const bcm_mb_ring *ring);
void bcm_mb_ring_commit(bcm_mb_ring *ring, uint32_t n);
/* D2H ring: items available given w (device), byte offset of item r; consume. */
uint32_t bcm_mb_ring_avail(const bcm_mb_ring *ring);
uint32_t bcm_mb_ring_read_slot(const bcm_mb_ring *ring);
void bcm_mb_ring_consume(bcm_mb_ring *ring, uint32_t n);

/* Messages */
#define BCM_MSG_GEN_STATUS          0x01u
#define BCM_MSG_RING_STATUS         0x02u
#define BCM_MSG_IOCTLPTR_REQ        0x09u
#define BCM_MSG_IOCTLPTR_REQ_ACK    0x0au
#define BCM_MSG_IOCTLRESP_BUF_POST  0x0bu
#define BCM_MSG_IOCTL_CMPLT         0x0cu
#define BCM_MSG_EVENT_BUF_POST      0x0du
#define BCM_MSG_WL_EVENT            0x0eu
#define BCM_MSG_D2H_MAILBOX_DATA    0x24u
#define BCM_MSG_H2D_MAILBOX_DATA    0x23u

/* Mailbox data bits (brcmfmac pcie.c BRCMF_D2H_DEV_* / BRCMF_H2D_HOST_*).  With shared
 * flag USE_MAILBOX clear (as on the BCM4378 firmware measured) they travel as control-ring
 * messages (mb_via_ctl): D2H_MAILBOX_DATA in, H2D_MAILBOX_DATA out. */
#define BCM_D2H_DEV_D3_ACK          0x00000001u
#define BCM_D2H_DEV_DS_ENTER_REQ    0x00000002u
#define BCM_D2H_DEV_DS_EXIT_NOTE    0x00000004u
#define BCM_D2H_DEV_FWHALT          0x10000000u
#define BCM_H2D_HOST_DS_ACK         0x00000002u
/* W4 data path (msgbuf.c MSGBUF_TYPE_*) */
#define BCM_MSG_FLOW_RING_CREATE        0x03u
#define BCM_MSG_FLOW_RING_CREATE_CMPLT  0x04u
#define BCM_MSG_FLOW_RING_DELETE        0x05u
#define BCM_MSG_FLOW_RING_DELETE_CMPLT  0x06u
#define BCM_MSG_TX_POST                 0x0fu
#define BCM_MSG_TX_STATUS               0x10u
#define BCM_MSG_RXBUF_POST              0x11u
#define BCM_MSG_RX_CMPLT                0x12u
#define BCM_PKT_FLAGS_FRAME_802_3       0x01u
#define BCM_PKT_FLAGS_FRAME_802_11      0x02u   /* monitor frames only */
#define BCM_PKT_FLAGS_FRAME_MASK        0x07u
#define BCM_PKT_FLAGS_PRIO_SHIFT        5u
#define BCM_FLOWRING_IDSTART            2u      /* BRCMF_H2D_MSGRING_FLOWRING_IDSTART */
#define BCM_FLOWRING_MAX_ITEM           512u    /* BRCMF_H2D_TXFLOWRING_MAX_ITEM */
#define BCM_FLOWRING_CAP_ITEM           768u    /* 0.1.62.0: largest ring a key may ask for (macOS per-board PlatformConfig wlan.tx.ring.size) */
#define BCM_FLOWRING_ITEMSIZE           48u     /* BRCMF_H2D_TXFLOWRING_ITEMSIZE */
#define BCM_ETH_HLEN                    14u
#define BCM_MSGBUF_MAX_PKT_SIZE         2048u
#define BCM_RXBUFPOST_THRESHOLD         32u
#define BCM_IOCTL_REQ_PKTID         0xfffeu
#define BCM_C_GET_VAR               262u

/* 40-byte H2D control items written into the ring slot. */
void bcm_mb_encode_buf_post(uint8_t *slot, uint32_t item_size, int event, uint32_t pktid,
                            uint64_t addr, uint16_t len);
void bcm_mb_encode_ioctl(uint8_t *slot, uint32_t item_size, uint32_t cmd, uint16_t trans_id,
                         uint16_t in_len, uint16_t out_len, uint64_t req_addr);

/* W4 H2D data items (msgbuf.c structs, natural alignment; offsets proven in the test).
 * TX_POST (48 B, per-flow ring): request_id = pktid + 1, flags = 802.3 | prio << 5,
 * seg_cnt 1, txhdr = the 14-byte Ethernet header, data = the payload after it. */
void bcm_mb_encode_tx_post(uint8_t *slot, uint32_t item_size, uint8_t ifidx, uint32_t pktid,
                           uint8_t prio, const uint8_t eth_hdr[14], uint64_t data_addr,
                           uint16_t data_len);
/* RXBUF_POST (32 B, RXPOST ring): request_id = pktid, data buffer address/length. */
void bcm_mb_encode_rxbuf_post(uint8_t *slot, uint32_t item_size, uint32_t pktid,
                              uint64_t addr, uint16_t len);
/* FLOW_RING_CREATE (40 B, control ring): request_id 0, flow_ring_id = flowid + 2,
 * tid = the flow's FIFO (brcmf_flowring_tid), 512 x 48 items at ring_addr. */
void bcm_mb_encode_flow_create(uint8_t *slot, uint32_t item_size, uint8_t ifidx,
                               uint16_t flowid, const uint8_t da[6], const uint8_t sa[6],
                               uint8_t tid, uint64_t ring_addr);
/* 0.1.54.0: with an explicit max_items (FLOW_RING_CREATE offset 28) */
void bcm_mb_encode_flow_create_n(uint8_t *slot, uint32_t item_size, uint8_t ifidx,
                                 uint16_t flowid, const uint8_t da[6], const uint8_t sa[6],
                                 uint8_t tid, uint64_t ring_addr, uint16_t max_items);
/* FLOW_RING_DELETE (40 B, control ring): flow_ring_id = flowid + 2, reason 0. */
void bcm_mb_encode_flow_delete(uint8_t *slot, uint32_t item_size, uint8_t ifidx, uint16_t flowid);

typedef struct bcm_mb_completion {
    uint8_t msgtype, ifidx;
    uint32_t request_id;
    int16_t status;
    uint16_t resp_len;          /* IOCTL_CMPLT */
    uint16_t trans_id;          /* IOCTL_CMPLT */
    uint32_t cmd;               /* IOCTL_CMPLT */
    uint16_t event_len;         /* WL_EVENT */
    uint16_t flow_ring_id;      /* completion header word 2 (TX_STATUS, FLOW_RING_*_CMPLT) */
    uint16_t tx_status;         /* TX_STATUS */
    uint16_t data_len;          /* RX_CMPLT */
    uint16_t data_offset;       /* RX_CMPLT (0: use the shared rx_dataoffset) */
    uint16_t flags;             /* RX_CMPLT */
    uint32_t mb_data;           /* D2H_MAILBOX_DATA */
} bcm_mb_completion;
void bcm_mb_decode(const uint8_t *item, bcm_mb_completion *out);

/* H2D_MAILBOX_DATA (40 B, control ring; brcmf_msgbuf_h2d_mb_write): ifidx -1,
 * request_id 0, data at 8. */
void bcm_mb_encode_h2d_mb_data(uint8_t *slot, uint32_t item_size, uint32_t data);

/* D2H mailbox-data classes as brcmf_pcie_handle_mb_data tests them (each bit on its
 * own; last = the last non-zero value).  Returns 1 when the value carries DS_ENTER_REQ, which brcmfmac answers with
 * H2D_HOST_DS_ACK. */
typedef struct bcm_mbdata_counts {
    uint32_t items, ds_enter, ds_exit, d3_ack, fwhalt, other, zero, last;
} bcm_mbdata_counts;
int bcm_mbdata_count(bcm_mbdata_counts *c, uint32_t data);

/* TX stall detector, ticked once per second: an episode is BCM_STALL_TICKS consecutive
 * ticks with posted - statuses > BCM_STALL_MIN_OUT and no new status after the first
 * (>= 2 s without a completion).  bcm_stall_tick returns 1 once per episode. */
#define BCM_STALL_MIN_OUT 8u
#define BCM_STALL_TICKS   3u
typedef struct bcm_stall {
    uint32_t last_status, stuck, fired, episodes, out_at_snap, primed;
} bcm_stall;
void bcm_stall_init(bcm_stall *s);
int bcm_stall_tick(bcm_stall *s, uint32_t posted, uint32_t status);

/* 0.1.30.0 M1: phase record of the last associated scan.  Up to BCM_PHASE_MAX samples
 * {kind << 24 | arg << 16 | ms (since the escan IOCTL, saturated at 0xffff), r << 16 | w}
 * of flowring slot 0 (r device-visible, w host).  PARTIAL is kept only when its channel
 * differs from the previous PARTIAL; PARTIAL and TXPOST stop BCM_PHASE_RESERVE samples
 * short so FINAL, COMPLETE and MOVE/NOMOVE always fit.  After COMPLETE the record waits
 * for the first r change (MOVE, ms = when observed) or 1000 ms without one (NOMOVE). */
#define BCM_PHASE_MAX     64u
#define BCM_PHASE_RESERVE 4u
#define BCM_PHASE_WAIT_MS 1000u
enum { BCM_PH_IOCTL = 1u, BCM_PH_PARTIAL = 2u, BCM_PH_FINAL = 3u, BCM_PH_COMPLETE = 4u,
       BCM_PH_TXPOST = 5u, BCM_PH_MOVE = 6u, BCM_PH_NOMOVE = 7u };
typedef struct bcm_phase {
    uint32_t armed;          /* 0 closed, 1 recording, 2 waiting for the first r move */
    uint32_t scan;           /* associated scans recorded; the record holds the last */
    uint32_t n, dropped, txposts, last_chan, r_done, t_done;
    uint32_t s[BCM_PHASE_MAX][2];
} bcm_phase;
void bcm_phase_begin(bcm_phase *p);
/* 0 stored, 1 skipped (repeated channel), -1 not armed or no room (dropped counted) */
int bcm_phase_add(bcm_phase *p, uint32_t kind, uint32_t arg, uint32_t ms, uint32_t r, uint32_t w);
void bcm_phase_complete(bcm_phase *p, uint32_t ms, uint32_t r, uint32_t w);
/* 1 MOVE stored, 2 NOMOVE stored, 0 still waiting, -1 not waiting */
int bcm_phase_poll(bcm_phase *p, uint32_t ms, uint32_t r, uint32_t w);

/* 0.1.40.0 dialect.  reset_phase: phase 1, counters 0 (ring create, flowring re-create).
 * commit_item: stamp the item at w (base + buf_off + w * item_size) per hdr_mode - BIT0
 * ORs 0x01, PHASE writes 0x01 | phase << 7 over bits 0 and 7 - then commit one item,
 * flipping the phase when w wraps.  check_phase (D2H, PHASE mode only): 1 and counted when
 * the item's bit 7 differs from the expected phase.  consume_checked: consume one item,
 * flipping the expected phase when r wraps.  host_cap_dialect: PhaseBits 1 adds
 * VALID_PHASE | TRAP_ON_BADPHASE (0x300, the macOS pair), 2 adds VALID_PHASE (0x100) only
 * (a diagnostic, not the macOS contract). */
void bcm_mb_ring_reset_phase(bcm_mb_ring *ring);
void bcm_mb_ring_commit_item(bcm_mb_ring *ring, uint8_t *base);
int bcm_mb_ring_check_phase(bcm_mb_ring *ring, const uint8_t *item);
void bcm_mb_ring_consume_checked(bcm_mb_ring *ring, uint32_t n);
uint32_t bcm_mb_host_cap_dialect(uint32_t cap, uint32_t phase_bits);

/* 0.1.41.0: per-ring snapshot of the associated scan (WIFI-T2 per-ring receipts).  Rings:
 * 0 control submit, 1 RX buffer post, 2..5 TX flowring slots 0..3 (H2D, BCM_RSNAP_H2D), then
 * 6 control complete, 7 TX complete, 8 RX complete (D2H).  Points: START (escan IOCTL), EXIT
 * (first result on a channel other than the home channel), FINAL (scan-end event), AFTER (the
 * record's MOVE/NOMOVE, <= 1 s after SCAN_COMPLETE).  Per ring two words: a = device index
 * << 16 | host index (H2D: device r, host w; D2H: device w, host r; 0xffffffff = not open);
 * b = phase << 31 | open << 30 | min(mismatch, 0x3fff) << 16 | min(wraps, 0xffff).  The host
 * checks the phase of D2H items only; an H2D phase error is the firmware's (a trap).  frozen:
 * H2D rings with items pending at AFTER (device r != host w) whose device r did not change
 * since EXIT (START when EXIT is missing). */
#define BCM_RSNAP_RINGS  9u
#define BCM_RSNAP_H2D    6u
#define BCM_RSNAP_POINTS 4u
enum { BCM_RS_START = 0u, BCM_RS_EXIT = 1u, BCM_RS_FINAL = 2u, BCM_RS_AFTER = 3u };
typedef struct bcm_rsnap_point {
    uint32_t valid, ms, chan;
    uint32_t e[BCM_RSNAP_RINGS][2];
} bcm_rsnap_point;
typedef struct bcm_rsnap {
    uint32_t scan, home, stale;
    uint32_t keys;                 /* 0.1.45.0: the scan keys this scan used (bcm_rsnap_keys) */
    uint32_t tx[BCM_RSNAP_POINTS]; /* 0.1.45.0: host TX posts counter at each point */
    bcm_rsnap_point p[BCM_RSNAP_POINTS];
} bcm_rsnap;
void bcm_rsnap_begin(bcm_rsnap *s, uint32_t home_chan, uint32_t keys);
/* 0.1.45.0: the scan keys word: ScanHomeAwayMs (bits 0..10), EscanTimesMac (bit 12),
 * ScanLowPrio (bit 13), ScanAssocMode (bits 16..19), escan params version used (24..27) */
uint32_t bcm_rsnap_keys(uint32_t home_away_ms, uint32_t times_mac, uint32_t low_prio,
                        uint32_t assoc_mode, uint32_t escan_ver);
/* 0.1.45.0: verdict on the station flowring (ring 2 = flowring slot 0) for one scan.
 * NA: START, EXIT or AFTER missing, or ring 2 not open at EXIT/AFTER; IDLE: host w did
 * not advance START->AFTER, or nothing was pending after EXIT (not attributable: the bench
 * must run TX through the scan); FROZEN: items pending at AFTER and device r unchanged
 * since EXIT; CLEAN: device r advanced after EXIT. */
enum { BCM_RSV_NA = 0u, BCM_RSV_CLEAN = 1u, BCM_RSV_FROZEN = 2u, BCM_RSV_IDLE = 3u,
       BCM_RSV_RECREATED = 4u, BCM_RSV_FROZEN_TO_FINAL = 5u };
/* 0.1.54.0: for the TX flowring slots (rings 2..5) bits 16..29 of word b carry the ring's
 * creation generation instead of the phase-mismatch count (the host checks phase on D2H
 * rings only).  Verdicts added (EXP2658-2663):
 *   RECREATED (4): ring 2 was closed or re-created between EXIT and FINAL, or between EXIT
 *     and AFTER without having been fetched by FINAL;
 *   FROZEN_TO_FINAL (5): ring 2's device r unchanged EXIT -> FINAL with items pending at
 *     FINAL, and AFTER missing or taken on a closed / re-created ring.
 * The frozen mask covers control submit and the flowrings, never RX post (ring 1 keeps
 * buffers posted ahead: pending there is its normal state). */
void bcm_rsnap_pack_gen(const bcm_mb_ring *ring, int open, uint32_t host_idx, uint32_t dev_idx,
                        uint32_t gen, uint32_t out[2]);
uint32_t bcm_rsnap_verdict(const bcm_rsnap *s);
void bcm_rsnap_pack(const bcm_mb_ring *ring, int open, uint32_t host_idx, uint32_t dev_idx,
                    uint32_t out[2]);
/* 1 when a result on chan is the scan's first one off the home channel (EXIT not yet taken) */
int bcm_rsnap_exit_due(const bcm_rsnap *s, uint32_t chan);
/* 0.1.43.0 (review 0142 finding 1): scan = the record's scan number the caller saw when it
 * decided to store; a store for another scan (a late AFTER of the previous scan landing after
 * the next scan began) is dropped and counted in s->stale */
void bcm_rsnap_store(bcm_rsnap *s, uint32_t scan, uint32_t point, uint32_t ms, uint32_t chan,
                     uint32_t txposted, const uint32_t e[BCM_RSNAP_RINGS][2]);
uint32_t bcm_rsnap_frozen(const bcm_rsnap *s);

/* 0.1.41.0 dialect, macOS createFirmwarePCIeIPC (WIFI-T2-NEWER-DIALECT (b), (c)).
 * PKT_TXSTATUS 0x400000: macOS sets it when the shared version is >= 7 and flags2 bit 8
 * (0x100) is set.  DS_INBAND_DW 0x2000 (next to DS_NO_OOB_DW 0x1000, which we already set):
 * macOS sets the pair when the shared flags carry bit 30 (0x40000000, inband DS supported)
 * and no boot-arg forces out-of-band wake.  host_cap_extra adds a bit only when its key is
 * 1 and the firmware's gate holds; *refused gets the asked bits whose gate failed. */
#define BCM_HOSTCAP_DS_INBAND_DW    0x00002000u
#define BCM_HOSTCAP_PKT_TXSTATUS    0x00400000u
#define BCM_SH_INBAND_DS            0x40000000u
#define BCM_SH2_PKT_TXSTATUS        0x00000100u
uint32_t bcm_mb_host_cap_extra(uint32_t cap, uint32_t sh_flags, uint32_t sh_flags2,
                               uint32_t key_pkt_txstatus, uint32_t key_ds_inband,
                               uint32_t *refused);
/* 0.1.41.0: the v7 TX status item is 24 bytes; we decode bytes 0..15.  tail_nonzero: 1 when
 * any of bytes 16..23 is non-zero (what PKT_TXSTATUS may fill); *lo gets bytes 16..19. */
int bcm_mb_txstatus_tail(const uint8_t *item, uint32_t item_size, uint32_t *lo);

/* 0.1.46.0: device gone.  With the function's memory space off (or the chip powered down)
 * the platform returns all-ones for every BAR read.  The shared-area flags word can never be
 * all-ones (its low byte is the shared version, 5..7), so two all-ones reads of it in a row
 * mean "device gone": 1.  Any other value: 0. */
int bcm_dev_gone(uint32_t flags_first, uint32_t flags_second);

/* 0.1.48.0 (EXP2633: a "gone" device whose memory space came back was left running at the
 * disable - no mask, no reset, bus master on - and its firmware kept DMAing into host memory
 * freed at ReleaseHardware).  The stop sequence re-probes the shared flags instead of trusting
 * an earlier "gone":
 *   alive     = not gone, or the probe reads something other than all-ones;
 *   recovered = it was gone and answers again;
 *   mask      = alive and the firmware was started (mailbox masked, line low);
 *   reset     = alive, firmware started, and the function is leaving for good (D3Final);
 *   bme_off   = leaving for good, or not alive (no DMA into memory about to be freed). */
typedef struct bcm_stop_plan { int alive, recovered, mask, reset, bme_off; } bcm_stop_plan;
void bcm_stop_plan_make(bcm_stop_plan *p, int dev_gone, uint32_t probe, int d3final, int fw_started);

/* 0.1.49.0: interrupt-storm detector, called on every ISR entry (claimed or not), in every
 * driver state.  Reason 1: BCM_STORM_RUN unclaimed entries in a row (a level line nobody of
 * ours de-asserts); reason 2: more than BCM_STORM_RATE entries within BCM_STORM_WINDOW
 * (100 ns units; a claimed storm the ack does not clear).  Returns the reason, 0 = none.
 * The caller serialises calls (WDF interrupt lock). */
#define BCM_STORM_RUN     64u
#define BCM_STORM_RATE    5000u          /* per window = 50 000 interrupts/s */
#define BCM_STORM_WINDOW  1000000ull     /* 100 ms */
typedef struct bcm_storm {
    uint64_t win_t0;
    uint32_t win_n, run;
} bcm_storm;
void bcm_storm_reset(bcm_storm *s);
uint32_t bcm_storm_isr(bcm_storm *s, uint64_t now, int claimed);

/* 0.1.51.0 (EXP2636: vINTID 695 = the Wi-Fi function's INTx stormed after a start that
 * followed a gone): what the ISR does with a MAILBOXINT value it read.  0 = not ours (0 or
 * all-ones); 1 = rings up: claim, mask, the DPC acks every bit read; 2 = rings not up
 * (start window): claim, mask everything and ack every bit read in the ISR itself, so no
 * source - known or not - can hold a level line before the rings exist. */
enum { BCM_ISR_NONE = 0u, BCM_ISR_CLAIM = 1u, BCM_ISR_EARLY = 2u };
uint32_t bcm_isr_plan(int rings_up, uint32_t mailboxint);

/* Host-capability word for the shared-area flags (brcmf_pcie_init_share_ram_info). */
uint32_t bcm_mb_host_cap(uint32_t flags);

/* 0.1.55.0: firmware health.  A trap shows as a non-zero shared-area trap address (offset 4)
 * or a D2H FWHALT mailbox item (EXP2686/EXP2689: the address appeared, FWHALT never came).
 * An all-ones read is the device-gone path (bcm_dev_gone), never a trap.  0.1.56.0: the
 * address counts only when two consecutive ticks read the same value (one transient read
 * never restarts the function); FWHALT is a discrete firmware message and counts at once.
 * The tick reports the sources once per start. */
enum { BCM_FWH_TRAP_ADDR = 1u, BCM_FWH_FWHALT = 2u, BCM_FWH_HOSTWORD = 4u,
       BCM_FWH_IOCTL = 8u,      /* 0.1.68.0: BCM_IOCTL_FAULT_RUN ioctl time-outs in a row */
       BCM_FWH_INJECT = 16u };  /* 0.1.68.0: with IOCTL, the time-outs were injected (bench) */
typedef struct bcm_fwhealth {
    uint32_t dead, source, trap_addr, at_ms, cand, hostword;
} bcm_fwhealth;
/* 0.1.57.0: hostword = the first word of the host trap buffer (use = HostTrapBuf in effect);
 * 0.1.61.0: its bit 28 (FWHALT, as the D2H mailbox bit) is a third source and counts at once (written by the
 * firmware into memory we zeroed, not a bus read) */
/* 0.1.69.0 (EXP2707): the association's link class from its d11ac chanspec, no channel
 * number: band 2/5/6, width 20/40/80/160 MHz, dfs 1 when a 20 MHz subchannel lies in 52-144
 * (5 GHz).  1 = decoded, 0 = not a valid chanspec (outputs 0).  pack = band | width << 8 |
 * dfs << 24 for one receipt. */
uint32_t bcm_chanspec_class(uint32_t cs, uint32_t *band, uint32_t *width, uint32_t *dfs);
uint32_t bcm_chanspec_pack(uint32_t band, uint32_t width, uint32_t dfs);
/* 0.1.70.1 (EXP2771 L1-d): WDI_INDICATION_LINK_STATE_CHANGE carries one WDI_TLV_LINK_INFO per
 * link, mandatory from WDI 2.0.5 (WiFiCxModel.xml: LinkInfo optional="false" multiContainer,
 * versionAdded WDI_VERSION_2_0_5).  One non-MLO link: LinkID 0, the join channel and WDI band,
 * RSSI in dBm, the bandwidth in MHz from the joined chanspec (20 when it does not decode).
 * MCS is not reported by this firmware's sta_info, so TxMCS / RxMCS stay 0. */
typedef struct bcm_link_info {
    uint32_t link_id, channel, band_id, bandwidth_mhz;
    int32_t rssi;
} bcm_link_info;
void bcm_link_info_fill(bcm_link_info *o, uint32_t chanspec, uint32_t channel, uint32_t band_id, int32_t rssi);
/* 0.1.69.0: TX-status bursts.  Per live-tick second: nz = non-zero statuses in that second,
 * hist_now / hist_prev = the cumulative TxStatusHist now and one tick ago.  A second with
 * >= BCM_TXBURST_MIN is a burst; first / last record {ms since the association, nz, scan
 * running, per-code counts of that second [16]} (codes: DHD wlfc 1 D11 suppress, 2 peer in
 * PS, 3 tossed by the firmware, 4 no ACK after retries; 15 = 15 or more). */
#define BCM_TXBURST_MIN   10u
#define BCM_TXBURST_WORDS 19u
typedef struct bcm_txburst { uint32_t bursts, first[BCM_TXBURST_WORDS], last[BCM_TXBURST_WORDS]; } bcm_txburst;
/* review N1: now - prev, or 0 when the counter went backwards (a restart, a stale base) */
uint32_t bcm_delta_u32(uint32_t now, uint32_t prev);
void bcm_txburst_reset(bcm_txburst *b);
uint32_t bcm_txburst_tick(bcm_txburst *b, uint32_t nz, const uint32_t hist_now[16], const uint32_t hist_prev[16],
                          uint32_t ms_since_assoc, uint32_t scan_active);
/* 0.1.68.0 (WIFI-RESET-CONTRACT): a fault found outside the tick (ioctl time-outs): the
 * first fault of a start wins; 1 when it made the firmware dead now */
uint32_t bcm_fwhealth_fault(bcm_fwhealth *h, uint32_t source, uint32_t at_ms);
#define BCM_IOCTL_FAULT_RUN 3u
/* one ioctl result: timed_out 1 extends the run, 0 resets it; 1 exactly when the run reaches
 * BCM_IOCTL_FAULT_RUN (a fault is raised once per run) */
uint32_t bcm_ioctl_timeout_step(uint32_t *run, uint32_t timed_out);
/* the reset at a final stop (healthy or recovery), from device key RecoverStopReset:
 * 0 / unknown = the chip watchdog (validated, W52), 1 = FLR of the function through the reset
 * interface (FLR_UNAVAILABLE = nothing when the interface offers none), 2 = none */
enum { BCM_STOPRST_NOT_NEEDED = 0u, BCM_STOPRST_WATCHDOG = 1u, BCM_STOPRST_FLR = 2u,
       BCM_STOPRST_FLR_UNAVAILABLE = 3u, BCM_STOPRST_NONE = 4u };
uint32_t bcm_stop_reset_choose(uint32_t key, uint32_t iface_flr, uint32_t plan_reset);
/* per start: the first fault plans the recovery (the persisted budget, bcm_fwrecover_plan),
 * later ones change nothing; one stop per start, reporting its path (1 = recovery) and its
 * reset choice; a start clears */
enum { BCM_RCV_E_FAULT_TRAP = 1u, BCM_RCV_E_FAULT_IOCTL = 2u, BCM_RCV_E_FAULT_INJECT = 3u,
       BCM_RCV_E_STOP = 4u, BCM_RCV_E_START = 5u };
#define BCM_RCV_A_PLAN            0x1u
#define BCM_RCV_A_STOP            0x2u
#define BCM_RCV_A_STOP_PATH(a)    (((a) >> 4) & 1u)
#define BCM_RCV_A_STOP_RESET(a)   (((a) >> 8) & 0xfu)
typedef struct bcm_rcv { uint32_t faulted, stopped, source; } bcm_rcv;
void bcm_rcv_init(bcm_rcv *m);
uint32_t bcm_rcv_event(bcm_rcv *m, uint32_t ev, uint32_t key, uint32_t iface_flr, uint32_t plan_reset);
uint32_t bcm_fwhealth_tick(bcm_fwhealth *h, uint32_t trap_addr, uint32_t fwhalt, uint32_t hostword,
                           uint32_t use, uint32_t now_ms);

/* 0.1.57.0: HostTrapBuf (dext createFirmwarePCIeIPC 0x100194380): host_cap bit to add for the
 * key and the firmware's shared flags2.  *used: 0 key off, 1 in effect, 2 asked but refused
 * (flags2 bit 0 clear: the firmware does not advertise extended trap data). */
#define BCM_HOSTCAP_EXT_TRAP    0x00020000u
#define BCM_SH_HOST_TRAP_ADDR   0x58u        /* sh_addr_t, low then high */
uint32_t bcm_hosttrap_plan(uint32_t key, uint32_t flags2, uint32_t *used);
/* 0.1.61.0: the first word is the D2H mailbox-data value (EXP2697 0x30000009 at the trap):
 * 1 bit 28 FWHALT (dext handleMBData -> handleFWTrap), 2 bit 29 extended trap data (REC),
 * 4 bit 30 (dext parseTrapMiniDump skips the record), 8 any of bits 21-23 (dext fatal-error /
 * coex indications), 16 bit 31 (dext trap-before-FLR acknowledgement).  The trap record
 * follows: u16 length at +6, TLVs {type, len, data} from +8. */
#define BCM_HOSTTRAP_FWHALT 0x10000000u
uint32_t bcm_hosttrap_word_flags(uint32_t word);
/* 0.1.57.0: at ReleaseHardware, before any host DMA memory is freed: TRUE when the firmware
 * may still run and master (started, no chip reset, bus master still on) */
int bcm_release_needs_bme_off(const bcm_stop_plan *p, int fw_started);
/* the trap record (len bytes at the trap address) lies inside the TCM window and is aligned */
int bcm_fw_trap_record_ok(uint32_t trap_addr, uint32_t tcm_len, uint32_t len);

/* 0.1.55.0: what the driver does about a trapped firmware.  report_only (Parameters key
 * FwTrapReportOnly 1, bench diagnosis) keeps the function as it is; otherwise up to max
 * function restarts per window (times in 100 ns since boot, kept in a volatile key), then
 * give up (the function stays failed).  A record whose start lies after now is from an
 * earlier boot and is reset. */
enum { BCM_FWR_REPORT_ONLY = 0u, BCM_FWR_RESTART = 1u, BCM_FWR_GIVE_UP = 2u };
typedef struct bcm_fwr_budget {
    uint32_t restarts;
    uint64_t first_t;
} bcm_fwr_budget;
/* 0.1.58.0 (review W1): store_ok 0 = the budget could not be read (key not opened): never
 * RESTART, fail closed to GIVE_UP.  commit: a RESTART whose budget write failed becomes
 * GIVE_UP, so no restart ever happens without its count persisted. */
uint32_t bcm_fwrecover_plan(uint32_t report_only, uint32_t max, uint64_t window, bcm_fwr_budget *b, uint64_t now,
                            uint32_t store_ok);
uint32_t bcm_fwrecover_commit(uint32_t action, uint32_t write_ok);

/* 0.1.71.0: WDI_TASK_SET_RADIO_STATE.  The host's software radio state follows only
 * WDI_INDICATION_RADIO_STATUS ("is sent both when a software radio change is triggered by the
 * host and when a hardware radio state change is detected", oid-wdi-task-set-radio-state);
 * the indication reports what the radio is after the task, not what was asked. */
#define BCM_RADIO_KEEP 0u
#define BCM_RADIO_UP   1u
#define BCM_RADIO_DOWN 2u
uint32_t bcm_radio_action(uint32_t want_on, uint32_t is_on);
uint32_t bcm_radio_reported(uint32_t want_on, uint32_t was_on, int ok);
#define BCM_RADIO_NONE 0xffffffffu
uint32_t bcm_radio_d0_up(uint32_t host_on);
uint32_t bcm_radio_d0_indicate(uint32_t is_on, uint32_t last_reported);
/* 0.1.71.1: per SET_RADIO_STATE task, 3 words: [0] header PortId << 16 | TransactionId & 0xffff;
 * [1] asked | was on << 1 | now << 2 | op << 4 | completed OK << 6 | DOT11_RESET tasks so far << 16;
 * [2] ms since start.  Slot = seq % N (newest overwrites the oldest); unused slots 0xffffffff. */
#define BCM_RADIO_RING_N 8u
typedef struct bcm_radio_ring {
    uint32_t seq;
    uint32_t e[BCM_RADIO_RING_N][3];
} bcm_radio_ring;
void bcm_radio_ring_init(bcm_radio_ring *r);
void bcm_radio_ring_push(bcm_radio_ring *r, uint32_t port, uint32_t txid, uint32_t asked, uint32_t was,
                         uint32_t now, uint32_t op, uint32_t ok, uint32_t resets, uint32_t ms);
/* 0.1.71.2: per Windows scan (EXP2977 A2: NO_VISIBLE_AP with no channel evidence), 5 words:
 * [0] ms (driver-start monotonic); [1] the escan's final status (0xffffffff not run);
 * [2] results on the join channel << 16 | results reported (each saturated at 0xffff);
 * [3] channels the firmware scans passively << 16 | channels in the request (0xffff = all / unknown);
 * [4] join key (band << 8 | channel, the last join's) << 16 | flags (bit0 ran, bit1 probe allowed,
 * bit4 bench self-scan).  Channel numbers and counts only: no name or address. */
#define BCM_SCAN_RING_N 8u
typedef struct bcm_scan_ring {
    uint32_t seq;
    uint32_t e[BCM_SCAN_RING_N][5];
} bcm_scan_ring;
void bcm_scan_ring_init(bcm_scan_ring *r);
void bcm_scan_ring_push(bcm_scan_ring *r, uint32_t ms, uint32_t final, uint32_t join_bss, uint32_t bss,
                        uint32_t passive, uint32_t nch, uint32_t join_key, uint32_t flags);
/* channels the firmware scans without probing: all of them for a passive scan, the DFS ones for
 * an active scan (bcm_chanspec_class); 0xffff when the request is "all channels" (n == 0) */
uint32_t bcm_scan_passive_count(const uint16_t *cs, size_t n, int active);
uint32_t bcm_join_key(uint32_t band, uint32_t channel);

#endif
