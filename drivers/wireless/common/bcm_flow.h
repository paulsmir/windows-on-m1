/* SPDX-License-Identifier: MIT */
/*
 * W4 TX flowring table for a station interface, OS-independent and host-tested.
 *
 * Behaviour reference (ported, not copied): brcmfmac flowring.c / msgbuf.c, ISC licence,
 * Broadcom + Asahi Linux.  In station mode (ADDR_INDIRECT) brcmfmac keys a flow by
 * (FIFO, ifidx) only - BRCMF_FLOWRING_HASH_STA ignores the destination - with FIFO =
 * prio2fifo[prio] {0,1,1,0,2,2,3,3}; the create request carries tid = that FIFO.  The
 * table here is that station keying without the 512-entry hash (no AP/TDLS peers).
 *
 * States: FREE -> CREATING (create request queued; brcmfmac RING_CLOSED) -> OPEN (create
 * completion status 0) -> CLOSING (delete request queued) -> FREE (delete completion 0).
 * A failed create frees the slot (brcmf_msgbuf_remove_flowring).  A failed delete drops
 * the table entry as brcmfmac does, but marks the slot LEAKED: the firmware may still
 * own the ring memory, so the slot (and its ring memory) is never reused this load.
 */
#ifndef BCM_FLOW_H
#define BCM_FLOW_H

#include "bcm_types.h"

#define BCM_FLOW_MAX        40u   /* EXP2516 max_flowrings */
#define BCM_FLOW_INVALID    0xffffu

enum bcm_flow_state { BCM_FLOW_FREE = 0, BCM_FLOW_CREATING, BCM_FLOW_OPEN, BCM_FLOW_CLOSING,
                      BCM_FLOW_LEAKED };

typedef struct bcm_flow {
    uint8_t state, fifo, ifidx;
    uint8_t da[6];               /* the peer (the AP in station mode), for the create request */
} bcm_flow;

typedef struct bcm_flow_table {
    uint32_t n;                  /* usable slots (<= BCM_FLOW_MAX, firmware max_flowrings) */
    bcm_flow f[BCM_FLOW_MAX];
    uint32_t creates, create_fail, opens, deletes, delete_fail, bad_resp, full;
} bcm_flow_table;

extern const uint8_t bcm_prio2fifo[8];

void bcm_flow_init(bcm_flow_table *t, uint32_t n);
/* flowid of the (fifo(prio), ifidx) flow in any non-free state, else BCM_FLOW_INVALID */
uint16_t bcm_flow_lookup(const bcm_flow_table *t, uint8_t prio, uint8_t ifidx);
/* new flow in CREATING; BCM_FLOW_INVALID when it exists already, prio > 7 or the table is full */
uint16_t bcm_flow_create(bcm_flow_table *t, uint8_t prio, uint8_t ifidx, const uint8_t da[6]);
/* FLOW_RING_CREATE_CMPLT: 0 opened, 1 failed and freed, -1 not a CREATING flow (counted) */
int bcm_flow_create_done(bcm_flow_table *t, uint16_t flowid, int16_t status);
/* OPEN or CREATING -> CLOSING: 0, else -1 */
int bcm_flow_delete_begin(bcm_flow_table *t, uint16_t flowid);
/* FLOW_RING_DELETE_CMPLT: 0 freed, 1 failed -> LEAKED, -1 not CLOSING (counted) */
int bcm_flow_delete_done(bcm_flow_table *t, uint16_t flowid, int16_t status);
int bcm_flow_is_open(const bcm_flow_table *t, uint16_t flowid);
/* completion flow_ring_id -> flowid, BCM_FLOW_INVALID when outside the table */
uint16_t bcm_flow_from_ring_id(const bcm_flow_table *t, uint16_t ring_id);

/* 0.1.76.0: TX depth and doorbells.  brcmfmac rings once per batch (msgbuf.c: after 32, then every 96) */
#define BCM_TX_BELL_MAX     96u
#define BCM_TX_WAKE         32u
/* TxBellBatch: 1 (a doorbell per packet, the default) .. 96; anything else = 1 */
uint32_t bcm_tx_bell_key(uint32_t raw);
/* ring now? unrung = packets in the ring the firmware was not told about, this one included */
int bcm_tx_bell_due(uint32_t batch, uint32_t unrung, int urgent);
/* may a sender that ran out of slots or ring entries go on: a useful batch fits */
int bcm_tx_room(uint32_t free_slots, uint32_t pool, uint32_t space, uint32_t ring_max);

/* 0.1.76.0: how much may wait in the radio's queue.  Up to BCM_TXQ_FLOOR packets always: that is the depth the 256-entry
 * Windows ring gave before.  Beyond it only as many bytes as the measured rate sends in BCM_TXQ_WAIT_US, and only
 * while TX_STATUS keeps coming.  The rate is bytes ahead of a packet / the time it waited, from deep queues only */
#define BCM_TXQ_SLOTS   512u
#define BCM_TXQ_FLOOR   255u
#define BCM_TXQ_WAIT_US 20000u
typedef struct bcm_txq {
    uint32_t pkts, bytes;
    uint32_t rate;                     /* bytes per ms, smoothed 1/8; 0 = not measured */
    uint32_t last_us;                  /* the last TX_STATUS */
    uint32_t wait_avg_us, wait_max_us;
    uint16_t len[BCM_TXQ_SLOTS];       /* 0 = the slot is not waiting */
    uint32_t at[BCM_TXQ_SLOTS], ahead[BCM_TXQ_SLOTS];   /* ahead 0 = no rate sample */
} bcm_txq;
void bcm_txq_reset(bcm_txq *q);
void bcm_txq_post(bcm_txq *q, uint32_t slot, uint32_t len, uint32_t now_us);
void bcm_txq_done(bcm_txq *q, uint32_t slot, uint32_t now_us);
/* the rings are gone: what never reported does not count any more */
void bcm_txq_forget(bcm_txq *q);
int bcm_txq_admit(const bcm_txq *q, uint32_t now_us);
/* a stopped sender may go on: a useful batch fits.  Implies bcm_txq_admit */
int bcm_txq_room(const bcm_txq *q, uint32_t now_us);

/* 0.1.30.0 M1: class of a ring's first DA against the joined BSSID (receipts carry the
 * class, never the address) */
enum { BCM_DA_NONE = 0u, BCM_DA_AP = 1u, BCM_DA_GROUP = 2u, BCM_DA_OTHER = 3u };
uint8_t bcm_flow_da_class(const uint8_t da[6], const uint8_t bssid[6]);

/* 0.1.31.0 FlowPrioMap: FLOW_RING_CREATE tid for a FIFO.  tid_mode 0 (firmware AC mapping,
 * brcmfmac): the FIFO itself; 1 (bus:fl_prio_map 1, as the macOS driver sets): the
 * representative TID it sends per AC - BE 0, BK 1, VI 5, VO 6.  Out of range: unchanged. */
uint8_t bcm_flow_create_tid(uint8_t fifo, int tid_mode);

#endif
