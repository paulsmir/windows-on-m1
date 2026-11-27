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

/* EXP2981 timeout records: mailbox interrupts taken so far (0 in polled mode). */
static smc_u32 IrqCount(void *c)
{
    return (smc_u32)((PAPPLESMC_DEVICE)c)->IsrCalls;
}

static void StallUs(void *c, smc_u32 us)
{
    UNREFERENCED_PARAMETER(c);
    KeStallExecutionProcessor(us);
}

/* Interrupt mode: drain whatever the ISR has not yet taken, then pop, all under the interrupt
 * lock so the ISR and the client never read the RECV0/RECV1 pair concurrently. */
static int IrqRecv(void *c, smc_u64 *m0, smc_u64 *m1)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)c;
    int got;
    /* MS Learn WdfInterruptAcquireLock: not before EvtInterruptEnable, not after
     * EvtInterruptDisable. IrqLocked is TRUE only inside that window (caller holds Lock).
     * INVARIANT (contract test test_every_receive_path_is_d0_gated): every SMC receive outside
     * D0Entry and ReleaseHardware is gated on InD0, which in interrupt mode is TRUE only while
     * IrqLocked is TRUE, so the lock-free branch never races the ISR. */
    if (!ctx->IrqLocked || !ctx->Interrupt) {
        (void)smc_ring_drain_mbox(&ctx->Ring, ctx, MboxRead32, MboxRead64, SMC_RING_SIZE);
        return smc_ring_pop(&ctx->Ring, m0, m1);
    }
    WdfInterruptAcquireLock(ctx->Interrupt);
    (void)smc_ring_drain_mbox(&ctx->Ring, ctx, MboxRead32, MboxRead64, SMC_RING_SIZE);
    got = smc_ring_pop(&ctx->Ring, m0, m1);
    WdfInterruptReleaseLock(ctx->Interrupt);
    return got;
}

/* After a (re)PrepareHardware the interrupt may have appeared or gone (rebalance). */
_Use_decl_annotations_
void AppleSmcPlatformSetRecv(PAPPLESMC_DEVICE Ctx, struct smc_platform *P)
{
    P->recv = Ctx->Interrupt ? IrqRecv : NULL;
}

/* Level-triggered recv-not-empty: empty the I2A FIFO before returning (PWR4 B3). Runs at DIRQL
 * under the interrupt lock; touches only the mailbox page and the ring. */
_Use_decl_annotations_
BOOLEAN AppleSmcEvtInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(WdfInterruptGetDevice(Interrupt));
    smc_u32 n;
    UNREFERENCED_PARAMETER(MessageID);
    ctx->IsrCalls++;
    if (!ctx->Mbox)
        return FALSE;
    n = smc_ring_drain_mbox(&ctx->Ring, ctx, MboxRead32, MboxRead64, SMC_RING_SIZE);
    if (n == 0) {
        ctx->IsrSpurious++;
        return FALSE;
    }
    ctx->IsrMessages += n;
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

_Use_decl_annotations_
VOID AppleSmcEvtInterruptDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(AssociatedObject);
    /* SMC transactions take the passive wait lock: hand over to the work item. */
    WdfWorkItemEnqueue(ctx->EventWork);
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
    P->irq_count = IrqCount;
    P->recv = Ctx->Interrupt ? IrqRecv : NULL; /* interrupt mode: the ISR ring */
}
