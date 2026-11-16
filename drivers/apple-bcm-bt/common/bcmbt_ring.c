/* SPDX-License-Identifier: MIT */
/* See bcmbt_ring.h.  Behaviour follows Asahi hci_bcm4377.c (MIT option). */
#include "bcmbt_ring.h"

#include <string.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "bcmbt_ring.c reads the shared index block with native 16-bit loads: little endian only"
#endif

/* Ordering against the device: read barrier between reading a producer index and the
 * entry it publishes (Linux dma_rmb); write barrier between filling an entry and
 * publishing the index. */
#if defined(_KERNEL_MODE) && defined(_M_ARM64)
#include <intrin.h>
#define BCMBT_RMB() __dmb(_ARM64_BARRIER_SY)
#define BCMBT_WMB() __dmb(_ARM64_BARRIER_SY)
#elif defined(_KERNEL_MODE)
#include <intrin.h>
#define BCMBT_RMB() _ReadWriteBarrier()
#define BCMBT_WMB() _ReadWriteBarrier()
#else
#define BCMBT_RMB() __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define BCMBT_WMB() __atomic_thread_fence(__ATOMIC_RELEASE)
#endif

#define BIT16(n) ((uint16_t)(1u << (n)))

static const bcmbt_layout layout_v1 = {
    1,
    {
        { BCMBT_COMP_ACK_CONTROL, 32, 0, 0, BIT16(BCMBT_XFER_CONTROL) },
        { BCMBT_COMP_ACK_HCI_ACL, 2 * BCMBT_RING_N_ENTRIES, 0, 1000,
          BIT16(BCMBT_XFER_HCI_H2D) | BIT16(BCMBT_XFER_ACL_H2D) },
        { BCMBT_COMP_EVENT_HCI_ACL, 2 * BCMBT_RING_N_ENTRIES, 264, 1000,
          BIT16(BCMBT_XFER_HCI_D2H) | BIT16(BCMBT_XFER_ACL_D2H) },
        { BCMBT_COMP_ACK_SCO, BCMBT_RING_N_ENTRIES, 0, 0, BIT16(BCMBT_XFER_SCO_H2D) },
        { BCMBT_COMP_EVENT_SCO, BCMBT_RING_N_ENTRIES, 260, 0, BIT16(BCMBT_XFER_SCO_D2H) },
    },
    {
        { BCMBT_XFER_CONTROL, BCMBT_DB_CONTROL, BCMBT_COMP_ACK_CONTROL, BCMBT_XR_ALLOW_WAIT,
          BCMBT_RING_N_ENTRIES, BCMBT_CONTROL_MSG_SIZE, 0 },
        { BCMBT_XFER_HCI_H2D, BCMBT_DB_HCI_H2D, BCMBT_COMP_ACK_HCI_ACL, 0,
          BCMBT_RING_N_ENTRIES, 264, 0 },
        { BCMBT_XFER_HCI_D2H, BCMBT_DB_HCI_D2H, BCMBT_COMP_EVENT_HCI_ACL, BCMBT_XR_VIRTUAL,
          BCMBT_RING_N_ENTRIES, 0, 0 },
        { BCMBT_XFER_SCO_H2D, BCMBT_DB_SCO, BCMBT_COMP_ACK_SCO, BCMBT_XR_SYNC,
          BCMBT_RING_N_ENTRIES, 260, 0 },
        { BCMBT_XFER_SCO_D2H, BCMBT_DB_SCO, BCMBT_COMP_EVENT_SCO, BCMBT_XR_VIRTUAL | BCMBT_XR_SYNC,
          BCMBT_RING_N_ENTRIES, 0, 0 },
        { BCMBT_XFER_ACL_H2D, BCMBT_DB_ACL_H2D, BCMBT_COMP_ACK_HCI_ACL, 0,
          BCMBT_RING_N_ENTRIES, 0, 1032 },
        { BCMBT_XFER_ACL_D2H, BCMBT_DB_ACL_D2H, BCMBT_COMP_EVENT_HCI_ACL, BCMBT_XR_D2H_BUFFERS,
          BCMBT_RING_N_ENTRIES, 0, 1032 },
    },
};

const bcmbt_layout *bcmbt_layout_v1(void)
{
    return &layout_v1;
}

