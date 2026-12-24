/* AppleAudio: PnP resources and power transitions. */
#include "apple_audio_device.h"

#include <acpiioct.h>

/*
 * Evaluate the ACPI object AMID (machine id string, generated per machine)
 * on our own device via IOCTL_ACPI_EVAL_METHOD (acpiioct.h, WDK 10.0.26100)
 * through the default I/O target.  Runtime behaviour on a Name object is
 * confirmed only at checkpoint H1.
 */
static NTSTATUS AaQueryMachine(_In_ WDFDEVICE Device, _Out_ const struct aa_machine **Machine)
{
    ACPI_EVAL_INPUT_BUFFER in;
    UCHAR outBuf[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 64];
    PACPI_EVAL_OUTPUT_BUFFER out = (PACPI_EVAL_OUTPUT_BUFFER)outBuf;
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    ULONG_PTR returned = 0;
    NTSTATUS status;
    size_t len;

    *Machine = NULL;
    RtlZeroMemory(&in, sizeof(in));
    RtlZeroMemory(outBuf, sizeof(outBuf));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = (ULONG)'DIMA'; /* "AMID" little-endian */
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, outBuf, sizeof(outBuf));
    status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL, IOCTL_ACPI_EVAL_METHOD,
                                               &inDesc, &outDesc, NULL, &returned);
    if (!NT_SUCCESS(status))
        return status;
    if (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out->Count != 1 ||
        out->Argument[0].Type != ACPI_METHOD_ARGUMENT_STRING || out->Argument[0].DataLength < 2 ||
        out->Argument[0].DataLength > 33)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    len = out->Argument[0].DataLength - 1; /* DataLength includes the NUL */
    *Machine = AaMachineFind((const char *)out->Argument[0].Data, len);
    return *Machine ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED; /* unknown machine: fail closed */
}

