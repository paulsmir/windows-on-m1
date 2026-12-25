/*
 * AppleAudio: one ADMAC channel per RT direction (machine table: headphone TX
 * channel for render, RX channel for capture, the speaker TX channel in the
 * speaker build), each a two-period cyclic ring over that stream's ACX RT
 * packets.  Register semantics: apple_audio_hw.h.  Even channels are TX, odd
 * channels RX; each direction has its own SRAM (TX_SRAM_SIZE / RX_SRAM_SIZE)
 * of 2 KiB blocks, one per channel (AaRtAdmacCarveoutBlock: headphone TX and
 * capture block 0, speaker TX block 1; this driver is the only admac-sio user).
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
#ifdef AA_SPEAKER_PROTECTION
    if (S->Dir == AA_RT_SPEAKER && Packet < 2u) { /* receipts only: the descriptor pushed (SpkLinkRcpt) */
        AaSpeakerRcptWord(Ctx, AA_SLR_DESC0_IOVA + 2u * Packet, words[0]);
        AaSpeakerRcptWord(Ctx, AA_SLR_DESC0_LEN + 2u * Packet, words[2]);
        AaSpeakerRcptDesc(Ctx, Packet, words); /* SpkDmaRcpt: all four words */
    }
#endif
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

    if (!S->HasChannel || rx != (S->Dir == AA_RT_CAPTURE))
        return STATUS_DEVICE_CONFIGURATION_ERROR; /* machine table channel parity */
    sram = READ_REGISTER_ULONG(AdReg(Ctx, rx ? AA_ADMAC_REG_RX_SRAM_SIZE : AA_ADMAC_REG_TX_SRAM_SIZE));
    if (AaAdmacPlanChannelSetup(ch, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, AaRtAdmacCarveoutBlock(S->Dir), sram,
                                &plan))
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

    if (!Ctx->Mem[AA_MMIO_ADMAC].Virtual || !Ctx->Machine || !S->HasChannel)
        return;
    if (!AaAdmacPlanStop(ch, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_INTMASK(ch, AA_ADMAC_IRQ_INDEX(Ctx))), 0);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), AA_ADMAC_CHAN_CTL_RST_RINGS);
    WRITE_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), 0);
}

static BOOLEAN AdAck(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S)
{
    ULONG reg, cause;

    if (!S->HasChannel)
        return FALSE; /* a direction without its own channel never reads another's status */
    reg = AA_ADMAC_REG_CHAN_INTSTATUS(S->AdmacChannel, AA_ADMAC_IRQ_INDEX(Ctx));
    cause = READ_REGISTER_ULONG(AdReg(Ctx, reg)) & (AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR);
    if (!cause)
        return FALSE;
    WRITE_REGISTER_ULONG(AdReg(Ctx, reg), cause);
    if (cause & AA_ADMAC_STATUS_DESC_DONE) /* completion time as close to the hardware as possible (0.1.12.10) */
        InterlockedExchange64(&S->IsrQpc, KeQueryPerformanceCounter(NULL).QuadPart);
    if (cause & AA_ADMAC_STATUS_ERR)
        InterlockedOr(&S->ErrPending, (LONG)AA_ADMAC_STATUS_ERR); /* handled in the DPC */
    return TRUE;
}

static ULONG AdUs(PAA_DEVICE_CONTEXT Ctx, ULONGLONG Ticks)
{
    ULONGLONG us;

    if (!Ctx->QpcHz)
        return 0;
    us = Ticks * 1000000ull / Ctx->QpcHz;
    return us > 0xffffffffull ? 0xffffffffu : (ULONG)us;
}

VOID AaPosReset(_Inout_ AA_STREAM_STATE *S)
{
    AaRtPosReset(&S->PosState);
    RtlZeroMemory(&S->Pos, sizeof(S->Pos));
    S->Pos.Version = 2;
    S->Pos.MinIntervalUs = 0xffffffffu;
    S->RunQpc = 0;
    S->LastPosQpc = 0;
    S->LastQueryQpc = 0;
    S->LastFrames = 0;
    S->PrevIsrQpc = 0;
    InterlockedExchange64(&S->IsrQpc, 0);
    RtlZeroMemory(S->StaleValid, sizeof(S->StaleValid));
}

