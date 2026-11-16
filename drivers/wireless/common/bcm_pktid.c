/* SPDX-License-Identifier: MIT */
/* See bcm_pktid.h for contracts and behaviour references. */
#include "bcm_pktid.h"

int bcm_pktid_init(bcm_pktid_map *m, bcm_pktid_entry *entries, uint32_t n)
{
    uint32_t i;
    if (!m || !entries || n == 0 || n == BCM_PKTID_NONE)
        return -1;
    m->e = entries;
    m->n = n;
    for (i = 0; i < n; i++) {
        entries[i].ctx = NULL;
        entries[i].addr = 0;
        entries[i].len = 0;
        entries[i].used = 0;
        entries[i].next = i + 1 < n ? i + 1 : BCM_PKTID_NONE;
    }
    m->head = 0;
    m->tail = n - 1;
    m->in_use = m->high_water = 0;
    m->alloc_fail = m->bad_id = m->not_in_use = 0;
    return 0;
}

int bcm_pktid_alloc(bcm_pktid_map *m, void *ctx, uint64_t addr, uint32_t len, uint32_t *id)
{
    bcm_pktid_entry *e;
    uint32_t i = m->head;
    if (i == BCM_PKTID_NONE) {
        m->alloc_fail++;
        return -1;
    }
    e = &m->e[i];
    m->head = e->next;
    if (m->head == BCM_PKTID_NONE)
        m->tail = BCM_PKTID_NONE;
    e->next = BCM_PKTID_NONE;
    e->ctx = ctx;
    e->addr = addr;
    e->len = len;
    e->used = 1;
    if (++m->in_use > m->high_water)
        m->high_water = m->in_use;
    *id = i;
    return 0;
}

static void release(bcm_pktid_map *m, uint32_t id)
{
    bcm_pktid_entry *e = &m->e[id];
    e->used = 0;
    e->ctx = NULL;
    e->next = BCM_PKTID_NONE;
    if (m->tail == BCM_PKTID_NONE)
        m->head = id;
    else
        m->e[m->tail].next = id;
    m->tail = id;
    m->in_use--;
}

int bcm_pktid_take(bcm_pktid_map *m, uint32_t id, void **ctx, uint64_t *addr, uint32_t *len)
{
    bcm_pktid_entry *e;
    if (id >= m->n) {
        m->bad_id++;
        return -1;
    }
    e = &m->e[id];
    if (!e->used) {
        m->not_in_use++;
        return -2;
    }
    if (ctx)
        *ctx = e->ctx;
    if (addr)
        *addr = e->addr;
    if (len)
        *len = e->len;
    release(m, id);
    return 0;
}

uint32_t bcm_pktid_drain(bcm_pktid_map *m, void (*cb)(void *arg, void *ctx, uint64_t addr, uint32_t len),
                         void *arg)
{
    uint32_t i, k = 0;
    for (i = 0; i < m->n; i++) {
        if (!m->e[i].used)
            continue;
        if (cb)
            cb(arg, m->e[i].ctx, m->e[i].addr, m->e[i].len);
        release(m, i);
        k++;
    }
    return k;
}

void bcm_rxpost_init(bcm_rxpost *r, uint32_t max, uint32_t threshold)
{
    r->max = max;
    r->posted = 0;
    r->threshold = threshold > max ? max : threshold;
    r->underflow = 0;
}

uint32_t bcm_rxpost_need(const bcm_rxpost *r)
{
    if (r->posted >= r->max)
        return 0;
    if (r->posted == 0 || r->posted <= r->max - r->threshold)
        return r->max - r->posted;
    return 0;
}

void bcm_rxpost_posted(bcm_rxpost *r, uint32_t n)
{
    r->posted += n;
}

void bcm_rxpost_completed(bcm_rxpost *r, uint32_t n)
{
    if (n > r->posted) {
        r->underflow += n - r->posted;
        r->posted = 0;
        return;
    }
    r->posted -= n;
}
