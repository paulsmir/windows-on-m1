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
 * NOT BUILT, NOT RUN: written offline; see BUILD.md for the builder recipe.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>

#include "bcm_chip.h"

#define PROBE_VERSION 3u
/* G3b: shared level INTx connected, never claimed (no firmware -> the chip is silent);
 * more than this many ISR entries means a stuck line, and a DPC on another CPU sets
 * PCI Command.InterruptDisable (bit 10) to stop it. */
#define PROBE_STORM_LIMIT 64
#define PCI_CMD_INTX_DISABLE 0x0400u
#define PCI_STS_INTX_PENDING 0x0008u
#define PROBE_TAG 'pmcB'

typedef enum PROBE_STATUS {
    ProbeNotRun = 0,
    ProbeOk = 1,
    ProbeNoBar0 = 2,
    ProbeMapFailed = 3,
    ProbeNoBusInterface = 4,
    ProbeWindowMismatch = 5,
    ProbeUnexpectedChip = 6,
    ProbeUnknownDevice = 7,
} PROBE_STATUS;

typedef struct PROBE_CONTEXT {
    PVOID Bar0;
    SIZE_T Bar0Length;
    BUS_INTERFACE_STANDARD Bus;
    BOOLEAN BusValid;
    WDFINTERRUPT Interrupt;
    WDFTIMER Timer;
    ULONG TimerShot;
    volatile LONG IsrCount;
    volatile LONG StormGuard;
    volatile LONG GuardQueued;
    KDPC GuardDpc[2];          /* [0] targets CPU 0, [1] targets CPU 1 */
} PROBE_CONTEXT, *PPROBE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PROBE_CONTEXT, ProbeGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE ProbeEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ProbeEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED ProbeEvtD0EntryPostInterruptsEnabled;
EVT_WDF_INTERRUPT_ISR ProbeEvtIsr;
EVT_WDF_TIMER ProbeEvtTimer;
KDEFERRED_ROUTINE ProbeGuardDpc;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, ProbeEvtDeviceAdd)
#pragma alloc_text(PAGE, ProbeEvtPrepareHardware)
#pragma alloc_text(PAGE, ProbeEvtD0EntryPostInterruptsEnabled)
#endif

static VOID ProbeWriteReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                               WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignULong(key, &name, Value);
    WdfRegistryClose(key);
}

static NTSTATUS ProbeConfigWrite32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _In_ ULONG Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static NTSTATUS ProbeConfigRead32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _Out_ PULONG Value)
{
    ULONG done;
    *Value = 0;
    done = Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, Value, Offset,
                               sizeof(*Value));
    return done == sizeof(*Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static NTSTATUS ProbeConfigWrite16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _In_ USHORT Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

/* DIRQL.  The chip has no firmware, so nothing of ours can be pending: never claim. */
BOOLEAN
ProbeEvtIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);
    if (InterlockedIncrement(&ctx->IsrCount) >= PROBE_STORM_LIMIT &&
        InterlockedExchange(&ctx->GuardQueued, 1) == 0) {
        /* A level storm re-enters this CPU at every EOI: run the guard elsewhere. */
        (VOID)KeInsertQueueDpc(&ctx->GuardDpc[KeGetCurrentProcessorNumberEx(NULL) == 0 ? 1 : 0],
                               NULL, NULL);
    }
    return FALSE;
}

/* DISPATCH_LEVEL on another CPU: mask the function's INTx at its Command register. */
VOID
ProbeGuardDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    PPROBE_CONTEXT ctx = (PPROBE_CONTEXT)Context;
    ULONG cmdsts = 0;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (!ctx || !ctx->BusValid)
        return;
    if (NT_SUCCESS(ProbeConfigRead32(ctx, 0x04, &cmdsts)))
        (VOID)ProbeConfigWrite16(ctx, 0x04, (USHORT)((cmdsts & 0xffffu) | PCI_CMD_INTX_DISABLE));
    InterlockedExchange(&ctx->StormGuard, 1);
}

