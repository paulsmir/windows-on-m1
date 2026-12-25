#include "apple_audio_device.h"

#ifdef AA_SPEAKER_PROTECTION

/*
 * AppleAudio track B: the speaker render stream (SPEAKER_STAGE3.md 5b P3, TX part; architect decisions
 * D9 / D11: first sound at the build's stage ceiling S, no sense data).
 *
 * Compiled only with the build flag AA_SPEAKER_PROTECTION; the circuit joins the device only when the
 * INF switch enabled the speaker model and the machine table names a speaker TX channel.
 *
 * Who owns what (no lock is held across the other's):
 *   - the speaker model (SpkLock, speaker.c drain): the speaker link and the TX data, as its FSM actions
 *     FSM_PREPARE (FE cluster configured, BE ports routed, NCO, clocks ON - BCLK/FSYNC run from here,
 *     before any SDZ release, so the amps never leave shutdown on a stopped clock: TAS2770 clock-error
 *     detection), FSM_START (TX SERDES arm, ADMAC channel start over the granted packets, SERDES run),
 *     FSM_STOP (SERDES and channel stop, after the amps went to the floor and shutdown - the model's
 *     order) and FSM_UNPREPARE (FE clocks off, ports off, only with SDZ low); "link running" for the amp
 *     executor is the model's fsm.hw (PREPARED = clocks on, STREAMING = data), so the amp writes of
 *     track A need no extra hook: the model never asks for ACTIVE before STREAMING and never stops the
 *     link before the amps are shut down.  F2 (first-sound review): SDZ is held only while the stream is
 *     meant to stream - Pause = floor, shutdown, SDZ low, then FSM_STOP (m1n1's LINK_OFF rule never sees
 *     the link stop under a grant); Run = a fresh grant and the amp init before FSM_START;
 *   - the device model (LinkLock, headphone.c): packet memory, the DART slots (IOVA 0x200000/0x240000)
 *     and the DMA grant (AaSpeakerDmaAction: its FSM_START grants, its FSM_STOP revokes and stops the
 *     data if a misordered FreeRtPackets/Dx found it running);
 *   - SpkDmaGranted / SpkLinkValid / SpkLink / Running under StreamLock are the only shared state.
 * The link is built only by AaMachineSpeakerLink for the speaker model's current action (the forbidden
 * speaker-port guard of the headphone link stays; named review item).  No MCA word is shared with the
 * headphone link: speaker FE cluster 1, ports 0/1 (port registers 0x600-0x608 of clusters 0 and 1),
 * NCO 1 and DMA adapter 1 against headphone FE cluster 0 (registers 0x000-0x5ff), port 2, NCO 0 and
 * adapter 0 - so no common MCA lock is needed for TX (SPEAKER_STAGE3 5b N3: none of its shared words
 * exists for this pair).  The sense capture (stage 1, speaker_sense.c) writes only the sense FE's own cluster
 * registers below the port registers and its DMA adapter B: no word shared with either link.
 *
 * User volume: an ACX volume and mute element on the circuit.  The level (the louder channel) is
 * clamped to the build's stage ceiling (speaker_stage.h, S = -30 dB in the first-sound build) and handed
 * to the supervisor (SsSetUserVolume) followed by the model's USER_VOLUME event; the protection limit
 * and the amp-write gate's ceiling clamp it again further down.  Mute = the lock level.  SpkVolRcpt
 * records request, applied level and clamps.
 */

C_ASSERT(AA_SPK_FRAME_BYTES == AA_FRAME_BYTES);
C_ASSERT(AA_SPK_CHANNELS == AA_HP_CHANNELS && AA_SPK_CONTAINER_BYTES == AA_HP_CONTAINER_BYTES);

#define AA_KS_DB (65536L)            /* KS volume units: 1/65536 dB */
#define AA_SPK_VOL_MIN_LEVEL (-96L * AA_KS_DB) /* the same in KS units, exact (F6: not -9600 x 655) */
#define AA_SPK_VOL_STEP (AA_KS_DB / 2L) /* 0.5 dB = one TAS2770 PLAY_CFG2 step */

static LONG MaxLevel(VOID);
static VOID SpkDmaCapture(PAA_DEVICE_CONTEXT Ctx);
static VOID SpkDartSample(PAA_DEVICE_CONTEXT Ctx, ULONG Point);
static VOID SpkLinkCapture(PAA_DEVICE_CONTEXT Ctx, ULONG Point);
C_ASSERT(sizeof(((AA_DEVICE_CONTEXT *)0)->SpkVolRcpt) == 32); /* d0-receipt-decode.ps1 SpkVolRcpt */

/* PrepareHardware (after AaSpeakerPrepare): the speaker TX channel from the machine table; without one
 * the circuit is not added (fail closed: no speaker endpoint, headphones unaffected). */
