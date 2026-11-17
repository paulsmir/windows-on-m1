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
    ULONG mem = 0, irq = 0;

    UNREFERENCED_PARAMETER(Raw);

    {
        NTSTATUS status = AaQueryMachine(Device, &ctx->Machine);
        if (!NT_SUCCESS(status))
            return status;
        ctx->Codec = AaHpCodecOps(ctx->Machine->hp_codec.kind);
        if (!ctx->Codec || ctx->Machine->speakers_enabled)
            return STATUS_NOT_SUPPORTED; /* no speaker path exists in this driver build */
        /* ADMAC channel per direction of the headphone link (machine table). */
        ctx->Strm[AA_RT_RENDER].Dir = AA_RT_RENDER;
        ctx->Strm[AA_RT_RENDER].AdmacChannel = ctx->Machine->headphone.admac_tx_channel;
        ctx->Strm[AA_RT_CAPTURE].Dir = AA_RT_CAPTURE;
        ctx->Strm[AA_RT_CAPTURE].AdmacChannel = ctx->Machine->headphone.admac_rx_channel;
    }

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (!d)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) {
            ULONGLONG length = RtlCmDecodeMemIoResource(d, NULL);
            if (mem >= AA_MEM_COUNT)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            /* Fail closed on any deviation from the generated contract. */
            if ((ULONGLONG)d->u.Memory.Start.QuadPart != ctx->Machine->mmio[mem].base ||
                length != ctx->Machine->mmio[mem].size)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            ctx->Mem[mem].Physical = d->u.Memory.Start;
            ctx->Mem[mem].Length = (SIZE_T)length;
            mem++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            irq++;
        }
    }
    if (mem != AA_MEM_COUNT || irq != AA_IRQ_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (i = 0; i < AA_MEM_COUNT; i++) {
        ctx->Mem[i].Virtual = (volatile UCHAR *)MmMapIoSpaceEx(ctx->Mem[i].Physical, ctx->Mem[i].Length,
                                                              PAGE_READWRITE | PAGE_NOCACHE);
        if (!ctx->Mem[i].Virtual)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    ctx->ResourcesValid = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Translated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);
    ULONG i;

    UNREFERENCED_PARAMETER(Translated);
    /* Surprise removal / stop: KMDF runs D0Exit first when the device was in
     * D0; this second, idempotent teardown covers the paths where it was not.
     * Translation off before the DART MMIO is unmapped. */
    if (ctx->Machine) {
        AaJackPollStop(ctx);
        WdfWorkItemFlush(ctx->FaultWork);
        if (ctx->ResourcesValid)
            AaStreamPowerEvent(ctx, AA_EV_D0_EXIT); /* idempotent: settles every direction to OFF */
        AaDartShutdown(ctx);
    }
    ctx->ResourcesValid = FALSE;
    for (i = 0; i < AA_MEM_COUNT; i++) {
        if (ctx->Mem[i].Virtual) {
            MmUnmapIoSpace((PVOID)ctx->Mem[i].Virtual, ctx->Mem[i].Length);
            ctx->Mem[i].Virtual = NULL;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);
    if (!ctx->ResourcesValid)
        return STATUS_DEVICE_NOT_READY;
    status = AaI2cInit(ctx);
    if (!NT_SUCCESS(status))
        return status;
    ctx->CodecPage = 0xff;
    /* Identity check + headphone forced muted; a missing codec fails the device. */
    status = AaHeadphoneProbe(ctx);
    if (!NT_SUCCESS(status))
        return status;
    /* Translation back over the kept tables, then re-prepare the directions ACX
     * still holds.  Streams start only in PostInterruptsEnabled (FSM: no START
     * without the DMA interrupt). */
    status = AaDartResume(ctx);
    if (NT_SUCCESS(status))
        AaStreamPowerEvent(ctx, AA_EV_D0_ENTRY);
    AaJackPollStart(ctx);
    return status;
}

NTSTATUS AaEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    AaStreamPowerEvent(AaGetDeviceContext(Device), AA_EV_POST_IRQ_ENABLED); /* restart running streams */
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0ExitPreInterruptsDisabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(TargetState);
    AaStreamPowerEvent(AaGetDeviceContext(Device), AA_EV_PRE_IRQ_DISABLE); /* stop (muted) while the IRQ still works */
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    AaJackPollStop(ctx);
    WdfWorkItemFlush(ctx->FaultWork); /* no fault work runs in Dx (review N4) */
    /* Streams were stopped in PreInterruptsDisabled; now the directions' hardware
     * goes down.  Logical stream state and the RT packet mappings are kept for the
     * ACX restore after D0Entry.  Sleep/hibernate/shutdown all pass here. */
    AaStreamPowerEvent(ctx, AA_EV_D0_EXIT);
    AaDartSuspend(ctx); /* translation off (never bypass); tables kept */
    return STATUS_SUCCESS;
}
