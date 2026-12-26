/* SPDX-License-Identifier: MIT */
/*
 * AppleTypeCPort: UrsCx client for one Apple USB-C port (ACPI\APPL0007).
 *
 * UrsCx enumerates the host child (URS\APPL0007&HOST, inbox usbxhci) when the port is a
 * USB host and removes it on Detach.  Two modes, chosen per port and boot (atc_choose_mode):
 *  - ATC_MODE_OWN: this driver owns port controller, PHY, USB controller core, its DARTs and
 *    the display crossbar.  own_port.c; docs/drivers/tb-extdisplay/E3_PORT.md.
 *  - ATC_MODE_FOLLOW: m1n1 (EL2) owns them; this driver only follows PORT_STATE of the
 *    mailbox and reports the host role release through GUEST_ROLE.  This file;
 *    docs/drivers/usb/DESIGN.md sections 4.1 and 5.4.
 *
 * KMDF/UrsCx calls follow the WDK 26100 headers km/urs/1.0/UrsDevice.h.
 */
#include <initguid.h>
#include <ntddk.h>
#include <wdf.h>
#include <UrsCx.h>

#include "apple_typec_logic.h"
#include "own_port.h"
#include "../../shared/include/apple_typec_mailbox.h"

typedef struct {
    atc_mode mode;             /* set by the resource filter, before the hardware */
    OWN_PORT own;
    volatile ULONG *mbox;      /* mapped mailbox window (this port) */
    SIZE_T mbox_len;
    WDFINTERRUPT interrupt;
    atc_port_tracker tracker;
} ATC_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ATC_CONTEXT, AtcGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AtcEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE AtcEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AtcEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AtcEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AtcEvtD0Exit;
EVT_WDF_DRIVER_UNLOAD AtcEvtDriverUnload;
EVT_WDF_INTERRUPT_ISR AtcEvtIsr;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED AtcEvtInterruptsConnected;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED AtcEvtInterruptsLeaving;
EVT_WDF_INTERRUPT_DPC AtcEvtDpc;
EVT_URS_DEVICE_FILTER_RESOURCE_REQUIREMENTS AtcEvtFilterResources;
EVT_URS_SET_ROLE AtcEvtSetRole;

static ULONG AtcRead(ATC_CONTEXT *ctx, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)ctx->mbox + off));
}

static VOID AtcWrite(ATC_CONTEXT *ctx, ULONG off, ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)ctx->mbox + off), value);
}

static VOID AtcReport(WDFDEVICE device, atc_urs_event ev)
{
    if (ev == ATC_URS_PORT_TYPE_DFP)
        UrsReportHardwareEvent(device, UrsHardwareEventPortTypeDfp);
    else if (ev == ATC_URS_DETACH)
        UrsReportHardwareEvent(device, UrsHardwareEventDetach);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    WDFDRIVER driver;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, AtcEvtDeviceAdd);
    config.EvtDriverUnload = AtcEvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config,
                             &driver);
    if (!NT_SUCCESS(status))
        return status;
    return OwnDriverLoad(driver); /* on failure it leaves nothing behind */
}

VOID AtcEvtDriverUnload(WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    OwnDriverUnload();
}

