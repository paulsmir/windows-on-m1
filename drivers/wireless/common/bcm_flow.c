/* SPDX-License-Identifier: MIT */
/* See bcm_flow.h for contracts and behaviour references. */
#include "bcm_flow.h"
#include "bcm_msgbuf.h"
#include <string.h>

const uint8_t bcm_prio2fifo[8] = {0, 1, 1, 0, 2, 2, 3, 3};

void bcm_flow_init(bcm_flow_table *t, uint32_t n)
{
    uint32_t i;
    uint8_t *p = (uint8_t *)t;
    for (i = 0; i < sizeof(*t); i++)
        p[i] = 0;
    t->n = n > BCM_FLOW_MAX ? BCM_FLOW_MAX : n;
}

uint16_t bcm_flow_lookup(const bcm_flow_table *t, uint8_t prio, uint8_t ifidx)
{
    uint32_t i;
    uint8_t fifo;
    if (prio > 7u)
        return BCM_FLOW_INVALID;
    fifo = bcm_prio2fifo[prio];
    for (i = 0; i < t->n; i++) {
        const bcm_flow *f = &t->f[i];
        if (f->state != BCM_FLOW_FREE && f->state != BCM_FLOW_LEAKED && f->fifo == fifo &&
            f->ifidx == ifidx)
            return (uint16_t)i;
    }
    return BCM_FLOW_INVALID;
}

uint16_t bcm_flow_create(bcm_flow_table *t, uint8_t prio, uint8_t ifidx, const uint8_t da[6])
{
    uint32_t i, k;
    if (prio > 7u || bcm_flow_lookup(t, prio, ifidx) != BCM_FLOW_INVALID)
        return BCM_FLOW_INVALID;
    for (i = 0; i < t->n; i++) {
        bcm_flow *f = &t->f[i];
        if (f->state != BCM_FLOW_FREE)
            continue;
        f->state = BCM_FLOW_CREATING;
        f->fifo = bcm_prio2fifo[prio];
        f->ifidx = ifidx;
        for (k = 0; k < 6; k++)
            f->da[k] = da[k];
        t->creates++;
        return (uint16_t)i;
    }
    t->full++;
    return BCM_FLOW_INVALID;
}

static bcm_flow *slot(bcm_flow_table *t, uint16_t flowid, uint8_t want)
{
    if (flowid >= t->n || t->f[flowid].state != want) {
        t->bad_resp++;
        return NULL;
    }
    return &t->f[flowid];
}

int bcm_flow_create_done(bcm_flow_table *t, uint16_t flowid, int16_t status)
{
    bcm_flow *f = slot(t, flowid, BCM_FLOW_CREATING);
    if (!f)
        return -1;
    if (status != 0) {
        t->create_fail++;
        f->state = BCM_FLOW_FREE;
        return 1;
    }
    t->opens++;
    f->state = BCM_FLOW_OPEN;
    return 0;
}

int bcm_flow_delete_begin(bcm_flow_table *t, uint16_t flowid)
{
    if (flowid >= t->n || (t->f[flowid].state != BCM_FLOW_OPEN && t->f[flowid].state != BCM_FLOW_CREATING))
        return -1;
    t->f[flowid].state = BCM_FLOW_CLOSING;
    t->deletes++;
    return 0;
}

int bcm_flow_delete_done(bcm_flow_table *t, uint16_t flowid, int16_t status)
{
    bcm_flow *f = slot(t, flowid, BCM_FLOW_CLOSING);
    if (!f)
        return -1;
    if (status != 0) {
        t->delete_fail++;
        f->state = BCM_FLOW_LEAKED;
        return 1;
    }
    f->state = BCM_FLOW_FREE;
    return 0;
}

int bcm_flow_is_open(const bcm_flow_table *t, uint16_t flowid)
{
    return flowid < t->n && t->f[flowid].state == BCM_FLOW_OPEN;
}