/* One aligned 16-bit load/store per index: the device updates these concurrently and
 * a byte-wise read could tear. */
static uint16_t rs_get(const bcmbt_rings *r, unsigned off)
{
    return *(const volatile uint16_t *)(const void *)(r->state + off);
}
static void rs_put(bcmbt_rings *r, unsigned off, uint16_t v)
{
    *(volatile uint16_t *)(void *)(r->state + off) = v;
}

static int is_d2h(const bcmbt_xfer_cfg *c)
{
    return (c->flags & (BCMBT_XR_VIRTUAL | BCMBT_XR_D2H_BUFFERS)) != 0;
}

size_t bcmbt_xfer_ring_bytes(const bcmbt_xfer_cfg *cfg)
{
    if (cfg->flags & BCMBT_XR_VIRTUAL)
        return 0;
    return (size_t)cfg->n_entries * (BCMBT_XFER_ENTRY_SIZE + (size_t)cfg->payload_size);
}

size_t bcmbt_xfer_payload_bytes(const bcmbt_xfer_cfg *cfg)
{
    return (size_t)cfg->n_entries * cfg->mapped_payload_size;
}

size_t bcmbt_comp_ring_bytes(const bcmbt_comp_cfg *cfg)
{
    return (size_t)cfg->n_entries * (BCMBT_COMPLETION_ENTRY_SIZE + (size_t)cfg->payload_size);
}

int bcmbt_dma_ok(uint64_t addr, uint64_t len)
{
    return len != 0 && addr < BCMBT_DMA_LIMIT && len <= BCMBT_DMA_LIMIT - addr;
}

int bcmbt_layout_validate(const bcmbt_layout *l)
{
    unsigned i, j;
    uint16_t comp_seen = 0, xfer_seen = 0;

    if (!l)
        return BCMBT_E_INVAL;
    for (i = 0; i < 5; i++) {
        const bcmbt_comp_cfg *c = &l->comp[i];
        if (c->ring_id >= BCMBT_N_COMPLETION_RINGS || (comp_seen & BIT16(c->ring_id)))
            return BCMBT_E_INVAL;
        comp_seen |= BIT16(c->ring_id);
        if (c->n_entries < 2 || c->n_entries > BCMBT_MAX_RING_SIZE)
            return BCMBT_E_INVAL;
        if ((c->payload_size & 3u) || c->payload_size > BCMBT_MAX_INPLACE_PAYLOAD)
            return BCMBT_E_INVAL;
    }
    for (i = 0; i < 7; i++) {
        const bcmbt_xfer_cfg *x = &l->xfer[i];
        const bcmbt_comp_cfg *c = NULL;
        if (x->ring_id >= BCMBT_N_XFER_RINGS || (xfer_seen & BIT16(x->ring_id)))
            return BCMBT_E_INVAL;
        xfer_seen |= BIT16(x->ring_id);
        if (x->n_entries < 2 || x->n_entries > BCMBT_MAX_RING_SIZE)
            return BCMBT_E_INVAL;
        if ((x->payload_size & 3u) || (x->mapped_payload_size & 3u) ||
            x->payload_size > BCMBT_MAX_INPLACE_PAYLOAD)
            return BCMBT_E_INVAL;
        if ((x->flags & BCMBT_XR_VIRTUAL) && (x->flags & BCMBT_XR_ALLOW_WAIT))
            return BCMBT_E_INVAL;
        if ((x->flags & BCMBT_XR_VIRTUAL) && (x->payload_size || x->mapped_payload_size))
            return BCMBT_E_INVAL;
        if (x->flags & BCMBT_XR_D2H_BUFFERS) {
            if ((x->flags & BCMBT_XR_VIRTUAL) || x->payload_size || !x->mapped_payload_size)
                return BCMBT_E_INVAL;
        }
        /* a device-to-host ring needs room for the initial credit */
        if (is_d2h(x) && x->n_entries <= BCMBT_D2H_INITIAL_CREDIT)
            return BCMBT_E_INVAL;
        for (j = 0; j < 5; j++)
            if (l->comp[j].ring_id == x->completion_ring)
                c = &l->comp[j];
        if (!c || !(c->xfer_mask & BIT16(x->ring_id)))
            return BCMBT_E_INVAL;
    }
    return BCMBT_OK;
}

