#include "apple_audio_device.h"

#ifdef AA_SPEAKER_PROTECTION

/*
 * AppleAudio sense stage 1: the speaker amps' V/I sense capture as a DIAGNOSTIC (SENSE_CAPTURE_STAGE0.md, section 0
 * corrected).  The protection model never consumes it (except in an AA_SPK_SENSE_EVIDENCE build, where the DPC also
 * hands each block to the model through apple_audio_spk_feed.h and doubt mutes the amps):
 * the speaker model's SENSE_START / SENSE_STOP start and stop
 * the capture, ceiling-only mode stays as it is, and a sense failure is the model's ordinary sense_failed (no retry
 * until the next Prepare) - it never blocks the speakers.  Everything recorded goes to SpkSenseRcpt; the
 * speaker-path receipts (SpkLinkRcpt, SpkAmpRcpt, SpkPcmRcpt) stay byte-comparable with EXP2774.
 *
 * Route (Linux mca.c consumer FE, USE_RXB_FOR_CAPTURE): the sense FE cluster (machine table) takes BCLK/FSYNC from the
 * speaker link's first port (SYNCGEN_MCLK_SEL = port + 7), its RXB SERDES records 16 x 16-bit slots from ports 0/1
 * (RX_SERDES_PORT = 0x3) and keeps slots 0..3 = L I, L V, R I, R V; DMA adapter B; ADMAC channel 4 x cluster + 3
 * (machine table) in RX SRAM block 1; two chunk buffers of 2400 frames in the DART slots after the speaker's (IOVA
 * 0x280000 / 0x2c0000).  No port register, no NCO, no other cluster is written (apple_audio_sense_test.c).
 *
 * Power proof before the first cluster-2 write: SENSE_START reads the SDZ guard page's FACTS (0xcc) and refuses
 * unless the page answers (ID 'SDZG') and FACTS bit 1 (platform ok) is set.  Bit 1 is m1n1's A1 plan executed with
 * failed_mask 0: pmgr_adt_power_enable(/arm-io/mca-switch) polled PS_ACTUAL to ACTIVE for every mca-switch clock
 * gate, MCA2 (ps_mca2, PMGR device 65) included (m1n1 src/pmgr.c pmgr_set_mode, src/hv_apple_audio.c power
 * actions; EXP2774: A0 read MCA2 off, A1 failed_mask 0x0).  Nothing powers it down afterwards: the guest has no
 * PMGR resource and m1n1 powers off only sgx / gfx-asc / dapf.  It is m1n1's read at launch, not a fresh read at
 * the write (a fresh PS read would need the PMGR page in _CRS or a guard fact re-read: an architect decision).  The
 * FACTS word is recorded in SpkSenseRcpt.facts with the read-backs taken right after the gate (point BEFORE).
 *
 * Ownership (the speaker stream's rules, speaker_stream.c):
 *   - the device model (LinkLock) owns the chunk buffers and their DART slots, with the speaker direction's packets:
 *     PK_ALLOC/PK_FREE allocate/free them, MAP/UNMAP map/unmap them (a failure leaves sense unavailable, never the
 *     speaker direction); UNMAP stops a running capture first (MMIO only, under StreamLock);
 *   - the speaker model (SpkLock) owns the sense link: SENSE_START / SENSE_STOP;
 *   - StreamLock: SenseMapped, SenseRunning, the descriptors, the DPC's drain and SpkSenseRcpt.
 * The SENSE_START check of SenseMapped and the channel start are one StreamLock section, so an UNMAP either finds
 * the capture running (and stops it) or SENSE_START finds the buffers gone.
 */

C_ASSERT(AA_SENSE_CHUNK_BYTES % 4u == 0u);
C_ASSERT(AA_SNR_REGS <= 32u); /* read_ok bit per id */
C_ASSERT(sizeof(((AA_DEVICE_CONTEXT *)0)->SenseRcpt) == AA_SNR_BYTES); /* d0-receipt-decode.ps1 SpkSenseRcpt */
C_ASSERT(sizeof(((AA_DEVICE_CONTEXT *)0)->SenseRing) == AA_RING_BYTES); /* d0-receipt-decode.ps1 SpkRingRcpt */

