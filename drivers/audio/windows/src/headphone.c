/*
 * AppleAudio: the headphone link = machine-table MCA FE -> port -> codec
 * backend, shared by headphone render (ADMAC TX) and headset-microphone
 * capture (ADMAC RX).  Ordering follows the Asahi DPCM sequence (DESIGN.md 2.3):
 *   link up (first user):  MCA/NCO/codec configure, FE clocks on, codec PLL
 *                          (+ HP unmute only while render is a user)
 *   prepare capture:       MCA RX port/SERDES, codec ASP TX format, ADC power
 *   run:                   SERDES arm (reset + resync), ADMAC start, SERDES enable
 *   pause:                 SERDES disable, ADMAC stop
 *   link down (last user): codec mute (SCLK still running), FE clocks off, port off
 * Both directions run at one link rate; a second user at another rate is refused.
 */
#include "apple_audio_device.h"

static struct aa_link_config HpLink(PAA_DEVICE_CONTEXT Ctx, ULONG Rate)
{
    struct aa_link_config l;

    /* Built only from the machine table; carries the speaker ports as forbidden. */
    if (AaMachineHeadphoneLink(Ctx->Machine, Rate, &l))
        RtlZeroMemory(&l, sizeof(l)); /* invalid link: every plan builder refuses it */
    return l;
}

static NTSTATUS RunBuilt(PAA_DEVICE_CONTEXT Ctx, int Built, const struct aa_plan *Plan)
{
    return Built ? STATUS_NOT_SUPPORTED : AaRunPlan(Ctx, Plan);
}

static ULONG JackUpdateLocked(PAA_DEVICE_CONTEXT Ctx);