int bcmbt_rings_init(bcmbt_rings *r, const bcmbt_layout *l, uint8_t *state, uint64_t state_dma)
{
    unsigned i;

    if (!r || !state || ((size_t)state & 1u) || bcmbt_layout_validate(l) != BCMBT_OK)
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(state_dma, BCMBT_RING_STATE_SIZE))
        return BCMBT_E_DMA;
    memset(r, 0, sizeof(*r));
    r->layout = l;
    r->state = state;
    r->state_dma = state_dma;
    memset(state, 0, BCMBT_RING_STATE_SIZE);
    for (i = 0; i < 5; i++)
        r->comp[i].cfg = &l->comp[i];
    for (i = 0; i < 7; i++)
        r->xfer[i].cfg = &l->xfer[i];
    return BCMBT_OK;
}

int bcmbt_rings_bind_xfer(bcmbt_rings *r, unsigned idx, uint8_t *ring, uint64_t ring_dma,
                          uint8_t *payloads, uint64_t payloads_dma)
{
    bcmbt_xfer_ring *x;
    size_t rb, pb;

    if (!r || idx >= 7)
        return BCMBT_E_INVAL;
    x = &r->xfer[idx];
    rb = bcmbt_xfer_ring_bytes(x->cfg);
    pb = bcmbt_xfer_payload_bytes(x->cfg);
    if ((rb != 0) != (ring != NULL) || (pb != 0) != (payloads != NULL))
        return BCMBT_E_INVAL;
    if (rb && !bcmbt_dma_ok(ring_dma, rb))
        return BCMBT_E_DMA;
    if (pb && !bcmbt_dma_ok(payloads_dma, pb))
        return BCMBT_E_DMA;
    x->ring = ring;
    x->ring_dma = ring_dma;
    x->payloads = payloads;
    x->payloads_dma = payloads_dma;
    return BCMBT_OK;
}

int bcmbt_rings_bind_comp(bcmbt_rings *r, unsigned idx, uint8_t *ring, uint64_t ring_dma)
{
    if (!r || idx >= 5 || !ring)
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(ring_dma, bcmbt_comp_ring_bytes(r->comp[idx].cfg)))
        return BCMBT_E_DMA;
    r->comp[idx].ring = ring;
    r->comp[idx].ring_dma = ring_dma;
    return BCMBT_OK;
}

bcmbt_xfer_ring *bcmbt_xfer_by_id(bcmbt_rings *r, unsigned ring_id)
{
    unsigned i;
    for (i = 0; i < 7; i++)
        if (r->xfer[i].cfg->ring_id == ring_id)
            return &r->xfer[i];
    return NULL;
}

bcmbt_comp_ring *bcmbt_comp_by_id(bcmbt_rings *r, unsigned ring_id)
{
    unsigned i;
    for (i = 0; i < 5; i++)
        if (r->comp[i].cfg->ring_id == ring_id)
            return &r->comp[i];
    return NULL;
}

uint32_t bcmbt_doorbell_value(uint8_t doorbell, uint16_t val)
{
    return ((uint32_t)val << 16) | ((uint32_t)doorbell << 8) | (1u << 5);
}