VOID AaSpeakerStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    AA_STREAM_STATE *s = &Ctx->Strm[AA_RT_SPEAKER];
    uint32_t ch = 0;
    LONG i;

    s->Dir = AA_RT_SPEAKER;
    s->HasChannel = AaMachineSpeakerAdmacChannel(Ctx->Machine, &ch) == 0 ? TRUE : FALSE;
    s->AdmacChannel = s->HasChannel ? ch : 0u;
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->SpkDmaGranted = FALSE;
    Ctx->SpkLinkValid = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
    for (i = 0; i < (LONG)AA_SPK_CHANNELS; i++)
        Ctx->SpkLevel[i] = AA_SPK_VOL_MIN_LEVEL; /* silent until someone sets a volume (it started at the ceiling) */
    Ctx->SpkVolRcpt.Version = 1;
    Ctx->SpkVolRcpt.CeilingCdb = AA_SPK_STAGE_CEILING_CDB;
    Ctx->SpkVolRcpt.StageId = AA_SPK_STAGE_ID;
    /* receipts package after EXP2770: the SpkLinkRcpt entries for this machine and channel */
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    Ctx->SpkRcptReady = (s->HasChannel &&
                         AaSlrLayout(Ctx->Machine, s->AdmacChannel, &Ctx->SpkLinkRcpt, Ctx->SpkLinkSrc) == 0)
                            ? TRUE : FALSE;
    WdfSpinLockRelease(Ctx->SpkRcptLock);
    WdfSpinLockAcquire(Ctx->StreamLock);
    AaSprReset(&Ctx->SpkPcm, &Ctx->SpkPcmState);
    WdfSpinLockRelease(Ctx->StreamLock);
    AaSensePrepare(Ctx); /* sense stage 1: the sense channel and SpkSenseRcpt */
}

/* SpkLock held (speaker drain): the link for the model's current action, or nothing. */
static NTSTATUS SpkLink(PAA_DEVICE_CONTEXT Ctx, UCHAR Kind, struct aa_link_config *L)
{
    struct aa_spk_act a = AaSpkNext(&Ctx->Spk.model);

    if (a.kind != Kind)
        return STATUS_INVALID_DEVICE_STATE;
    return AaMachineSpeakerLink(Ctx->Machine, AA_SPK_RATE, &Ctx->Spk.model, a, L) ? STATUS_DEVICE_CONFIGURATION_ERROR
                                                                                   : STATUS_SUCCESS;
}

static NTSTATUS RunBuilt(PAA_DEVICE_CONTEXT Ctx, int Built, const struct aa_plan *Plan)
{
    return Built ? STATUS_NOT_SUPPORTED : AaRunPlan(Ctx, Plan);
}

#ifdef AA_SPK_GUARD_TEST
/* Checkpoint 3 (SpkLock held): the speaker FE's frame clock generator off or on, nothing else.  One read-modify-write
 * of the bit TxConfigure / TxShutdown own; the speaker model, their only caller, waits for the same lock. */
NTSTATUS AaSpeakerClockGate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ BOOLEAN On)
{
    struct aa_link_config l;
    struct aa_plan plan;
    BOOLEAN valid;

    WdfSpinLockAcquire(Ctx->StreamLock);
    valid = Ctx->SpkLinkValid;
    l = Ctx->SpkLink;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (!valid)
        return STATUS_DEVICE_NOT_READY;
    return RunBuilt(Ctx, AaMcaPlanProviderFrameClock(&l, On ? 1 : 0, &plan), &plan);
}
#endif