static volatile ULONG *SnAd(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_ADMAC].Virtual + Offset);
}

static ULONG SnIrq(PAA_DEVICE_CONTEXT Ctx)
{
    return (ULONG)Ctx->Machine->soc->admac_irq_index;
}

static ULONG SnUs(PAA_DEVICE_CONTEXT Ctx, ULONGLONG Ticks)
{
    ULONGLONG us;

    if (!Ctx->QpcHz)
        return 0;
    us = Ticks * 1000000ull / Ctx->QpcHz;
    return us > 0xffffffffull ? 0xffffffffu : (ULONG)us;
}

/* PrepareHardware (AaSpeakerStreamPrepare): the sense channel from the machine table; the receipt starts over. */
VOID AaSensePrepare(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    uint32_t ch = 0;

    Ctx->SenseHasChannel = AaMachineSenseAdmacChannel(Ctx->Machine, &ch) == 0 ? TRUE : FALSE;
    Ctx->SenseChannel = Ctx->SenseHasChannel ? ch : 0u;
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseRunning = FALSE;
    Ctx->SenseLinkValid = FALSE;
    AaSnrReset(&Ctx->SenseRcpt);
    if (Ctx->Machine->protection && Ctx->Machine->protection->speaker_count >= 2u) {
        const struct sp_model_params *p = Ctx->Machine->protection;
        AaSnrSetVoltageChannels(&Ctx->SenseRcpt, p->spk[0].vs_chan, p->spk[1].vs_chan);
    }
    Ctx->SensePrevActive = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
    InterlockedExchange(&Ctx->SenseAmpActive, 0);
}

/* v2 (after EXP2780): the amp state for the chunk tags, from the speaker drain (SpkLock).  Each change of state, and
 * each volume write, bumps the epoch, so the DPC tags no chunk that straddles one. */
static VOID SenseAmpSet(PAA_DEVICE_CONTEXT Ctx, LONG Active, BOOLEAN Bump)
{
    if (InterlockedExchange(&Ctx->SenseAmpActive, Active) != Active || Bump)
        InterlockedIncrement(&Ctx->SenseAmpEpoch);
}

VOID AaSenseAmpBefore(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ struct aa_spk_act A)
{
    switch (A.kind) {
    case AA_SA_AMP_SHUTDOWN:
    case AA_SA_SDZ_LOW:
    case AA_SA_FSM_STOP:
    case AA_SA_FSM_UNPREPARE:
    case AA_SA_SENSE_STOP:
        SenseAmpSet(Ctx, 0, FALSE); /* the amps leave ACTIVE (or may): before the action */
        break;
    case AA_SA_AMP_DVC:
        SenseAmpSet(Ctx, Ctx->SenseAmpActive, TRUE); /* the level changes inside the chunk */
        break;
    default:
        break;
    }
}

VOID AaSenseAmpAfter(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ struct aa_spk_act A)
{
    UNREFERENCED_PARAMETER(A);
    SenseAmpSet(Ctx, (Ctx->Spk.model.amp == AA_AMP_ACTIVE && Ctx->Spk.model.sdz) ? 1 : 0, FALSE);
}

/* ------------------------------------------------- device model hooks (LinkLock) -- */

VOID AaSenseAllocate(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG i;

    if (!Ctx->SenseHasChannel)
        return;
    for (i = 0; i < AA_RT_RING_PACKETS; i++)
        if (!Ctx->SenseBuf[i].Raw && !NT_SUCCESS(AaDmaAllocate(Ctx, AA_SENSE_CHUNK_BYTES, &Ctx->SenseBuf[i])))
            break; /* sense unavailable; the speaker direction is unaffected */
}