int bcmbt_context_build(const bcmbt_rings *r, uint64_t peripheral_info_dma, uint8_t ctx[BCMBT_CONTEXT_SIZE])
{
    const bcmbt_comp_ring *cc;
    const bcmbt_xfer_ring *cx;

    if (!r || !ctx)
        return BCMBT_E_INVAL;
    cc = bcmbt_comp_by_id((bcmbt_rings *)r, BCMBT_COMP_ACK_CONTROL);
    cx = bcmbt_xfer_by_id((bcmbt_rings *)r, BCMBT_XFER_CONTROL);
    if (!cc || !cx || !cc->ring || !cx->ring)
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(peripheral_info_dma, BCMBT_PERIPHERAL_INFO_SIZE))
        return BCMBT_E_DMA;

    memset(ctx, 0, BCMBT_CONTEXT_SIZE);
    bcmbt_put16(ctx + BCMBT_CTX_VERSION, BCMBT_CTX_VERSION_VALUE);
    bcmbt_put16(ctx + BCMBT_CTX_SIZE, BCMBT_CONTEXT_SIZE);
    bcmbt_put32(ctx + BCMBT_CTX_ENABLED_CAPS, BCMBT_CTX_CAPS_VALUE);
    bcmbt_put64(ctx + BCMBT_CTX_PERIPHERAL_INFO, peripheral_info_dma);
    bcmbt_put64(ctx + BCMBT_CTX_COMP_HEADS, r->state_dma + BCMBT_RS_COMP_HEAD);
    bcmbt_put64(ctx + BCMBT_CTX_XFER_TAILS, r->state_dma + BCMBT_RS_XFER_TAIL);
    bcmbt_put64(ctx + BCMBT_CTX_COMP_TAILS, r->state_dma + BCMBT_RS_COMP_TAIL);
    bcmbt_put64(ctx + BCMBT_CTX_XFER_HEADS, r->state_dma + BCMBT_RS_XFER_HEAD);
    bcmbt_put16(ctx + BCMBT_CTX_N_COMP, BCMBT_N_COMPLETION_RINGS);
    bcmbt_put16(ctx + BCMBT_CTX_N_XFER, BCMBT_N_XFER_RINGS);
    bcmbt_put64(ctx + BCMBT_CTX_CTL_COMP_ADDR, cc->ring_dma);
    bcmbt_put64(ctx + BCMBT_CTX_CTL_XFER_ADDR, cx->ring_dma);
    bcmbt_put16(ctx + BCMBT_CTX_CTL_XFER_N, cx->cfg->n_entries);
    bcmbt_put16(ctx + BCMBT_CTX_CTL_COMP_N, cc->cfg->n_entries);
    bcmbt_put16(ctx + BCMBT_CTX_CTL_XFER_DB, cx->cfg->doorbell);
    bcmbt_put16(ctx + BCMBT_CTX_CTL_COMP_DB, 0xffff);
    ctx[BCMBT_CTX_CTL_XFER_FTR] = (uint8_t)(cx->cfg->payload_size / 4u);
    ctx[BCMBT_CTX_CTL_COMP_FTR] = (uint8_t)(cc->cfg->payload_size / 4u);
    return BCMBT_OK;
}

static int msgid_alloc(bcmbt_xfer_ring *x)
{
    unsigned i;
    for (i = 0; i < x->cfg->n_entries; i++) {
        if (!(x->msgids[i / 32u] & (1u << (i % 32u)))) {
            x->msgids[i / 32u] |= 1u << (i % 32u);
            return (int)i;
        }
    }
    return -1;
}

unsigned bcmbt_xfer_in_flight(const bcmbt_xfer_ring *ring)
{
    unsigned i, n = 0;
    for (i = 0; i < ring->cfg->n_entries; i++)
        n += (ring->msgids[i / 32u] >> (i % 32u)) & 1u;
    return n;
}

int bcmbt_xfer_enqueue(bcmbt_rings *r, bcmbt_xfer_ring *x, const uint8_t *data, size_t len,
                       bcmbt_kick *kick)
{
    const bcmbt_xfer_cfg *c;
    uint16_t head, tail, new_head, raw;
    uint8_t *entry, *payload;
    int msgid;

    if (!r || !x || !kick || (!data && len))
        return BCMBT_E_INVAL;
    c = x->cfg;
    kick->ring_doorbell = 0;
    if (is_d2h(c) || !x->enabled || !x->ring)
        return BCMBT_E_INVAL;
    if (len > c->payload_size && len > c->mapped_payload_size)
        return BCMBT_E_TOOBIG;

    head = rs_get(r, BCMBT_RS_XFER_HEAD + 2u * c->ring_id);
    tail = rs_get(r, BCMBT_RS_XFER_TAIL + 2u * c->ring_id);
    if (head >= c->n_entries || tail >= c->n_entries)
        return BCMBT_E_PROTO;
    new_head = (uint16_t)((head + 1u) % c->n_entries);
    if (new_head == tail)
        return BCMBT_E_FULL;
    msgid = msgid_alloc(x);
    if (msgid < 0)
        return BCMBT_E_FULL;

    raw = (uint16_t)(((unsigned)x->generation << 8) | (unsigned)msgid);
    entry = x->ring + (size_t)head * (BCMBT_XFER_ENTRY_SIZE + (size_t)c->payload_size);
    memset(entry, 0, BCMBT_XFER_ENTRY_SIZE);
    bcmbt_put16(entry + BCMBT_XE_ID, raw);
    bcmbt_put16(entry + BCMBT_XE_LEN, (uint16_t)len);
    if (len <= c->payload_size) {
        entry[BCMBT_XE_FLAGS] = BCMBT_ENTRY_FLAG_PAYLOAD_IN_FOOTER;
        payload = entry + BCMBT_XFER_ENTRY_SIZE;
    } else {
        size_t off = (size_t)msgid * c->mapped_payload_size;
        entry[BCMBT_XE_FLAGS] = BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED;
        bcmbt_put64(entry + BCMBT_XE_PAYLOAD, x->payloads_dma + off);
        payload = x->payloads + off;
    }
    if (len)
        memcpy(payload, data, len);

    BCMBT_WMB();
    rs_put(r, BCMBT_RS_XFER_HEAD + 2u * c->ring_id, new_head);
    kick->raw_msgid = raw;
    kick->doorbell_reg = bcmbt_doorbell_value(c->doorbell, new_head);
    kick->ring_doorbell = !(c->flags & BCMBT_XR_SYNC);
    return BCMBT_OK;
}

