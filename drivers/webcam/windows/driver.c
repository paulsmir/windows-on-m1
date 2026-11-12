/* AppleIsp device lifecycle: DriverEntry, PnP start/stop, power. */
#include "appleisp.h"

#include <acpiioct.h>

DRIVER_INITIALIZE DriverEntry;

static NTSTATUS EvalInteger(PDEVICE_OBJECT Lower, const char Name[4], UINT64 *Value)
{
    ACPI_EVAL_INPUT_BUFFER in = {0};
    UCHAR outRaw[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 16] = {0};
    PACPI_EVAL_OUTPUT_BUFFER out = (PACPI_EVAL_OUTPUT_BUFFER)outRaw;
    IO_STATUS_BLOCK iosb;
    KEVENT done;
    PIRP irp;
    NTSTATUS status;

    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(&in.MethodNameAsUlong, Name, 4);
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD, Lower, &in, sizeof(in), outRaw,
                                        sizeof(outRaw), FALSE, &done, &iosb);
    if (irp == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    status = IoCallDriver(Lower, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL);
        status = iosb.Status;
    }
    if (!NT_SUCCESS(status))
        return status;
    if (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out->Count != 1 ||
        out->Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER)
        return STATUS_ACPI_INVALID_DATA;
    /* UNKNOWN U9: a 64-bit Name may come back with DataLength 8; accept 4 or 8. */
    if (out->Argument[0].DataLength == sizeof(ULONG)) {
        *Value = out->Argument[0].Argument;
    } else if (out->Argument[0].DataLength == sizeof(UINT64)) {
        RtlCopyMemory(Value, out->Argument[0].Data, sizeof(UINT64));
    } else {
        return STATUS_ACPI_INVALID_DATA;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AispReadBootValues(PAISP_DEVICE Dev)
{
    static const char names[AISP_BOOT_VALUE_COUNT][4] = {
        {'F', 'T', 'X', 'P'}, {'F', 'T', 'X', 'I'}, {'F', 'T', 'X', 'S'}, {'F', 'D', 'T', 'P'},
        {'F', 'D', 'T', 'I'}, {'F', 'D', 'T', 'S'}, {'O', 'S', 'F', 'W'},
    };
    UINT64 v[AISP_BOOT_VALUE_COUNT];
    for (ULONG i = 0; i < AISP_BOOT_VALUE_COUNT; i++) {
        NTSTATUS status = EvalInteger(Dev->KsDevice->NextDeviceObject, names[i], &v[i]);
        if (!NT_SUCCESS(status))
            return status;
    }
    /* Fail closed: an unpatched sentinel, a segment inside Windows RAM or an
     * unknown system firmware stops here, before any MMIO is mapped. */
    if (aisp_boot_values_parse(v, Dev->Segment, &Dev->OsFirmware) != AISP_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (aisp_heap_top_for(AISP_REVISION_T8103, Dev->OsFirmware, &Dev->HeapTop) != AISP_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS ParseResources(PAISP_DEVICE Dev, PCM_RESOURCE_LIST Translated)
{
    static const struct aisp_mmio_window expected[] = AISP_ACPI_WINDOWS;
    ULONG mem = 0;

    if (Translated == NULL || Translated->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_LIST list = &Translated->List[0].PartialResourceList;
    for (ULONG i = 0; i < list->Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &list->PartialDescriptors[i];
        if (d->Type == CmResourceTypeMemory) {
            /* Exact match with the generated contract, in _CRS order. */
            if (mem >= AISP_ACPI_WINDOW_COUNT ||
                (UINT64)d->u.Memory.Start.QuadPart != expected[mem].base ||
                d->u.Memory.Length != expected[mem].size)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Dev->WindowPa[mem] = d->u.Memory.Start;
            Dev->WindowSize[mem] = d->u.Memory.Length;
            mem++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            if (Dev->InterruptCount >= RTL_NUMBER_OF(Dev->Interrupt))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Dev->Interrupt[Dev->InterruptCount++] = *d;
        }
    }
    if (mem != AISP_ACPI_WINDOW_COUNT || Dev->InterruptCount != 2)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS AispAdd(PKSDEVICE Device)
{
    PAISP_DEVICE dev = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*dev), AISP_POOL_TAG);
    if (dev == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    dev->KsDevice = Device;
    dev->Pdo = Device->PhysicalDeviceObject;
    dev->ReadyFrame = -1;
    dev->Stream = AISP_STREAM_IDLE;
    ExInitializeFastMutex(&dev->CommandLock);
    KeInitializeSpinLock(&dev->StreamLock);
    KeInitializeDpc(&dev->Dpc, AispDpc, dev);
    dev->ServiceWork = IoAllocateWorkItem(Device->FunctionalDeviceObject);
    if (dev->ServiceWork == NULL) {
        ExFreePoolWithTag(dev, AISP_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Device->Context = dev;
    return STATUS_SUCCESS;
}

static NTSTATUS AispStart(PKSDEVICE Device, PIRP Irp, PCM_RESOURCE_LIST Translated,
                          PCM_RESOURCE_LIST Untranslated)
{
    PAISP_DEVICE dev = Device->Context;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(Untranslated);

    status = ParseResources(dev, Translated);
    if (!NT_SUCCESS(status))
        return status;
    status = AispReadBootValues(dev);
    if (!NT_SUCCESS(status))
        return status;
#if AISP_STAGE == 0
    return STATUS_SUCCESS; /* stage 0: contract only, no MMIO */
#else
    {
        /* Mu _PS0 raised ps_isp_sys on the way to D0; touching ISP MMIO with
         * the parent domain off would fault the bus, so check it first. */
        UINT64 ps = 0;
        status = EvalInteger(Device->NextDeviceObject, "PSTA", &ps);
        if (!NT_SUCCESS(status) || !aisp_pmgr_ps_active((uint32_t)ps))
            return STATUS_DEVICE_POWER_FAILURE;
    }
    status = AispHwMapWindows(dev);
    if (!NT_SUCCESS(status))
        return status;
    AispHwInitOps(dev);
#if AISP_STAGE == 1
    /* Boot, prove the firmware answers and the sensor is the IMX248, then
     * suspend and power down: the camera is powered only for this check
     * (Asahi apple_isp_detect_camera does the same at probe). */
    return AispHwDetect(dev);
#else
    {
        /* Line-based connect hands both lines (ISP 246, DART 251) to AispIsr;
         * a DART fault is not handled yet (DESIGN.md U10). */
        IO_CONNECT_INTERRUPT_PARAMETERS p;
        RtlZeroMemory(&p, sizeof(p));
        p.Version = CONNECT_LINE_BASED;
        p.LineBased.PhysicalDeviceObject = dev->Pdo;
        p.LineBased.InterruptObject = &dev->IspInterrupt;
        p.LineBased.ServiceRoutine = AispIsr;
        p.LineBased.ServiceContext = dev;
        status = IoConnectInterruptEx(&p);
        if (!NT_SUCCESS(status))
            AispHwUnmapWindows(dev);
    }
    return status; /* stage 2 powers the ISP per stream (pin.c) */
#endif
#endif
}

static void AispStop(PKSDEVICE Device, PIRP Irp)
{
    PAISP_DEVICE dev = Device->Context;
    UNREFERENCED_PARAMETER(Irp);
#if AISP_STAGE >= 1
    AispHwStopStream(dev);
    AispHwShutdown(dev);
    if (dev->IspInterrupt != NULL) {
        IO_DISCONNECT_INTERRUPT_PARAMETERS d;
        RtlZeroMemory(&d, sizeof(d));
        d.Version = CONNECT_LINE_BASED;
        d.ConnectionContext.InterruptObject = dev->IspInterrupt;
        IoDisconnectInterruptEx(&d);
        dev->IspInterrupt = NULL;
    }
    AispHwUnmapWindows(dev);
#else
    UNREFERENCED_PARAMETER(dev);
#endif
}

static void AispRemove(PKSDEVICE Device, PIRP Irp)
{
    AispStop(Device, Irp);
    if (Device->Context != NULL) {
        PAISP_DEVICE dev = Device->Context;
        /* TODO before stage 2 (DESIGN.md U8): drain a queued service work
         * item and the DPC before freeing the context. */
        if (dev->ServiceWork != NULL)
            IoFreeWorkItem(dev->ServiceWork);
        for (ULONG i = 0; i < 2; i++)
            if (dev->Staging[i] != NULL)
                ExFreePoolWithTag(dev->Staging[i], AISP_POOL_TAG);
        ExFreePoolWithTag(Device->Context, AISP_POOL_TAG);
        Device->Context = NULL;
    }
}

static void AispSetPower(PKSDEVICE Device, PIRP Irp, DEVICE_POWER_STATE To, DEVICE_POWER_STATE From)
{
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(From);
#if AISP_STAGE >= 1
    /* Leaving D0 always stops the sensor channel and the ASC; the next stream
     * boots the firmware again (DESIGN.md "Power"). */
    if (To != PowerDeviceD0) {
        PAISP_DEVICE dev = Device->Context;
        AispHwStopStream(dev);
        AispHwShutdown(dev);
    }
#else
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(To);
#endif
}

static const KSDEVICE_DISPATCH AispDeviceDispatch = {
    AispAdd,      /* Add */
    AispStart,    /* Start */
    NULL,         /* PostStart */
    NULL,         /* QueryStop */
    NULL,         /* CancelStop */
    AispStop,     /* Stop */
    NULL,         /* QueryRemove */
    NULL,         /* CancelRemove */
    AispRemove,   /* Remove */
    NULL,         /* QueryCapabilities */
    AispStop,     /* SurpriseRemoval: quiesce only; Remove frees */
    NULL,         /* QueryPower */
    AispSetPower, /* SetPower */
    NULL,         /* QueryInterface */
};

static const KSFILTER_DESCRIPTOR *const AispFilters[] = {&AispFilterDescriptor};

const KSDEVICE_DESCRIPTOR AispDeviceDescriptor = {
    &AispDeviceDispatch,
    RTL_NUMBER_OF(AispFilters),
    AispFilters,
    KSDEVICE_DESCRIPTOR_VERSION,
    0,
};

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    return KsInitializeDriver(DriverObject, RegistryPath, &AispDeviceDescriptor);
}
