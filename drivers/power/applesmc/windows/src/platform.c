/* SPDX-License-Identifier: MIT */
/* Platform callbacks for the common SMC client: mailbox MMIO, SRAM copy, time. */
#include "applesmc_device.h"

static smc_u32 MboxRead32(void *c, smc_u32 off)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)c;
    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Mbox + off));
}

static smc_u64 MboxRead64(void *c, smc_u32 off)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)c;
    smc_u64 v = READ_REGISTER_ULONG64((volatile ULONG64 *)(ctx->Mbox + off));
    KeMemoryBarrier(); /* m1n1 asc_recv dma_rmb after the RECV pair */
    return v;
}

static void MboxWrite64(void *c, smc_u32 off, smc_u64 v)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)c;
    KeMemoryBarrier(); /* m1n1 asc_send dma_wmb before SEND0 */
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(ctx->Mbox + off), v);
}

/* Bounded copy out of the SRAM window; anything outside it reads as zero. */
static void SramRead(void *c, smc_u64 pa, smc_u8 *buf, smc_u32 len)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)c;
    smc_u64 base = (smc_u64)ctx->SramPhysical.QuadPart;
    smc_u32 i;
    if (pa < base || pa - base > ctx->SramLength || len > ctx->SramLength - (pa - base)) {
        RtlZeroMemory(buf, len);
        return;
    }
    for (i = 0; i < len; i++)
        buf[i] = READ_REGISTER_UCHAR(ctx->Sram + (pa - base) + i);
}

static smc_u64 NowUs(void *c)
{
    ULONG64 qpc;
    UNREFERENCED_PARAMETER(c);
    return (smc_u64)KeQueryInterruptTimePrecise(&qpc) / 10u;
}

static void StallUs(void *c, smc_u32 us)
{
    UNREFERENCED_PARAMETER(c);
    KeStallExecutionProcessor(us);
}

_Use_decl_annotations_
void AppleSmcPlatformInit(PAPPLESMC_DEVICE Ctx, struct smc_platform *P)
{
    P->ctx = Ctx;
    P->read32 = MboxRead32;
    P->read64 = MboxRead64;
    P->write64 = MboxWrite64;
    P->shmem_read = SramRead;
    P->now_us = NowUs;
    P->stall_us = StallUs;
}