void bcmbt_msg_create_comp(const bcmbt_comp_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE])
{
    memset(msg, 0, BCMBT_CONTROL_MSG_SIZE);
    msg[0] = BCMBT_CTL_CREATE_COMPLETION_RING;
    msg[2] = (uint8_t)(ring->cfg->payload_size / 4u);
    bcmbt_put16(msg + 4, ring->cfg->ring_id);
    bcmbt_put16(msg + 6, ring->cfg->ring_id);
    bcmbt_put64(msg + 8, ring->ring_dma);
    bcmbt_put16(msg + 16, ring->cfg->n_entries);
    bcmbt_put32(msg + 18, 0xffffffffu);
    bcmbt_put16(msg + 28, 0);                       /* msi: must be 0 */
    bcmbt_put16(msg + 30, ring->cfg->delay);
    bcmbt_put32(msg + 32, 0xffffffffu);             /* intmod_bytes */
}

void bcmbt_msg_destroy_comp(const bcmbt_comp_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE])
{
    memset(msg, 0, BCMBT_CONTROL_MSG_SIZE);
    msg[0] = BCMBT_CTL_DESTROY_COMPLETION_RING;
    bcmbt_put16(msg + 2, ring->cfg->ring_id);
}

void bcmbt_msg_create_xfer(bcmbt_rings *r, bcmbt_xfer_ring *x, uint8_t msg[BCMBT_CONTROL_MSG_SIZE])
{
    const bcmbt_xfer_cfg *c = x->cfg;
    uint16_t flags = 0;

    if (c->flags & BCMBT_XR_VIRTUAL)
        flags |= BCMBT_CREATE_FLAG_VIRTUAL;
    if (c->flags & BCMBT_XR_SYNC)
        flags |= BCMBT_CREATE_FLAG_SYNC;
    memset(msg, 0, BCMBT_CONTROL_MSG_SIZE);
    msg[0] = BCMBT_CTL_CREATE_XFER_RING;
    msg[2] = (uint8_t)(c->payload_size / 4u);
    bcmbt_put16(msg + 4, c->ring_id);
    bcmbt_put16(msg + 6, c->ring_id);
    bcmbt_put64(msg + 8, x->ring_dma);
    bcmbt_put16(msg + 24, c->n_entries);
    bcmbt_put16(msg + 26, c->completion_ring);
    bcmbt_put16(msg + 28, c->doorbell);
    bcmbt_put16(msg + 30, flags);

    rs_put(r, BCMBT_RS_XFER_HEAD + 2u * c->ring_id, 0);
    rs_put(r, BCMBT_RS_XFER_TAIL + 2u * c->ring_id, 0);
    x->generation++;
    /* HARDENED: ids of the previous generation can never be acknowledged again. */
    memset(x->msgids, 0, sizeof(x->msgids));
}

void bcmbt_msg_destroy_xfer(const bcmbt_xfer_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE])
{
    memset(msg, 0, BCMBT_CONTROL_MSG_SIZE);
    msg[0] = BCMBT_CTL_DESTROY_XFER_RING;
    bcmbt_put16(msg + 2, ring->cfg->ring_id);
}