/* Stop a running capture (StreamLock held, MMIO only, no delay): RXB off, then the channel. */
static VOID SenseStopLocked(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;
    ULONG ch = Ctx->SenseChannel;

    if (!Ctx->SenseRunning)
        return;
    Ctx->SenseRunning = FALSE;
    if (Ctx->SenseLinkValid && !AaMcaPlanRxStop(&Ctx->SenseLink, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    if (Ctx->Mem[AA_MMIO_ADMAC].Virtual) {
        if (!AaAdmacPlanStop(ch, &plan))
            (VOID)AaRunPlan(Ctx, &plan);
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_CHAN_INTMASK(ch, SnIrq(Ctx))), 0);
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), AA_ADMAC_CHAN_CTL_RST_RINGS);
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_CHAN_CTL(ch)), 0);
    }
}

VOID AaSenseMap(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    if (!Ctx->SenseHasChannel)
        return;
    for (i = 0; i < AA_RT_RING_PACKETS && NT_SUCCESS(status); i++)
        status = Ctx->SenseBuf[i].Raw ? AaDmaMap(Ctx, &Ctx->SenseBuf[i], AA_RT_SENSE, i) : STATUS_NO_MEMORY;
    if (!NT_SUCCESS(status)) {
        for (i = 0; i < AA_RT_RING_PACKETS; i++)
            AaDmaUnmap(Ctx, &Ctx->SenseBuf[i], TRUE);
        return;
    }
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseMapped = TRUE;
    WdfSpinLockRelease(Ctx->StreamLock);
}

VOID AaSenseUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ BOOLEAN Invalidate)
{
    ULONG i;

    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseMapped = FALSE;
    if (Invalidate)
        SenseStopLocked(Ctx); /* never a running DMA on an unmapped slot */
    else
        Ctx->SenseRunning = FALSE; /* no hardware access: the channel is already down with the device */
    WdfSpinLockRelease(Ctx->StreamLock);
    for (i = 0; i < AA_RT_RING_PACKETS; i++)
        AaDmaUnmap(Ctx, &Ctx->SenseBuf[i], Invalidate);
}

VOID AaSenseFree(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG i;

    AaSenseUnmap(Ctx, FALSE); /* bookkeeping: the model's UNMAP came first */
    for (i = 0; i < AA_RT_RING_PACKETS; i++)
        AaDmaFree(&Ctx->SenseBuf[i]);
}

/* DART_FREE: tables gone, nothing mapped (memory only). */
VOID AaSenseDartFreed(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG i;

    for (i = 0; i < AA_RT_RING_PACKETS; i++) {
        Ctx->SenseBuf[i].Mapped = FALSE;
        Ctx->SenseBuf[i].Iova = 0;
    }
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseMapped = FALSE;
    Ctx->SenseRunning = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
}

/* ------------------------------------------------------- receipts (reads only) -- */

static ULONG SenseHpPort(PAA_DEVICE_CONTEXT Ctx, ULONG Fallback)
{
    ULONG p, mask = Ctx->Machine->headphone.present ? Ctx->Machine->headphone.be_port_mask : 0u;

    for (p = 0; p < 8u; p++)
        if (mask & (1u << p))
            return p;
    return Fallback;
}