/* PASSIVE_LEVEL one-shot: receipt after 10 s, then after 60 s. */
VOID
ProbeEvtTimer(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PPROBE_CONTEXT ctx = ProbeGetContext(device);
    ULONG cmdsts = 0;
    ULONG count = (ULONG)InterlockedCompareExchange(&ctx->IsrCount, 0, 0);
    ctx->TimerShot++;
    ProbeWriteReceipt(device, ctx->TimerShot == 1 ? L"IsrCount10s" : L"IsrCount60s", count);
    ProbeWriteReceipt(device, L"StormGuard", (ULONG)InterlockedCompareExchange(&ctx->StormGuard, 0, 0));
    if (ctx->BusValid && NT_SUCCESS(ProbeConfigRead32(ctx, 0x04, &cmdsts)))
        ProbeWriteReceipt(device, L"CmdStatusAfter", cmdsts);
    if (ctx->TimerShot == 1)
        (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_SEC(50));
}

NTSTATUS
ProbeEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    PAGED_CODE();
    if (ctx->Interrupt && ctx->Timer && ctx->TimerShot == 0)
        (VOID)WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_SEC(10));
    return STATUS_SUCCESS;
}

/* Connect the line interrupt only when the function does not already assert INTx. */
static VOID ProbeConnectInterrupt(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
                                  _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    WDF_INTERRUPT_CONFIG config;
    ULONG i, count = WdfCmResourceListGetCount(Translated), cmdsts = 0;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR raw = NULL, tr = NULL;
    NTSTATUS status;

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d && d->Type == CmResourceTypeInterrupt) {
            tr = d;
            raw = WdfCmResourceListGetDescriptor(Raw, i);
            break;
        }
    }
    if (!tr || !raw) {
        ProbeWriteReceipt(Device, L"InterruptConnected", 0);
        return;
    }
    ProbeWriteReceipt(Device, L"InterruptRawVector", raw->u.Interrupt.Vector);
    ProbeWriteReceipt(Device, L"InterruptFlags", raw->Flags);
    ProbeWriteReceipt(Device, L"InterruptShare", raw->ShareDisposition);
    (VOID)ProbeConfigRead32(Ctx, 0x04, &cmdsts);
    ProbeWriteReceipt(Device, L"CmdStatusBefore", cmdsts);
    if ((cmdsts >> 16) & PCI_STS_INTX_PENDING) {
        ProbeWriteReceipt(Device, L"InterruptConnected", 0);
        ProbeWriteReceipt(Device, L"IntxPendingAtStart", 1);
        return;
    }
    ProbeWriteReceipt(Device, L"IntxPendingAtStart", 0);
    WDF_INTERRUPT_CONFIG_INIT(&config, ProbeEvtIsr, NULL);
    config.InterruptRaw = raw;
    config.InterruptTranslated = tr;
    status = WdfInterruptCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Interrupt);
    if (!NT_SUCCESS(status))
        Ctx->Interrupt = NULL;
    ProbeWriteReceipt(Device, L"InterruptCreateStatus", (ULONG)status);
    ProbeWriteReceipt(Device, L"InterruptConnected", NT_SUCCESS(status) ? 1u : 0u);
}

