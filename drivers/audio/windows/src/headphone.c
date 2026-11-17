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

static VOID AaJackRead(PAA_DEVICE_CONTEXT Ctx, BOOLEAN Notify);

NTSTATUS AaHeadphoneProbe(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    UCHAR ab = 0, cd = 0, e = 0;
    NTSTATUS status;
    struct aa_plan plan;

    const struct aa_hp_codec_ops *c = Ctx->Codec;

    status = AaCodecRead(Ctx, c->devid_regs[0], &ab);
    if (NT_SUCCESS(status))
        status = AaCodecRead(Ctx, c->devid_regs[1], &cd);
    if (NT_SUCCESS(status))
        status = AaCodecRead(Ctx, c->devid_regs[2], &e);
    if (!NT_SUCCESS(status))
        return status;
    if (c->device_id(ab, cd, e) != c->chip_id)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Ctx->CodecPresent = TRUE;
    /* Known state: global power on, blocks off, ASP format, headphone muted. */
    status = RunBuilt(Ctx, c->plan_init(&plan), &plan);
    if (NT_SUCCESS(status))
        status = AaHeadphoneMixerMute(Ctx); /* do not rely on the reset default (warm reboot) */
    if (!NT_SUCCESS(status))
        return status;
    /* Tip-sense plug detection (machine table ts_inv), then the initial state
     * (a plugged jack runs headset type detection here). */
    Ctx->JackInserted = FALSE;
    Ctx->HeadsetMic = FALSE;
    status = RunBuilt(Ctx, c->plan_jack_init(Ctx->Machine->hp_codec.ts_inv, &plan), &plan);
    if (NT_SUCCESS(status))
        AaJackRead(Ctx, FALSE);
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

NTSTATUS AaHeadphoneStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir, _In_ ULONG SampleRate)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    const struct aa_hp_codec_ops *c = Ctx->Codec;
    struct aa_link_config link;
    struct aa_plan plan;
    NTSTATUS status;

    if (!Ctx->CodecPresent || s->Prepared)
        return STATUS_INVALID_DEVICE_STATE;
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    if (Dir == AA_RT_CAPTURE && !(Ctx->JackInserted && Ctx->HeadsetMic)) {
        WdfWaitLockRelease(Ctx->LinkLock);
        return STATUS_DEVICE_NOT_CONNECTED; /* no headset microphone detected */
    }
    status = LinkAcquire(Ctx, Dir, SampleRate);
    if (NT_SUCCESS(status) && Dir == AA_RT_CAPTURE) {
        link = HpLink(Ctx, SampleRate);
        status = RunBuilt(Ctx, AaMcaPlanRxConfigure(&link, &plan), &plan);
        if (NT_SUCCESS(status))
            status = RunBuilt(Ctx, c->plan_capture_format(AA_HP_CONTAINER_BYTES, &plan), &plan);
        if (NT_SUCCESS(status))
            status = RunBuilt(Ctx, c->plan_capture_power_up(&plan), &plan);
        if (!NT_SUCCESS(status)) {
            if (!c->plan_capture_power_down(&plan))
                (VOID)AaRunPlan(Ctx, &plan);
            LinkRelease(Ctx, Dir);
        }
    }
    if (NT_SUCCESS(status)) {
        /* Packet numbering restarts only here (Stop -> Pause), never on Pause -> Run. */
        s->CompletedPackets = 0;
        s->LastCompletionQpc = 0;
        s->Prepared = TRUE;
    }
    WdfWaitLockRelease(Ctx->LinkLock);
    return status;
}

