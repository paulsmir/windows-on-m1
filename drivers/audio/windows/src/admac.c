/*
 * AppleAudio: one ADMAC channel per direction of the headphone link (machine
 * table: TX channel for render, RX channel for capture), each a two-period
 * cyclic ring over that stream's ACX RT packets.  Register semantics:
 * apple_audio_hw.h.  Even channels are TX, odd channels RX; each direction has
 * its own SRAM (TX_SRAM_SIZE / RX_SRAM_SIZE) and this driver uses block 0 of
 * each (it is the only admac-sio user).
 */
#include "apple_audio_device.h"

#define AA_ADMAC_IRQ_INDEX(Ctx) ((ULONG)(Ctx)->Machine->soc->admac_irq_index)

static volatile ULONG *AdReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_ADMAC].Virtual + Offset);
}

static NTSTATUS AdPushDescriptor(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S, ULONG Packet)
{
    uint32_t words[4];
    uint32_t buf = 0, off = 0;
    ULONG i;

    if (READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_RING(S->AdmacChannel))) & AA_ADMAC_RING_FULL)
        return STATUS_DEVICE_BUSY;

    /* Ring descriptor `Packet` -> driver buffer + offset, length = the DMA chunk (AaRtChunkBytes): the ACX packet
     * for event-driven streams, half of the single packet (or all of it) for timer-driven ones (EXP2739). */
    AaRtDescriptor(S->AcxPackets, Packet, S->PacketBytes, S->ChunkBytes, &buf, &off);
    if (buf >= AA_RT_PACKETS || !S->ChunkBytes || !S->Packets[buf].Mapped ||
        (SIZE_T)off + S->ChunkBytes > S->Packets[buf].Bytes ||
        AaAdmacDescriptor(S->Packets[buf].Iova + off, S->ChunkBytes, words))
        return STATUS_INVALID_DEVICE_STATE;
    for (i = 0; i < 4; i++)
        WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_WRITE(S->AdmacChannel)), words[i]);
    return STATUS_SUCCESS;
}

/* Called with StreamLock held (DISPATCH_LEVEL): MMIO plans only, no delays. */
NTSTATUS AaAdmacStart(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S)
{
    struct aa_plan plan;
    ULONG ch = S->AdmacChannel;
    BOOLEAN rx = (ch & 1u) != 0;
    ULONG sram;
    NTSTATUS status;

    if (rx != (S->Dir == AA_RT_CAPTURE))
        return STATUS_DEVICE_CONFIGURATION_ERROR; /* machine table channel parity */
    sram = READ_REGISTER_ULONG(AdReg(Ctx, rx ? AA_ADMAC_REG_RX_SRAM_SIZE : AA_ADMAC_REG_TX_SRAM_SIZE));
    if (AaAdmacPlanChannelSetup(ch, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 0, sram, &plan))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    /* Continue the ACX packet sequence (reset only in Prepare): after a pause
     * the next packet is CompletedPackets, in ring slot CompletedPackets % 2. */
    status = AdPushDescriptor(Ctx, S, AaRtPacketIndex(S->CompletedPackets));
    if (!NT_SUCCESS(status))
        return status;
    if (AaAdmacPlanStart(ch, AA_ADMAC_IRQ_INDEX(Ctx), &plan))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    return AdPushDescriptor(Ctx, S, AaRtPacketIndex(S->CompletedPackets + 1u));
}

VOID AaAdmacStop(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S)
{
    struct aa_plan plan;
    ULONG ch = S->AdmacChannel;

    if (!Ctx->Mem[AA_MMIO_ADMAC].Virtual || !Ctx->Machine)
        return;
    if (!AaAdmacPlanStop(ch, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_INTMASK(ch, AA_ADMAC_IRQ_INDEX(Ctx))), 0);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), AA_ADMAC_CHAN_CTL_RST_RINGS);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), 0);
}

