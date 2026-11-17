/*
 * AppleAudio: headphone link = machine-table MCA FE -> port -> codec backend.
 * Ordering follows the Asahi DPCM sequence (DESIGN.md 2.3):
 *   prepare: MCA/NCO/codec configure, FE clocks on, codec PLL + unmute
 *   run:     SERDES arm (reset + resync), ADMAC start, SERDES enable
 *   pause:   SERDES disable, ADMAC stop
 *   release: codec mute (SCLK still running), FE clocks off, port off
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
    if (c->plan_init(&plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    /* Tip-sense plug detection (machine table ts_inv), then the initial state. */
    if (c->plan_jack_init(Ctx->Machine->hp_codec.ts_inv, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (NT_SUCCESS(status))
        AaJackRead(Ctx, FALSE);
    return status;
}

NTSTATUS AaHeadphoneApplyVolume(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    LONG db = Ctx->VolumeDbX100 >= 0 ? 0 : -((-Ctx->VolumeDbX100 + 99) / 100); /* toward attenuation */
    UCHAR reg = (UCHAR)Ctx->Codec->mixer_reg(Ctx->Muted ? -1000 : db);
    NTSTATUS status = AaCodecWrite(Ctx, Ctx->Codec->mixer_regs[0], reg);

    if (NT_SUCCESS(status))
        status = AaCodecWrite(Ctx, Ctx->Codec->mixer_regs[1], reg);
    return status;
}

NTSTATUS AaHeadphoneStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG SampleRate)
{
    struct aa_link_config link = HpLink(Ctx, SampleRate);
    struct aa_plan plan;
    NTSTATUS status;
    ULONG sclk = (ULONG)link.bclk_ratio * SampleRate;

    if (!Ctx->CodecPresent || Ctx->StreamPrepared)
        return STATUS_INVALID_DEVICE_STATE;
    if (AaMcaPlanTxConfigure(&link, &plan))
        return STATUS_NOT_SUPPORTED;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    if (Ctx->Codec->plan_configure(sclk, SampleRate, 2, 4, &plan))
        return STATUS_NOT_SUPPORTED;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    status = AaHeadphoneApplyVolume(Ctx);
    if (!NT_SUCCESS(status))
        return status;
    if (AaMcaPlanClocksOn(&link, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    if (Ctx->Codec->plan_unmute(sclk, SampleRate, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status)) {
        AaHeadphoneQuiesce(Ctx);
        return status;
    }
    Ctx->SampleRate = SampleRate;
    Ctx->StreamPrepared = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS AaHeadphoneStreamRun(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;
    NTSTATUS status;

    if (!Ctx->StreamPrepared)
        return STATUS_INVALID_DEVICE_STATE;
    if (AaMcaPlanTxArm(&link, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->StreamRunning = TRUE;
    WdfSpinLockRelease(Ctx->StreamLock);
    status = AaAdmacStart(Ctx);
    if (!NT_SUCCESS(status)) {
        AaHeadphoneStreamPause(Ctx);
        return status;
    }
    if (AaMcaPlanTxRun(&link, &plan))
        return STATUS_INTERNAL_ERROR;
    return AaRunPlan(Ctx, &plan);
}

VOID AaHeadphoneStreamPause(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;

    if (!AaMcaPlanTxStop(&link, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    AaAdmacStop(Ctx);
    WdfSpinLockAcquire(Ctx->StreamLock);
    Ctx->StreamRunning = FALSE;
    WdfSpinLockRelease(Ctx->StreamLock);
}

VOID AaHeadphoneStreamRelease(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_link_config link = HpLink(Ctx, Ctx->SampleRate);
    struct aa_plan plan;

    if (!Ctx->StreamPrepared)
        return;
    if (!Ctx->Codec->plan_mute(&plan))
        (VOID)AaRunPlan(Ctx, &plan); /* SCLK must still run during the clock switch */
    if (!AaMcaPlanTxShutdown(&link, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    Ctx->StreamPrepared = FALSE;
}

VOID AaHeadphoneQuiesce(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    if (!Ctx->ResourcesValid)
        return;
    if (Ctx->StreamRunning)
        AaHeadphoneStreamPause(Ctx);
    if (Ctx->StreamPrepared)
        AaHeadphoneStreamRelease(Ctx);
}

static VOID AaJackRead(PAA_DEVICE_CONTEXT Ctx, BOOLEAN Notify)
{
    UCHAR status = 0;
    int state;

    if (!Ctx->Codec || !NT_SUCCESS(AaCodecRead(Ctx, Ctx->Codec->jack_status_reg, &status)))
        return;
    state = Ctx->Codec->jack_state(status);
    if (state < 0)
        return; /* transition: keep the last stable state */
    if ((state != 0) != (Ctx->JackInserted != FALSE)) {
        Ctx->JackInserted = state ? TRUE : FALSE;
        if (Notify && Ctx->Jack)
            AcxJackChangeStateNotification(Ctx->Jack);
    }
}

VOID AaJackPollTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));

    if (!ctx->Machine)
        return;
    AaJackRead(ctx, TRUE);
    WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(ctx->Machine->hp_codec.jack_poll_ms));
}