NTSTATUS AaHeadphoneProbe(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    UCHAR ab = 0, cd = 0, e = 0;
    NTSTATUS status;
    struct aa_plan plan;

    const struct aa_hp_codec_ops *c = Ctx->Codec;

    /* D0 receipts (H1s EXP2686): each step records the I2C transfers so far; no decision reads them. */
    status = AaCodecRead(Ctx, c->devid_regs[0], &ab);
    AaD0Receipt(Ctx, 410, status);
    if (NT_SUCCESS(status)) {
        status = AaCodecRead(Ctx, c->devid_regs[1], &cd);
        AaD0Receipt(Ctx, 411, status);
    }
    if (NT_SUCCESS(status)) {
        status = AaCodecRead(Ctx, c->devid_regs[2], &e);
        Ctx->DevId = ((ULONG)ab << 16) | ((ULONG)cd << 8) | e;
        AaD0Receipt(Ctx, 412, status);
    }
    if (!NT_SUCCESS(status))
        return status;
    if (c->device_id(ab, cd, e) != c->chip_id) {
        AaD0Receipt(Ctx, 413, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Ctx->CodecPresent = TRUE;
    /* Known state: global power on, blocks off, ASP format, headphone muted. */
    status = RunBuilt(Ctx, c->plan_init(&plan), &plan);
    AaD0Receipt(Ctx, 420, status);
    if (NT_SUCCESS(status)) {
        status = AaHeadphoneMixerMute(Ctx); /* do not rely on the reset default (warm reboot) */
        AaD0Receipt(Ctx, 421, status);
    }
    if (!NT_SUCCESS(status))
        return status;
    /* Tip-sense plug detection (machine table ts_inv), then the initial state
     * (a plugged jack runs headset type detection here). */
    Ctx->JackInserted = FALSE; /* re-read below; HeadsetMic kept while capture is prepared */
    if (AaModelHsDetectAllowed(&Ctx->Model))
        Ctx->HeadsetMic = FALSE;
    status = RunBuilt(Ctx, c->plan_jack_init(Ctx->Machine->hp_codec.ts_inv, &plan), &plan);
    AaD0Receipt(Ctx, 422, status);
    if (NT_SUCCESS(status)) {
        (VOID)JackUpdateLocked(Ctx); /* PROBE runs under LinkLock: lock-held variant */
        AaD0Receipt(Ctx, 423, STATUS_SUCCESS);
    }
    return status;
}

/*
 * Hearing safety (DESIGN.md 2.3a): the headphone mixer is at mute (code 0x3f)
 * whenever no render stream runs.  It leaves mute only in render Run, after
 * the TX SERDES carries DMA data, by a ramp to AaHpTargetDb(user, machine
 * ceiling) and returns to mute first thing in render Pause.  No other code
 * writes the mixer.
 */
static NTSTATUS MixerRamp(PAA_DEVICE_CONTEXT Ctx, int32_t FromDb, int32_t ToDb, uint32_t StepDb, uint32_t StepUs)
{
    struct aa_plan plan;

    return RunBuilt(Ctx, Ctx->Codec->plan_mixer_ramp(FromDb, ToDb, StepDb, StepUs, &plan), &plan);
}

NTSTATUS AaHeadphoneMixerMute(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    return MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, CS42L83_MIXER_MUTE_DB, 1u, 0u);
}

static int32_t HpTargetDb(PAA_DEVICE_CONTEXT Ctx)
{
    return AaHpTargetDb(Ctx->VolumeDbX100, Ctx->Machine->hp_codec.hp_max_db);
}

/* ---------------------------------------------------------------- link -- */

static VOID LinkDown(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;

    if (!Ctx->Codec->plan_mute(&plan))
        (VOID)AaRunPlan(Ctx, &plan); /* SCLK must still run during the clock switch */
    if (!AaMcaPlanTxShutdown(&link, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
}

/* LinkLock held. */
static NTSTATUS LinkAcquire(PAA_DEVICE_CONTEXT Ctx, enum aa_rt_dir Dir, ULONG Rate)
{
    const struct aa_hp_codec_ops *c = Ctx->Codec;
    ULONG bit = 1u << Dir;
    struct aa_link_config link;
    struct aa_plan plan;
    NTSTATUS status;
    ULONG sclk;

    if (Ctx->LinkUsers & bit)
        return STATUS_INVALID_DEVICE_STATE;
    if (Ctx->LinkUsers) {
        if (Rate != Ctx->SampleRate)
            return STATUS_DEVICE_BUSY; /* one link rate for both directions */
        if (Dir == AA_RT_RENDER) {
            status = AaHeadphoneMixerMute(Ctx); /* the ramp in Run raises it */
            if (NT_SUCCESS(status))
                status = RunBuilt(Ctx, c->plan_hp_mute(0, &plan), &plan);
            if (!NT_SUCCESS(status))
                return status;
        }
        Ctx->LinkUsers |= bit;
        return STATUS_SUCCESS;
    }

    link = HpLink(Ctx, Rate);
    sclk = (ULONG)link.bclk_ratio * Rate;
    Ctx->SampleRate = Rate;
    status = RunBuilt(Ctx, AaMcaPlanTxConfigure(&link, &plan), &plan);
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, c->plan_configure(sclk, Rate, AA_HP_CHANNELS, AA_HP_CONTAINER_BYTES, &plan), &plan);
    if (NT_SUCCESS(status))
        status = AaHeadphoneMixerMute(Ctx); /* before any HP power/unmute */
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, AaMcaPlanClocksOn(&link, &plan), &plan);
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, c->plan_unmute(sclk, Rate, &plan), &plan);
    /* Capture alone: clocks and PLL run, the headphone output stays muted. */
    if (NT_SUCCESS(status) && Dir != AA_RT_RENDER)
        status = RunBuilt(Ctx, c->plan_hp_mute(1, &plan), &plan);
    if (!NT_SUCCESS(status)) {
        LinkDown(Ctx);
        return status;
    }
    Ctx->LinkUsers = bit;
    return STATUS_SUCCESS;
}

/* LinkLock held. */
static VOID LinkRelease(PAA_DEVICE_CONTEXT Ctx, enum aa_rt_dir Dir)
{
    struct aa_plan plan;

    if (!(Ctx->LinkUsers & (1u << Dir)))
        return;
    Ctx->LinkUsers &= ~(1u << Dir);
    if (!Ctx->LinkUsers)
        LinkDown(Ctx);
    else if (Dir == AA_RT_RENDER) {
        /* Capture keeps the link; headphones go quiet. */
        (VOID)AaHeadphoneMixerMute(Ctx);
        if (!Ctx->Codec->plan_hp_mute(1, &plan))
            (VOID)AaRunPlan(Ctx, &plan);
    }
}

/* ------------------------------------------------------------- streams -- */
/*
 * Every PnP, power, ACX and work-item callback is one model event
 * (common/apple_audio_dev_model.[ch], exhaustively host-tested) followed by
 * the actions the model lists, executed here under LinkLock one at a time
 * with their results reported back.  Nothing else touches stream hardware,
 * the DART or packet memory - except the DPC, which (at DISPATCH) only stops
 * the data of a faulted channel and flags it; that flag becomes the model's
 * DPC_FAULT event at the next lock acquisition (an edge the test covers).
 */