VOID AaPosOnRun(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!S->RunQpc)
        S->RunQpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    AaRtPosRestart(&S->PosState); /* the DMA restarts at the chunk boundary CompletedPackets */
}

static UCHAR AdRingByte(ULONG Ring)
{
    return (UCHAR)((Ring & 0x33u) | ((Ring >> 6) & 0x0cu) | ((Ring >> 4) & 0x40u));
}

/*
 * EvtAcxStreamGetPresentationPosition (StreamLock held, DISPATCH_LEVEL).  Residue position as Linux
 * admac_cyclic_read_residue (AaRtPositionBytes: race rule, range, monotonic clamp, counted fallback to the
 * chunk-step position of 0.1.12.7).  QPC: the read time for a residue position, the ISR time of the completion
 * for a chunk-step position, the previous one for a held position.
 */
VOID AaAdmacPosition(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_STREAM_STATE *S, _Out_ PULONGLONG Frames,
                     _Out_ PULONGLONG Qpc)
{
    struct aa_rt_pos_regs r = {0};
    BOOLEAN hw = S->Running && Ctx->Mem[AA_MMIO_ADMAC].Virtual && S->ChunkBytes;
    AA_POS_RECEIPT *p = &S->Pos;
    AA_POS_SAMPLE *e;
    ULONGLONG now, bytes, frames, base = S->CompletedPackets * S->ChunkBytes;
    uint32_t path = AA_RT_POS_CHUNK;

    if (hw) {
        ULONG ch = S->AdmacChannel;
        r.ring1 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch)));
        r.res1 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_RESIDUE(ch)));
        r.ring2 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch)));
        r.res2 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_RESIDUE(ch)));
    }
    now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    bytes = AaRtPositionBytes(&S->PosState, S->CompletedPackets, S->ChunkBytes, AA_RT_RING_PACKETS, hw ? &r : NULL,
                              &path);
    frames = bytes / AA_FRAME_BYTES;
    if (path == AA_RT_POS_RESIDUE)
        S->LastPosQpc = now;
    else if (bytes == base && S->LastCompletionQpc)
        S->LastPosQpc = S->LastCompletionQpc;
    if (!S->LastPosQpc)
        S->LastPosQpc = now;
    *Frames = frames;
    *Qpc = S->LastPosQpc;

    p->Queries++;
    if (path < RTL_NUMBER_OF(p->PathCount))
        p->PathCount[path]++;
    p->Rejects = S->PosState.rejects;
    p->Back = S->PosState.back;
    p->Disabled = S->PosState.disabled;
    if (path == AA_RT_POS_CHUNK) {
        p->ChunkLastUs = (S->RunQpc && now >= S->RunQpc) ? AdUs(Ctx, now - S->RunQpc) : 0;
        if (hw)
            p->ChunkWhileRunning++;
    }
    if (hw && S->LastQueryQpc) {
        ULONG gap = AdUs(Ctx, now - S->LastQueryQpc);
        if (frames == S->LastFrames) {
            ULONG t = S->RunQpc ? AdUs(Ctx, now - S->RunQpc) : 0;
            if (!p->ZeroAdvance)
                p->FirstZeroAdvanceUs = t;
            p->LastZeroAdvanceUs = t;
            p->ZeroAdvance++;
        }
        else if (frames > S->LastFrames && frames - S->LastFrames > p->MaxStepFrames)
            p->MaxStepFrames = (ULONG)min(frames - S->LastFrames, 0xffffffffull);
        if (gap > p->MaxGapUs)
            p->MaxGapUs = gap;
    }
    S->LastQueryQpc = hw ? now : 0;
    S->LastFrames = frames;
    e = &p->Ring[p->RingNext % AA_POS_RING_N];
    p->RingNext++;
    e->TUs = (S->RunQpc && now >= S->RunQpc) ? AdUs(Ctx, now - S->RunQpc) : 0;
    e->Frames = (ULONG)frames;
    e->Residue = r.res2;
    e->Completed = (USHORT)S->CompletedPackets;
    e->Ring = AdRingByte(r.ring2);
    e->Path = (UCHAR)path;
}