/* PASSIVE, the speaker model's lock held: one read-back point (AaSnrRegAddr), only after the FACTS gate. */
static VOID SenseReadBack(PAA_DEVICE_CONTEXT Ctx, const struct aa_link_config *L, ULONG Point)
{
    ULONG v[AA_SNR_REGS], i, ok = 0;
    ULONG hp = SenseHpPort(Ctx, L->fe_cluster);

    for (i = 0; i < AA_SNR_REGS; i++) {
        uint8_t block = 0, unit = 0;
        uint32_t off = 0;
        ULONG role, base;
        v[i] = AA_SNR_NOT_READ;
        if (AaSnrRegAddr(i, L->fe_cluster, hp, Ctx->SenseChannel, SnIrq(Ctx), &block, &unit, &off))
            continue;
        if (block == AA_BLOCK_MCA_CLUSTER) {
            role = AA_MMIO_MCA_CLUSTER;
            base = (ULONG)unit * AA_MCA_CLUSTER_STRIDE;
        } else if (block == AA_BLOCK_MCA_SWITCH) {
            role = AA_MMIO_MCA_SWITCH;
            base = 0;
        } else {
            role = AA_MMIO_ADMAC;
            base = 0;
        }
        if (!Ctx->Mem[role].Virtual || ((base + off) & 3u) || (SIZE_T)base + off + 4u > Ctx->Mem[role].Length)
            continue;
        v[i] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->Mem[role].Virtual + base + off));
        ok |= 1u << i;
    }
    WdfSpinLockAcquire(Ctx->StreamLock);
    if (Point < AA_SNR_POINTS) {
        for (i = 0; i < AA_SNR_REGS; i++)
            Ctx->SenseRcpt.reg[Point][i] = v[i];
        Ctx->SenseRcpt.read_ok[Point] = ok;
    }
    WdfSpinLockRelease(Ctx->StreamLock);
}

/* PASSIVE: SpkSenseRcpt under the service Parameters key (with the instance trailer). */
VOID AaSenseRcptPublish(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vSense, L"SpkSenseRcpt");
    DECLARE_CONST_UNICODE_STRING(vShadow, L"SpkShadowRcpt");
    struct aa_shd_rcpt shadow;
    struct aa_snr *r;
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !Ctx->SenseHasChannel)
        return;
    r = (struct aa_snr *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), AA_POOL_TAG);
    if (!r)
        return;
    WdfSpinLockAcquire(Ctx->StreamLock);
    RtlCopyMemory(r, &Ctx->SenseRcpt, sizeof(*r));
    shadow = Ctx->ShadowRcpt;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vSense, r, (ULONG)sizeof(*r));
        (VOID)AaRcptAssign(key, &vShadow, &shadow, (ULONG)sizeof(shadow));
#ifdef AA_SPK_SENSE_EVIDENCE
        {
            DECLARE_CONST_UNICODE_STRING(vFeed, L"SpkFeedRcpt");
            struct ss_feed_rcpt feed;
            SsFeedReceipt(&Ctx->Spk, &Ctx->SenseFeed, &feed);
            (VOID)AaRcptAssign(key, &vFeed, &feed, (ULONG)sizeof(feed));
        }
#endif
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(r, AA_POOL_TAG);
}

/* PASSIVE: SpkRingRcpt.  51 KB, so only at the start (empty: nothing of an earlier tone is left to be read) and at the
 * stop of a capture, not with the once-a-second receipts. */
static VOID SenseRingPublish(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRing, L"SpkRingRcpt");
    struct aa_ring *g;
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    g = (struct aa_ring *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*g), AA_POOL_TAG);
    if (!g)
        return;
    WdfSpinLockAcquire(Ctx->StreamLock);
    RtlCopyMemory(g, &Ctx->SenseRing, sizeof(*g));
    WdfSpinLockRelease(Ctx->StreamLock);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRing, g, (ULONG)sizeof(*g));
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(g, AA_POOL_TAG);
}

/* ----------------------------------------------- the speaker model's actions (SpkLock) -- */

static NTSTATUS SensePush(PAA_DEVICE_CONTEXT Ctx, ULONG Buffer)
{
    uint32_t words[4];
    ULONG i, ch = Ctx->SenseChannel;
    const AA_RT_BUFFER *b = &Ctx->SenseBuf[Buffer % AA_RT_RING_PACKETS];

    if (READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_DESC_RING(ch))) & AA_ADMAC_RING_FULL)
        return STATUS_DEVICE_BUSY;
    if (!b->Mapped || b->Bytes < AA_SENSE_CHUNK_BYTES || AaAdmacDescriptor(b->Iova, AA_SENSE_CHUNK_BYTES, words))
        return STATUS_INVALID_DEVICE_STATE;
    for (i = 0; i < 4; i++)
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_DESC_WRITE(ch)), words[i]);
    return STATUS_SUCCESS;
}

