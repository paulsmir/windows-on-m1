/* SPDX-License-Identifier: MIT */
/*
 * W4 packet-ID maps and RX buffer-post accounting, OS-independent and host-tested.
 *
 * Behaviour reference (ported, not copied): brcmfmac msgbuf.c brcmf_msgbuf_alloc_pktid /
 * brcmf_msgbuf_get_pktid / brcmf_msgbuf_update_rxbufpost_count, ISC licence, Broadcom +
 * Asahi Linux.  The wire IDs are plain indexes as in brcmfmac (TX request_id = id + 1,
 * RX request_id = id); no generation bits are put on the wire.
 *
 * Differences from brcmfmac: the free list is FIFO (an ID freed last is reused last,
 * which keeps a late duplicate completion from hitting a fresh packet as long as
 * possible), and every misuse is counted instead of logged: allocation with no free ID,
 * an ID out of range, an ID that is not in use (duplicate or stale completion).
 */
#ifndef BCM_PKTID_H
#define BCM_PKTID_H

#include "bcm_types.h"

#define BCM_PKTID_NONE 0xffffffffu

typedef struct bcm_pktid_entry {
    void *ctx;                  /* the OS packet / pool buffer */
    uint64_t addr;              /* device address posted */
    uint32_t len;
    uint32_t next;              /* free-list link */
    uint8_t used;
} bcm_pktid_entry;

typedef struct bcm_pktid_map {
    bcm_pktid_entry *e;
    uint32_t n, head, tail;     /* FIFO free list */
    uint32_t in_use, high_water;
    uint32_t alloc_fail, bad_id, not_in_use;
} bcm_pktid_map;

/* entries[n] supplied by the caller (n >= 1); all free */
int bcm_pktid_init(bcm_pktid_map *m, bcm_pktid_entry *entries, uint32_t n);
/* 0 and *id, or -1 when none is free (counted) */
int bcm_pktid_alloc(bcm_pktid_map *m, void *ctx, uint64_t addr, uint32_t len, uint32_t *id);
/* release an ID returned by the device: 0 with the stored values, -1 out of range, -2 not
 * in use (both counted; nothing changes) */
int bcm_pktid_take(bcm_pktid_map *m, uint32_t id, void **ctx, uint64_t *addr, uint32_t *len);
/* teardown: hand every in-use entry to cb and free it; returns how many */
uint32_t bcm_pktid_drain(bcm_pktid_map *m, void (*cb)(void *arg, void *ctx, uint64_t addr, uint32_t len),
                         void *arg);

/* RX buffer posts (max_rxbufpost from the shared area, refill threshold 32). */
typedef struct bcm_rxpost {
    uint32_t max, posted, threshold;
    uint32_t underflow;         /* completions beyond what was posted (counted, clamped) */
} bcm_rxpost;
void bcm_rxpost_init(bcm_rxpost *r, uint32_t max, uint32_t threshold);
/* buffers to post now: the initial fill, then max - posted once posted <= max - threshold */
uint32_t bcm_rxpost_need(const bcm_rxpost *r);
void bcm_rxpost_posted(bcm_rxpost *r, uint32_t n);
void bcm_rxpost_completed(bcm_rxpost *r, uint32_t n);

#endif