/* Capture side of the link: MCA RX port/SERDES, codec ASP TX format, ADC power. */
static NTSTATUS CaptureHwUp(PAA_DEVICE_CONTEXT Ctx, ULONG Rate)
{
    const struct aa_hp_codec_ops *c = Ctx->Codec;
    struct aa_link_config link = HpLink(Ctx, Rate);
    struct aa_plan plan;
    NTSTATUS status;

    status = RunBuilt(Ctx, AaMcaPlanRxConfigure(&link, &plan), &plan);
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, c->plan_capture_format(AA_HP_CONTAINER_BYTES, &plan), &plan);
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, c->plan_capture_power_up(&plan), &plan);
    if (!NT_SUCCESS(status) && !c->plan_capture_power_down(&plan))
        (VOID)AaRunPlan(Ctx, &plan);
    return status;
}

/* FSM STOP: render mixer to mute first, DPC off, SERDES stop, channel stop. */
static VOID HwStop(PAA_DEVICE_CONTEXT Ctx, enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;

    if (Dir == AA_RT_RENDER)
        (VOID)AaHeadphoneMixerMute(Ctx);
    WdfSpinLockAcquire(Ctx->StreamLock);
    s->Running = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (!(Dir == AA_RT_CAPTURE ? AaMcaPlanRxStop(&link, &plan) : AaMcaPlanTxStop(&link, &plan)))
        (VOID)AaRunPlan(Ctx, &plan);
    AaAdmacStop(Ctx, s);
}

/* FSM START (the model issues it only with the IRQ enabled and the packets mapped). */
/* Render output path registers read back at Run (receipt only; order fixed for the decoder). */
static const USHORT AaCodecSnapRegs[AA_CODEC_SNAP_N] = {
    CS42L83_PWR_CTL1, CS42L83_HP_CTL, CS42L83_MIXER_CHA_VOL, CS42L83_MIXER_CHB_VOL,
    CS42L83_ASP_CLK_CFG, CS42L83_ASP_FRM_CFG, CS42L83_ASP_RX_DAI0_EN, CS42L83_ASP_RX_DAI0_CH1_AP_RES,
    CS42L83_MCLK_SRC_SEL, CS42L83_PLL_LOCK_STATUS, CS42L83_OSC_SWITCH, CS42L83_FS_RATE_EN,
};

/* Capture path at Run (EXP2745: the Rx receipt had no snapshot).  Order fixed for the decoder. */
static const USHORT AaCodecSnapRegsRx[AA_CODEC_SNAP_N] = {
    CS42L83_PWR_CTL1, CS42L83_ASP_TX_SZ_EN, CS42L83_ASP_TX_CH_EN, CS42L83_ASP_TX_CH_AP_RES,
    CS42L83_ADC_CTL, CS42L83_ADC_VOLUME, CS42L83_ADC_WNF_HPF_CTL, CS42L83_MISC_DET_CTL,
    CS42L83_HS_BIAS_CTL, CS42L83_HSBIAS_SC_AUTOCTL, CS42L83_PLL_LOCK_STATUS, CS42L83_ASP_CLK_CFG,
};

static VOID CodecSnap(PAA_DEVICE_CONTEXT Ctx, AA_STREAM_RECEIPT *R, const USHORT *Regs)
{
    ULONG i;

    for (i = 0; i < AA_CODEC_SNAP_N; i++) {
        UCHAR v = 0xee; /* 0xee = read failed */
        if (!NT_SUCCESS(AaCodecRead(Ctx, Regs[i], &v)))
            v = 0xee;
        R->CodecRegs[i] = v;
    }
}