uint16_t bcm_flow_from_ring_id(const bcm_flow_table *t, uint16_t ring_id)
{
    if (ring_id < BCM_FLOWRING_IDSTART || (uint32_t)(ring_id - BCM_FLOWRING_IDSTART) >= t->n)
        return BCM_FLOW_INVALID;
    return (uint16_t)(ring_id - BCM_FLOWRING_IDSTART);
}

uint8_t bcm_flow_da_class(const uint8_t da[6], const uint8_t bssid[6])
{
    unsigned i;
    if (da[0] & 1u)
        return BCM_DA_GROUP;
    for (i = 0; i < 6; i++)
        if (da[i] != bssid[i])
            return BCM_DA_OTHER;
    return BCM_DA_AP;
}

uint8_t bcm_flow_create_tid(uint8_t fifo, int tid_mode)
{
    static const uint8_t tid[4] = {0, 1, 5, 6};
    if (!tid_mode || fifo > 3u)
        return fifo;
    return tid[fifo];
}

uint32_t bcm_tx_bell_key(uint32_t raw)
{
    return raw >= 1u && raw <= BCM_TX_BELL_MAX ? raw : 1u;
}

int bcm_tx_bell_due(uint32_t batch, uint32_t unrung, int urgent)
{
    return urgent || unrung >= batch;
}

int bcm_tx_room(uint32_t free_slots, uint32_t pool, uint32_t space, uint32_t ring_max)
{
    uint32_t slots = pool < BCM_TX_WAKE ? pool : BCM_TX_WAKE;
    uint32_t items = ring_max <= BCM_TX_WAKE ? ring_max - 1u : BCM_TX_WAKE;   /* a ring holds max - 1 */
    return free_slots >= slots && space >= items;
}

void bcm_txq_reset(bcm_txq *q)
{
    memset(q, 0, sizeof(*q));
}

void bcm_txq_forget(bcm_txq *q)
{
    memset(q->len, 0, sizeof(q->len));
    q->pkts = 0;
    q->bytes = 0;
}

void bcm_txq_post(bcm_txq *q, uint32_t slot, uint32_t len, uint32_t now_us)
{
    if (slot >= BCM_TXQ_SLOTS || q->len[slot] || !len || len > 0xffffu)
        return;
    q->pkts++;
    q->bytes += len;
    q->len[slot] = (uint16_t)len;
    q->at[slot] = now_us;
    q->ahead[slot] = q->pkts > BCM_TXQ_FLOOR / 2u ? q->bytes : 0u;
}

void bcm_txq_done(bcm_txq *q, uint32_t slot, uint32_t now_us)
{
    uint32_t wait;
    if (slot >= BCM_TXQ_SLOTS || !q->len[slot])
        return;
    wait = now_us - q->at[slot];
    q->pkts--;
    q->bytes -= q->len[slot];
    q->len[slot] = 0;
    q->last_us = now_us;
    if (wait > q->wait_max_us)
        q->wait_max_us = wait;
    q->wait_avg_us = (uint32_t)(((uint64_t)q->wait_avg_us * 15u + wait) / 16u);
    if (q->ahead[slot]) {
        uint32_t r = (uint32_t)((uint64_t)q->ahead[slot] * 1000u / (wait ? wait : 1u));
        q->rate = q->rate ? (uint32_t)(((uint64_t)q->rate * 7u + r) / 8u) : r;
    }
}

static int bcm_txq_fits(const bcm_txq *q, uint32_t now_us, uint32_t pkts, uint32_t bytes)
{
    if (q->pkts + pkts <= BCM_TXQ_FLOOR)
        return 1;
    return now_us - q->last_us <= BCM_TXQ_WAIT_US &&
           q->bytes + bytes <= (uint64_t)q->rate * BCM_TXQ_WAIT_US / 1000u;
}

int bcm_txq_admit(const bcm_txq *q, uint32_t now_us)
{
    return bcm_txq_fits(q, now_us, 1, 1514u);
}

int bcm_txq_room(const bcm_txq *q, uint32_t now_us)
{
    return bcm_txq_fits(q, now_us, BCM_TX_WAKE, BCM_TX_WAKE * 1514u);
}