static NTSTATUS RunBuiltPlan(PAA_DEVICE_CONTEXT Ctx, int Built, const struct aa_plan *Plan)
{
    return Built ? STATUS_NOT_SUPPORTED : AaRunPlan(Ctx, Plan);
}

/* SENSE_START: `L` is the link AaMachineSenseLink built for the model's current SENSE_START.  PASSIVE, SpkLock. */
NTSTATUS AaSenseStart(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_link_config *L)
{
    struct aa_plan plan;
    ULONG facts, sram, ch = Ctx->SenseChannel;
    NTSTATUS status;
    BOOLEAN configured = FALSE;

    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseRcpt.starts++;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (!Ctx->SenseHasChannel || !Ctx->Mem[AA_MMIO_ADMAC].Virtual || !Ctx->Mem[AA_MMIO_MCA_CLUSTER].Virtual) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto out;
    }
    /* The power proof, before any cluster-2 access (see the header comment). */
    facts = AaSpeakerGuardFacts(Ctx);
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseRcpt.facts = facts;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (facts == SDZP_DROPPED || !(facts & SDZP_FACT_PLATFORM)) {
        status = STATUS_DEVICE_NOT_READY;
        goto out;
    }
    SenseReadBack(Ctx, L, AA_SNR_PT_BEFORE);
    status = RunBuiltPlan(Ctx, AaMcaPlanSenseConfigure(L, &plan), &plan); /* fmt, RXB, port mask, adapter B */
    configured = NT_SUCCESS(status);
    if (NT_SUCCESS(status))
        status = RunBuiltPlan(Ctx, AaMcaPlanSenseClocksOn(L, &plan), &plan); /* consumer SYNCGEN from port 0 */
    if (NT_SUCCESS(status))
        status = RunBuiltPlan(Ctx, AaMcaPlanRxArm(L, &plan), &plan); /* RXB reset and resync (delays: unlocked) */
    if (NT_SUCCESS(status)) {
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->SenseLink = *L;
        Ctx->SenseLinkValid = TRUE;
        if (!Ctx->SenseMapped) {
            status = STATUS_DEVICE_NOT_READY; /* the device model has not mapped the chunk buffers */
        } else {
            sram = READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_RX_SRAM_SIZE));
            status = AaAdmacPlanChannelSetup(ch, AA_SENSE_SAMPLE_BYTES, AA_SENSE_CHANNELS,
                                             AaRtAdmacCarveoutBlock(AA_RT_SENSE), sram, &plan)
                         ? STATUS_DEVICE_CONFIGURATION_ERROR : AaRunPlan(Ctx, &plan);
            Ctx->SenseCompleted = 0;
            Ctx->SenseFirstQpc = Ctx->SenseLastQpc = 0;
            Ctx->SensePrevActive = FALSE;
            AaSnrCaptureReset(&Ctx->SenseRcpt); /* a new capture: a new phase, and averages of this tone alone */
            AaRingReset(&Ctx->SenseRing, AA_RT_RING_PACKETS * Ctx->Strm[AA_RT_SPEAKER].ChunkBytes / AA_FRAME_BYTES,
                        Ctx->SenseRcpt.v_ch[0], Ctx->SenseRcpt.v_ch[1]);
            Ctx->SenseRing.capture = Ctx->SenseRcpt.starts;
            /* the protection shadow: its own context, receipt only (apple_audio_spk_shadow.h) */
            AaShdStart(&Ctx->SenseShadow, &Ctx->ShadowRcpt, Ctx->Machine->protection, KeQueryInterruptTime());
#ifdef AA_SPK_SENSE_EVIDENCE
            AaFeedStart(&Ctx->SenseFeed); /* what is still queued belongs to an earlier capture */