/* Data off: Running cleared first (the DPC stops draining), TX SERDES of the speaker FE, the channel. */
static VOID DataStop(PAA_DEVICE_CONTEXT Ctx, const struct aa_link_config *L)
{
    AA_STREAM_STATE *s = &Ctx->Strm[AA_RT_SPEAKER];
    struct aa_plan plan;

    WdfSpinLockAcquire(Ctx->StreamLock);
    s->Running = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (L && !AaMcaPlanTxStop(L, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    if (s->HasChannel)
        AaAdmacStop(Ctx, s);
}

/* The speaker model's link actions (speaker.c LinkAction, SpkLock held, PASSIVE_LEVEL). */
NTSTATUS AaSpeakerLinkAction(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind)
{
    AA_STREAM_STATE *s = &Ctx->Strm[AA_RT_SPEAKER];
    struct aa_link_config l;
    struct aa_plan plan;
    NTSTATUS status;
    BOOLEAN built;

    RtlZeroMemory(&l, sizeof(l));
    switch (Kind) {
    case AA_SA_FSM_PREPARE:
        status = (!s->HasChannel || s->Rate != AA_SPK_RATE) ? STATUS_DEVICE_CONFIGURATION_ERROR : SpkLink(Ctx, Kind, &l);
        built = NT_SUCCESS(status);
        if (NT_SUCCESS(status))
            status = RunBuilt(Ctx, AaMcaPlanTxConfigure(&l, &plan), &plan); /* FE fmt, BE ports 0/1, FE hw_params, NCO */
        if (NT_SUCCESS(status))
            status = RunBuilt(Ctx, AaMcaPlanClocksOn(&l, &plan), &plan);    /* BCLK/FSYNC on the speaker ports */
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(Ctx->StreamLock);
            Ctx->SpkLink = l;
            Ctx->SpkLinkValid = TRUE;
            AaSprReset(&Ctx->SpkPcm, &Ctx->SpkPcmState); /* receipts: the PCM analysis restarts per link */
            WdfSpinLockRelease(Ctx->StreamLock);
            SpkLinkCapture(Ctx, AA_SLR_PREPARE); /* receipts only: reads */
        } else if (built && !AaMcaPlanTxShutdown(&l, &plan)) {
            (VOID)AaRunPlan(Ctx, &plan);
        }
        break;
    case AA_SA_FSM_START:
        status = SpkLink(Ctx, Kind, &l);
        built = NT_SUCCESS(status);
        if (NT_SUCCESS(status)) {
            status = RunBuilt(Ctx, AaMcaPlanTxArm(&l, &plan), &plan);
            AaStreamNote(Ctx, AA_RT_SPEAKER, AA_SS_MCA_ARM, status);
        }
        if (NT_SUCCESS(status)) {
            /* Channel setup + both descriptors under StreamLock, only over packets the device model granted. */
            WdfSpinLockAcquire(Ctx->StreamLock);
            if (!Ctx->SpkDmaGranted || !s->HasChannel) {
                status = STATUS_DEVICE_NOT_READY;
            } else {
                InterlockedExchange(&s->ErrPending, 0);
                s->Faulted = FALSE;
                AaPosOnRun(Ctx, s);
                status = AaAdmacStart(Ctx, s);
                s->Running = NT_SUCCESS(status);
                /* F5: the TX run in the same StreamLock section (MMIO only, no delay), so the device model's
                 * revoke cannot stop the channel between the start and the SERDES enable */
                if (s->Running) {
                    status = RunBuilt(Ctx, AaMcaPlanTxRun(&l, &plan), &plan);
                    s->Running = NT_SUCCESS(status);
                }
            }
            WdfSpinLockRelease(Ctx->StreamLock);
            AaStreamNote(Ctx, AA_RT_SPEAKER, AA_SS_ADMAC_START, status);
            AaStreamNote(Ctx, AA_RT_SPEAKER, AA_SS_MCA_RUN, status);
        }
        if (!NT_SUCCESS(status) && built)
            DataStop(Ctx, &l); /* the model records START failed: faulted, stays PREPARED */
        if (NT_SUCCESS(status)) {
            SpkLinkCapture(Ctx, AA_SLR_START); /* receipts only: reads */
            SpkDmaCapture(Ctx);
            SpkDartSample(Ctx, AA_SDE_START);
        }
        break;
    case AA_SA_FSM_STOP:
        SpkLinkCapture(Ctx, AA_SLR_STOP); /* receipts only: reads, before the stop */
        SpkDartSample(Ctx, AA_SDE_BEFORE_STOP);
        status = SpkLink(Ctx, Kind, &l);
        DataStop(Ctx, NT_SUCCESS(status) ? &l : NULL);
        SpkDartSample(Ctx, AA_SDE_AFTER_STOP);
        status = STATUS_SUCCESS; /* teardown always advances */
        break;
    case AA_SA_FSM_UNPREPARE:
        if (NT_SUCCESS(SpkLink(Ctx, Kind, &l)) && !AaMcaPlanTxShutdown(&l, &plan))
            (VOID)AaRunPlan(Ctx, &plan); /* FE clocks off, NCO off, both ports' data and clocks off */
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->SpkLinkValid = FALSE;
        WdfSpinLockRelease(Ctx->StreamLock);
        status = STATUS_SUCCESS;
        break;
    case AA_SA_SENSE_START:
        /* Sense stage 1 (diagnostic, speaker_sense.c): the consumer link only for the model's own SENSE_START; a
         * failure is the model's sense_failed and never blocks the speakers (ceiling-only mode needs no sense). */
        status = AaMachineSenseLink(Ctx->Machine, AA_SPK_RATE, &Ctx->Spk.model, AaSpkNext(&Ctx->Spk.model), &l)
                     ? STATUS_DEVICE_CONFIGURATION_ERROR : AaSenseStart(Ctx, &l);
        break;
    case AA_SA_SENSE_STOP:
        AaSenseStop(Ctx);
        status = STATUS_SUCCESS; /* teardown always advances */
        break;
    default:
        status = STATUS_INVALID_PARAMETER;
        break;
    }
    if (!NT_SUCCESS(status))
        Ctx->SpkLinkLastStatus = status;
    return status;
}

/*
 * The device model's FSM actions for the speaker direction (headphone.c Execute, LinkLock held): the DMA
 * grant over the mapped packets.  START grants, STOP revokes; a revoke that finds the data running (the
 * speaker model has not stopped it: FreeRtPackets or Dx out of the usual order) stops it here and tells
 * the speaker model through the fault work item (AA_SE_DMA_FAULT: floor, shutdown, stop).
 */
NTSTATUS AaSpeakerDmaAction(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind)
{
    AA_STREAM_STATE *s = &Ctx->Strm[AA_RT_SPEAKER];
    struct aa_link_config l;
    struct aa_plan plan;
    BOOLEAN ok = TRUE, running, link;
    ULONG i;

    switch (Kind) {
    case AA_MA_FSM_START:
        for (i = 0; i < AA_RT_PACKETS; i++)
            if (s->Packets[i].Raw && !s->Packets[i].Mapped)
                ok = FALSE;
        if (!s->Packets[0].Mapped || !s->HasChannel)
            ok = FALSE;
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->SpkDmaGranted = ok;
        WdfSpinLockRelease(Ctx->StreamLock);
        return ok ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
    case AA_MA_FSM_STOP:
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->SpkDmaGranted = FALSE;
        running = s->Running;
        s->Running = FALSE;
        link = Ctx->SpkLinkValid;
        l = Ctx->SpkLink;
        WdfSpinLockRelease(Ctx->StreamLock);
        if (running) {
            if (link && !AaMcaPlanTxStop(&l, &plan))
                (VOID)AaRunPlan(Ctx, &plan);
            AaAdmacStop(Ctx, s);
            InterlockedExchange(&Ctx->SpkDmaFault, 1);
            WdfWorkItemEnqueue(Ctx->FaultWork);
        }
        return STATUS_SUCCESS;
    default:
        return STATUS_SUCCESS; /* PREPARE / UNPREPARE: no hardware (the link is the speaker model's) */
    }
}

/* DPC (StreamLock held, DISPATCH_LEVEL): the speaker channel faulted; stop the speaker FE's TX SERDES
 * (MMIO only) - the caller stops the channel - and flag the speaker model's DMA_FAULT. */
VOID AaSpeakerDpcStop(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;

    if (Ctx->SpkLinkValid && !AaMcaPlanTxStop(&Ctx->SpkLink, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    InterlockedExchange(&Ctx->SpkDmaFault, 1);
}

/* The fault work item (PASSIVE): the speaker model learns that its data stopped. */
VOID AaSpeakerFaultWork(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    if (InterlockedExchange(&Ctx->SpkDmaFault, 0))
        AaSpeakerEvent(Ctx, AA_SE_DMA_FAULT);
}

/* One speaker-stream event from the circuit (PASSIVE): the speaker model's verdict as an NTSTATUS. */
NTSTATUS AaSpeakerStreamEvent(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind)
{
    struct aa_stream_fsm f;
    BOOLEAN enabled;
    NTSTATUS last;

    AaSpeakerEvent(Ctx, Kind);
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    f = Ctx->Spk.model.fsm;
    enabled = Ctx->Spk.model.enabled ? TRUE : FALSE;
    last = Ctx->SpkLinkLastStatus;
    WdfWaitLockRelease(Ctx->SpkLock);
    if (!enabled)
        return STATUS_DEVICE_NOT_READY;
    switch (Kind) {
    case AA_SE_CREATE:
        return f.owned ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    case AA_SE_PREPARE:
        return f.acx != AA_ACX_STOP ? STATUS_SUCCESS : (NT_SUCCESS(last) ? STATUS_DEVICE_NOT_READY : last);
    case AA_SE_RUN:
        return (f.acx == AA_ACX_RUN && !f.faulted) ? STATUS_SUCCESS : (NT_SUCCESS(last) ? STATUS_DEVICE_NOT_READY : last);
    default:
        return STATUS_SUCCESS;
    }
}

/* ------------------------------------------------------------- user volume -- */

typedef struct _AA_SPK_ELEM_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
} AA_SPK_ELEM_CONTEXT, *PAA_SPK_ELEM_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_SPK_ELEM_CONTEXT, AaGetSpkElemContext)

/* The stage ceiling in KS units (rounded toward attenuation), at least one step above the element's floor:
 * in the floor build the ceiling (-100 dB) lies below -96 dB, so the element offers one step that the
 * supervisor clamps to the floor anyway (F6: Max < Min there before, which AcxVolumeCreate may refuse). */
static LONG MaxLevel(VOID)
{
    LONGLONG v = (LONGLONG)AA_SPK_STAGE_CEILING_CDB * AA_KS_DB;
    LONG top = (LONG)(v >= 0 ? v / 100 : -((-v + 99) / 100));

    if (top < AA_SPK_VOL_MIN_LEVEL + AA_SPK_VOL_STEP)
        top = AA_SPK_VOL_MIN_LEVEL + AA_SPK_VOL_STEP;
    return top;
}

/* KS level (1/65536 dB) -> centi-dB, rounded toward attenuation. */
static LONG CdbOfLevel(LONG Level)
{
    LONGLONG v = (LONGLONG)Level * 100;
    return (LONG)(v >= 0 ? v / AA_KS_DB : -((-v + AA_KS_DB - 1) / AA_KS_DB));
}

static VOID SpkVolReceipt(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkVolRcpt");
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)AaRcptAssign(key, &vRcpt, &Ctx->SpkVolRcpt, (ULONG)(sizeof(Ctx->SpkVolRcpt)));
    WdfRegistryClose(key);
}