void bcmbt_xfer_created(bcmbt_rings *r, bcmbt_xfer_ring *x, bcmbt_kick *kick)
{
    const bcmbt_xfer_cfg *c = x->cfg;
    unsigned i;

    kick->ring_doorbell = 0;
    if (c->flags & BCMBT_XR_D2H_BUFFERS) {
        for (i = 0; i < c->n_entries; i++) {
            uint8_t *e = x->ring + (size_t)i * BCMBT_XFER_ENTRY_SIZE;
            memset(e, 0, BCMBT_XFER_ENTRY_SIZE);
            bcmbt_put16(e + BCMBT_XE_ID, (uint16_t)(((unsigned)x->generation << 8) | i));
            bcmbt_put16(e + BCMBT_XE_LEN, c->mapped_payload_size);
            e[BCMBT_XE_FLAGS] = BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED;
            bcmbt_put64(e + BCMBT_XE_PAYLOAD, x->payloads_dma + (uint64_t)i * c->mapped_payload_size);
        }
    }
    if (is_d2h(c)) {
        BCMBT_WMB();
        rs_put(r, BCMBT_RS_XFER_HEAD + 2u * c->ring_id, BCMBT_D2H_INITIAL_CREDIT);
        kick->doorbell_reg = bcmbt_doorbell_value(c->doorbell, BCMBT_D2H_INITIAL_CREDIT);
        kick->ring_doorbell = 1;
    }
    x->enabled = 1;
}

void bcmbt_control_ready(bcmbt_rings *r)
{
    bcmbt_comp_by_id(r, BCMBT_COMP_ACK_CONTROL)->enabled = 1;
    bcmbt_xfer_by_id(r, BCMBT_XFER_CONTROL)->enabled = 1;
}

/* generation and range check of a raw message id; returns the id or -1 */
static int msgid_extract(const bcmbt_xfer_ring *x, uint16_t raw)
{
    if ((uint8_t)(raw >> 8) != x->generation)
        return -1;
    if ((raw & 0xffu) >= x->cfg->n_entries)
        return -1;
    return (int)(raw & 0xffu);
}

int bcmbt_comp_next(bcmbt_rings *r, bcmbt_comp_ring *ring, bcmbt_event *ev)
{
    const bcmbt_comp_cfg *c;
    const uint8_t *entry;
    uint16_t head, tail, xfer_id, raw;
    uint32_t len;
    uint8_t flags;
    bcmbt_xfer_ring *x;
    int id;

    if (!r || !ring || !ev)
        return BCMBT_E_INVAL;
    memset(ev, 0, sizeof(*ev));
    if (!ring->enabled)
        return 0;
    c = ring->cfg;
    tail = rs_get(r, BCMBT_RS_COMP_TAIL + 2u * c->ring_id);
    head = rs_get(r, BCMBT_RS_COMP_HEAD + 2u * c->ring_id);
    if (head >= c->n_entries || tail >= c->n_entries)
        return BCMBT_E_PROTO;
    if (tail == head)
        return 0;
    BCMBT_RMB();

    entry = ring->ring + (size_t)tail * (BCMBT_COMPLETION_ENTRY_SIZE + (size_t)c->payload_size);
    flags = entry[BCMBT_CE_FLAGS];
    xfer_id = bcmbt_get16(entry + BCMBT_CE_RING_ID);
    raw = bcmbt_get16(entry + BCMBT_CE_MSG_ID);
    len = bcmbt_get32(entry + BCMBT_CE_LEN);

    ev->kind = BCMBT_EV_BAD;
    if (xfer_id >= BCMBT_N_XFER_RINGS || !(c->xfer_mask & BIT16(xfer_id)))
        return 1;
    x = bcmbt_xfer_by_id(r, xfer_id);
    if (!x)
        return 1;
    ev->xfer_ring = (uint8_t)xfer_id;

    if (!is_d2h(x->cfg)) {
        id = msgid_extract(x, raw);
        if (id < 0 || !(x->msgids[(unsigned)id / 32u] & (1u << ((unsigned)id % 32u))))
            return 1;
        x->msgids[(unsigned)id / 32u] &= ~(1u << ((unsigned)id % 32u));
        ev->kind = BCMBT_EV_ACK;
        ev->msgid = (uint8_t)id;
        return 1;
    }

    ev->d2h = 1;
    if (!x->enabled)
        return 1;
    if ((x->cfg->flags & BCMBT_XR_D2H_BUFFERS) && (flags & BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED)) {
        id = msgid_extract(x, raw);
        if (id < 0 || len > x->cfg->mapped_payload_size)
            return 1;
        ev->data = x->payloads + (size_t)id * x->cfg->mapped_payload_size;
    } else {
        if (len > c->payload_size)
            return 1;
        ev->data = entry + BCMBT_COMPLETION_ENTRY_SIZE;
    }
    ev->len = len;
    ev->kind = BCMBT_EV_DATA;
    return 1;
}

