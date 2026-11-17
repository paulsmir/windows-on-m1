/* SPDX-License-Identifier: MIT */
#include "smc_ring.h"
#include "smc_client.h"

void smc_ring_init(struct smc_ring *r)
{
    r->head = 0;
    r->count = 0;
    r->dropped = 0;
    r->pushed = 0;
}

void smc_ring_push(struct smc_ring *r, smc_u64 m0, smc_u64 m1)
{
    smc_u32 tail;
    if (r->count == SMC_RING_SIZE) {
        r->head = (r->head + 1u) & (SMC_RING_SIZE - 1u);
        r->count--;
        r->dropped++;
    }
    tail = (r->head + r->count) & (SMC_RING_SIZE - 1u);
    r->slot[tail].m0 = m0;
    r->slot[tail].m1 = m1;
    r->count++;
    r->pushed++;
}

int smc_ring_pop(struct smc_ring *r, smc_u64 *m0, smc_u64 *m1)
{
    if (r->count == 0)
        return 0;
    *m0 = r->slot[r->head].m0;
    *m1 = r->slot[r->head].m1;
    r->head = (r->head + 1u) & (SMC_RING_SIZE - 1u);
    r->count--;
    return 1;
}

smc_u32 smc_ring_drain_mbox(struct smc_ring *r, void *ctx,
                            smc_u32 (*read32)(void *ctx, smc_u32 off),
                            smc_u64 (*read64)(void *ctx, smc_u32 off), smc_u32 budget)
{
    smc_u32 n = 0;
    while (n < budget && !(read32(ctx, SMC_MBOX_I2A_CONTROL) & SMC_MBOX_EMPTY)) {
        smc_u64 m0 = read64(ctx, SMC_MBOX_I2A_RECV0);
        smc_u64 m1 = read64(ctx, SMC_MBOX_I2A_RECV1) & 0xffffffffull;
        smc_ring_push(r, m0, m1);
        n++;
    }
    return n;
}