static BOOLEAN AdAck(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S)
{
    ULONG reg = AA_ADMAC_REG_CHAN_INTSTATUS(S->AdmacChannel, AA_ADMAC_IRQ_INDEX(Ctx));
    ULONG cause = READ_REGISTER_ULONG(AdReg(Ctx, reg)) & (AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR);

    if (!cause)
        return FALSE;
    WRITE_REGISTER_ULONG(AdReg(Ctx, reg), cause);
    if (cause & AA_ADMAC_STATUS_ERR)
        InterlockedOr(&S->ErrPending, (LONG)AA_ADMAC_STATUS_ERR); /* handled in the DPC */
    return TRUE;
}

BOOLEAN AaAdmacIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfInterruptGetDevice(Interrupt));
    BOOLEAN mine = FALSE;
    ULONG d;

    UNREFERENCED_PARAMETER(MessageID);
    if (!ctx->Mem[AA_MMIO_ADMAC].Virtual || !ctx->Machine)
        return FALSE;
    for (d = 0; d < AA_RT_DIRS; d++)
        mine |= AdAck(ctx, &ctx->Strm[d]);
    if (mine)
        WdfInterruptQueueDpcForIsr(Interrupt);
    return mine;
}

/*
 * ADMAC channel error (review audio-0160 #6), StreamLock held, DISPATCH_LEVEL:
 * stop the data now (SERDES off + channel stopped: the codec sees no samples),
 * mark the stream Faulted, count it; the passive work item mutes the mixer and
 * writes the receipt.  Positions stop; ACX Pause/Release proceed normally and
 * the next Run clears the fault.
 */
static BOOLEAN AdFault(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S)
{
    struct aa_link_config link;
    struct aa_plan plan;

    if (!InterlockedExchange(&S->ErrPending, 0) || !S->Running)
        return FALSE;
    S->Running = FALSE;
    S->Faulted = TRUE;
    S->AdmacErrors++;
    if (!AaMachineHeadphoneLink(Ctx->Machine, Ctx->SampleRate, &link) &&
        !(S->Dir == AA_RT_CAPTURE ? AaMcaPlanRxStop(&link, &plan) : AaMcaPlanTxStop(&link, &plan)))
        (VOID)AaRunPlan(Ctx, &plan); /* MCA MMIO only, no delays */
    AaAdmacStop(Ctx, S);
    return TRUE;
}

/* Drain one report (4 words) per completed period; re-queue that packet. */
static VOID AdDrain(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S)
{
    ULONG ch = S->AdmacChannel;
    LARGE_INTEGER qpc;

    if (!S->Running)
        return;
    while (!(READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch))) & AA_ADMAC_RING_EMPTY)) {
        ULONG i, packet = AaRtPacketIndex(S->CompletedPackets);
        for (i = 0; i < 4; i++)
            (VOID)READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_READ(ch)));
        S->CompletedPackets++;
        qpc = KeQueryPerformanceCounter(NULL);
        S->LastCompletionQpc = (ULONGLONG)qpc.QuadPart;
        (VOID)AdPushDescriptor(Ctx, S, packet);
        /* Packet events only for event-driven streams (two ACX packets = the two ring descriptors); a
         * timer-driven stream (one packet, EXP2739) is driven by GetPresentationPosition, no events. */
        if (S->Stream && S->AcxPackets == AA_RT_PACKETS)
            AcxRtStreamNotifyPacketComplete(S->Stream, S->CompletedPackets - 1, (ULONGLONG)qpc.QuadPart);
    }
    if (READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_RING(ch))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_DESC_RING(ch)), AA_ADMAC_RING_ERR);
    if (READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch)), AA_ADMAC_RING_ERR);
}

VOID AaAdmacDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT Associated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfInterruptGetDevice(Interrupt));
    ULONG d;

    BOOLEAN fault = FALSE;

    UNREFERENCED_PARAMETER(Associated);
    WdfSpinLockAcquire(ctx->StreamLock);
    for (d = 0; d < AA_RT_DIRS; d++) {
        fault |= AdFault(ctx, &ctx->Strm[d]);
        AdDrain(ctx, &ctx->Strm[d]);
    }
    WdfSpinLockRelease(ctx->StreamLock);
    if (fault)
        WdfWorkItemEnqueue(ctx->FaultWork);
}