void bcmbt_event_done(bcmbt_rings *r, bcmbt_comp_ring *ring, const bcmbt_event *ev, bcmbt_kick *kick)
{
    const bcmbt_comp_cfg *c = ring->cfg;
    uint16_t tail = rs_get(r, BCMBT_RS_COMP_TAIL + 2u * c->ring_id);

    kick->ring_doorbell = 0;
    if (ev->d2h) {
        const bcmbt_xfer_cfg *xc = bcmbt_xfer_by_id(r, ev->xfer_ring)->cfg;
        uint16_t head = rs_get(r, BCMBT_RS_XFER_HEAD + 2u * xc->ring_id);
        head = (uint16_t)((head + 1u) % xc->n_entries);
        rs_put(r, BCMBT_RS_XFER_HEAD + 2u * xc->ring_id, head);
        kick->doorbell_reg = bcmbt_doorbell_value(xc->doorbell, head);
        kick->ring_doorbell = 1;
    }
    rs_put(r, BCMBT_RS_COMP_TAIL + 2u * c->ring_id, (uint16_t)((tail + 1u) % c->n_entries));
}

static size_t align_up(size_t v)
{
    return (v + BCMBT_MEM_ALIGN - 1u) & ~(size_t)(BCMBT_MEM_ALIGN - 1u);
}

int bcmbt_mem_plan_make(const bcmbt_layout *l, bcmbt_mem_plan *p)
{
    size_t off = 0, n;
    unsigned i;

    if (!p || bcmbt_layout_validate(l) != BCMBT_OK)
        return BCMBT_E_INVAL;
    memset(p, 0, sizeof(*p));
    p->state = off; off = align_up(off + BCMBT_RING_STATE_SIZE);
    p->ctx = off; off = align_up(off + BCMBT_CONTEXT_SIZE);
    p->periph = off; off = align_up(off + BCMBT_PERIPHERAL_INFO_SIZE);
    for (i = 0; i < 5; i++) {
        p->comp[i] = off;
        off = align_up(off + bcmbt_comp_ring_bytes(&l->comp[i]));
    }
    for (i = 0; i < 7; i++) {
        n = bcmbt_xfer_ring_bytes(&l->xfer[i]);
        p->xfer_ring[i] = n ? off : 0;
        off = align_up(off + n);
        n = bcmbt_xfer_payload_bytes(&l->xfer[i]);
        p->xfer_pay[i] = n ? off : 0;
        off = align_up(off + n);
    }
    p->total = off;
    return BCMBT_OK;
}

int bcmbt_mem_plan_bind(bcmbt_rings *r, const bcmbt_layout *l, const bcmbt_mem_plan *p,
                        uint8_t *va, uint64_t dma)
{
    unsigned i;
    int rc;

    if (!r || !p || !va || ((size_t)va & (BCMBT_MEM_ALIGN - 1u)))
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(dma, p->total))
        return BCMBT_E_DMA;
    memset(va, 0, p->total);
    rc = bcmbt_rings_init(r, l, va + p->state, dma + p->state);
    for (i = 0; rc == BCMBT_OK && i < 7; i++) {
        int has_r = bcmbt_xfer_ring_bytes(&l->xfer[i]) != 0, has_p = bcmbt_xfer_payload_bytes(&l->xfer[i]) != 0;
        rc = bcmbt_rings_bind_xfer(r, i, has_r ? va + p->xfer_ring[i] : NULL, has_r ? dma + p->xfer_ring[i] : 0,
                                   has_p ? va + p->xfer_pay[i] : NULL, has_p ? dma + p->xfer_pay[i] : 0);
    }
    for (i = 0; rc == BCMBT_OK && i < 5; i++)
        rc = bcmbt_rings_bind_comp(r, i, va + p->comp[i], dma + p->comp[i]);
    return rc;
}