/* Level (the louder channel) clamped to the stage ceiling, mute = the lock level; then the model event. */
static VOID SpkApplyVolume(PAA_DEVICE_CONTEXT Ctx)
{
    LONG req = CdbOfLevel(Ctx->SpkLevel[0] > Ctx->SpkLevel[1] ? Ctx->SpkLevel[0] : Ctx->SpkLevel[1]);
    LONG applied = req > AA_SPK_STAGE_CEILING_CDB ? AA_SPK_STAGE_CEILING_CDB : req;

    Ctx->SpkVolRcpt.Calls++;
    Ctx->SpkVolRcpt.RequestedCdb = req;
    if (req > AA_SPK_STAGE_CEILING_CDB)
        Ctx->SpkVolRcpt.Clamps++;
    if (Ctx->SpkMuteState)
        applied = SS_LOCK_CDB;
    Ctx->SpkVolRcpt.AppliedCdb = applied;
    Ctx->SpkVolRcpt.MuteState = Ctx->SpkMuteState;
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    (VOID)SsSetUserVolume(&Ctx->Spk, applied); /* the event is submitted below, with the drain */
    WdfWaitLockRelease(Ctx->SpkLock);
    AaSpeakerEvent(Ctx, AA_SE_USER_VOLUME);
    SpkVolReceipt(Ctx);
}

static EVT_ACX_VOLUME_ASSIGN_LEVEL AaSpkVolumeAssign;
static EVT_ACX_VOLUME_RETRIEVE_LEVEL AaSpkVolumeRetrieve;
static EVT_ACX_MUTE_ASSIGN_STATE AaSpkMuteAssign;
static EVT_ACX_MUTE_RETRIEVE_STATE AaSpkMuteRetrieve;