static NTSTATUS HwStart(PAA_DEVICE_CONTEXT Ctx, enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    BOOLEAN rx = Dir == AA_RT_CAPTURE;
    struct aa_plan plan;
    NTSTATUS status;

    status = RunBuilt(Ctx, rx ? AaMcaPlanRxArm(&link, &plan) : AaMcaPlanTxArm(&link, &plan), &plan);
    AaStreamNote(Ctx, Dir, AA_SS_MCA_ARM, status);
    if (!NT_SUCCESS(status))
        return status;
    /* Channel setup + both descriptor pushes under StreamLock: the DPC can
     * neither drain nor push into a half-written descriptor FIFO. */
    WdfSpinLockAcquire(Ctx->StreamLock);
    InterlockedExchange(&s->ErrPending, 0);
    s->Faulted = FALSE;
    AaPosOnRun(Ctx, s); /* before the DMA starts: RunQpc, hold until the residue passes the last position */
    status = AaAdmacStart(Ctx, s);
    s->Running = NT_SUCCESS(status);
    WdfSpinLockRelease(Ctx->StreamLock);
    AaStreamNote(Ctx, Dir, AA_SS_ADMAC_START, status); /* after the spin lock: the note may write the registry */
    if (NT_SUCCESS(status)) {
        status = RunBuilt(Ctx, rx ? AaMcaPlanRxRun(&link, &plan) : AaMcaPlanTxRun(&link, &plan), &plan);
        AaStreamNote(Ctx, Dir, AA_SS_MCA_RUN, status);
    }
    /* Render: leave mute only now that DMA data reaches the codec (ramp from mute). */
    if (NT_SUCCESS(status) && !rx) {
        status = MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, HpTargetDb(Ctx), 3u, 2000u);
        CodecSnap(Ctx, &s->Rcpt, AaCodecSnapRegs); /* read-only: the output path as it stands after the ramp */
        AaStreamNote(Ctx, Dir, AA_SS_RAMP, status);
    }
    if (NT_SUCCESS(status) && rx) {
        CodecSnap(Ctx, &s->Rcpt, AaCodecSnapRegsRx); /* read-only: the capture path at Run */
        AaStreamReceiptWrite(Ctx, Dir);
    }
    if (!NT_SUCCESS(status))
        HwStop(Ctx, Dir); /* the model records START failed -> faulted, stays PREPARED */
    return status;
}

static VOID Receipt(PAA_DEVICE_CONTEXT Ctx, PCUNICODE_STRING Name, ULONG Value)
{
    WDFKEY key;

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignULong(key, Name, Value);
    WdfRegistryClose(key);
}

