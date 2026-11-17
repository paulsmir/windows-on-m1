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
    if (Ctx->LinkSuspended)
        return; /* hardware already down (D0Exit); Resume restores only the remaining users */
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

NTSTATUS AaHeadphoneStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir, _In_ ULONG SampleRate)
{
    AA_STREAM_STATE *s = &Ctx->Strm[Dir];
    NTSTATUS status;

    if (!Ctx->CodecPresent || s->Prepared)
        return STATUS_INVALID_DEVICE_STATE;
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    if (Dir == AA_RT_CAPTURE && !(Ctx->JackInserted && Ctx->HeadsetMic)) {
        WdfWaitLockRelease(Ctx->LinkLock);
        return STATUS_DEVICE_NOT_CONNECTED; /* no headset microphone detected */
    }
    status = Ctx->LinkSuspended ? STATUS_DEVICE_NOT_READY : LinkAcquire(Ctx, Dir, SampleRate);
    if (NT_SUCCESS(status) && Dir == AA_RT_CAPTURE) {
        status = CaptureHwUp(Ctx, SampleRate);
        if (!NT_SUCCESS(status))
            LinkRelease(Ctx, Dir);
    }
    if (NT_SUCCESS(status)) {
        /* Packet numbering restarts only here (Stop -> Pause), never on Pause -> Run. */
        s->CompletedPackets = 0;
        s->LastCompletionQpc = 0;
        s->Faulted = FALSE;
        s->ResumeRunning = FALSE;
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
    InterlockedExchange(&s->ErrPending, 0);
    s->Faulted = FALSE;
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

    s->ResumeRunning = FALSE; /* an ACX Pause during Dx cancels the restore */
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
    s->ResumeRunning = FALSE;
    if (Dir == AA_RT_CAPTURE && !Ctx->LinkSuspended && !Ctx->Codec->plan_capture_power_down(&plan))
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

/*
 * D0Exit (review audio-0160 #1/#4): hardware off, logical stream state KEPT.
 * MS Learn (acx-device-enumeration): after D0Entry "ACX Moves the streams (if
 * any) to their previous state before the device was powered down"; the docs
 * do not say whether ACX pauses/releases streams before D0Exit.  This works
 * either way: streams ACX already paused/released are untouched here; streams
 * still running/prepared are stopped in hardware now and restored by
 * AaHeadphoneResume, so a later ACX Run/Pause/Release finds a consistent state.
 */
VOID AaHeadphoneSuspend(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;
    ULONG d;

    if (!Ctx->ResourcesValid)
        return;
    for (d = AA_RT_DIRS; d-- > 0;) {
        if (Ctx->Strm[d].Running) {
            AaHeadphoneStreamPause(Ctx, (enum aa_rt_dir)d); /* mutes the mixer first (render) */
            Ctx->Strm[d].ResumeRunning = TRUE;
        }
    }
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    if (Ctx->LinkUsers && !Ctx->LinkSuspended) {
        if ((Ctx->LinkUsers & (1u << AA_RT_CAPTURE)) && !Ctx->Codec->plan_capture_power_down(&plan))
            (VOID)AaRunPlan(Ctx, &plan);
        LinkDown(Ctx);
        Ctx->LinkSuspended = TRUE;
    }
    WdfWaitLockRelease(Ctx->LinkLock);
}

/* D0Entry, after the probe: bring back the link for the kept users, then the
 * streams that were running.  On failure the prepared state is dropped (ACX Run
 * then fails cleanly instead of running on a dead link). */
NTSTATUS AaHeadphoneResume(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG users, d;

    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    users = Ctx->LinkSuspended ? Ctx->LinkUsers : 0;
    Ctx->LinkSuspended = FALSE;
    if (users) {
        Ctx->LinkUsers = 0;
        if (users & (1u << AA_RT_RENDER))
            status = LinkAcquire(Ctx, AA_RT_RENDER, Ctx->SampleRate);
        if (NT_SUCCESS(status) && (users & (1u << AA_RT_CAPTURE))) {
            status = LinkAcquire(Ctx, AA_RT_CAPTURE, Ctx->SampleRate);
            if (NT_SUCCESS(status))
                status = CaptureHwUp(Ctx, Ctx->SampleRate);
        }
        if (!NT_SUCCESS(status)) {
            if (Ctx->LinkUsers)
                LinkDown(Ctx);
            Ctx->LinkUsers = 0;
            for (d = 0; d < AA_RT_DIRS; d++) {
                Ctx->Strm[d].Prepared = FALSE;
                Ctx->Strm[d].ResumeRunning = FALSE;
            }
        }
    }
    WdfWaitLockRelease(Ctx->LinkLock);
    for (d = 0; d < AA_RT_DIRS; d++) {
        if (Ctx->Strm[d].ResumeRunning) {
            Ctx->Strm[d].ResumeRunning = FALSE;
            if (Ctx->Strm[d].Prepared)
                (VOID)AaHeadphoneStreamRun(Ctx, (enum aa_rt_dir)d); /* ramps from mute (render) */
        }
    }
    return status;
}

/* Passive follow-up of an ADMAC channel error (the DPC already stopped the data):
 * mixer to mute and a receipt AdmacErrTx/AdmacErrRx under Device Parameters. */
VOID AaFaultWork(_In_ WDFWORKITEM WorkItem)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(vTx, L"AdmacErrTx");
    DECLARE_CONST_UNICODE_STRING(vRx, L"AdmacErrRx");

    if (ctx->Strm[AA_RT_RENDER].Faulted)
        (VOID)AaHeadphoneMixerMute(ctx);
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignULong(key, &vTx, ctx->Strm[AA_RT_RENDER].AdmacErrors);
    (VOID)WdfRegistryAssignULong(key, &vRx, ctx->Strm[AA_RT_CAPTURE].AdmacErrors);
    WdfRegistryClose(key);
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
    if (Ctx->JackInserted && !Ctx->Strm[AA_RT_CAPTURE].Running) {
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
    AaJackRead(ctx, TRUE);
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
