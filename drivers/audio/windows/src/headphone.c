/*
 * AppleAudio: headphone link = MCA FE cluster 0 -> port 2 -> CS42L83.
 * Ordering follows the Asahi DPCM sequence (DESIGN.md 2.3):
 *   prepare: MCA/NCO/codec configure, FE clocks on, codec PLL + unmute
 *   run:     SERDES arm (reset + resync), ADMAC start, SERDES enable
 *   pause:   SERDES disable, ADMAC stop
 *   release: codec mute (SCLK still running), FE clocks off, port off
 */
#include "apple_audio_device.h"

static struct aa_link_config HpLink(ULONG Rate)
{
    struct aa_link_config l;

    RtlZeroMemory(&l, sizeof(l));
    l.fe_cluster = (uint8_t)J313_AUDIO_HP_FE_CLUSTER;
    l.be_port = (uint8_t)J313_AUDIO_HP_BE_PORT;
    l.channels = 2;
    l.slots = 2;
    l.slot_width = (uint8_t)J313_AUDIO_HP_SLOT_WIDTH;
    l.sample_width = 32; /* Windows 24-in-32 / 32-bit containers are MSB aligned: no pad */
    l.bclk_ratio = (uint16_t)J313_AUDIO_HP_BCLK_RATIO;
    l.sample_rate = Rate;
    l.slot_mask = 0x3;
    l.nco_fin_hz = J313_AUDIO_NCO_REF_HZ;
    return l;
}

NTSTATUS AaHeadphoneProbe(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    UCHAR ab = 0, cd = 0, e = 0;
    NTSTATUS status;
    struct aa_plan plan;

    status = AaCodecRead(Ctx, CS42L83_DEVID_AB, &ab);
    if (NT_SUCCESS(status))
        status = AaCodecRead(Ctx, CS42L83_DEVID_CD, &cd);
    if (NT_SUCCESS(status))
        status = AaCodecRead(Ctx, CS42L83_DEVID_E, &e);
    if (!NT_SUCCESS(status))
        return status;
    if (Cs42l83DeviceId(ab, cd, e) != CS42L83_CHIP_ID)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Ctx->CodecPresent = TRUE;
    /* Known state: global power on, blocks off, ASP format, headphone muted. */
    if (Cs42l83PlanInit(&plan))
        return STATUS_INTERNAL_ERROR;
    return AaRunPlan(Ctx, &plan);
}

NTSTATUS AaHeadphoneApplyVolume(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    LONG db = Ctx->VolumeDbX100 >= 0 ? 0 : -((-Ctx->VolumeDbX100 + 99) / 100); /* toward attenuation */
    UCHAR reg = (UCHAR)Cs42l83MixerVolumeReg(Ctx->Muted ? -63 : db);
    NTSTATUS status = AaCodecWrite(Ctx, CS42L83_MIXER_CHA_VOL, reg);

    if (NT_SUCCESS(status))
        status = AaCodecWrite(Ctx, CS42L83_MIXER_CHB_VOL, reg);
    return status;
}

NTSTATUS AaHeadphoneStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG SampleRate)
{
    struct aa_link_config link = HpLink(SampleRate);
    struct aa_plan plan;
    NTSTATUS status;
    ULONG sclk = (ULONG)J313_AUDIO_HP_BCLK_RATIO * SampleRate;

    if (!Ctx->CodecPresent || Ctx->StreamPrepared)
        return STATUS_INVALID_DEVICE_STATE;
    Ctx->PllRow = Cs42l83FindPllRow(sclk, SampleRate);
    if (!Ctx->PllRow || AaMcaPlanTxConfigure(&link, &plan))
        return STATUS_NOT_SUPPORTED;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    if (Cs42l83PlanPlaybackConfigure(sclk, SampleRate, 2, 4, &plan))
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
    if (Cs42l83PlanPlaybackUnmute(Ctx->PllRow, &plan))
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
    struct aa_link_config link = HpLink(Ctx->SampleRate);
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
    struct aa_link_config link = HpLink(Ctx->SampleRate);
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
    struct aa_link_config link = HpLink(Ctx->SampleRate);
    struct aa_plan plan;

    if (!Ctx->StreamPrepared)
        return;
    if (!Cs42l83PlanPlaybackMute(&plan))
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

VOID AaJackPollTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));
#ifdef AA_JACK_DETECT_VERIFIED
    UCHAR status = 0;
    BOOLEAN inserted;

    if (!NT_SUCCESS(AaCodecRead(ctx, CS42L83_TSRS_PLUG_STATUS, &status)))
        return;
    inserted = (status & CS42L83_TS_PLUG) ? TRUE : FALSE;
    if (inserted != ctx->JackInserted) {
        ctx->JackInserted = inserted;
        if (ctx->Jack)
            AcxJackChangeStateNotification(ctx->Jack); /* VERIFY(acx): signature */
    }
#else
    /* Stage 1a: tip-sense enable sequence not yet derived (DESIGN.md U-J1);
     * the endpoint is reported as always connected. */
    ctx->JackInserted = TRUE;
#endif
}