#define AA_ALL_CHANNELS 0xffffffffu /* ACX AudioCodec sample ALL_CHANNELS_ID */

static NTSTATUS AaSpkVolumeAssign(ACXVOLUME Volume, ULONG Channel, LONG Level)
{
    PAA_DEVICE_CONTEXT dev = AaGetSpkElemContext(Volume)->Dev;
    ULONG i;

    if (Channel != AA_ALL_CHANNELS && Channel >= AA_SPK_CHANNELS)
        return STATUS_INVALID_PARAMETER;
    if (Level > MaxLevel())
        Level = MaxLevel();
    if (Level < AA_SPK_VOL_MIN_LEVEL)
        Level = AA_SPK_VOL_MIN_LEVEL;
    for (i = 0; i < AA_SPK_CHANNELS; i++)
        if (Channel == AA_ALL_CHANNELS || Channel == i)
            dev->SpkLevel[i] = Level;
    SpkApplyVolume(dev);
    return STATUS_SUCCESS;
}

static NTSTATUS AaSpkVolumeRetrieve(ACXVOLUME Volume, ULONG Channel, LONG *Level)
{
    PAA_DEVICE_CONTEXT dev = AaGetSpkElemContext(Volume)->Dev;

    if (Channel != AA_ALL_CHANNELS && Channel >= AA_SPK_CHANNELS)
        return STATUS_INVALID_PARAMETER;
    *Level = dev->SpkLevel[Channel == AA_ALL_CHANNELS ? 0 : Channel];
    return STATUS_SUCCESS;
}

static NTSTATUS AaSpkMuteAssign(ACXMUTE Mute, ULONG Channel, ULONG State)
{
    PAA_DEVICE_CONTEXT dev = AaGetSpkElemContext(Mute)->Dev;

    if (Channel != AA_ALL_CHANNELS && Channel >= AA_SPK_CHANNELS)
        return STATUS_INVALID_PARAMETER;
    dev->SpkMuteState = State ? 1u : 0u; /* one mute for both amps */
    SpkApplyVolume(dev);
    return STATUS_SUCCESS;
}

static NTSTATUS AaSpkMuteRetrieve(ACXMUTE Mute, ULONG Channel, ULONG *State)
{
    PAA_DEVICE_CONTEXT dev = AaGetSpkElemContext(Mute)->Dev;

    if (Channel != AA_ALL_CHANNELS && Channel >= AA_SPK_CHANNELS)
        return STATUS_INVALID_PARAMETER;
    *State = dev->SpkMuteState;
    return STATUS_SUCCESS;
}

/* Volume + mute elements of the speaker circuit (ACX AudioCodec sample RenderCircuit: elements created
 * with the circuit as parent, then AcxCircuitAddElements).  Steps 520-524. */
NTSTATUS AaSpeakerAddElements(_In_ ACXCIRCUIT Circuit, _In_ PAA_DEVICE_CONTEXT Ctx)
{
    ACXELEMENT elements[2];
    ACX_VOLUME_CALLBACKS vcb;
    ACX_VOLUME_CONFIG vcfg;
    ACX_MUTE_CALLBACKS mcb;
    ACX_MUTE_CONFIG mcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    NTSTATUS status;

    ACX_VOLUME_CALLBACKS_INIT(&vcb);
    vcb.EvtAcxVolumeAssignLevel = AaSpkVolumeAssign;
    vcb.EvtAcxVolumeRetrieveLevel = AaSpkVolumeRetrieve;
    ACX_VOLUME_CONFIG_INIT(&vcfg);
    vcfg.ChannelsCount = AA_SPK_CHANNELS;
    vcfg.Maximum = MaxLevel();
    vcfg.Minimum = AA_SPK_VOL_MIN_LEVEL;
    vcfg.SteppingDelta = AA_SPK_VOL_STEP;
    vcfg.Callbacks = &vcb;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_SPK_ELEM_CONTEXT);
    attr.ParentObject = Circuit;
    AA_ADD_STEP(520, AcxVolumeCreate(Circuit, &attr, &vcfg, &Ctx->SpkVolume));
    AaGetSpkElemContext(Ctx->SpkVolume)->Dev = Ctx;

    ACX_MUTE_CALLBACKS_INIT(&mcb);
    mcb.EvtAcxMuteAssignState = AaSpkMuteAssign;
    mcb.EvtAcxMuteRetrieveState = AaSpkMuteRetrieve;
    ACX_MUTE_CONFIG_INIT(&mcfg);
    mcfg.ChannelsCount = AA_SPK_CHANNELS;
    mcfg.Callbacks = &mcb;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_SPK_ELEM_CONTEXT);
    attr.ParentObject = Circuit;
    AA_ADD_STEP(521, AcxMuteCreate(Circuit, &attr, &mcfg, &Ctx->SpkMute));
    AaGetSpkElemContext(Ctx->SpkMute)->Dev = Ctx;

    elements[0] = (ACXELEMENT)Ctx->SpkVolume;
    elements[1] = (ACXELEMENT)Ctx->SpkMute;
    AA_ADD_STEP(522, AcxCircuitAddElements(Circuit, elements, ARRAYSIZE(elements)));
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------- receipts (after EXP2770) -- */
/*
 * SpkLinkRcpt / SpkPcmRcpt (FIRST_SOUND_EXP2770_ANALYSIS.md 5.1 / 5.3): reads only, diagnostic only.
 * Read safety, the same rules as every other MMIO access of this driver:
 *   - an MMIO entry is read only through its role's mapping (Mem[role].Virtual, offset + 4 <= Length; the layout
 *     itself refuses an entry outside the machine table's range);
 *   - only while the speaker model has hardware access with its link up: the capture points are inside the
 *     model's own link actions (FSM_PREPARE / FSM_START / FSM_STOP, issued only with Access), and the 1 s capture
 *     checks res, hw_ok, D0 and the link under SpkLock; the jack poll that calls it runs only in D0 and is
 *     stopped before D0Exit and ReleaseHardware.  The blocks (MCA, NCO, ADMAC, DART) are powered by m1n1's A1
 *     plan for the whole guest lifetime, as for the headphone path;
 *   - the page entries are read from the DART L2 table only under StreamLock with the device model's grant held
 *     (the grant is revoked under StreamLock before any unmap or table free).
 */