/* Executes one model action.  LinkLock held, PASSIVE_LEVEL. */
static NTSTATUS Execute(PAA_DEVICE_CONTEXT Ctx, struct aa_model_act A)
{
    enum aa_rt_dir dir = (enum aa_rt_dir)A.dir;
    AA_STREAM_STATE *s = &Ctx->Strm[dir < AA_RT_DIRS ? dir : 0];
    struct aa_plan plan;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;
    DECLARE_CONST_UNICODE_STRING(vRestTx, L"RestoreFailTx");
    DECLARE_CONST_UNICODE_STRING(vRestRx, L"RestoreFailRx");
    DECLARE_CONST_UNICODE_STRING(vRestSpk, L"RestoreFailSpk");

    /* The speaker direction's FSM actions are the DMA grant, not the headphone link (apple_audio_dev_model.h). */
    if (dir >= AA_RT_HP_DIRS && (A.kind == AA_MA_FSM_PREPARE || A.kind == AA_MA_FSM_START ||
                                 A.kind == AA_MA_FSM_STOP || A.kind == AA_MA_FSM_UNPREPARE)) {
        status = (A.kind == AA_MA_FSM_PREPARE || A.kind == AA_MA_FSM_START) ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
#ifdef AA_SPEAKER_PROTECTION
        status = AaSpeakerDmaAction(Ctx, A.kind);
#endif
        return status;
    }
    switch (A.kind) {
    case AA_MA_PROBE:
        return AaHeadphoneProbe(Ctx);
    case AA_MA_DART_ENABLE:
        return AaDartEnable(Ctx);
    case AA_MA_DART_DISABLE:
        AaDartSuspend(Ctx);
        return STATUS_SUCCESS;
    case AA_MA_DART_FREE:
        AaDartFreeTables(Ctx);
        return STATUS_SUCCESS;
    case AA_MA_MAP:
        for (i = 0; i < AA_RT_PACKETS && NT_SUCCESS(status); i++)
            if (s->Packets[i].Raw) /* a timer-driven stream has one buffer (EXP2739) */
                status = AaDmaMap(Ctx, &s->Packets[i], dir, i);
        if (!NT_SUCCESS(status))
            for (i = 0; i < AA_RT_PACKETS; i++)
                AaDmaUnmap(Ctx, &s->Packets[i], TRUE); /* no half-mapped direction (model: unmapped) */
#ifdef AA_SPEAKER_PROTECTION
        if (NT_SUCCESS(status) && dir == AA_RT_SPEAKER)
            AaSenseMap(Ctx); /* sense stage 1: its chunk buffers with the speaker packets; a failure only disables sense */
#endif
        return status;
    case AA_MA_UNMAP: {
        BOOLEAN mmio = AaModelActionIsMmio(&Ctx->Model, A) ? TRUE : FALSE;
#ifdef AA_SPEAKER_PROTECTION
        if (dir == AA_RT_SPEAKER)
            AaSenseUnmap(Ctx, mmio); /* a running capture stops before its slots go */
#endif
        for (i = 0; i < AA_RT_PACKETS; i++)
            AaDmaUnmap(Ctx, &s->Packets[i], mmio);
        return STATUS_SUCCESS;
    }
    case AA_MA_PK_ALLOC:
        status = AaPacketsAllocate(Ctx, dir);
#ifdef AA_SPEAKER_PROTECTION
        if (NT_SUCCESS(status) && dir == AA_RT_SPEAKER)
            AaSenseAllocate(Ctx);
#endif
        return status;
    case AA_MA_PK_FREE:
#ifdef AA_SPEAKER_PROTECTION
        if (dir == AA_RT_SPEAKER)
            AaSenseFree(Ctx);
#endif
        AaPacketsFree(Ctx, dir);
        return STATUS_SUCCESS;
    case AA_MA_FSM_PREPARE:
        status = LinkAcquire(Ctx, dir, s->Rate);
        if (NT_SUCCESS(status) && dir == AA_RT_CAPTURE) {
            status = CaptureHwUp(Ctx, s->Rate);
            if (!NT_SUCCESS(status))
                LinkRelease(Ctx, dir);
        }
        return status;
    case AA_MA_FSM_START:
        return HwStart(Ctx, dir);
    case AA_MA_FSM_STOP:
        HwStop(Ctx, dir);
        return STATUS_SUCCESS;
    case AA_MA_FSM_UNPREPARE:
        if (dir == AA_RT_CAPTURE && !Ctx->Codec->plan_capture_power_down(&plan))
            (VOID)AaRunPlan(Ctx, &plan);
        LinkRelease(Ctx, dir);
        return STATUS_SUCCESS;
    case AA_MA_HW_OFF:
        return STATUS_SUCCESS; /* bookkeeping: no hardware access after this */
    case AA_MA_RES_UNMAP:
        AaUnmapResources(Ctx);
        return STATUS_SUCCESS;
    case AA_MA_RECEIPT_RESTORE:
        s->RestoreFailures++;
        Receipt(Ctx, dir == AA_RT_RENDER ? &vRestTx : dir == AA_RT_CAPTURE ? &vRestRx : &vRestSpk, s->RestoreFailures);
        return STATUS_SUCCESS;
    default:
        return STATUS_INTERNAL_ERROR;
    }
}

/* LinkLock held: executes the model's actions until settled; returns the first failure. */
static NTSTATUS Drain(PAA_DEVICE_CONTEXT Ctx)
{
    NTSTATUS first = STATUS_SUCCESS, status;
    struct aa_model_act a;
    ULONG guard = 0;

    while ((a = AaModelNext(&Ctx->Model)).kind != AA_MA_NONE && guard++ < 64u) {
        status = Execute(Ctx, a);
        AaModelDone(&Ctx->Model, a, NT_SUCCESS(status));
        if (!NT_SUCCESS(status) && NT_SUCCESS(first))
            first = status;
    }
    return guard >= 64u ? STATUS_INTERNAL_ERROR : first;
}

/* LinkLock held: channel errors the DPC flagged become model events (the DPC
 * already stopped the data; the model's STOP mutes and stops again, idempotent). */
static VOID TakeDpcFaults(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_model_ev e;
    ULONG d;

    for (d = 0; d < AA_RT_DIRS; d++) {
        BOOLEAN fault;
        WdfSpinLockAcquire(Ctx->StreamLock);
        fault = Ctx->Strm[d].Faulted;
        Ctx->Strm[d].Faulted = FALSE;
        WdfSpinLockRelease(Ctx->StreamLock);
        if (fault) {
            e.kind = AA_ME_DPC_FAULT;
            e.dir = (uint8_t)d;
            e.id = 0;
            (VOID)AaModelEvent(&Ctx->Model, &e);
        }
    }
}

/* LinkLock held.  One event: refused -> STATUS_INVALID_DEVICE_STATE (BUSY for
 * CREATE/ALLOC); a taken DPC fault is drained and the event resubmitted. */