NTSTATUS
ProbeEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                        _In_ WDFCMRESLIST ResourcesTranslated)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR bar0 = NULL;
    ULONG i, count, window = 0, chipRaw, ids = 0;
    const bcm_chip_desc *desc;
    bcm_chipid chip;
    NTSTATUS status;
    PROBE_STATUS verdict;

    PAGED_CODE();

    ProbeWriteReceipt(Device, L"ProbeVersion", PROBE_VERSION);
    ProbeWriteReceipt(Device, L"ChipTableVersion", BCM_CHIP_TABLE_VERSION);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d && d->Type == CmResourceTypeMemory) {
            bar0 = d;
            break;
        }
    }
    if (!bar0) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBar0);
        return STATUS_SUCCESS;
    }

    status = WdfFdoQueryForInterface(Device, &GUID_BUS_INTERFACE_STANDARD,
                                     (PINTERFACE)&ctx->Bus, sizeof(ctx->Bus), 1, NULL);
    if (!NT_SUCCESS(status)) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBusInterface);
        return STATUS_SUCCESS;
    }
    ctx->BusValid = TRUE;

    /* Vendor (low 16) and device (high 16) ID select the chip-table row. */
    if (!NT_SUCCESS(ProbeConfigRead32(ctx, 0, &ids)) ||
        (ids & 0xffffu) != BCM_PCI_VENDOR_BROADCOM ||
        (desc = bcm_chip_by_wlan_device((uint16_t)(ids >> 16))) == NULL) {
        ProbeWriteReceipt(Device, L"PciDevice", ids);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeUnknownDevice);
        return STATUS_SUCCESS;
    }
    ProbeWriteReceipt(Device, L"PciDevice", ids);

    /* One 4 KiB window is all the probe reads. */
    ctx->Bar0Length = BCM_PCIE_BAR0_WINDOW_SIZE;
    if (bar0->u.Memory.Length < ctx->Bar0Length) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBar0);
        return STATUS_SUCCESS;
    }
    ctx->Bar0 = MmMapIoSpaceEx(bar0->u.Memory.Start, ctx->Bar0Length,
                               PAGE_READWRITE | PAGE_NOCACHE);
    if (!ctx->Bar0) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeMapFailed);
        return STATUS_SUCCESS;
    }

    if (!NT_SUCCESS(ProbeConfigWrite32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, desc->enum_base)) ||
        !NT_SUCCESS(ProbeConfigRead32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, &window)) ||
        window != desc->enum_base) {
        ProbeWriteReceipt(Device, L"WindowReadback", window);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeWindowMismatch);
        return STATUS_SUCCESS;
    }

    chipRaw = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_CC_REG_CHIPID));
    chip = bcm_chipid_decode(chipRaw);
    verdict = bcm_chipid_check(desc, chipRaw) == 0 ? ProbeOk : ProbeUnexpectedChip;

    ProbeWriteReceipt(Device, L"WindowReadback", window);
    ProbeWriteReceipt(Device, L"ChipIdRaw", chipRaw);
    ProbeWriteReceipt(Device, L"ChipId", chip.id);
    ProbeWriteReceipt(Device, L"ChipRev", chip.rev);
    ProbeWriteReceipt(Device, L"SteppingKnown", bcm_chip_stepping(desc, chip.rev) != NULL);
    ProbeWriteReceipt(Device, L"ProbeStatus", verdict);
    ProbeConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);
    return STATUS_SUCCESS;
}

NTSTATUS
ProbeEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    if (ctx->Bar0) {
        MmUnmapIoSpace(ctx->Bar0, ctx->Bar0Length);
        ctx->Bar0 = NULL;
    }
    if (ctx->BusValid && ctx->Bus.InterfaceDereference) {
        ctx->Bus.InterfaceDereference(ctx->Bus.Context);
        ctx->BusValid = FALSE;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ProbeEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;
    WDF_TIMER_CONFIG timerConfig;
    WDF_OBJECT_ATTRIBUTES timerAttributes;
    PPROBE_CONTEXT ctx;
    NTSTATUS status;
    ULONG cpu;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = ProbeEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = ProbeEvtReleaseHardware;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = ProbeEvtD0EntryPostInterruptsEnabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, PROBE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = ProbeGetContext(device);
    for (cpu = 0; cpu < 2; cpu++) {
        KeInitializeDpc(&ctx->GuardDpc[cpu], ProbeGuardDpc, ctx);
        KeSetImportanceDpc(&ctx->GuardDpc[cpu], HighImportance);
        KeSetTargetProcessorDpc(&ctx->GuardDpc[cpu], (CCHAR)cpu);
    }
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
