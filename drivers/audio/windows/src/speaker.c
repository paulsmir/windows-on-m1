/*
 * AppleAudio speaker stage 3 glue (docs/drivers/audio/SPEAKER_STAGE3.md).
 *
 * Compiled only with the build flag AA_SPEAKER_PROTECTION (vcxproj property
 * AaSpeakerProtection, default false).  Even then nothing is reachable unless the
 * INF switch SpeakerProtection (device hardware key, written 0 at every install)
 * is 1: with the switch at 0 the speaker model is disabled, which refuses every
 * speaker event and returns no action (exhaustively tested).
 *
 * Every speaker decision is the model's (apple_audio_spk_model.c); this file only
 * feeds it events under LinkLock and executes its actions one at a time:
 *   - amp actions: plans from the supervisor (SpAmpDvcReg is the only volume
 *     writer) run on the amps' I2C buses;
 *   - SDZ: requests to m1n1's audio guard page;
 *   - sense: the V/I capture of the speaker link.
 * Platform prerequisites that do not exist yet (SPEAKER_STAGE3.md section 5):
 * P1 the left amp's I2C1 in _CRS + the A1 plan, P2 the audio guard page, P3 the
 * speaker ACX circuit with its TX and sense DMA.  Until they exist the matching
 * executors fail closed (STATUS_NOT_SUPPORTED): an SDZ request is refused, so
 * the amps are never powered.
 */
#include "apple_audio_device.h"

#ifdef AA_SPEAKER_PROTECTION

#define AA_SPK_TICK_MS 50u /* protection timer: lock latency <= lock_timeout + this */

static ULONGLONG Now100ns(VOID)
{
    return (ULONGLONG)KeQueryInterruptTime();
}

/* P2: m1n1 audio guard page (not in _CRS yet): every request is refused. */
static NTSTATUS SdzRequest(PAA_DEVICE_CONTEXT Ctx, BOOLEAN Release)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Release);
    return STATUS_NOT_SUPPORTED;
}

/* P1: amp I2C (left amp on I2C1, not in _CRS yet): every plan is refused. */
static NTSTATUS AmpRun(PAA_DEVICE_CONTEXT Ctx, const struct aa_plan *Plan)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Plan);
    return STATUS_NOT_SUPPORTED;
}

/* P3: speaker link, TX DMA and V/I sense capture (no speaker circuit yet). */
static NTSTATUS LinkAction(PAA_DEVICE_CONTEXT Ctx, UCHAR Kind)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Kind);
    return STATUS_NOT_SUPPORTED;
}

/* Executes one model action; TRUE = done. */
static BOOLEAN Execute(PAA_DEVICE_CONTEXT Ctx, struct aa_spk_act A)
{
    struct aa_plan plan;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    switch (A.kind) {
    case AA_SA_SDZ_RELEASE:
        status = SdzRequest(Ctx, TRUE);
        if (!NT_SUCCESS(status))
            break;
        /* Amps powered at their defaults: bring-up (reset, link config, no volume write). */
        for (i = 0; i < Ctx->Spk.amp_count && NT_SUCCESS(status); i++)
            status = SsAmpInitPlan(&Ctx->Spk, i, &plan) ? STATUS_INVALID_PARAMETER : AmpRun(Ctx, &plan);
        if (!NT_SUCCESS(status))
            (VOID)SdzRequest(Ctx, FALSE); /* a failed bring-up leaves SDZ low before reporting */
        break;
    case AA_SA_SDZ_LOW:
        (VOID)SdzRequest(Ctx, FALSE); /* m1n1 never refuses a drop */
        return TRUE;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        status = SsAmpPlan(&Ctx->Spk, A, &plan) ? STATUS_INVALID_PARAMETER : AmpRun(Ctx, &plan);
        break;
    case AA_SA_FSM_PREPARE:
    case AA_SA_FSM_START:
    case AA_SA_SENSE_START:
        status = LinkAction(Ctx, A.kind);
        break;
    case AA_SA_FSM_STOP:
    case AA_SA_FSM_UNPREPARE:
    case AA_SA_SENSE_STOP:
        (VOID)LinkAction(Ctx, A.kind); /* teardown always advances */
        return TRUE;
    default:
        return TRUE; /* HW_OFF, RES_RELEASE: bookkeeping */
    }
    if (!NT_SUCCESS(status))
        Ctx->SpkLastStatus = status;
    return NT_SUCCESS(status) ? TRUE : FALSE;
}

/* LinkLock held: one event, then every action it causes. */
static VOID SubmitLocked(PAA_DEVICE_CONTEXT Ctx, UCHAR Kind, UCHAR Arg)
{
    struct aa_spk_ev ev;
    struct aa_spk_act a;
    ULONG guard = 0;

    if (Kind != SS_NO_EVENT) {
        ev.kind = Kind;
        ev.arg = Arg;
        if (AaSpkEvent(&Ctx->Spk.model, &ev))
            return; /* refused (e.g. disabled): nothing to do */
    }
    while ((a = AaSpkNext(&Ctx->Spk.model)).kind != AA_SA_NONE && guard++ < 64u)
        SsActionDone(&Ctx->Spk, a, Execute(Ctx, a) ? 1 : 0, Now100ns(), Ctx->SpkSenseSeq);
}

VOID AaSpeakerEvent(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind)
{
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    SubmitLocked(Ctx, Kind, 0);
    WdfWaitLockRelease(Ctx->LinkLock);
}

/* PrepareHardware: the INF switch decides whether the model is enabled at all. */
VOID AaSpeakerPrepare(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vSwitch, L"SpeakerProtection");
    WDFKEY key;
    ULONG on = 0;

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &vSwitch, &on)))
            on = 0;
        WdfRegistryClose(key);
    }
    WdfWaitLockAcquire(Ctx->LinkLock, NULL);
    /* Cold-boot proof (volatile marker) is not implemented yet: always the warm, worst-case
     * start (coil at its limit), the conservative choice. */
    (VOID)SsPrepare(&Ctx->Spk, Ctx->Machine, on == 1u, 0);
    SubmitLocked(Ctx, SS_NO_EVENT, 0);
    WdfWaitLockRelease(Ctx->LinkLock);
    if (Ctx->Spk.model.enabled)
        WdfTimerStart(Ctx->SpkTimer, WDF_REL_TIMEOUT_IN_MS(AA_SPK_TICK_MS));
}

/* Protection watchdog: independent of the sense path. */
VOID AaSpeakerTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));

    WdfWaitLockAcquire(ctx->LinkLock, NULL);
    SubmitLocked(ctx, SsTick(&ctx->Spk, Now100ns()), 0);
    WdfWaitLockRelease(ctx->LinkLock);
}

NTSTATUS AaSpeakerCreate(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx)
{
    WDF_TIMER_CONFIG tc;
    WDF_OBJECT_ATTRIBUTES ta;

    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, AaSpeakerTimer, AA_SPK_TICK_MS);
    WDF_OBJECT_ATTRIBUTES_INIT(&ta);
    ta.ParentObject = Device;
    ta.ExecutionLevel = WdfExecutionLevelPassive;
    tc.AutomaticSerialization = FALSE;
    AaSpkInit(&Ctx->Spk.model); /* disabled until PrepareHardware reads the switch */
    return WdfTimerCreate(&tc, &ta, &Ctx->SpkTimer);
}

#endif /* AA_SPEAKER_PROTECTION */
