/* AppleIsp device lifecycle: DriverEntry, PnP start/stop, power.
 * Machine values come from ACPI (ICFG + _CRS), SoC values from the SoC table
 * the contract names, sensor values from the sensor the firmware reports. */
#include "appleisp.h"

#include <acpiioct.h>

DRIVER_INITIALIZE DriverEntry;

/* Evaluates a 4-character ACPI object below the device.  The answer is one
 * integer (DataLength 4 or 8) or one buffer, copied to Out. */
static NTSTATUS EvalObject(PDEVICE_OBJECT Lower, const char Name[4], USHORT WantType, PVOID Out,
                           ULONG OutSize, ULONG *Got)
{
    ACPI_EVAL_INPUT_BUFFER in = {0};
    UCHAR outRaw[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 256] = {0};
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
        out->Argument[0].Type != WantType || out->Argument[0].DataLength > OutSize ||
        FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) + (SIZE_T)out->Argument[0].DataLength >
            sizeof(outRaw) - FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument))
        return STATUS_ACPI_INVALID_DATA;
    RtlZeroMemory(Out, OutSize);
    RtlCopyMemory(Out, out->Argument[0].Data, out->Argument[0].DataLength);
    *Got = out->Argument[0].DataLength;
    return STATUS_SUCCESS;
}

/* Fail closed before any MMIO: unpatched sentinel, unknown layout version,
 * firmware inside Windows RAM, unported SoC, unknown OS firmware. */
static NTSTATUS ReadMachineContract(PAISP_DEVICE Dev)
{
    UCHAR raw[AISP_MACHINE_SIZE];
    ULONG got = 0;
    NTSTATUS status = EvalObject(Dev->KsDevice->NextDeviceObject, "ICFG", ACPI_METHOD_ARGUMENT_BUFFER, raw,
                                 sizeof(raw), &got);
    if (!NT_SUCCESS(status))
        return status;
    if (aisp_machine_decode(raw, got, &Dev->Machine) != AISP_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Dev->Soc = aisp_soc_lookup(Dev->Machine.soc_id);
    if (Dev->Soc == NULL)
        return STATUS_NOT_SUPPORTED;
    if (aisp_fw_heap_top(Dev->Soc, Dev->Machine.fw, &Dev->HeapTop) != AISP_OK)
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

/* Role order from the generator: coproc, dart x n, power-states, extra
 * register pages; two interrupts.  Addresses are whatever ACPI says. */
static NTSTATUS ParseResources(PAISP_DEVICE Dev, PCM_RESOURCE_LIST Translated)
{
    if (Translated == NULL || Translated->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_LIST list = &Translated->List[0].PartialResourceList;
    for (ULONG i = 0; i < list->Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &list->PartialDescriptors[i];
        if (d->Type == CmResourceTypeMemory) {
            if (Dev->WindowCount >= AISP_MAX_WINDOWS)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Dev->WindowPa[Dev->WindowCount] = d->u.Memory.Start;
            Dev->WindowSize[Dev->WindowCount] = d->u.Memory.Length;
            Dev->WindowCount++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            if (Dev->InterruptCount >= RTL_NUMBER_OF(Dev->Interrupt))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Dev->Interrupt[Dev->InterruptCount++] = *d;
        }
    }
    if (Dev->WindowCount < 2 + Dev->Soc->dart_count || Dev->InterruptCount != 2)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* Every register the SoC table names must sit in a declared window. */
    return AispHwCheckWindows(Dev);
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

    status = ReadMachineContract(dev);
    if (!NT_SUCCESS(status))
        return status;
    status = ParseResources(dev, Translated);
    if (!NT_SUCCESS(status))
        return status;
#if AISP_STAGE == 0
    return STATUS_SUCCESS; /* stage 0: contract only, no MMIO */
#else
    {
        /* Mu _PS0 raised the parent domain on the way to D0; touching ISP
         * MMIO with it off would fault the bus, so check it first. */
        UINT64 ps = 0;
        ULONG got = 0;
        status = EvalObject(Device->NextDeviceObject, "PSTA", ACPI_METHOD_ARGUMENT_INTEGER, &ps, sizeof(ps), &got);
        if (!NT_SUCCESS(status) || !aisp_pmgr_ps_active((uint32_t)ps))
            return STATUS_DEVICE_POWER_FAILURE;
    }
    status = AispHwMapWindows(dev);
    if (!NT_SUCCESS(status))
        return status;
    AispHwInitOps(dev);
    /* Boot, prove the firmware answers and the sensor has a table entry, then
     * suspend and power down (Asahi apple_isp_detect_camera at probe). */
    status = AispHwDetect(dev);
#if AISP_STAGE >= 2
    if (NT_SUCCESS(status))
        status = AispCreateFilter(dev); /* formats from the sensor presets */
    if (NT_SUCCESS(status)) {
        /* Line-based connect hands both lines (ISP, DART) to AispIsr; a DART
         * fault is not handled yet (DESIGN.md U10). */
        IO_CONNECT_INTERRUPT_PARAMETERS p;
        RtlZeroMemory(&p, sizeof(p));
        p.Version = CONNECT_LINE_BASED;
        p.LineBased.PhysicalDeviceObject = dev->Pdo;
        p.LineBased.InterruptObject = &dev->IspInterrupt;
        p.LineBased.ServiceRoutine = AispIsr;
        p.LineBased.ServiceContext = dev;
        status = IoConnectInterruptEx(&p);
    }
#endif
    if (!NT_SUCCESS(status))
        AispHwUnmapWindows(dev);
    return status;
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
        AispFreeFilter(dev);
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

/* No static filters: the filter factory is created in StartDevice once the
 * sensor (and so its formats) is known. */
const KSDEVICE_DESCRIPTOR AispDeviceDescriptor = {
    &AispDeviceDispatch,
    0,
    NULL,
    KSDEVICE_DESCRIPTOR_VERSION,
    0,
};

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    return KsInitializeDriver(DriverObject, RegistryPath, &AispDeviceDescriptor);
}
