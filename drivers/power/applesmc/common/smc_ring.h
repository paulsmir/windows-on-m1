/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_RING_H
#define APPLE_SMC_RING_H
/*
 * Receive ring between the mailbox interrupt (producer, at DIRQL under the interrupt lock)
 * and the SMC client (consumer, under the same lock). The ISR must empty the I2A FIFO
 * before it returns, because the recv-not-empty line is level-triggered (PWR4 B3); the ring
 * therefore never refuses a message: when full it drops the oldest and counts it, which at
 * worst turns into one command time-out the client already handles.
 * Pure data structure, no locking (the caller provides it), host-tested.
 */
#include "smc_proto.h"

#define SMC_RING_SIZE 64u /* power of two */

struct smc_ring_msg {
    smc_u64 m0;
    smc_u64 m1;
};

struct smc_ring {
    struct smc_ring_msg slot[SMC_RING_SIZE];
    smc_u32 head;    /* next to pop */
    smc_u32 count;
    smc_u32 dropped; /* oldest entries overwritten while full */
    smc_u32 pushed;
};

void smc_ring_init(struct smc_ring *r);
void smc_ring_push(struct smc_ring *r, smc_u64 m0, smc_u64 m1);
int smc_ring_pop(struct smc_ring *r, smc_u64 *m0, smc_u64 *m1);

/*
 * Moves every message waiting in the I2A FIFO into the ring (the ISR body). `read32` and
 * `read64` are the platform MMIO accessors. Stops after `budget` messages so a stuck EMPTY
 * bit cannot hold the CPU. Returns the number moved.
 */
smc_u32 smc_ring_drain_mbox(struct smc_ring *r, void *ctx,
                            smc_u32 (*read32)(void *ctx, smc_u32 off),
                            smc_u64 (*read64)(void *ctx, smc_u32 off), smc_u32 budget);

#endif