/*
 * Render: has the chunk just fetched the same data as one lap earlier (the engine did not write it in time)?
 * 16 probe frames compared with the copy kept at the previous completion of the same ring slot.  Reads only.
 * Not meaningful for content periodic with the lap (e.g. a 1 kHz tone in a 960-frame exclusive ring).
 */
static VOID AdStaleProbe(AA_STREAM_STATE *S, ULONG Slot)
{
    uint32_t buf = 0, off = 0;
    ULONG j, step, bitmap = 0, stale = 0, zero = 0;
    BOOLEAN constant = TRUE;
    PUCHAR va;

    if (S->Dir == AA_RT_CAPTURE || Slot >= AA_RT_RING_PACKETS || !S->ChunkBytes)
        return; /* render directions (headphone and speaker) only */
    AaRtDescriptor(S->AcxPackets, Slot, S->PacketBytes, S->ChunkBytes, &buf, &off);
    if (buf >= AA_RT_PACKETS || !S->Packets[buf].Va || (SIZE_T)off + S->ChunkBytes > S->Packets[buf].Bytes)
        return;
    step = (S->ChunkBytes / AA_STALE_PROBES) & ~(AA_FRAME_BYTES - 1u);
    if (step < AA_FRAME_BYTES)
        return;
    va = (PUCHAR)S->Packets[buf].Va + off;
    for (j = 0; j < AA_STALE_PROBES; j++) {
        volatile ULONG *w = (volatile ULONG *)(va + (SIZE_T)j * step);
        ULONG a = w[0], b = w[1];
        if (j && (a != S->StaleSaved[Slot][0][0] || b != S->StaleSaved[Slot][0][1]))
            constant = FALSE; /* probe 0 was already replaced by this lap's value */
        if (S->StaleValid[Slot] && a == S->StaleSaved[Slot][j][0] && b == S->StaleSaved[Slot][j][1]) {
            if (a | b) {
                stale++;
                bitmap |= 1u << j;
            } else {
                zero++;
            }
        }
        S->StaleSaved[Slot][j][0] = a;
        S->StaleSaved[Slot][j][1] = b;
    }
    S->StaleValid[Slot] = TRUE;
    S->Pos.ZeroEqualProbes += zero;
    /* A whole chunk equal to the previous lap with varying content: the engine did not write it (an audible repeat). */
    if (stale == AA_STALE_PROBES && !constant) {
        S->Pos.StaleFullChunks++;
        S->Pos.StaleFullLastCompletion = S->Pos.Completions;
    }
    if (stale) {
        S->Pos.StaleChunks++;
        S->Pos.StaleProbes += stale;
        S->Pos.StaleLastBitmap = bitmap;
        S->Pos.StaleLastCompletion = S->Pos.Completions;
    }
}