static NTSTATUS ModelEventLocked(PAA_DEVICE_CONTEXT Ctx, enum aa_model_event Kind, enum aa_rt_dir Dir, ULONG Id)
{
    struct aa_model_ev e;
    NTSTATUS status = STATUS_SUCCESS;
    int r, guard = 0;

    e.kind = (uint8_t)Kind;
    e.dir = (uint8_t)Dir;
    e.id = (uint8_t)Id;
    TakeDpcFaults(Ctx);
    while ((r = AaModelEvent(&Ctx->Model, &e)) == 1 && guard++ < 4)
        (VOID)Drain(Ctx);
    if (r != 0)
        return (Kind == AA_ME_CREATE || Kind == AA_ME_ALLOC) ? STATUS_DEVICE_BUSY : STATUS_INVALID_DEVICE_STATE;
    status = Drain(Ctx);
    return status;
}

/*
 * Receipt for the sleep/resume sheet (AUDIO-H3), written at power and cleanup
 * events (PASSIVE, LinkLock held) under Device Parameters:
 *   ModelEvents     REG_BINARY ULONG[AA_ME_COUNT], accepted events by enum aa_model_event
 *   ModelState      REG_BINARY struct aa_dev_model (byte layout pinned by the host test)
 *   CleanupDeferred REG_DWORD  stream cleanups that ran above PASSIVE_LEVEL
 */
static VOID ModelReceiptLocked(PAA_DEVICE_CONTEXT Ctx)
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(vEv, L"ModelEvents");
    DECLARE_CONST_UNICODE_STRING(vSt, L"ModelState");
    DECLARE_CONST_UNICODE_STRING(vCd, L"CleanupDeferred");

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignValue(key, &vEv, REG_BINARY, sizeof(Ctx->ModelEventCount), Ctx->ModelEventCount);
    (VOID)WdfRegistryAssignValue(key, &vSt, REG_BINARY, sizeof(Ctx->Model), &Ctx->Model);
    (VOID)WdfRegistryAssignULong(key, &vCd, (ULONG)Ctx->CleanupDeferred);
    WdfRegistryClose(key);
}

/* The one entry point for every callback.  PASSIVE_LEVEL. */
NTSTATUS AaModelSubmit(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_model_event Kind, _In_ enum aa_rt_dir Dir,
                       _In_ ULONG Id)
{
    NTSTATUS status;

    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    if (Kind == AA_ME_PREPARE && Dir == AA_RT_CAPTURE && !(Ctx->JackInserted && Ctx->HeadsetMic)) {
        WdfWaitLockRelease(Ctx->LinkLock);
        return STATUS_DEVICE_NOT_CONNECTED; /* no headset microphone detected */
    }
    if (Kind == AA_ME_PREPARE && Ctx->Model.d[Dir].fsm.acx == AA_ACX_STOP) {
        /* Packet numbering restarts only here (Stop -> Pause), never on Pause -> Run. */
        WdfSpinLockAcquire(Ctx->StreamLock);
        Ctx->Strm[Dir].CompletedPackets = 0;
        Ctx->Strm[Dir].LastCompletionQpc = 0;
        AaPosReset(&Ctx->Strm[Dir]); /* position state + PosRcpt restart with the packet numbering */
        WdfSpinLockRelease(Ctx->StreamLock);
    }
    status = ModelEventLocked(Ctx, Kind, Dir, Id);
    if (status != STATUS_INVALID_DEVICE_STATE && status != STATUS_DEVICE_BUSY && (ULONG)Kind < AA_ME_COUNT)
        Ctx->ModelEventCount[Kind]++;
    if (Kind == AA_ME_D0_ENTRY || Kind == AA_ME_POST_IRQ || Kind == AA_ME_PRE_IRQ || Kind == AA_ME_D0_EXIT ||
        Kind == AA_ME_CLEANUP || Kind == AA_ME_PREPARE_HW)
        ModelReceiptLocked(Ctx);
    if (Kind == AA_ME_RUN && !NT_SUCCESS(status)) {
        /* ACX keeps the stream in PAUSE when Run fails: follow it, so a later
         * power cycle cannot start a stream ACX believes paused. */
        (VOID)ModelEventLocked(Ctx, AA_ME_PAUSE, Dir, Id);
    }
    WdfWaitLockRelease(Ctx->LinkLock);
    return status;
}

