/* SPDX-License-Identifier: MIT */
/*
 * BCM4377-family Bluetooth ring engine: transfer rings, completion rings, control
 * messages and the IPC context, over caller-supplied (DMA) memory.  No OS calls, no
 * locking (the caller serialises per device), no allocation.
 * Behaviour follows Asahi hci_bcm4377.c (MIT option); differences are marked HARDENED.
 */
#ifndef BCMBT_RING_H
#define BCMBT_RING_H

#include "bcmbt_wire.h"

#define BCMBT_XR_SYNC          0x01u  /* SCO: no doorbell on enqueue */
#define BCMBT_XR_VIRTUAL       0x02u  /* no ring memory; only credits the device */
#define BCMBT_XR_D2H_BUFFERS   0x04u  /* ring only offers mapped receive buffers */
#define BCMBT_XR_ALLOW_WAIT    0x08u

typedef struct bcmbt_xfer_cfg {
    uint8_t ring_id;
    uint8_t doorbell;
    uint8_t completion_ring;
    uint8_t flags;                 /* BCMBT_XR_* */
    uint16_t n_entries;
    uint16_t payload_size;         /* in-entry footer bytes, multiple of 4 */
    uint16_t mapped_payload_size;  /* out-of-entry buffer bytes, multiple of 4 */
} bcmbt_xfer_cfg;

typedef struct bcmbt_comp_cfg {
    uint8_t ring_id;
    uint16_t n_entries;
    uint16_t payload_size;         /* footer bytes, multiple of 4 */
    uint16_t delay;
    uint16_t xfer_mask;            /* bit n: transfer ring n may appear here */
} bcmbt_comp_cfg;

/* One versioned layout = the full ring set the firmware has hard coded. */
typedef struct bcmbt_layout {
    uint16_t version;
    bcmbt_comp_cfg comp[5];
    bcmbt_xfer_cfg xfer[7];
} bcmbt_layout;

const bcmbt_layout *bcmbt_layout_v1(void);

typedef struct bcmbt_xfer_ring {
    const bcmbt_xfer_cfg *cfg;
    uint8_t *ring;            /* n_entries * (0x10 + payload_size); NULL when virtual */
    uint64_t ring_dma;
    uint8_t *payloads;        /* n_entries * mapped_payload_size or NULL */
    uint64_t payloads_dma;
    uint8_t generation;
    uint8_t enabled;
    uint32_t msgids[BCMBT_MAX_RING_SIZE / 32];
} bcmbt_xfer_ring;

typedef struct bcmbt_comp_ring {
    const bcmbt_comp_cfg *cfg;
    uint8_t *ring;            /* n_entries * (0x10 + payload_size) */
    uint64_t ring_dma;
    uint8_t enabled;
} bcmbt_comp_ring;

typedef struct bcmbt_rings {
    const bcmbt_layout *layout;
    uint8_t *state;           /* BCMBT_RING_STATE_SIZE bytes shared with the device */
    uint64_t state_dma;
    bcmbt_comp_ring comp[5];
    bcmbt_xfer_ring xfer[7];
} bcmbt_rings;

/* Bytes of ring / payload memory a ring needs (0 = none). */
size_t bcmbt_xfer_ring_bytes(const bcmbt_xfer_cfg *cfg);
size_t bcmbt_xfer_payload_bytes(const bcmbt_xfer_cfg *cfg);
size_t bcmbt_comp_ring_bytes(const bcmbt_comp_cfg *cfg);

/* Validates one layout against the wire limits (sizes, alignment, flag combinations,
 * ids).  A layout that fails must never reach hardware. */
int bcmbt_layout_validate(const bcmbt_layout *l);

/* True when [addr, addr+len) is usable by the device. */
int bcmbt_dma_ok(uint64_t addr, uint64_t len);

/* Binds memory.  Every non-NULL region must pass bcmbt_dma_ok for its full size. */
int bcmbt_rings_init(bcmbt_rings *r, const bcmbt_layout *l, uint8_t *state, uint64_t state_dma);
int bcmbt_rings_bind_xfer(bcmbt_rings *r, unsigned idx, uint8_t *ring, uint64_t ring_dma,
                          uint8_t *payloads, uint64_t payloads_dma);
int bcmbt_rings_bind_comp(bcmbt_rings *r, unsigned idx, uint8_t *ring, uint64_t ring_dma);
bcmbt_xfer_ring *bcmbt_xfer_by_id(bcmbt_rings *r, unsigned ring_id);
bcmbt_comp_ring *bcmbt_comp_by_id(bcmbt_rings *r, unsigned ring_id);