VOID AaSpeakerRcptEcho(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_plan *Plan)
{
    if (!Ctx->SpkRcptLock)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    if (Ctx->SpkRcptReady)
        AaSlrEcho(&Ctx->SpkLinkRcpt, Ctx->SpkLinkSrc, Plan);
    else
        Ctx->SpkLinkRcpt.echo_failed++; /* a plan before the layout existed: not recorded */
    WdfSpinLockRelease(Ctx->SpkRcptLock);
}

VOID AaSpeakerRcptWord(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Id, _In_ ULONG Value)
{
    if (!Ctx->SpkRcptLock)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    if (Ctx->SpkRcptReady)
        AaSlrEchoWord(&Ctx->SpkLinkRcpt, Id, Value);
    WdfSpinLockRelease(Ctx->SpkRcptLock);
}

VOID AaSpeakerRcptPte(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Iova, _In_ ULONGLONG Pte)
{
    if (!Ctx->SpkRcptLock)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    if (Ctx->SpkRcptReady)
        AaSlrEchoPte(&Ctx->SpkLinkRcpt, Ctx->SpkLinkSrc, Iova, Pte);
    WdfSpinLockRelease(Ctx->SpkRcptLock);
}

VOID AaSpeakerRcptDesc(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Index, _In_reads_(4) const uint32_t *Words)
{
    ULONG i;

    if (!Ctx->SpkRcptLock || Index >= 2u)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    for (i = 0; i < 4u; i++)
        Ctx->SpkDmaDesc[Index][i] = Words[i];
    WdfSpinLockRelease(Ctx->SpkRcptLock);
}

static VOID SpkRcptPublish(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vLink, L"SpkLinkRcpt");
    DECLARE_CONST_UNICODE_STRING(vPcm, L"SpkPcmRcpt");
    struct aa_spk_link_rcpt *r;
    struct aa_spk_pcm_rcpt pcm;
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    r = (struct aa_spk_link_rcpt *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), AA_POOL_TAG);
    if (!r)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    RtlCopyMemory(r, &Ctx->SpkLinkRcpt, sizeof(*r));
    WdfSpinLockRelease(Ctx->SpkRcptLock);
    WdfSpinLockAcquire(Ctx->StreamLock);
    pcm = Ctx->SpkPcm;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vLink, r, (ULONG)(sizeof(*r)));
        (VOID)AaRcptAssign(key, &vPcm, &pcm, (ULONG)(sizeof(pcm)));
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(r, AA_POOL_TAG);
}

/* Callers guarantee hardware access (see above).  PASSIVE_LEVEL. */
static VOID SpkLinkCapture(PAA_DEVICE_CONTEXT Ctx, ULONG Point)
{
    ULONG reads[AA_SLR_N], ok[2] = {0, 0};
    ULONG i, skipped = 0, flags = 0;
    BOOLEAN ready;

    if (!Ctx->SpkRcptLock)
        return;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    ready = Ctx->SpkRcptReady;
    WdfSpinLockRelease(Ctx->SpkRcptLock);
    if (!ready)
        return;
    for (i = 0; i < AA_SLR_N; i++) {
        const struct aa_slr_src *src = &Ctx->SpkLinkSrc[i];
        const AA_MMIO *mm;
        reads[i] = AA_SLR_NOT_READ;
        if (src->kind != AA_SLR_K_MMIO)
            continue;
        mm = (src->role < AA_MEM_MAX) ? &Ctx->Mem[src->role] : NULL;
        if (!mm || !mm->Virtual || (src->offset & 3u) || (SIZE_T)src->offset + 4u > mm->Length) {
            skipped++;
            continue;
        }
        reads[i] = READ_REGISTER_ULONG((volatile ULONG *)(mm->Virtual + src->offset));
        ok[i / 32u] |= 1u << (i % 32u);
    }
    WdfSpinLockAcquire(Ctx->StreamLock);
    flags = (Ctx->SpkLinkValid ? AA_SLR_F_LINK : 0u) | (Ctx->SpkDmaGranted ? AA_SLR_F_GRANT : 0u) |
            (Ctx->Strm[AA_RT_SPEAKER].Running ? AA_SLR_F_RUNNING : 0u);
    for (i = 0; i < AA_SLR_N; i++) {
        const struct aa_slr_src *src = &Ctx->SpkLinkSrc[i];
        if (src->kind != AA_SLR_K_PTE_LO && src->kind != AA_SLR_K_PTE_HI)
            continue;
        if (Ctx->SpkDmaGranted && Ctx->Dart.L2) {
            ULONGLONG pte = Ctx->Dart.L2[AaDartL2Index(src->offset)];
            reads[i] = src->kind == AA_SLR_K_PTE_LO ? (ULONG)pte : (ULONG)(pte >> 32);
            ok[i / 32u] |= 1u << (i % 32u);
        } else {
            skipped++;
        }
    }
    WdfSpinLockRelease(Ctx->StreamLock);
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    for (i = 0; i < AA_SLR_N; i++)
        Ctx->SpkLinkRcpt.e[i].read = reads[i];
    Ctx->SpkLinkRcpt.point = Point;
    Ctx->SpkLinkRcpt.seq++;
    Ctx->SpkLinkRcpt.flags = flags;
    Ctx->SpkLinkRcpt.skipped = skipped;
    Ctx->SpkLinkRcpt.read_ok[0] = ok[0];
    Ctx->SpkLinkRcpt.read_ok[1] = ok[1];
    WdfSpinLockRelease(Ctx->SpkRcptLock);
    SpkRcptPublish(Ctx);
}