#endif
            InterlockedExchange(&Ctx->SenseErrPending, 0);
            if (NT_SUCCESS(status))
                status = SensePush(Ctx, 0);
            if (NT_SUCCESS(status))
                status = AaAdmacPlanStart(ch, SnIrq(Ctx), &plan) ? STATUS_DEVICE_CONFIGURATION_ERROR
                                                                 : AaRunPlan(Ctx, &plan);
            Ctx->SenseRunning = NT_SUCCESS(status);
            if (NT_SUCCESS(status))
                status = SensePush(Ctx, 1);
            if (NT_SUCCESS(status))
                status = RunBuiltPlan(Ctx, AaMcaPlanRxRun(L, &plan), &plan); /* RXB on: data flows */
            if (!NT_SUCCESS(status))
                SenseStopLocked(Ctx);
        }
        WdfSpinLockRelease(Ctx->StreamLock);
    }
    if (NT_SUCCESS(status)) {
        SenseReadBack(Ctx, L, AA_SNR_PT_STARTED);
    } else if (configured) {
        if (!AaMcaPlanSenseClocksOff(L, &plan))
            (VOID)AaRunPlan(Ctx, &plan);
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->SenseLinkValid = FALSE;
        WdfSpinLockRelease(Ctx->StreamLock);
    }
out:
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SenseRcpt.start_status = (uint32_t)status;
    WdfSpinLockRelease(Ctx->StreamLock);
    AaSenseRcptPublish(Ctx);
    SenseRingPublish(Ctx);
    return status;
}

/* SENSE_STOP (teardown always advances): the stored link; PASSIVE, SpkLock. */
VOID AaSenseStop(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_link_config l;
    struct aa_plan plan;
    BOOLEAN valid;

    WdfSpinLockAcquire(Ctx->StreamLock);
    valid = Ctx->SenseLinkValid;
    l = Ctx->SenseLink;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (valid)
        SenseReadBack(Ctx, &l, AA_SNR_PT_STOP);
    WdfSpinLockAcquire(Ctx->StreamLock);
    SenseStopLocked(Ctx);
#ifdef AA_SPK_SENSE_EVIDENCE
    AaFeedStop(&Ctx->SenseFeed);
#endif
    Ctx->SenseLinkValid = FALSE;
    Ctx->SenseRcpt.stops++;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (valid && !AaMcaPlanSenseClocksOff(&l, &plan))
        (VOID)AaRunPlan(Ctx, &plan); /* mca_fe_hw_free: the consumer SYNCGEN off */
    AaSenseRcptPublish(Ctx);
    SenseRingPublish(Ctx);
}

/* --------------------------------------------------------------- ISR / DPC -- */

/* ISR (DIRQL): the sense channel's status, acknowledged; errors for the DPC. */
BOOLEAN AaSenseIsrAck(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG reg, cause;

    if (!Ctx->SenseHasChannel)
        return FALSE;
    reg = AA_ADMAC_REG_CHAN_INTSTATUS(Ctx->SenseChannel, SnIrq(Ctx));
    cause = READ_REGISTER_ULONG(SnAd(Ctx, reg)) & (AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR);
    if (!cause)
        return FALSE;
    WRITE_REGISTER_ULONG(SnAd(Ctx, reg), cause);
    if (cause & AA_ADMAC_STATUS_ERR)
        InterlockedOr(&Ctx->SenseErrPending, (LONG)AA_ADMAC_STATUS_ERR);
    return TRUE;
}

/* DPC, StreamLock held: an error stops the capture (diagnostic: no model event); each report = one chunk analysed
 * (SpkSenseRcpt) and its buffer re-queued. */
