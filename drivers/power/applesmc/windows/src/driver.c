/* SPDX-License-Identifier: MIT */
/* AppleSmc v1: SMC owner + battery miniport (PWR1_DESIGN.md 3.1). Read-only, polled. */
#include <ntddk.h>
#include <initguid.h> /* instantiates GUID_DEVICE_BATTERY (poclass.h) in this unit */
#include "applesmc_device.h"

C_ASSERT(sizeof(((APPLESMC_TELEMETRY *)0)->Raw) / sizeof(long long) == SMC_BK_COUNT);

DRIVER_INITIALIZE DriverEntry;

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AppleSmcEvtDeviceAdd);
    config.DriverPoolTag = APPLESMC_POOL_TAG;
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config,
                           WDF_NO_HANDLE);
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_TIMER_CONFIG timer;
    WDFDEVICE device;
    PAPPLESMC_DEVICE ctx;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BATTERY);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AppleSmcEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AppleSmcEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AppleSmcEvtD0Entry;
    pnp.EvtDeviceD0Exit = AppleSmcEvtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit = AppleSmcEvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = AppleSmcEvtSelfManagedIoCleanup;
    pnp.EvtDeviceSelfManagedIoSuspend = AppleSmcEvtSelfManagedIoSuspend;
    pnp.EvtDeviceSelfManagedIoRestart = AppleSmcEvtSelfManagedIoRestart;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    /* Battery class IOCTLs go to battc as WDM IRPs before KMDF sees them (battc completes or
     * pends them itself); everything else continues to the framework queue. */
    status = WdfDeviceInitAssignWdmIrpPreprocessCallback(DeviceInit, AppleSmcWdmDeviceControl,
                                                         IRP_MJ_DEVICE_CONTROL, NULL, 0);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, APPLESMC_DEVICE);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = AppleSmcGetDevice(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->NextTag = 1;
    ctx->LastStartStatus = STATUS_DEVICE_NOT_READY;

    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->Lock);
    if (NT_SUCCESS(status))
        status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->ClassLock);
    if (!NT_SUCCESS(status))
        return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.EvtIoDeviceControl = AppleSmcEvtIoDeviceControl;
    queue.PowerManaged = WdfFalse; /* telemetry only; never holds a power transition */
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
        return status;

    /* One-shot passive-level tick, re-armed by its callback (SMC I/O runs at PASSIVE): services
     * the mailbox every tick (syslog/ioreport acks), refreshes the battery every N ticks. */
    WDF_TIMER_CONFIG_INIT(&timer, AppleSmcEvtPollTimer);
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(&timer, &attrs, &ctx->PollTimer);
    if (!NT_SUCCESS(status))
        return status;

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVICE_BATTERY, NULL);
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    ULONG i, memories = 0;
    UNREFERENCED_PARAMETER(Raw);

    for (i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (!d || d->Type != CmResourceTypeMemory)
            continue;
        if (memories == 0) {
            ctx->MboxPhysical = d->u.Memory.Start;
            ctx->MboxLength = d->u.Memory.Length;
        } else if (memories == 1) {
            ctx->SramPhysical = d->u.Memory.Start;
            ctx->SramLength = d->u.Memory.Length;
        }
        memories++;
    }
    /* _CRS shape is the contract: exactly two memory ranges, mailbox page covers 0x83c. */
    if (memories != 2 || ctx->MboxLength < SMC_MBOX_I2A_RECV1 + 8u || ctx->SramLength < 0x1000u)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    ctx->Mbox = (volatile UCHAR *)MmMapIoSpaceEx(ctx->MboxPhysical, ctx->MboxLength,
                                                 PAGE_READWRITE | PAGE_NOCACHE);
    ctx->Sram = (volatile UCHAR *)MmMapIoSpaceEx(ctx->SramPhysical, ctx->SramLength,
                                                 PAGE_READONLY | PAGE_NOCACHE);
    if (!ctx->Mbox || !ctx->Sram)
        return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (ctx->Mbox)
        MmUnmapIoSpace((PVOID)ctx->Mbox, ctx->MboxLength);
    if (ctx->Sram)
        MmUnmapIoSpace((PVOID)ctx->Sram, ctx->SramLength);
    ctx->Mbox = NULL;
    ctx->Sram = NULL;
    return STATUS_SUCCESS;
}