NTSTATUS AtcEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_INTERRUPT_CONFIG icfg;
    URS_CONFIG urs;
    WDFDEVICE device;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    status = UrsDeviceInitInitialize(DeviceInit);
    if (!NT_SUCCESS(status))
        return status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AtcEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AtcEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AtcEvtD0Entry;
    pnp.EvtDeviceD0Exit = AtcEvtD0Exit;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = AtcEvtInterruptsConnected;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = AtcEvtInterruptsLeaving;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, ATC_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
        return status;

    URS_CONFIG_INIT(&urs, UrsHostInterfaceTypeXhci, AtcEvtFilterResources);
    urs.EvtUrsSetRole = AtcEvtSetRole;
    status = UrsDeviceInitialize(device, &urs);
    if (!NT_SUCCESS(status))
        return status;
    /* Role events come from this driver (port state), not from ID-pin GPIOs. */
    UrsSetHardwareEventSupport(device, TRUE);

    status = OwnPortCreate(device, &AtcGetContext(device)->own);
    if (!NT_SUCCESS(status))
        return status;

    /* One interrupt is left to this device after the resource filter: of the mailbox, or
     * of the port controllers.  KMDF binds it to the interrupt resource it receives. */
    WDF_INTERRUPT_CONFIG_INIT(&icfg, AtcEvtIsr, AtcEvtDpc);
    status = WdfInterruptCreate(device, &icfg, WDF_NO_OBJECT_ATTRIBUTES,
                                &AtcGetContext(device)->interrupt);
    AtcGetContext(device)->own.Interrupt = AtcGetContext(device)->interrupt;
    return status;
}

/* Moves the xHCI window and the xHCI interrupt to the host role; keeps the rest (contracts
 * with the generated ACPI: atc_resource_goes_to_host, atc_owned_resource_goes_to_host). */
