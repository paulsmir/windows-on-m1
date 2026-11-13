/*
 * AppleAudio: the headphone ADMAC TX channel (machine table) as a two-period cyclic ring
 * over the ACX RT packets.  Register semantics: apple_audio_hw.h.
 */
#include "apple_audio_device.h"

#define AA_ADMAC_CH ((ULONG)Ctx->Machine->headphone.admac_tx_channel)
#define AA_ADMAC_IRQ_INDEX ((ULONG)Ctx->Machine->soc->admac_irq_index)

static volatile ULONG *AdReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_ADMAC].Virtual + Offset);
}

static NTSTATUS AdPushDescriptor(PAA_DEVICE_CONTEXT Ctx, ULONG Packet)
{
    uint32_t words[4];
    ULONG i;

    if (READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_RING(AA_ADMAC_CH))) & AA_ADMAC_RING_FULL)
        return STATUS_DEVICE_BUSY;
    if (!Ctx->Packets[Packet].Mapped ||
        AaAdmacDescriptor(Ctx->Packets[Packet].Iova, (uint32_t)Ctx->Packets[Packet].Bytes, words))
        return STATUS_INVALID_DEVICE_STATE;
    for (i = 0; i < 4; i++)
        WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_WRITE(AA_ADMAC_CH)), words[i]);
    return STATUS_SUCCESS;
}

NTSTATUS AaAdmacStart(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;
    ULONG sram = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_TX_SRAM_SIZE));
    NTSTATUS status;

    /* Block 0 of the TX SRAM: this driver is the only ADMAC (admac-sio) user. */
    if (AaAdmacPlanChannelSetup(AA_ADMAC_CH, 4, 2, 0, sram, &plan))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    Ctx->CompletedPackets = 0;
    status = AdPushDescriptor(Ctx, 0);
    if (!NT_SUCCESS(status))
        return status;
    if (AaAdmacPlanStart(AA_ADMAC_CH, AA_ADMAC_IRQ_INDEX, &plan))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    return AdPushDescriptor(Ctx, 1);
}

VOID AaAdmacStop(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;

    if (!Ctx->Mem[AA_MMIO_ADMAC].Virtual)
        return;
    if (!AaAdmacPlanStop(AA_ADMAC_CH, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_INTMASK(AA_ADMAC_CH, AA_ADMAC_IRQ_INDEX)), 0);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(AA_ADMAC_CH)), AA_ADMAC_CHAN_CTL_RST_RINGS);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(AA_ADMAC_CH)), 0);
}

BOOLEAN AaAdmacIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfInterruptGetDevice(Interrupt));
    PAA_DEVICE_CONTEXT Ctx = ctx;
    ULONG cause;

    UNREFERENCED_PARAMETER(MessageID);
    if (!ctx->Mem[AA_MMIO_ADMAC].Virtual || !ctx->Machine)
        return FALSE;
    cause = READ_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_CHAN_INTSTATUS(AA_ADMAC_CH, AA_ADMAC_IRQ_INDEX)));
    if (!(cause & (AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR)))
        return FALSE;
    WRITE_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_CHAN_INTSTATUS(AA_ADMAC_CH, AA_ADMAC_IRQ_INDEX)),
                         cause & (AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR));
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

VOID AaAdmacDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT Associated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfInterruptGetDevice(Interrupt));
    PAA_DEVICE_CONTEXT Ctx = ctx;
    LARGE_INTEGER qpc;

    UNREFERENCED_PARAMETER(Associated);
    WdfSpinLockAcquire(ctx->StreamLock);
    if (!ctx->StreamRunning) {
        WdfSpinLockRelease(ctx->StreamLock);
        return;
    }
    /* Drain one report (4 words) per completed period; re-queue that packet. */
    while (!(READ_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_REPORT_RING(AA_ADMAC_CH))) & AA_ADMAC_RING_EMPTY)) {
        ULONG i, packet = ctx->CompletedPackets % AA_RT_PACKETS;
        for (i = 0; i < 4; i++)
            (VOID)READ_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_REPORT_READ(AA_ADMAC_CH)));
        ctx->CompletedPackets++;
        qpc = KeQueryPerformanceCounter(NULL);
        ctx->LastCompletionQpc = (ULONGLONG)qpc.QuadPart;
        (VOID)AdPushDescriptor(ctx, packet);
        if (ctx->Stream)
            AcxRtStreamNotifyPacketComplete(ctx->Stream, ctx->CompletedPackets - 1, (ULONGLONG)qpc.QuadPart);
    }
    if (READ_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_DESC_RING(AA_ADMAC_CH))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_DESC_RING(AA_ADMAC_CH)), AA_ADMAC_RING_ERR);
    if (READ_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_REPORT_RING(AA_ADMAC_CH))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(AdReg(ctx, AA_ADMAC_REG_REPORT_RING(AA_ADMAC_CH)), AA_ADMAC_RING_ERR);
    WdfSpinLockRelease(ctx->StreamLock);
}