NTSTATUS AaHeadphoneStreamRun(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    BOOLEAN rx = Dir == AA_RT_CAPTURE;
    struct aa_plan plan;
    NTSTATUS status;

    if (!s->Prepared)
        return STATUS_INVALID_DEVICE_STATE;
    status = RunBuilt(Ctx, rx ? AaMcaPlanRxArm(&link, &plan) : AaMcaPlanTxArm(&link, &plan), &plan);
    if (!NT_SUCCESS(status))
        return status;
    /* Channel setup + both descriptor pushes under StreamLock: the DPC can
     * neither drain nor push into a half-written descriptor FIFO. */
    WdfSpinLockAcquire(Ctx->StreamLock);
    status = AaAdmacStart(Ctx, s);
    s->Running = NT_SUCCESS(status);
    WdfSpinLockRelease(Ctx->StreamLock);
    if (NT_SUCCESS(status))
        status = RunBuilt(Ctx, rx ? AaMcaPlanRxRun(&link, &plan) : AaMcaPlanTxRun(&link, &plan), &plan);
    /* Render: leave mute only now that DMA data reaches the codec (3 dB / 2 ms). */
    if (NT_SUCCESS(status) && !rx)
        status = MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, HpTargetDb(Ctx), 3u, 2000u);
    if (!NT_SUCCESS(status))
        AaHeadphoneStreamPause(Ctx, Dir);
    return status;
}

VOID AaHeadphoneStreamPause(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;

    /* Render: mixer to mute before the data stops (no click, no stale level on the next Run). */
    if (Dir == AA_RT_RENDER)
        (VOID)AaHeadphoneMixerMute(Ctx);
    /* DPC stops draining/pushing before the channel is torn down. */
    WdfSpinLockAcquire(Ctx->StreamLock);
    s->Running = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
    if (!(Dir == AA_RT_CAPTURE ? AaMcaPlanRxStop(&link, &plan) : AaMcaPlanTxStop(&link, &plan)))
        (VOID)AaRunPlan(Ctx, &plan);
    AaAdmacStop(Ctx, s);
}

VOID AaHeadphoneStreamRelease(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    struct aa_plan plan;

    if (!s->Prepared)
        return;
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    if (Dir == AA_RT_CAPTURE && !Ctx->Codec->plan_capture_power_down(&plan))
        (VOID)AaRunPlan(Ctx, &plan);
    LinkRelease(Ctx, Dir);
    s->Prepared = FALSE;
    WdfWaitLockRelease(Ctx->LinkLock);
}

VOID AaHeadphoneQuiesce(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG d;

    if (!Ctx->ResourcesValid)
        return;
    /* Capture first: the render stream may be the last link user. */
    for (d = AA_RT_DIRS; d-- > 0;) {
        if (Ctx->Strm[d].Running)
            AaHeadphoneStreamPause(Ctx, (enum aa_rt_dir)d);
        if (Ctx->Strm[d].Prepared)
            AaHeadphoneStreamRelease(Ctx, (enum aa_rt_dir)d);
    }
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

static VOID AaJackRead(PAA_DEVICE_CONTEXT Ctx, BOOLEAN Notify)
{
    UCHAR status = 0;
    BOOLEAN mic;
    int state;

    if (!Ctx->Codec || !NT_SUCCESS(AaCodecRead(Ctx, Ctx->Codec->jack_status_reg, &status)))
        return;
    state = Ctx->Codec->jack_state(status);
    if (state < 0)
        return; /* transition: keep the last stable state */
    if ((state != 0) == (Ctx->JackInserted != FALSE))
        return;
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    mic = Ctx->HeadsetMic;
    Ctx->JackInserted = state ? TRUE : FALSE;
    if (Ctx->JackInserted && !Ctx->Strm[AA_RT_CAPTURE].Prepared) {
        HsDetect(Ctx);
    } else if (!Ctx->JackInserted) {
        struct aa_plan plan;
        Ctx->HeadsetMic = FALSE;
        if (!Ctx->Codec->plan_hs_bias_off(&plan))
            (VOID)AaRunPlan(Ctx, &plan);
    }
    WdfWaitLockRelease(Ctx->LinkLock);
    if (Notify && Ctx->Jack)
        AcxJackChangeStateNotification(Ctx->Jack);
    if (Notify && Ctx->MicJack && mic != Ctx->HeadsetMic)
        AcxJackChangeStateNotification(Ctx->MicJack);
}

VOID AaJackPollTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));

    if (!ctx->Machine)
        return;
    AaJackRead(ctx, TRUE);
    WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(ctx->Machine->hp_codec.jack_poll_ms));
}