/* Value for BCMBT_BAR0_DOORBELL. */
uint32_t bcmbt_doorbell_value(uint8_t doorbell, uint16_t val);

/* Writes the 0x68-byte IPC context. */
int bcmbt_context_build(const bcmbt_rings *r, uint64_t peripheral_info_dma, uint8_t ctx[BCMBT_CONTEXT_SIZE]);

typedef struct bcmbt_kick {
    int ring_doorbell;        /* 1: write doorbell_reg to BCMBT_BAR0_DOORBELL */
    uint32_t doorbell_reg;
    uint16_t raw_msgid;
} bcmbt_kick;

/* Queues one message on a host-to-device ring.  The caller writes
 * BCMBT_SLEEP_AWAKE to BCMBT_BAR0_SLEEP_CONTROL before the doorbell. */
int bcmbt_xfer_enqueue(bcmbt_rings *r, bcmbt_xfer_ring *ring, const uint8_t *data, size_t len,
                       bcmbt_kick *kick);

/* Control messages (0x34 bytes each, sent on BCMBT_XFER_CONTROL). */
void bcmbt_msg_create_comp(const bcmbt_comp_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE]);
void bcmbt_msg_destroy_comp(const bcmbt_comp_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE]);
/* Resets head/tail, bumps the generation and builds the message. */
void bcmbt_msg_create_xfer(bcmbt_rings *r, bcmbt_xfer_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE]);
void bcmbt_msg_destroy_xfer(const bcmbt_xfer_ring *ring, uint8_t msg[BCMBT_CONTROL_MSG_SIZE]);
/* After the create message was queued: prefill receive buffers, hand the device its
 * initial credit and mark the ring enabled.  kick->ring_doorbell tells whether a
 * doorbell write is due. */
void bcmbt_xfer_created(bcmbt_rings *r, bcmbt_xfer_ring *ring, bcmbt_kick *kick);

enum { BCMBT_EV_NONE = 0, BCMBT_EV_ACK, BCMBT_EV_DATA, BCMBT_EV_BAD };

typedef struct bcmbt_event {
    int kind;                 /* BCMBT_EV_* */
    uint8_t xfer_ring;        /* transfer ring the entry refers to */
    uint8_t msgid;            /* valid for ACK */
    const uint8_t *data;      /* valid for DATA until bcmbt_event_done */
    uint32_t len;
    int d2h;                  /* entry refers to a device-to-host transfer ring */
} bcmbt_event;

/* Decodes the entry at the tail of a completion ring WITHOUT consuming it.  Returns 1
 * with *ev filled, 0 when the ring is empty or disabled, BCMBT_E_PROTO when a shared
 * index is outside the ring (fatal: the device state is corrupt; Linux would spin).
 * An ACK releases its message id here.  ev->data stays valid until bcmbt_event_done.
 * HARDENED: an in-entry payload longer than the ring's footer is BCMBT_EV_BAD (Linux
 * copies it unchecked). */
int bcmbt_comp_next(bcmbt_rings *r, bcmbt_comp_ring *ring, bcmbt_event *ev);

/* Consumes the entry returned by bcmbt_comp_next: advances the completion tail and,
 * for an entry of a device-to-host ring, returns the receive slot to the device
 * (transfer ring head + doorbell in *kick).  Copy ev->data out before calling. */
void bcmbt_event_done(bcmbt_rings *r, bcmbt_comp_ring *ring, const bcmbt_event *ev, bcmbt_kick *kick);

/* Marks the two control rings usable (RTI reached state 2). */
void bcmbt_control_ready(bcmbt_rings *r);

/* One common buffer holds everything the device reads or writes at run time.  Every
 * region starts on BCMBT_MEM_ALIGN; a zero-sized region keeps offset 0 and is unused. */
#define BCMBT_MEM_ALIGN 64u
typedef struct bcmbt_mem_plan {
    size_t state, ctx, periph;
    size_t comp[5];
    size_t xfer_ring[7];
    size_t xfer_pay[7];
    size_t total;
} bcmbt_mem_plan;
int bcmbt_mem_plan_make(const bcmbt_layout *l, bcmbt_mem_plan *p);
/* Binds the rings of a plan to a buffer (va, dma).  BCMBT_E_DMA when any region falls
 * outside the device window; nothing is bound then. */
int bcmbt_mem_plan_bind(bcmbt_rings *r, const bcmbt_layout *l, const bcmbt_mem_plan *p,
                        uint8_t *va, uint64_t dma);

/* Number of message ids in flight on a ring (diagnostic receipt). */
unsigned bcmbt_xfer_in_flight(const bcmbt_xfer_ring *ring);

#endif
