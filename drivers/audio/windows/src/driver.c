/* AppleAudio: driver entry and device add (KMDF + ACX). */
#include "apple_audio_device.h"

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    ACX_DRIVER_CONFIG acxConfig;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, AaEvtDeviceAdd);
    config.DriverPoolTag = AA_POOL_TAG;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status))
        return status;

    ACX_DRIVER_CONFIG_INIT(&acxConfig);
    return AcxDriverInitialize(driver, &acxConfig);
}

NTSTATUS AaEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    ACX_DEVICEINIT_CONFIG devInitConfig;
    ACX_DEVICE_CONFIG devConfig;
    WDFDEVICE device;
    PAA_DEVICE_CONTEXT ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AaEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AaEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AaEvtD0Entry;
    pnp.EvtDeviceD0Exit = AaEvtD0Exit;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = AaEvtD0EntryPostInterruptsEnabled;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = AaEvtD0ExitPreInterruptsDisabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    /* ACX: must run before WdfDeviceCreate (acxdevice.h, MS docs). */
    ACX_DEVICEINIT_CONFIG_INIT(&devInitConfig);
    status = AcxDeviceInitInitialize(DeviceInit, &devInitConfig);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AA_DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;

    ctx = AaGetDeviceContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->CodecPage = 0xff;
    AaModelInit(&ctx->Model);
    ctx->VolumeDbX100 = -2000; /* level request; the machine ceiling caps it (hp_max_db) */

    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->I2cLock);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfSpinLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->StreamLock);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->LinkLock);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->JackLock);
    if (!NT_SUCCESS(status))
        return status;
    {
        WDF_WORKITEM_CONFIG wc;
        WDF_OBJECT_ATTRIBUTES wa;
        WDF_WORKITEM_CONFIG_INIT(&wc, AaFaultWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&wa);
        wa.ParentObject = device;
        status = WdfWorkItemCreate(&wc, &wa, &ctx->FaultWork);
        if (!NT_SUCCESS(status))
            return status;
        WDF_WORKITEM_CONFIG_INIT(&wc, AaCleanupWork);
        status = WdfWorkItemCreate(&wc, &wa, &ctx->CleanupWork);
        if (!NT_SUCCESS(status))
            return status;
    }

    ACX_DEVICE_CONFIG_INIT(&devConfig);
    status = AcxDeviceInitialize(device, &devConfig);
    if (!NT_SUCCESS(status))
        return status;

    {
        WDF_INTERRUPT_CONFIG ic;
        WDF_INTERRUPT_CONFIG_INIT(&ic, AaAdmacIsr, AaAdmacDpc);
        ic.InterruptTranslated = NULL; /* resources bound in PrepareHardware order */
        status = WdfInterruptCreate(device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt[AA_IRQ_ADMAC]);
        if (!NT_SUCCESS(status))
            return status;
    }

    {
        WDF_TIMER_CONFIG tc;
        WDF_OBJECT_ATTRIBUTES ta;
        /* One-shot, re-armed by the callback with the machine's poll period. */
        WDF_TIMER_CONFIG_INIT(&tc, AaJackPollTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&ta);
        ta.ParentObject = device;
        ta.ExecutionLevel = WdfExecutionLevelPassive;
        tc.AutomaticSerialization = FALSE;
        status = WdfTimerCreate(&tc, &ta, &ctx->JackTimer);
        if (!NT_SUCCESS(status))
            return status;
    }

#ifdef AA_SPEAKER_PROTECTION
    status = AaSpeakerCreate(device, ctx);
    if (!NT_SUCCESS(status))
        return status;
#endif

    status = AaCreateRenderCircuit(device, ctx);
    if (!NT_SUCCESS(status))
        return status;
    return AaCreateCaptureCircuit(device, ctx);
}