NTSTATUS AaEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);
    ULONG i, count = WdfCmResourceListGetCount(Translated);
    ULONG seen = 0, irq = 0;

    UNREFERENCED_PARAMETER(Raw);

    {
        NTSTATUS status = AaQueryMachine(Device, &ctx->Machine);
        if (!NT_SUCCESS(status))
            return status;
        {   /* ForceJackPlugged (device hardware key): diagnostic for unattended streams, any failure = 0 (off) */
            DECLARE_CONST_UNICODE_STRING(vForce, L"ForceJackPlugged");
            WDFKEY key;
            ULONG on = 0;
            if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES,
                                                    &key))) {
                if (!NT_SUCCESS(WdfRegistryQueryULong(key, &vForce, &on)))
                    on = 0;
                WdfRegistryClose(key);
            }
            ctx->ForceJackPlugged = on == 1u ? TRUE : FALSE;
            ctx->JackRcpt.Forced = ctx->ForceJackPlugged ? 1u : 0u;
        }
        ctx->Codec = AaHpCodecOps(ctx->Machine->hp_codec.kind);
        if (!ctx->Codec || ctx->Machine->speakers_enabled)
            return STATUS_NOT_SUPPORTED; /* no speaker path exists in this driver build */
        /* ADMAC channel per direction of the headphone link (machine table); the speaker direction has
         * none unless the speaker build finds its own (speaker_stream.c). */
        ctx->Strm[AA_RT_RENDER].Dir = AA_RT_RENDER;
        ctx->Strm[AA_RT_RENDER].AdmacChannel = ctx->Machine->headphone.admac_tx_channel;
        ctx->Strm[AA_RT_RENDER].HasChannel = TRUE;
        ctx->Strm[AA_RT_CAPTURE].Dir = AA_RT_CAPTURE;
        ctx->Strm[AA_RT_CAPTURE].AdmacChannel = ctx->Machine->headphone.admac_rx_channel;
        ctx->Strm[AA_RT_CAPTURE].HasChannel = TRUE;
        ctx->Strm[AA_RT_SPEAKER].Dir = AA_RT_SPEAKER;
        ctx->Strm[AA_RT_SPEAKER].HasChannel = FALSE;
    }

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (!d)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) {
            ULONGLONG length = RtlCmDecodeMemIoResource(d, NULL);
            /* Fail closed on any deviation from the generated contract: each range must be one
             * role's exact base and size (an optional role only where the machine has it), once. */
            int role = AaMachineMemAccept(ctx->Machine, seen, (ULONGLONG)d->u.Memory.Start.QuadPart, length);
            if (role < 0)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            seen |= 1u << role;
            ctx->Mem[role].Physical = d->u.Memory.Start;
            ctx->Mem[role].Length = (SIZE_T)length;
        } else if (d->Type == CmResourceTypeInterrupt) {
            irq++;
        }
    }
    if (!AaMachineMemSetOk(ctx->Machine, seen) || irq != AA_IRQ_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    /* Every accepted range is mapped; the optional ones (amp bus, SDZ guard page) are never
     * accessed by this build. */
    for (i = 0; i < AA_MEM_MAX; i++) {
        if (!(seen & (1u << i)))
            continue;
        ctx->Mem[i].Virtual = (volatile UCHAR *)MmMapIoSpaceEx(ctx->Mem[i].Physical, ctx->Mem[i].Length,
                                                              PAGE_READWRITE | PAGE_NOCACHE);
        if (!ctx->Mem[i].Virtual)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    ctx->ResourcesValid = TRUE;
#ifdef AA_SPEAKER_PROTECTION
    AaSpeakerPrepare(ctx); /* INF switch; disabled = no speaker action, ever */
    AaSpeakerStreamPrepare(ctx); /* track B: the speaker TX channel (machine table), the volume element's start */
#endif
    {
        NTSTATUS status = AaModelSubmit(ctx, AA_ME_PREPARE_HW, AA_RT_RENDER, 0);
        if (!NT_SUCCESS(status))
            return status;
        /* Circuits join the device here, as in the ACX AudioCodec sample (Codec_EvtDevicePrepareHardware);
         * a failure is undone by ReleaseHardware. */
        if (!ctx->CircuitsAdded) {
            AA_ADD_STEP(300, AcxDeviceAddCircuit(Device, ctx->RenderCircuit));
            status = AcxDeviceAddCircuit(Device, ctx->CaptureCircuit);
            AaAddReceipt(301, status);
            if (!NT_SUCCESS(status)) {
                (VOID)AcxDeviceRemoveCircuit(Device, ctx->RenderCircuit);
                return status;
            }
            ctx->CircuitsAdded = TRUE;
        }
#ifdef AA_SPEAKER_PROTECTION
        /* Track B: the speaker endpoint exists only with the model enabled (INF switch) and a speaker
         * TX channel; a failure leaves the headphones as they are (receipt AddStep 302). */
        if (!ctx->SpeakerCircuitAdded && ctx->SpeakerCircuit && ctx->Spk.model.enabled &&
            ctx->Strm[AA_RT_SPEAKER].HasChannel) {
            status = AcxDeviceAddCircuit(Device, ctx->SpeakerCircuit);
            AaAddReceipt(302, status);
            ctx->SpeakerCircuitAdded = NT_SUCCESS(status) ? TRUE : FALSE;
        }
#endif
        return STATUS_SUCCESS;
    }
}

/* Model action RES_UNMAP (and ReleaseHardware's fallback): MMIO unmapped. */
VOID AaUnmapResources(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG i;

    Ctx->ResourcesValid = FALSE;
    for (i = 0; i < AA_MEM_MAX; i++) {
        if (Ctx->Mem[i].Virtual) {
            MmUnmapIoSpace((PVOID)Ctx->Mem[i].Virtual, Ctx->Mem[i].Length);
            Ctx->Mem[i].Virtual = NULL;
        }
    }
}

/*
 * Every PnP/power callback = one model event (apple_audio_dev_model, ordering
 * table in AUDIT_0.1.x.md addendum 3) + the actions it lists.  The work items
 * are flushed first, without LinkLock held: they take LinkLock themselves, and
 * WdfWorkItemFlush waits for a running one (MS Learn), so no deadlock.
 */
NTSTATUS AaEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Translated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);

    UNREFERENCED_PARAMETER(Translated);
    if (ctx->Machine) {
        AaJackPollStop(ctx);
        WdfWorkItemFlush(ctx->FaultWork);
        WdfWorkItemFlush(ctx->CleanupWork); /* review X1: no deferred unmap after this */
#ifdef AA_SPK_SENSE_EVIDENCE
        AaSenseWorkFlush(ctx);
#endif
        /* Teardown even without a preceding D0Exit (surprise removal: ordering
         * undocumented); the last action unmaps the MMIO. */
#ifdef AA_SPEAKER_PROTECTION
        AaSpeakerEvent(ctx, AA_SE_RELEASE_HW); /* SDZ low before the MMIO goes; ends the timer's re-arm */
        WdfTimerStop(ctx->SpkTimer, TRUE);     /* cancels a queued tick, waits for a running one */
#endif
        (VOID)AaModelSubmit(ctx, AA_ME_RELEASE_HW, AA_RT_RENDER, 0);
    }
    AaUnmapResources(ctx); /* no-op after RES_UNMAP; covers a failed PrepareHardware */