/*
 * D0Entry wakes the SMC RTKit endpoint and probes the battery key table. A failure is
 * recorded (telemetry) but does not fail D0: the device stays loaded so the receipt is
 * readable, and the battery reports "no battery" (QueryTag fails) instead of wrong data.
 */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    struct smc_platform platform;
    UNREFERENCED_PARAMETER(PreviousState);

    WdfWaitLockAcquire(ctx->Lock, NULL);
    AppleSmcPlatformInit(ctx, &platform);
    smc_client_init(&ctx->Client, &platform, (smc_u64)ctx->SramPhysical.QuadPart,
                    (smc_u64)ctx->SramLength);
    ctx->Probed = FALSE;
    ctx->InD0 = TRUE;
    /* The battery tag survives D0 cycles (same battery); it is dropped only when a read fails. */
    if (smc_client_start(&ctx->Client, APPLESMC_START_TIMEOUT_US) != SMC_OK) {
        ctx->LastStartStatus = STATUS_IO_TIMEOUT;
    } else if (smc_client_probe_battery(&ctx->Client) != SMC_OK) {
        ctx->LastStartStatus = STATUS_DEVICE_PROTOCOL_ERROR;
    } else {
        ctx->LastStartStatus = STATUS_SUCCESS;
        ctx->Probed = TRUE;
        (void)AppleSmcBatteryRefreshLocked(ctx);
    }
    AppleSmcWriteTelemetry(ctx);
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

/* Leave the SMC quiesced (Asahi apple_rtkit_quiesce at remove), never key writes. */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(TargetState);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Client.rtk.phase == RTK_READY)
        (void)smc_client_quiesce(&ctx->Client, APPLESMC_QUIESCE_TIMEOUT_US);
    ctx->Probed = FALSE;
    ctx->InD0 = FALSE; /* battc queries are served from the cached view until D0 */
    AppleSmcWriteTelemetry(ctx);
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtSelfManagedIoInit(WDFDEVICE Device)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    NTSTATUS status = AppleSmcBatteryRegister(ctx);
    if (!NT_SUCCESS(status))
        return status;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->PollStop = FALSE;
    WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(APPLESMC_TICK_MS));
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID AppleSmcEvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->PollStop = TRUE;
    WdfWaitLockRelease(ctx->Lock);
    WdfTimerStop(ctx->PollTimer, TRUE);
    AppleSmcBatteryUnregister(ctx);
}

/* No SMC traffic while the device is out of D0 (the RTKit session is quiesced). */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtSelfManagedIoSuspend(WDFDEVICE Device)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->PollStop = TRUE;
    WdfWaitLockRelease(ctx->Lock);
    WdfTimerStop(ctx->PollTimer, TRUE);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtSelfManagedIoRestart(WDFDEVICE Device)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->PollStop = FALSE;
    WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(APPLESMC_TICK_MS));
    WdfWaitLockRelease(ctx->Lock);
    /* Back in D0: let Windows re-query (state may have changed while suspended). */
    WdfWaitLockAcquire(ctx->ClassLock, NULL);
    if (ctx->ClassHandle)
        (void)BatteryClassStatusNotify(ctx->ClassHandle);
    WdfWaitLockRelease(ctx->ClassLock);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID AppleSmcEvtPollTimer(WDFTIMER Timer)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice((WDFDEVICE)WdfTimerGetParentObject(Timer));
    BOOLEAN notify = FALSE;

    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Client.rtk.phase == RTK_READY)
        smc_client_service(&ctx->Client, 32); /* syslog / ioreport acks */
    if (++ctx->Ticks >= APPLESMC_POLL_TICKS) {
        ctx->Ticks = 0;
        notify = AppleSmcBatteryRefreshLocked(ctx);
    }
    WdfWaitLockRelease(ctx->Lock);

    if (notify) {
        WdfWaitLockAcquire(ctx->ClassLock, NULL);
        if (ctx->ClassHandle)
            (void)BatteryClassStatusNotify(ctx->ClassHandle);
        WdfWaitLockRelease(ctx->ClassLock);
    }
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (!ctx->PollStop)
        WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(APPLESMC_TICK_MS));
    WdfWaitLockRelease(ctx->Lock);
}

_Use_decl_annotations_
NTSTATUS AppleSmcWdmDeviceControl(WDFDEVICE Device, PIRP Irp)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    if (stack->Parameters.DeviceIoControl.IoControlCode != IOCTL_APPLESMC_TELEMETRY) {
        WdfWaitLockAcquire(ctx->ClassLock, NULL);
        if (ctx->ClassHandle)
            status = BatteryClassIoctl(ctx->ClassHandle, Irp);
        WdfWaitLockRelease(ctx->ClassLock);
        if (status != STATUS_NOT_SUPPORTED)
            return status; /* battc completed or pended the IRP */
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
}

_Use_decl_annotations_
VOID AppleSmcEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                                size_t InputLength, ULONG IoControlCode)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(WdfIoQueueGetDevice(Queue));
    NTSTATUS status;
    UNREFERENCED_PARAMETER(InputLength);

    if (IoControlCode == IOCTL_APPLESMC_TELEMETRY) {
        APPLESMC_TELEMETRY *out;
        size_t len = 0;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, &len);
        if (NT_SUCCESS(status) && len < sizeof(*out))
            status = STATUS_BUFFER_TOO_SMALL;
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->Lock, NULL);
            AppleSmcFillTelemetry(ctx, out);
            WdfWaitLockRelease(ctx->Lock);
            WdfRequestCompleteWithInformation(Request, status, sizeof(*out));
        } else {
            WdfRequestComplete(Request, status);
        }
        UNREFERENCED_PARAMETER(OutputLength);
        return;
    }

    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
}