/* Passive follow-up of an ADMAC channel error: the model event (mute + stop under
 * LinkLock) and the receipt AdmacErrTx/AdmacErrRx under Device Parameters. */
VOID AaFaultWork(_In_ WDFWORKITEM WorkItem)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    DECLARE_CONST_UNICODE_STRING(vTx, L"AdmacErrTx");
    DECLARE_CONST_UNICODE_STRING(vRx, L"AdmacErrRx");

    (VOID)AaModelSubmit(ctx, AA_ME_FAULT_WORK, AA_RT_RENDER, 0);
    Receipt(ctx, &vTx, ctx->Strm[AA_RT_RENDER].AdmacErrors);
    Receipt(ctx, &vRx, ctx->Strm[AA_RT_CAPTURE].AdmacErrors);
#ifdef AA_SPEAKER_PROTECTION
    {
        DECLARE_CONST_UNICODE_STRING(vSpk, L"AdmacErrSpk");
        AaSpeakerFaultWork(ctx); /* the speaker model's DMA_FAULT (its own lock, after LinkLock is released) */
        Receipt(ctx, &vSpk, ctx->Strm[AA_RT_SPEAKER].AdmacErrors);
    }
#endif
}

/* ------------------------------------------------------- jack / headset -- */

/* Receipt of the last headset detection under the devnode's Device Parameters
 * key (HsDetStatus = raw HS_DET_STATUS, HsDetResult = NTSTATUS, HsMic = 0/1).
 * Same in every build; read by the AUDIO-M1 sheet. */
static VOID HsReceipt(PAA_DEVICE_CONTEXT Ctx, NTSTATUS Result)
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(vStatus, L"HsDetStatus");
    DECLARE_CONST_UNICODE_STRING(vResult, L"HsDetResult");
    DECLARE_CONST_UNICODE_STRING(vMic, L"HsMic");

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignULong(key, &vStatus, Ctx->HsDetStatus);
    (VOID)WdfRegistryAssignULong(key, &vResult, (ULONG)Result);
    (VOID)WdfRegistryAssignULong(key, &vMic, Ctx->HeadsetMic ? 1u : 0u);
    WdfRegistryClose(key);
}

/* Headset type detection on plug (LinkLock held).  Fail closed: any error or
 * a timeout means no microphone; headphone playback is unaffected. */
static VOID HsDetect(PAA_DEVICE_CONTEXT Ctx)
{
    const struct aa_hp_codec_ops *c = Ctx->Codec;
    const struct aa_codec_desc *d = &Ctx->Machine->hp_codec;
    struct aa_plan plan;
    UCHAR st = 0;
    NTSTATUS status;

    Ctx->HeadsetMic = FALSE;
    status = RunBuilt(Ctx, c->plan_hs_detect_start(d->hsbias_ramp_ms * 1000u, d->hsdet_timeout_ms * 1000u, &plan),
                      &plan);
    if (NT_SUCCESS(status))
        status = AaCodecRead(Ctx, c->hs_det_status_reg, &st);
    if (!c->plan_hs_detect_finish(&plan))
        (VOID)AaRunPlan(Ctx, &plan);
    Ctx->HsDetStatus = st;
    if (NT_SUCCESS(status) && c->hs_has_mic(st)) {
        Ctx->HeadsetMic = TRUE;
    } else if (!c->plan_hs_bias_off(&plan)) {
        (VOID)AaRunPlan(Ctx, &plan);
    }
    HsReceipt(Ctx, status);
}