#ifdef AA_SPEAKER_PROTECTION
    if (ctx->SpeakerCircuitAdded) {
        (VOID)AcxDeviceRemoveCircuit(Device, ctx->SpeakerCircuit);
        ctx->SpeakerCircuitAdded = FALSE;
    }
#endif
    if (ctx->CircuitsAdded) {
        (VOID)AcxDeviceRemoveCircuit(Device, ctx->CaptureCircuit);
        (VOID)AcxDeviceRemoveCircuit(Device, ctx->RenderCircuit);
        ctx->CircuitsAdded = FALSE;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);
    AaI2cTraceReset(ctx);
    ctx->DevId = 0;
    AaD0Receipt(ctx, 400, ctx->ResourcesValid ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY);
    if (!ctx->ResourcesValid)
        return STATUS_DEVICE_NOT_READY;
    status = AaI2cInit(ctx);
    AaD0Receipt(ctx, 401, status);
    if (!NT_SUCCESS(status))
        return status;
    ctx->CodecPage = 0xff;
    /* Model D0_ENTRY: probe (identity, init, mixer mute, jack), DART back over the
     * kept tables, re-map, re-prepare what ACX holds.  Never a START here: the
     * DMA interrupt is connected only after this callback returns. */
    AaD0Receipt(ctx, 402, STATUS_SUCCESS);
    status = AaModelSubmit(ctx, AA_ME_D0_ENTRY, AA_RT_RENDER, 0);
#ifdef AA_SPEAKER_PROTECTION
    AaSpeakerEvent(ctx, AA_SE_D0_ENTRY);
#endif
    AaJackPollStart(ctx);
    if (NT_SUCCESS(status))
        AaD0Receipt(ctx, 499, STATUS_SUCCESS); /* a failure keeps the failing step's receipt */
    return status;
}

NTSTATUS AaEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    (VOID)AaModelSubmit(AaGetDeviceContext(Device), AA_ME_POST_IRQ, AA_RT_RENDER, 0); /* the only START edge */
#ifdef AA_SPEAKER_PROTECTION
    AaSpeakerEvent(AaGetDeviceContext(Device), AA_SE_POST_IRQ);
#endif
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0ExitPreInterruptsDisabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(TargetState);
#ifdef AA_SPEAKER_PROTECTION
    AaSpeakerEvent(AaGetDeviceContext(Device), AA_SE_PRE_IRQ); /* amps to the floor and shut first */
#endif
    (VOID)AaModelSubmit(AaGetDeviceContext(Device), AA_ME_PRE_IRQ, AA_RT_RENDER, 0); /* stop (muted) with the IRQ alive */
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    AaJackPollStop(ctx);
    WdfWorkItemFlush(ctx->FaultWork);   /* no fault work runs in Dx (review N4) */
    WdfWorkItemFlush(ctx->CleanupWork); /* nor a deferred cleanup (review X1) */
#ifdef AA_SPK_SENSE_EVIDENCE
    AaSenseWorkFlush(ctx); /* nor a sense block */
#endif
    /* Model D0_EXIT: directions down, translation off, tables/PTEs and the
     * logical stream state kept for the ACX restore; HW_OFF ends access. */
#ifdef AA_SPEAKER_PROTECTION
    AaSpeakerEvent(ctx, AA_SE_D0_EXIT); /* SDZ low, sense off, speaker link down */
#endif
    (VOID)AaModelSubmit(ctx, AA_ME_D0_EXIT, AA_RT_RENDER, 0);
    return STATUS_SUCCESS;
}