static ULONG DartRead(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    const AA_MMIO *mm = &Ctx->Mem[AA_MMIO_DART];

    if (!mm->Virtual || (SIZE_T)Offset + 4u > mm->Length)
        return AA_SLR_NOT_READ;
    return READ_REGISTER_ULONG((volatile ULONG *)(mm->Virtual + Offset));
}

/* SpkDmaRcpt at a stream start (apple_audio_spk_rcpt.h): where the DMA reads and where the CPU writes.  PASSIVE,
 * SpkLock held, the stream runs; tables and buffers are looked at only under the grant (StreamLock). */
static VOID SpkDmaCapture(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vDma, L"SpkDmaRcpt");
    const AA_STREAM_STATE *s = &Ctx->Strm[AA_RT_SPEAKER];
    struct aa_spk_dma_rcpt *r;
    ULONG i, sid = Ctx->Machine->dma.dart_stream;
    WDFKEY key;

    if (!Ctx->SpkRcptLock || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    ++Ctx->SpkDmaSeq;
    r = (struct aa_spk_dma_rcpt *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), AA_POOL_TAG); /* zeroed */
    if (!r)
        return;
    r->version = AA_SDR_VERSION;
    r->bytes = AA_SDR_BYTES;
    r->seq = Ctx->SpkDmaSeq;
    r->dart_pa = (uint64_t)Ctx->Mem[AA_MMIO_DART].Physical.QuadPart;
    r->dart_stream = sid;
    r->dart_config = DartRead(Ctx, AA_DART_REG_CONFIG);
    r->dart_enabled = DartRead(Ctx, AA_DART_REG_ENABLED_STREAMS);
    r->dart_tcr = DartRead(Ctx, AA_DART_REG_TCR(sid));
    r->dart_ttbr0 = DartRead(Ctx, AA_DART_REG_TTBR(sid, 0));
    r->dart_error = DartRead(Ctx, AA_DART_REG_ERROR);
    r->l1_pa_dart = AaDartTtbrPa(r->dart_ttbr0);
    r->admac_ch = s->AdmacChannel;
    WdfSpinLockAcquire(Ctx->SpkRcptLock);
    RtlCopyMemory(r->desc, Ctx->SpkDmaDesc, sizeof(r->desc));
    WdfSpinLockRelease(Ctx->SpkRcptLock);
    WdfSpinLockAcquire(Ctx->StreamLock);
    r->acx_packets = s->AcxPackets;
    r->packet_bytes = (uint32_t)s->PacketBytes;
    r->chunk_bytes = (uint32_t)s->ChunkBytes;
    r->ring_bytes = AA_RT_RING_PACKETS * r->chunk_bytes;
    r->pages = AaSdrPageCount(r->ring_bytes);
    if (Ctx->SpkDmaGranted && Ctx->Dart.L1 && Ctx->Dart.L2) {
        r->granted = 1u;
        r->l1_pa_cpu = (uint64_t)MmGetPhysicalAddress((PVOID)Ctx->Dart.L1).QuadPart;
        r->l2_pa_cpu = (uint64_t)MmGetPhysicalAddress((PVOID)Ctx->Dart.L2).QuadPart;
        for (i = 0; i < r->pages; i++) {
            struct aa_sdr_page *p = &r->page[i];
            uint32_t ring = AaSdrPageOffset(r->ring_bytes, i), d = ring / r->chunk_bytes, in = ring % r->chunk_bytes;
            uint32_t buf = 0, off = 0;
            const AA_RT_BUFFER *b;

            p->ring_off = ring;
            (VOID)AaDartWalk(r->dart_ttbr0, Ctx->Dart.L1, r->l1_pa_cpu, Ctx->Dart.L2, r->l2_pa_cpu, r->desc[d][0] + in, p);
            AaRtDescriptor(s->AcxPackets, d, s->PacketBytes, s->ChunkBytes, &buf, &off);
            if (buf >= AA_RT_PACKETS || (SIZE_T)off + in >= s->Packets[buf].Bytes)
                continue;
            b = &s->Packets[buf];
            if (b->Va)
                p->cpu_pa = (uint64_t)MmGetPhysicalAddress((PUCHAR)b->Va + off + in).QuadPart;
            if (b->Mdl && off + in < MmGetMdlByteCount(b->Mdl)) /* the buffer starts on a page */
                p->mdl_pa = ((uint64_t)MmGetMdlPfnArray(b->Mdl)[(off + in) >> PAGE_SHIFT] << PAGE_SHIFT) +
                            ((off + in) & (PAGE_SIZE - 1u));
        }
    }
    WdfSpinLockRelease(Ctx->StreamLock);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vDma, r, (ULONG)sizeof(*r));
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(r, AA_POOL_TAG);
}