/* LinkLock held.  Returns bit 0: jack state changed, bit 1: mic presence changed. */
static ULONG JackUpdateLocked(PAA_DEVICE_CONTEXT Ctx)
{
    UCHAR status = 0;
    BOOLEAN mic;
    int state;

    if (!Ctx->Codec)
        return 0;
    if (!NT_SUCCESS(AaCodecRead(Ctx, Ctx->Codec->jack_status_reg, &status))) {
        /* Receipt (EXP2739: an unplug that was likely missed): poll errors keep the state. */
        if (++Ctx->JackRcpt.PollErrors <= 16u || (Ctx->JackRcpt.PollErrors & 63u) == 0)
            AaJackReceiptWrite(Ctx);
        return 0;
    }
    Ctx->JackRcpt.LastRaw = status;
    state = Ctx->Codec->jack_state(status);
    if (state < 0) {
        if (++Ctx->JackRcpt.TransitionReads <= 16u || (Ctx->JackRcpt.TransitionReads & 63u) == 0)
            AaJackReceiptWrite(Ctx);
        return 0; /* transition: keep the last stable state */
    }
    if ((state != 0) == (Ctx->JackInserted != FALSE))
        return 0;
    if (state)
        Ctx->JackRcpt.RawAtPlug = status;
    else
        Ctx->JackRcpt.RawAtUnplug = status;
    Ctx->JackRcpt.Changes++;
    Ctx->JackRcpt.LastChangeTime = KeQueryInterruptTime();
    AaJackReceiptWrite(Ctx);
    mic = Ctx->HeadsetMic;
    Ctx->JackInserted = state ? TRUE : FALSE;
    if (Ctx->JackInserted && AaModelHsDetectAllowed(&Ctx->Model)) {
        HsDetect(Ctx);
    } else if (Ctx->JackInserted) {
        /* Capture prepared (also across Dx): keep the last detection, do not
         * rewrite bias/DAC controls under a prepared ADC (review N5). */
    } else {
        struct aa_plan plan;
        Ctx->HeadsetMic = FALSE;
        if (!Ctx->Codec->plan_hs_bias_off(&plan))
            (VOID)AaRunPlan(Ctx, &plan);
    }
    return 1u | (mic != Ctx->HeadsetMic ? 2u : 0u);
}

static VOID AaJackRead(PAA_DEVICE_CONTEXT Ctx)
{
    ULONG changed;

    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    /* Only with hardware accessible (the model's D0 window). */
    changed = (Ctx->Model.res && Ctx->Model.hw_ok) ? JackUpdateLocked(Ctx) : 0;
    WdfWaitLockRelease(Ctx->LinkLock);
    if ((changed & 1u) && Ctx->Jack)
        AcxJackChangeStateNotification(Ctx->Jack);
    if ((changed & 2u) && Ctx->MicJack)
        AcxJackChangeStateNotification(Ctx->MicJack);
}

/*
 * Jack poll timer (review audio-0160 #2): the callback re-arms itself only while
 * JackPollEnabled, checked under JackLock, so AaJackPollStop (flag off under the
 * same lock, then WdfTimerStop with wait) leaves no queued or running callback.
 */
VOID AaJackPollTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));

    if (!ctx->Machine || !ctx->JackPollEnabled)
        return;
    AaJackRead(ctx);
    /* Live receipts (0.1.12.11, after EXP2748: a running stream published nothing for 17 minutes): every 2nd poll
     * (1 s at 500 ms), PASSIVE_LEVEL, two registry values per running direction. */
    if (++ctx->LiveTick % 2u == 0) {
        ULONG d;
        for (d = 0; d < AA_RT_DIRS; d++) {
            BOOLEAN run;
            WdfSpinLockAcquire(ctx->StreamLock);
            run = ctx->Strm[d].Running;
            if (run)
                ctx->Strm[d].Pos.LivePublishes++;
            WdfSpinLockRelease(ctx->StreamLock);
            if (run)
                AaStreamReceiptWrite(ctx, (enum aa_rt_dir)d);
        }
#ifdef AA_SPEAKER_PROTECTION
        AaSpeakerGuardReceipt(ctx);
#endif
#ifdef AA_SPEAKER_PROTECTION
        AaSpeakerRcptTick(ctx); /* SpkLinkRcpt / SpkPcmRcpt at most once a second (reads only) */
#endif
    }
    WdfWaitLockAcquire(ctx->JackLock, NULL);
    if (ctx->JackPollEnabled)
        WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(ctx->Machine->hp_codec.jack_poll_ms));
    WdfWaitLockRelease(ctx->JackLock);
}

VOID AaJackPollStart(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    WdfWaitLockAcquire(Ctx->JackLock, NULL);
    Ctx->JackPollEnabled = TRUE;
    WdfTimerStart(Ctx->JackTimer, WDF_REL_TIMEOUT_IN_MS(Ctx->Machine->hp_codec.jack_poll_ms));
    WdfWaitLockRelease(Ctx->JackLock);
}

VOID AaJackPollStop(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    WdfWaitLockAcquire(Ctx->JackLock, NULL);
    Ctx->JackPollEnabled = FALSE;
    WdfWaitLockRelease(Ctx->JackLock);
    WdfTimerStop(Ctx->JackTimer, TRUE); /* cancels a queued re-arm, waits for a running callback */
}
