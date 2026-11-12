/* AppleAudio: PnP resources and power transitions. */
#include "apple_audio_device.h"

static const ULONGLONG kExpectedBase[AA_MEM_COUNT] = {
    J313_AUDIO_MCA_CLUSTER_BASE, J313_AUDIO_MCA_SWITCH_BASE, J313_AUDIO_ADMAC_BASE,
    J313_AUDIO_NCO_BASE, J313_AUDIO_I2C3_BASE,
};
static const ULONGLONG kExpectedSize[AA_MEM_COUNT] = {
    J313_AUDIO_MCA_CLUSTER_SIZE, J313_AUDIO_MCA_SWITCH_SIZE, J313_AUDIO_ADMAC_SIZE,
    J313_AUDIO_NCO_SIZE, J313_AUDIO_I2C3_SIZE,
};

NTSTATUS AaEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);
    ULONG i, count = WdfCmResourceListGetCount(Translated);
    ULONG mem = 0, irq = 0;

    UNREFERENCED_PARAMETER(Raw);

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (!d)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) {
            ULONGLONG length = RtlCmDecodeMemIoResource(d, NULL);
            if (mem >= AA_MEM_COUNT)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            /* Fail closed on any deviation from the generated contract. */
            if ((ULONGLONG)d->u.Memory.Start.QuadPart != kExpectedBase[mem] || length != kExpectedSize[mem])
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
    WdfTimerStart(ctx->JackTimer, WDF_REL_TIMEOUT_IN_MS(J313_AUDIO_HP_JACK_POLL_MS));
    return STATUS_SUCCESS;
}

NTSTATUS AaEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    WdfTimerStop(ctx->JackTimer, TRUE);
    /* Mute codec, stop DMA and clocks.  Sleep/hibernate/shutdown all pass here. */
    AaHeadphoneQuiesce(ctx);
    return STATUS_SUCCESS;
}