VOID AaSenseDpc(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG ch = Ctx->SenseChannel;
    ULONGLONG now;

    if (!Ctx->SenseHasChannel)
        return;
    if (InterlockedExchange(&Ctx->SenseErrPending, 0) && Ctx->SenseRunning) {
        Ctx->SenseRcpt.admac_errors++;
        SenseStopLocked(Ctx);
#ifdef AA_SPK_SENSE_EVIDENCE
        (VOID)AaFeedPut(&Ctx->SenseFeed, NULL, 0, KeQueryInterruptTime()); /* no data: the volume locks now */
        WdfWorkItemEnqueue(Ctx->SenseWork);
#endif
        return;
    }
    if (!Ctx->SenseRunning)
        return;
    while (!(READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_REPORT_RING(ch))) & AA_ADMAC_RING_EMPTY)) {
        ULONG i, buf = (ULONG)(Ctx->SenseCompleted % AA_RT_RING_PACKETS);
        const AA_RT_BUFFER *b = &Ctx->SenseBuf[buf];
        LONG act = InterlockedCompareExchange(&Ctx->SenseAmpActive, 0, 0);
        LONG ep = InterlockedCompareExchange(&Ctx->SenseAmpEpoch, 0, 0);
        int tag; /* int: MSVC /W4 C4244 on a logical result into BOOLEAN */
        for (i = 0; i < 4; i++)
            (VOID)READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_REPORT_READ(ch)));
        now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
        if (!Ctx->SenseFirstQpc)
            Ctx->SenseFirstQpc = now;
        else if (SnUs(Ctx, now - Ctx->SenseLastQpc) > Ctx->SenseRcpt.max_gap_us)
            Ctx->SenseRcpt.max_gap_us = SnUs(Ctx, now - Ctx->SenseLastQpc);
        Ctx->SenseLastQpc = now;
        Ctx->SenseRcpt.elapsed_us = SnUs(Ctx, now - Ctx->SenseFirstQpc);
        /* ACTIVE over the whole chunk: at this completion and at the previous one, no change in between */
        tag = act && Ctx->SensePrevActive && ep == Ctx->SensePrevEpoch;
        Ctx->SensePrevActive = act ? TRUE : FALSE;
        Ctx->SensePrevEpoch = ep;
        AaSnrChunk(&Ctx->SenseRcpt, (b->Va && b->Bytes >= AA_SENSE_CHUNK_BYTES) ? (const int16_t *)b->Va : NULL,
                   AA_SENSE_CHUNK_FRAMES, tag ? 1 : 0);
        AaRingChunk(&Ctx->SenseRing, (b->Va && b->Bytes >= AA_SENSE_CHUNK_BYTES) ? (const int16_t *)b->Va : NULL,
                    AA_SENSE_CHUNK_FRAMES, tag ? 1 : 0);
        AaShdChunk(&Ctx->SenseShadow, &Ctx->ShadowRcpt,
                   (b->Va && b->Bytes >= AA_SENSE_CHUNK_BYTES) ? (const int16_t *)b->Va : NULL, AA_SENSE_CHUNK_FRAMES,
                   tag ? 1 : 0, KeQueryInterruptTime());
#ifdef AA_SPK_SENSE_EVIDENCE
        /* a copy: the buffer goes back to the DMA below */
        (VOID)AaFeedPut(&Ctx->SenseFeed, (b->Va && b->Bytes >= AA_SENSE_CHUNK_BYTES) ? (const int16_t *)b->Va : NULL,
                        AA_SENSE_CHUNK_FRAMES, KeQueryInterruptTime());
        WdfWorkItemEnqueue(Ctx->SenseWork);
#endif
        Ctx->SenseCompleted++;
        (VOID)SensePush(Ctx, buf);
    }
    if (READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_DESC_RING(ch))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_DESC_RING(ch)), AA_ADMAC_RING_ERR);
    if (READ_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_REPORT_RING(ch))) & AA_ADMAC_RING_ERR)
        WRITE_REGISTER_ULONG(SnAd(Ctx, AA_ADMAC_REG_REPORT_RING(ch)), AA_ADMAC_RING_ERR);
}

#endif /* AA_SPEAKER_PROTECTION */