/* One drained completion: timing receipt (ISR QPC), per-second counts. */
static ULONGLONG AdCompletionTiming(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S, ULONG InDpc, ULONGLONG DpcQpc)
{
    AA_POS_RECEIPT *p = &S->Pos;
    ULONGLONG isr = (ULONGLONG)InterlockedCompareExchange64(&S->IsrQpc, 0, 0);
    ULONGLONG stamp = (isr && isr <= DpcQpc) ? isr : DpcQpc;

    p->Completions++;
    if (InDpc) {
        p->MultiPerDpc++;
    } else {
        ULONG lat = AdUs(Ctx, DpcQpc - stamp);
        if (lat > p->MaxIsrToDpcUs)
            p->MaxIsrToDpcUs = lat;
    }
    if (S->PrevIsrQpc && stamp > S->PrevIsrQpc) {
        ULONG iv = AdUs(Ctx, stamp - S->PrevIsrQpc);
        if (iv < p->MinIntervalUs)
            p->MinIntervalUs = iv;
        if (iv > p->MaxIntervalUs)
            p->MaxIntervalUs = iv;
    }
    S->PrevIsrQpc = stamp;
    if (S->RunQpc && stamp >= S->RunQpc && Ctx->QpcHz) {
        ULONGLONG sec = (stamp - S->RunQpc) / Ctx->QpcHz, k;
        if (sec > p->CurSec) {
            for (k = (ULONGLONG)p->CurSec + 1u; k <= sec && k <= (ULONGLONG)p->CurSec + AA_POS_SECONDS_N; k++)
                p->PerSec[k % AA_POS_SECONDS_N] = 0;
            p->CurSec = (ULONG)min(sec, 0xffffffffull);
        }
        if (sec == p->CurSec && p->PerSec[sec % AA_POS_SECONDS_N] < 0xffffu)
            p->PerSec[sec % AA_POS_SECONDS_N]++;
    }
    return stamp;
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
#ifdef AA_SPEAKER_PROTECTION
    mine |= AaSenseIsrAck(ctx); /* sense stage 1: the sense RX channel on the same line */
#endif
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
#ifdef AA_SPEAKER_PROTECTION
    if (S->Dir == AA_RT_SPEAKER) {
        AaSpeakerDpcStop(Ctx); /* the speaker FE's TX SERDES (MMIO only), DMA_FAULT for the speaker model */
        AaAdmacStop(Ctx, S);
        return TRUE;
    }
#endif
    if (S->Dir < AA_RT_HP_DIRS && !AaMachineHeadphoneLink(Ctx->Machine, Ctx->SampleRate, &link) &&
        !(S->Dir == AA_RT_CAPTURE ? AaMcaPlanRxStop(&link, &plan) : AaMcaPlanTxStop(&link, &plan)))
        (VOID)AaRunPlan(Ctx, &plan); /* MCA MMIO only, no delays */
    AaAdmacStop(Ctx, S);
    return TRUE;
}

/* Drain one report (4 words) per completed period; re-queue that packet. */
static VOID AdDrain(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_STATE *S)
{
    ULONG ch = S->AdmacChannel;
    ULONG n = 0;
    ULONGLONG dpc;

    if (!S->Running)
        return;
    dpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    while (!(READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch))) & AA_ADMAC_RING_EMPTY)) {
        ULONG i, packet = AaRtPacketIndex(S->CompletedPackets);
        ULONGLONG stamp;
        for (i = 0; i < 4; i++)
            (VOID)READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_READ(ch)));
        AdStaleProbe(S, packet); /* render: before the slot is re-queued */
#ifdef AA_SPEAKER_PROTECTION
        if (S->Dir == AA_RT_SPEAKER)
            AaSpeakerPcmChunk(Ctx, S, packet); /* receipts only: the words just fetched (SpkPcmRcpt) */
#endif
        S->CompletedPackets++;
        stamp = AdCompletionTiming(Ctx, S, n++, dpc);
        S->LastCompletionQpc = stamp; /* ISR time (0.1.12.10; was the DPC time) */
        (VOID)AdPushDescriptor(Ctx, S, packet);
        /* Packet events only for event-driven streams (two ACX packets = the two ring descriptors); a
         * timer-driven stream (one packet, EXP2739) is driven by GetPresentationPosition, no events. */
        if (S->Stream && S->AcxPackets == AA_RT_PACKETS)
            AcxRtStreamNotifyPacketComplete(S->Stream, S->CompletedPackets - 1, stamp);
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
#ifdef AA_SPEAKER_PROTECTION
    AaSenseDpc(ctx); /* sense stage 1: an error stops only the capture; no model event */
#endif
    WdfSpinLockRelease(ctx->StreamLock);
    if (fault)
        WdfWorkItemEnqueue(ctx->FaultWork);
}