/* SpkDartRcpt (apple_audio_spk_rcpt.h): one look at the DART's fault registers.  PASSIVE, SpkLock held, from the
 * model's own link actions.  The start opens the receipt, the look after the stop writes and closes it; a stop
 * without a start writes nothing. */
static VOID SpkDartSample(PAA_DEVICE_CONTEXT Ctx, ULONG Point)
{
    DECLARE_CONST_UNICODE_STRING(vDart, L"SpkDartRcpt");
    struct aa_spk_dart_rcpt *r = &Ctx->SpkDart;
    WDFKEY key;

    if (!Ctx->SpkRcptLock || KeGetCurrentIrql() != PASSIVE_LEVEL || Point >= AA_SDE_POINTS)
        return;
    if (Point == AA_SDE_START) {
        RtlZeroMemory(r, sizeof(*r));
        r->version = AA_SDE_VERSION;
        r->bytes = AA_SDE_BYTES;
        r->seq = Ctx->SpkDmaSeq;
        r->dart_stream = Ctx->Machine->dma.dart_stream;
    } else if (!r->points) {
        return;
    }
    if (Point == AA_SDE_BEFORE_STOP) {
        WdfSpinLockAcquire(Ctx->StreamLock);
        r->running = Ctx->Strm[AA_RT_SPEAKER].Running ? 1u : 0u;
        WdfSpinLockRelease(Ctx->StreamLock);
    }
    r->sample[Point][0] = DartRead(Ctx, AA_DART_REG_ERROR);
    r->sample[Point][1] = DartRead(Ctx, AA_DART_REG_ERROR_ADDR_LO);
    r->sample[Point][2] = DartRead(Ctx, AA_DART_REG_ERROR_ADDR_HI);
    r->points |= 1u << Point;
    if (Point != AA_SDE_AFTER_STOP)
        return;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vDart, r, (ULONG)sizeof(*r));
        WdfRegistryClose(key);
    }
    r->points = 0;
}

/* The jack poll's live publish (PASSIVE, at most once a second): a capture only while the speaker model has
 * hardware access and its link is up; the PCM receipt is published either way. */
VOID AaSpeakerRcptTick(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    BOOLEAN up;

    if (!Ctx->SpkRcptLock || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    up = Ctx->Spk.model.enabled && Ctx->Spk.model.res && Ctx->Spk.model.hw_ok && Ctx->Spk.model.power != AA_PWR_DX &&
         Ctx->Spk.model.fsm.hw != AA_HW_OFF && Ctx->ResourcesValid;
    if (up)
        SpkLinkCapture(Ctx, AA_SLR_PERIODIC); /* under SpkLock: the link cannot go down meanwhile */
    WdfWaitLockRelease(Ctx->SpkLock);
    if (!up)
        SpkRcptPublish(Ctx);
    AaSenseRcptPublish(Ctx); /* sense stage 1: the DPC's analysis, once a second */
}

/* DPC, StreamLock held: the boundary the DMA has just crossed (SpkPcmRcpt v2).  The engine writes ahead of
 * the DMA, and in timer-driven mode its lead can exceed one chunk (EXP2774: 31.7..36.7 ms), so the start of
 * the completed chunk may already hold the next lap: only the window across the boundary is judged, and the
 * lead is measured from the rewrite boundary (AaSprBoundary). */
VOID AaSpeakerPcmChunk(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ AA_STREAM_STATE *S, _In_ ULONG Packet)
{
    uint32_t buf = 0, off = 0, nbuf = 0, noff = 0;
    const volatile uint32_t *next = NULL;

    if (!S->ChunkBytes || Packet >= AA_RT_RING_PACKETS)
        return;
    AaRtDescriptor(S->AcxPackets, Packet, S->PacketBytes, S->ChunkBytes, &buf, &off);
    if (buf >= AA_RT_PACKETS || !S->Packets[buf].Va || (SIZE_T)off + S->ChunkBytes > S->Packets[buf].Bytes)
        return;
    AaRtDescriptor(S->AcxPackets, (Packet + 1u) % AA_RT_RING_PACKETS, S->PacketBytes, S->ChunkBytes, &nbuf, &noff);
    if (nbuf < AA_RT_PACKETS && S->Packets[nbuf].Va && (SIZE_T)noff + S->ChunkBytes <= S->Packets[nbuf].Bytes)
        next = (const volatile uint32_t *)((PUCHAR)S->Packets[nbuf].Va + noff);
#ifdef AA_SPK_SENSE_EVIDENCE
    /* the level sent, for the plausibility check of the sense blocks */
    AaFeedTx(&Ctx->SenseFeed, (const volatile int32_t *)((PUCHAR)S->Packets[buf].Va + off), S->ChunkBytes / AA_FRAME_BYTES,
             KeQueryInterruptTime());
#endif
    AaSprBoundary(&Ctx->SpkPcm, &Ctx->SpkPcmState, (const volatile uint32_t *)((PUCHAR)S->Packets[buf].Va + off), next,
                  S->ChunkBytes / AA_FRAME_BYTES, (uint32_t)S->CompletedPackets);
}

#endif /* AA_SPEAKER_PROTECTION */
