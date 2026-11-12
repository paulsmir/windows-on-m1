/* SPDX-License-Identifier: MIT */
/*
 * AppleBcmProbe: milestone M2 of docs/drivers/wifi-bt/DESIGN.md.
 *
 * KMDF function driver for PCI\VEN_14E4&DEV_4425 (BCM4378 Wi-Fi function) that does
 * exactly one read-only identification and nothing else:
 *   1. map BAR0 (the first memory resource) uncached;
 *   2. point the BAR0 backplane window (PCI config 0x80) at ChipCommon (0x18000000);
 *   3. read the chip-ID word at offset 0 and decode it;
 *   4. write a receipt under the device's hardware registry key (Device Parameters):
 *        ProbeVersion, ChipIdRaw, ChipId, ChipRev, WindowReadback, ProbeStatus.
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
#include <wdmguid.h>

#include "bcm_chip.h"

#define PROBE_VERSION 1u
#define PROBE_TAG 'pmcB'

typedef enum PROBE_STATUS {
    ProbeNotRun = 0,
    ProbeOk = 1,
    ProbeNoBar0 = 2,
    ProbeMapFailed = 3,
    ProbeNoBusInterface = 4,
    ProbeWindowMismatch = 5,
    ProbeUnexpectedChip = 6,
} PROBE_STATUS;

typedef struct PROBE_CONTEXT {
    PVOID Bar0;
    SIZE_T Bar0Length;
    BUS_INTERFACE_STANDARD Bus;
    BOOLEAN BusValid;
} PROBE_CONTEXT, *PPROBE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PROBE_CONTEXT, ProbeGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE ProbeEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ProbeEvtReleaseHardware;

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

NTSTATUS
ProbeEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                        _In_ WDFCMRESLIST ResourcesTranslated)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR bar0 = NULL;
    ULONG i, count, window = 0, chipRaw;
    bcm_chipid chip;
    NTSTATUS status;
    PROBE_STATUS verdict;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    PAGED_CODE();

    ProbeWriteReceipt(Device, L"ProbeVersion", PROBE_VERSION);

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

    if (!NT_SUCCESS(ProbeConfigWrite32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, BCM_SI_ENUM_BASE)) ||
        !NT_SUCCESS(ProbeConfigRead32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, &window)) ||
        window != BCM_SI_ENUM_BASE) {
        ProbeWriteReceipt(Device, L"WindowReadback", window);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeWindowMismatch);
        return STATUS_SUCCESS;
    }

    chipRaw = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_CC_REG_CHIPID));
    chip = bcm_chipid_decode(chipRaw);
    verdict = bcm_chipid_check_4378(chipRaw) == 0 ? ProbeOk : ProbeUnexpectedChip;

    ProbeWriteReceipt(Device, L"WindowReadback", window);
    ProbeWriteReceipt(Device, L"ChipIdRaw", chipRaw);
    ProbeWriteReceipt(Device, L"ChipId", chip.id);
    ProbeWriteReceipt(Device, L"ChipRev", chip.rev);
    ProbeWriteReceipt(Device, L"ProbeStatus", verdict);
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

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = ProbeEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = ProbeEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, PROBE_CONTEXT);
    return WdfDeviceCreate(&DeviceInit, &attributes, &device);
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, ProbeEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config,
                           WDF_NO_HANDLE);
}