NTSTATUS AtcEvtFilterResources(WDFDEVICE Device, WDFIORESREQLIST IoResourceRequirementsList,
                               URSIORESLIST HostRoleResources, URSIORESLIST FunctionRoleResources)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);
    ULONG configs, c;
    NTSTATUS status;

    ctx->mode = ATC_MODE_REFUSE;
    ctx->own.Row = NULL;
    UNREFERENCED_PARAMETER(FunctionRoleResources); /* no function role on this platform */

    /* Each logical configuration carries the same descriptors (ACPI _CRS). The host role
     * lists are filled from the first configuration only. */
    configs = WdfIoResourceRequirementsListGetCount(IoResourceRequirementsList);
    for (c = 0; c < configs; c++) {
        WDFIORESLIST list = WdfIoResourceRequirementsListGetIoResList(IoResourceRequirementsList, c);
        ULONG count = WdfIoResourceListGetCount(list);
        ULONG i, pos = 0;

        if (c == 0) {
            PIO_RESOURCE_DESCRIPTOR xhci = WdfIoResourceListGetDescriptor(list, 0);
            const ATC_TABLE_PORT *row;

            if (!xhci || xhci->Type != CmResourceTypeMemory)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            ctx->own.Host.base = (ULONG64)xhci->u.Memory.MinimumAddress.QuadPart;
            ctx->own.Host.size = xhci->u.Memory.Length;
            ctx->mode = OwnChooseMode(ctx->own.Host.base, &row);
            if (ctx->mode == ATC_MODE_REFUSE)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            if (ctx->mode == ATC_MODE_OWN)
                ctx->own.Row = row;
        }
        for (i = 0; i < count; i++) {
            PIO_RESOURCE_DESCRIPTOR d = WdfIoResourceListGetDescriptor(list, pos);
            int to_host, interrupt;

            if (!d)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            interrupt = d->Type == CmResourceTypeInterrupt;
            if (!interrupt && d->Type != CmResourceTypeMemory)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            to_host = ctx->mode == ATC_MODE_OWN
                          ? atc_owned_resource_goes_to_host(i, interrupt, count)
                          : atc_resource_goes_to_host(i, interrupt, count);
            if (to_host < 0)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            if (!to_host) {
                pos++;
                continue;
            }
            if (c == 0) {
                status = UrsIoResourceListAppendDescriptor(HostRoleResources, d);
                if (!NT_SUCCESS(status))
                    return status;
            }
            WdfIoResourceListRemove(list, pos);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);
    ULONG i, n = WdfCmResourceListGetCount(Translated);

    UNREFERENCED_PARAMETER(Raw);
    if (ctx->mode == ATC_MODE_OWN)
        return OwnPrepare(&ctx->own, Translated);
    if (ctx->mode != ATC_MODE_FOLLOW)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d && d->Type == CmResourceTypeMemory && !ctx->mbox) {
            if (d->u.Memory.Length < ATC_MBOX_STRIDE)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            ctx->mbox = (volatile ULONG *)MmMapIoSpaceEx(d->u.Memory.Start, ATC_MBOX_STRIDE,
                                                         PAGE_READWRITE | PAGE_NOCACHE);
            ctx->mbox_len = ATC_MBOX_STRIDE;
        }
    }
    if (!ctx->mbox)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!atc_mailbox_compatible(AtcRead(ctx, ATC_MBOX_MAGIC), AtcRead(ctx, ATC_MBOX_VERSION)))
        return STATUS_DEVICE_CONFIGURATION_ERROR; /* never drive an unknown ABI */
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    UNREFERENCED_PARAMETER(Translated);
    if (ctx->mode == ATC_MODE_OWN)
        OwnRelease(&ctx->own);
    if (ctx->mbox) {
        AtcWrite(ctx, ATC_MBOX_GUEST_ROLE, 0);
        MmUnmapIoSpace((PVOID)ctx->mbox, ctx->mbox_len);
        ctx->mbox = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    UNREFERENCED_PARAMETER(PreviousState);
    if (ctx->mode == ATC_MODE_OWN)
        return OwnD0Entry(&ctx->own);
    /* Report the boot state once (cold plug, including a reason-4 boot plan). */
    AtcReport(Device, atc_track_port_state(&ctx->tracker, AtcRead(ctx, ATC_MBOX_PORT_STATE)));
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    if (ctx->mode == ATC_MODE_OWN)
        OwnD0Exit(&ctx->own);
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtInterruptsConnected(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    UNREFERENCED_PARAMETER(PreviousState);
    if (ctx->mode == ATC_MODE_OWN)
        OwnInterruptConnected(&ctx->own, TRUE);
    return STATUS_SUCCESS;
}

NTSTATUS AtcEvtInterruptsLeaving(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    if (ctx->mode == ATC_MODE_OWN)
        OwnInterruptConnected(&ctx->own, FALSE);
    return STATUS_SUCCESS;
}

BOOLEAN AtcEvtIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    ATC_CONTEXT *ctx = AtcGetContext(WdfInterruptGetDevice(Interrupt));
    ULONG seq;

    UNREFERENCED_PARAMETER(MessageID);
    if (ctx->mode == ATC_MODE_OWN)
        return OwnIsr(&ctx->own);
    if (!ctx->mbox)
        return FALSE;
    seq = AtcRead(ctx, ATC_MBOX_EVENT_SEQ);
    if (!atc_isr_claim(seq, AtcRead(ctx, ATC_MBOX_ACK_SEQ)))
        return FALSE; /* level line not ours */
    AtcWrite(ctx, ATC_MBOX_ACK_SEQ, seq); /* lowers the level line */
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

VOID AtcEvtDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    WDFDEVICE device = WdfInterruptGetDevice(Interrupt);
    ATC_CONTEXT *ctx = AtcGetContext(device);

    UNREFERENCED_PARAMETER(AssociatedObject);
    AtcReport(device, atc_track_port_state(&ctx->tracker, AtcRead(ctx, ATC_MBOX_PORT_STATE)));
}

/* UrsCx created (Host) or removed (None) the host child, or is about to: the documentation
 * does not say which. */
NTSTATUS AtcEvtSetRole(WDFDEVICE Device, URS_ROLE Role)
{
    ATC_CONTEXT *ctx = AtcGetContext(Device);

    if (Role == UrsRoleFunction)
        return STATUS_NOT_SUPPORTED;
    if (ctx->mode == ATC_MODE_OWN) {
        OwnSetRole(&ctx->own, Role == UrsRoleHost);
        return STATUS_SUCCESS;
    }
    if (!ctx->mbox)
        return STATUS_DEVICE_NOT_READY;
    AtcWrite(ctx, ATC_MBOX_GUEST_ROLE, atc_guest_role_for(Role == UrsRoleHost));
    return STATUS_SUCCESS;
}
