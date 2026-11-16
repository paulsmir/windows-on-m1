/* SPDX-License-Identifier: MIT */
/*
 * AppleBcmProbe: milestone M2 of docs/drivers/wifi-bt/DESIGN.md.
 *
 * KMDF function driver for the Wi-Fi function of any chip in the wireless chip table
 * (drivers/wireless/common/bcm_chips.c).  It does exactly one read-only identification:
 *   1. read the PCI device ID and look the chip up in the table (unknown -> stop);
 *   2. map BAR0 (the first memory resource) uncached;
 *   3. point the BAR0 backplane window (PCI config 0x80) at the chip's enumeration base;
 *   4. read the chip-ID word at offset 0, decode it, map the revision to a stepping;
 *   5. write a receipt under the device's hardware registry key (Device Parameters):
 *        ProbeVersion, ChipTableVersion, PciDevice, ChipIdRaw, ChipId, ChipRev,
 *        SteppingKnown, WindowReadback, ProbeStatus.
 * No bus mastering, no interrupt connection, no firmware download, no write to BAR0.
 * PrepareHardware succeeds even when the chip ID is unexpected so the receipt is
 * readable; the receipt's ProbeStatus carries the verdict.
 *
 * Contracts (see DESIGN.md "Windows contract"):
 *   - config-space access through BUS_INTERFACE_STANDARD (WdfFdoQueryForInterface,
 *     GUID_BUS_INTERFACE_STANDARD) at PASSIVE_LEVEL;
 *   - BAR mapping with MmMapIoSpaceEx(PAGE_READWRITE | PAGE_NOCACHE) from the
 *     translated CmResourceTypeMemory descriptor, unmapped in ReleaseHardware.
 * Rev 4: NOT BUILT, NOT RUN when written; see BUILD.md for the builder recipe.
 */
#include <ntddk.h>
#include <wdf.h>

#include "BcmBus.h"

/* Rev 18 (W1a): the bus/firmware logic of revs 4-17 moved unchanged into the shared
 * drivers/wireless/windows/bcmbus layer (also used by the AppleBcmWlan WiFiCx miniport);
 * this file keeps the probe's driver callbacks, the 10 s / 60 s receipt timer and the
 * registry StageMask.  Behaviour and receipt names are identical to rev 17. */
/* Rev 19 (W2): bcmbus scan split into the shared primitives BcmBusScanPrepare /
 * BcmBusEscanRun (used by the miniport) and a per-result hook (NULL here); the probe's
 * scan sequence, timings and receipt names are unchanged. */
/* Rev 20: bcmbus clears the previous load's receipts at every PrepareHardware (receipt
 * ReceiptsCleared); everything else unchanged. */
#define PROBE_VERSION 22u

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE ProbeEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ProbeEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED ProbeEvtD0EntryPostInterruptsEnabled;
EVT_WDF_TIMER ProbeEvtTimer;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, ProbeEvtDeviceAdd)
#pragma alloc_text(PAGE, ProbeEvtPrepareHardware)
#pragma alloc_text(PAGE, ProbeEvtD0EntryPostInterruptsEnabled)
#endif

VOID
ProbeEvtTimer(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PBCM_BUS ctx = BcmBusGetContext(device);
    ULONG cmdsts = 0;
    ULONG count = (ULONG)InterlockedCompareExchange(&ctx->IsrCount, 0, 0);
    ctx->TimerShot++;
    BcmWriteReceipt(device, ctx->TimerShot == 1 ? L"IsrCount10s" : L"IsrCount60s", count);
    BcmWriteReceipt(device, L"StormGuard", (ULONG)InterlockedCompareExchange(&ctx->StormGuard, 0, 0));
    if (ctx->BusValid && NT_SUCCESS(BcmConfigRead32(ctx, 0x04, &cmdsts)))
        BcmWriteReceipt(device, L"CmdStatusAfter", cmdsts);
    if (ctx->TimerShot == 1)
        (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_SEC(50));
}

NTSTATUS
ProbeEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PBCM_BUS ctx = BcmBusGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    PAGED_CODE();
    if (ctx->Interrupt && ctx->Timer && ctx->TimerShot == 0)
        (VOID)WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_SEC(10));
    BcmBusD0EntryPostInterruptsEnabled(Device);
    return STATUS_SUCCESS;
}

NTSTATUS
ProbeEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                        _In_ WDFCMRESLIST ResourcesTranslated)
{
    PAGED_CODE();
    BcmBusGetContext(Device)->ClientVersion = PROBE_VERSION;
    return BcmBusPrepareHardware(Device, ResourcesRaw, ResourcesTranslated);
}

NTSTATUS
ProbeEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    return BcmBusReleaseHardware(Device, ResourcesTranslated);
}

NTSTATUS
ProbeEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;
    WDF_TIMER_CONFIG timerConfig;
    WDF_OBJECT_ATTRIBUTES timerAttributes;
    PBCM_BUS ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = ProbeEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = ProbeEvtReleaseHardware;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = ProbeEvtD0EntryPostInterruptsEnabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, BCM_BUS);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = BcmBusGetContext(device);
    BcmBusInitDevice(ctx);
    WDF_TIMER_CONFIG_INIT(&timerConfig, ProbeEvtTimer);
    timerConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttributes);
    timerAttributes.ParentObject = device;
    timerAttributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timerConfig, &timerAttributes, &ctx->Timer);
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, ProbeEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config,
                           WDF_NO_HANDLE);
}
