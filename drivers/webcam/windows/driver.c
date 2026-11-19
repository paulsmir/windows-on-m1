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
    /* Room for the largest object (IDAP, 0x328 bytes) and the headers. */
    const ULONG rawSize = (ULONG)sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 0x400;
    PUCHAR outRaw;
    PACPI_EVAL_OUTPUT_BUFFER out;
    IO_STATUS_BLOCK iosb;
    KEVENT done;
    PIRP irp;
    NTSTATUS status;

    if (OutSize > 0x400)
        return STATUS_INVALID_PARAMETER;
    outRaw = ExAllocatePool2(POOL_FLAG_NON_PAGED, rawSize, AISP_POOL_TAG);
    if (outRaw == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    out = (PACPI_EVAL_OUTPUT_BUFFER)outRaw;
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(&in.MethodNameAsUlong, Name, 4);
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD, Lower, &in, sizeof(in), outRaw, rawSize, FALSE,
                                        &done, &iosb);
    if (irp == NULL) {
        ExFreePoolWithTag(outRaw, AISP_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    status = IoCallDriver(Lower, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL);
        status = iosb.Status;
    }
    if (NT_SUCCESS(status) &&
        (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out->Count != 1 ||
         out->Argument[0].Type != WantType || out->Argument[0].DataLength > OutSize ||
         FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) + (SIZE_T)out->Argument[0].DataLength >
             rawSize - FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument)))
        status = STATUS_ACPI_INVALID_DATA;
    if (NT_SUCCESS(status)) {
        RtlZeroMemory(Out, OutSize);
        RtlCopyMemory(Out, out->Argument[0].Data, out->Argument[0].DataLength);
        *Got = out->Argument[0].DataLength;
    }
    ExFreePoolWithTag(outRaw, AISP_POOL_TAG);
    return status;
}

NTSTATUS AispParentPowered(PAISP_DEVICE Dev)
{
    UINT64 ps = 0;
    ULONG got = 0;
    NTSTATUS status =
        EvalObject(Dev->KsDevice->NextDeviceObject, "PSTA", ACPI_METHOD_ARGUMENT_INTEGER, &ps, sizeof(ps), &got);
    if (!NT_SUCCESS(status) || !aisp_pmgr_ps_active((uint32_t)ps))
        return STATUS_DEVICE_POWER_FAILURE;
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
    /* ISP DART address filter of this boot (IDAP, filled by Mu from the
     * ADT).  Unfilled or malformed: fail closed, like ICFG. */
    {
        PUCHAR idap = ExAllocatePool2(POOL_FLAG_NON_PAGED, AISP_IDAP_SIZE(AISP_DAPF_T8020_ENTRY), AISP_POOL_TAG);
        if (idap == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        status = EvalObject(Dev->KsDevice->NextDeviceObject, "IDAP", ACPI_METHOD_ARGUMENT_BUFFER, idap,
                            AISP_IDAP_SIZE(AISP_DAPF_T8020_ENTRY), &got);
        int rc = NT_SUCCESS(status) ? aisp_idap_decode(idap, got, &Dev->Dapf) : AISP_E_ARG;
        ExFreePoolWithTag(idap, AISP_POOL_TAG);
        Dev->DapfError = NT_SUCCESS(status) ? (ULONG)rc : (ULONG)status;
        if (!NT_SUCCESS(status))
            return status;
        if (rc != AISP_OK)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        /* Entry 0 = this boot's firmware text (ICFG segment 0); no entry in
         * guest RAM (cross-review F4). */
        rc = aisp_dapf_check_machine(&Dev->Dapf, &Dev->Machine);
        if (rc != AISP_OK) {
            Dev->DapfError = (ULONG)(0x200 - rc);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }
    return STATUS_SUCCESS;
}

/* Role order from the generator: coproc, dart x n, power-states, extra
 * register pages; two interrupts.  Addresses are whatever ACPI says. */
static NTSTATUS ParseResources(PAISP_DEVICE Dev, PCM_RESOURCE_LIST Translated)
{
    if (Translated == NULL || Translated->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_LIST list = &Translated->List[0].PartialResourceList;
    /* A STOP/START rebalance parses again: start from empty (finding 4). */
    Dev->WindowCount = 0;
    Dev->InterruptCount = 0;
    RtlZeroMemory(Dev->WindowPa, sizeof(Dev->WindowPa));
    RtlZeroMemory(Dev->WindowSize, sizeof(Dev->WindowSize));
    RtlZeroMemory(Dev->Interrupt, sizeof(Dev->Interrupt));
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

/* Receipt in the device's "Device Parameters" key:
 *   reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0004\0\Device Parameters"
 * Best effort; never changes the device state. */
static VOID PutDword(HANDLE Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (void)ZwSetValueKey(Key, &n, 0, REG_DWORD, &Value, sizeof(Value));
}

static VOID PutQword(HANDLE Key, PCWSTR Name, ULONG64 Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (void)ZwSetValueKey(Key, &n, 0, REG_QWORD, &Value, sizeof(Value));
}

static VOID PutBinary(HANDLE Key, PCWSTR Name, const VOID *Data, ULONG Size)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (void)ZwSetValueKey(Key, &n, 0, REG_BINARY, (PVOID)Data, Size);
}

VOID AispWriteReceipt(PAISP_DEVICE Dev, PCWSTR Step, NTSTATUS Status)
{
    HANDLE key;
    UNICODE_STRING n;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !NT_SUCCESS(IoOpenDeviceRegistryKey(Dev->Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE, &key)))
        return;
    RtlInitUnicodeString(&n, L"AispStep");
    (void)ZwSetValueKey(key, &n, 0, REG_SZ, (PVOID)Step, (ULONG)((wcslen(Step) + 1) * sizeof(WCHAR)));
    PutDword(key, L"AispStage", AISP_STAGE);
    PutDword(key, L"AispStatus", (ULONG)Status);
    PutDword(key, L"AispSocId", Dev->Machine.soc_id);
    PutDword(key, L"AispOsFirmware", (ULONG)Dev->Machine.fw);
    PutDword(key, L"AispBootPhase", (ULONG)Dev->Boot.phase);
    PutDword(key, L"AispBootError", (ULONG)Dev->Boot.error);
    PutDword(key, L"AispRevision", Dev->Boot.revision);
    PutDword(key, L"AispChanCount", Dev->Boot.stage1.chan_count);
    PutDword(key, L"AispExtraSize", Dev->Boot.stage1.extra_size);
    PutDword(key, L"AispLastCmdOpcode", Dev->LastCmdOpcode);
    PutDword(key, L"AispLastCmdStatus", (ULONG)Dev->LastCmdStatus);
    PutDword(key, L"AispChannels", Dev->Config.num_channels);
    PutDword(key, L"AispSensorVersion", Dev->Sensor.version);
    /* Privacy review P5: never the serial or a hash of it (an identifier);
     * only whether one was read and its length. */
    {
        ULONG len = 0;
        while (len < sizeof(Dev->Sensor.module_sn) && Dev->Sensor.module_sn[len])
            len++;
        PutDword(key, L"AispSensorSerialRead", len != 0 ? 1u : 0u);
        PutDword(key, L"AispSensorSerialLength", len);
    }
    PutDword(key, L"AispFirmwareBoots", Dev->FirmwareBoots);
    PutDword(key, L"AispIspIrqs", (ULONG)Dev->IspIrqs);
    PutDword(key, L"AispIrqConnect", (ULONG)Dev->IrqConnectStatus);
    PutDword(key, L"AispSmMallocs", (ULONG)Dev->SmMallocs);
    PutDword(key, L"AispSmFrees", (ULONG)Dev->SmFrees);
    PutDword(key, L"AispS2aHeld", Dev->S2aHeld);
    PutDword(key, L"AispDartFaults", (ULONG)Dev->DartFaults);
    PutDword(key, L"AispDartFaultInstance", Dev->DartFault.instance);
    PutDword(key, L"AispDartFaultError", Dev->DartFault.error); /* the ERROR word: cause code, no address */
    PutDword(key, L"AispFramesDelivered", Dev->FramesDelivered);
    PutDword(key, L"AispFramesDropped", Dev->FramesDropped);
    PutDword(key, L"AispSetfileSize", Dev->SetfileSize);
    PutDword(key, L"AispSetfileState", Dev->SetfileState);
    PutDword(key, L"AispFaultTeardowns", Dev->FaultTeardowns);
    PutDword(key, L"AispDartInvalTimeouts", Dev->DartInvalTimeouts);
    PutDword(key, L"AispIrqStorms", Dev->IrqStorms);
    PutDword(key, L"AispDartStatusAtStart", Dev->DartStatusAtStart);
    PutDword(key, L"AispArmed", Dev->Armed);
    PutDword(key, L"AispDmaLeakedRegions", Dev->DmaLeakedRegions);
    PutDword(key, L"AispQuiesceTimeouts", Dev->QuiesceTimeouts);
    PutDword(key, L"AispSvcFaulted", Dev->SvcFaulted ? 1u : 0u);
    /* DAPF (DAPF.md option A): entries of this boot, the step's result and the
     * read-back of slots 0 and 1 (r0, r4, start lo/hi, end lo/hi). */
    PutDword(key, L"AispDapfEntries", Dev->Dapf.count);
    PutDword(key, L"AispDapfError", Dev->DapfError);
    PutDword(key, L"AispDapfProgrammed", Dev->DapfProgrammed);
    /* Round 2, R2: pass/fail and a count; the words only in the diagnostic build. */
    {
        ULONG ok = Dev->DapfError == 0 && Dev->DapfProgrammed != 0;
        ULONG slots = ok ? Dev->Dapf.count
                         : (Dev->DapfError >= 0x100 && Dev->DapfError < 0x100 + Dev->Dapf.count ? Dev->DapfError - 0x100
                                                                                                 : 0);
        PutDword(key, L"AispDapfVerifyPass", ok);
        PutDword(key, L"AispDapfVerifiedSlots", slots);
    }
    PutDword(key, L"AispParentPowerRefusals", Dev->ParentPowerRefusals);
    /* DART ERROR words as found at the last DartInit, before the clear (the
     * address words only in the diagnostic build). */
    {
        ULONG words[AISP_DART_ERR_SLOTS];
        for (ULONG i = 0; i < AISP_DART_ERR_SLOTS; i++)
            words[i] = Dev->DartErrorAtInit[i][0];
        PutBinary(key, L"AispDartErrorWordsAtInit", words, sizeof(words));
    }
#if AISP_DIAG
    /* Physical addresses only in the diagnostic build (privacy review P5). */
    PutQword(key, L"AispFwTextPhys", Dev->Machine.seg[0].phys);
    PutQword(key, L"AispFwDataPhys", Dev->Machine.seg[1].phys);
    PutQword(key, L"AispTableIova", Dev->Boot.table_iova);
    PutDword(key, L"AispArgsOffset", Dev->Boot.stage1.args_offset); /* offset in the firmware's region */
    PutBinary(key, L"AispDartFault", &Dev->DartFault, sizeof(Dev->DartFault)); /* instance, ERROR, ADDR lo/hi */
    PutBinary(key, L"AispDapfReadback", Dev->DapfReadback,
              Dev->Dapf.count * (ULONG)sizeof(Dev->DapfReadback[0])); /* slots 0..count-1 */
    PutBinary(key, L"AispDartErrorAtInit", Dev->DartErrorAtInit, sizeof(Dev->DartErrorAtInit));
    /* Boot-failure snapshot (appleisp.h AISP_DIAG); all zero when no step failed. */
    PutDword(key, L"AispDiagTaken", Dev->Diag.taken);
    PutDword(key, L"AispDiagPhase", Dev->Diag.fail_phase);
    PutDword(key, L"AispDiagError", (ULONG)Dev->Diag.fail_error);
    PutDword(key, L"AispDiagElapsedUs", Dev->DiagElapsedUs);
    PutDword(key, L"AispDiagControl", Dev->Diag.control);
    PutDword(key, L"AispDiagStatus", Dev->Diag.status);
    PutBinary(key, L"AispDiagGpio", Dev->Diag.gpio, sizeof(Dev->Diag.gpio));
    PutDword(key, L"AispDiagBusy0", Dev->Diag.busy[0]);
    PutDword(key, L"AispDiagBusy1", Dev->Diag.busy[1]);
    PutDword(key, L"AispDiagMboxIrqStatus", Dev->Diag.mbox_irq_status);
    PutDword(key, L"AispDiagMboxIrqEnable", Dev->Diag.mbox_irq_enable);
    PutDword(key, L"AispDiagSensorClockEn", Dev->Diag.sensor_clock_en);
    PutBinary(key, L"AispDiagPs", Dev->Diag.ps, Dev->Diag.ps_count * (ULONG)sizeof(Dev->Diag.ps[0]));
    PutBinary(key, L"AispDiagDart", Dev->DiagDart, sizeof(Dev->DiagDart));
    PutDword(key, L"AispDiagDapfMapped", Dev->DiagDapfMapped);
    PutBinary(key, L"AispDiagDapf", Dev->DiagDapf, sizeof(Dev->DiagDapf));
    PutDword(key, L"AispDiagPmgrMapped", Dev->DiagPmgrMapped);
    PutDword(key, L"AispDiagPsIspSys", Dev->DiagPsIspSys);
    PutDword(key, L"AispDiagPsRmx", Dev->DiagPsRmx);
#endif
    ZwClose(key);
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
    KeInitializeMutex(&dev->StateLock, 0);
    aisp_svc_init(&dev->Svc);
    KeInitializeSpinLock(&dev->SvcLock);
    dev->Halting = 1; /* nothing booted */
    dev->ServiceWork = IoAllocateWorkItem(Device->FunctionalDeviceObject);
    dev->ResumeWork = IoAllocateWorkItem(Device->FunctionalDeviceObject);
    dev->FaultWork = IoAllocateWorkItem(Device->FunctionalDeviceObject);
    dev->StormWork = IoAllocateWorkItem(Device->FunctionalDeviceObject);
    aisp_storm_init(&dev->Storm);
#if AISP_STAGE >= 1
    for (CCHAR i = 0; i < 2; i++) {
        KeInitializeDpc(&dev->StormDpc[i], AispStormDpc, dev);
        KeSetTargetProcessorDpc(&dev->StormDpc[i], i); /* PASSIVE here; the ISR picks the other one */
    }
#endif
    dev->Scratch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(AISP_SCRATCH), AISP_POOL_TAG);
    if (dev->ServiceWork == NULL || dev->ResumeWork == NULL || dev->FaultWork == NULL || dev->StormWork == NULL ||
        dev->Scratch == NULL) {
        if (dev->StormWork != NULL)
            IoFreeWorkItem(dev->StormWork);
        if (dev->ServiceWork != NULL)
            IoFreeWorkItem(dev->ServiceWork);
        if (dev->ResumeWork != NULL)
            IoFreeWorkItem(dev->ResumeWork);
        if (dev->FaultWork != NULL)
            IoFreeWorkItem(dev->FaultWork);
        if (dev->Scratch != NULL)
            ExFreePoolWithTag(dev->Scratch, AISP_POOL_TAG);
        ExFreePoolWithTag(dev, AISP_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Device->Context = dev;
    return STATUS_SUCCESS;
}

#if AISP_CONNECT_IRQ
/* Line-based connect hands every interrupt resource of _CRS (ISP AIC 246,
 * ISP-DART AIC 251; level) to AispIsr. */
static NTSTATUS AispConnectIrq(PAISP_DEVICE Dev)
{
    IO_CONNECT_INTERRUPT_PARAMETERS p;
    if (Dev->IspInterrupt != NULL)
        return STATUS_SUCCESS;
    RtlZeroMemory(&p, sizeof(p));
    p.Version = CONNECT_LINE_BASED;
    p.LineBased.PhysicalDeviceObject = Dev->Pdo;
    p.LineBased.InterruptObject = &Dev->IspInterrupt;
    p.LineBased.ServiceRoutine = AispIsr;
    p.LineBased.ServiceContext = Dev;
    Dev->IrqConnectStatus = IoConnectInterruptEx(&p);
    if (!NT_SUCCESS(Dev->IrqConnectStatus))
        Dev->IspInterrupt = NULL;
    return Dev->IrqConnectStatus;
}
#endif

#if AISP_STAGE >= 1
/* Whoever takes the pointer disconnects: PnP stop/remove or the storm work. */
static VOID AispDisconnectIrq(PAISP_DEVICE Dev)
{
    PKINTERRUPT i = InterlockedExchangePointer((PVOID volatile *)&Dev->IspInterrupt, NULL);
    if (i != NULL) {
        IO_DISCONNECT_INTERRUPT_PARAMETERS d;
        RtlZeroMemory(&d, sizeof(d));
        d.Version = CONNECT_LINE_BASED;
        d.ConnectionContext.InterruptObject = i;
        IoDisconnectInterruptEx(&d);
    }
}

/* EXP2800 storm guard, DISPATCH on a processor the storm is not holding. */
VOID AispStormDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    PAISP_DEVICE dev = Context;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    if (dev != NULL && InterlockedCompareExchange(&dev->StormOutstanding, 1, 0) == 0)
        IoQueueWorkItem(dev->StormWork, AispStormWork, CriticalWorkQueue, dev);
}

/* PASSIVE: disconnect the interrupt (Windows masks the line once no ISR is
 * connected), keep the device faulted, write the receipt.  Not under
 * StateLock: a detection holding it must not keep the storm alive. */
VOID AispStormWork(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAISP_DEVICE dev = Context;
    UNREFERENCED_PARAMETER(DeviceObject);
    if (dev == NULL)
        return;
    AispDisconnectIrq(dev);
    dev->IrqStorms++;
    InterlockedExchange(&dev->DeviceFault, 1);
    AispWriteReceipt(dev, L"irq-storm", STATUS_DEVICE_HARDWARE_ERROR);
    InterlockedExchange(&dev->StormOutstanding, 0); /* last access to dev */
}

/* One-shot arm (EXP2800 process fix): TRUE when Device Parameters AispArm
 * was 1; the value is deleted, so the next start is inert again. */
static BOOLEAN AispArmConsume(PAISP_DEVICE Dev)
{
#if AISP_ARM_GATE
    HANDLE key;
    UNICODE_STRING n;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG got = 0;
    BOOLEAN armed = FALSE;
    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Dev->Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, &key)))
        return FALSE;
    RtlInitUnicodeString(&n, L"AispArm");
    if (NT_SUCCESS(ZwQueryValueKey(key, &n, KeyValuePartialInformation, buf, sizeof(buf), &got))) {
        const KEY_VALUE_PARTIAL_INFORMATION *v = (const KEY_VALUE_PARTIAL_INFORMATION *)buf;
        armed = v->Type == REG_DWORD && v->DataLength == sizeof(ULONG) && *(const ULONG *)v->Data == 1;
        (void)ZwDeleteValueKey(key, &n);
    }
    ZwClose(key);
    Dev->Armed = armed ? 1u : 0u;
    return armed;
#else
    Dev->Armed = 1;
    UNREFERENCED_PARAMETER(Dev);
    return TRUE;
#endif
}
#endif

static NTSTATUS AispStart(PKSDEVICE Device, PIRP Irp, PCM_RESOURCE_LIST Translated,
                          PCM_RESOURCE_LIST Untranslated)
{
    PAISP_DEVICE dev = Device->Context;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(Untranslated);

    status = ReadMachineContract(dev);
    if (!NT_SUCCESS(status)) {
        AispWriteReceipt(dev, L"contract", status);
        return status;
    }
    status = ParseResources(dev, Translated);
    if (!NT_SUCCESS(status)) {
        AispWriteReceipt(dev, L"resources", status);
        return status;
    }
#if AISP_STAGE == 0
    AispWriteReceipt(dev, L"stage0-ok", STATUS_SUCCESS);
    return STATUS_SUCCESS; /* stage 0: contract only, no MMIO */
#else
    /* Mu _PS0 raised the parent domain on the way to D0; touching ISP MMIO
     * with it off would fault the bus, so check it first (and again at every
     * power-up, AispHwPowerUpAndBoot). */
    if (!NT_SUCCESS(AispParentPowered(dev))) {
        AispWriteReceipt(dev, L"parent-power", STATUS_DEVICE_POWER_FAILURE);
        return STATUS_DEVICE_POWER_FAILURE;
    }
    status = AispHwMapWindows(dev);
    if (!NT_SUCCESS(status))
        return status;
    AispHwInitOps(dev);
    /* EXP2800: every DART status bit is cleared (a previous instance or boot
     * may have left one holding the level line) and the ISR's DART gate is
     * open BEFORE the line is connected, so the first invocation can always
     * clear what asserts it (Asahi apple_dart_hw_reset order). */
    AispStateLock(dev);
    dev->InD0 = TRUE; /* PnP start leaves the device in D0 */
    AispHwQuiesceDart(dev);
    AispHwSetRegsLive(dev, TRUE);
    AispStateUnlock(dev);
    aisp_storm_init(&dev->Storm);
#if AISP_CONNECT_IRQ
    /* Interrupts before detection (S1b): the boot doorbells and the detection
     * replies raise the ISP line once mbox_irq_enable = ALL; the DART line
     * carries faults. */
    status = AispConnectIrq(dev);
    if (!NT_SUCCESS(status)) {
        AispWriteReceipt(dev, L"interrupt", status);
        AispStateLock(dev);
        AispHwSetRegsLive(dev, FALSE);
        AispStateUnlock(dev);
        AispHwUnmapWindows(dev);
        return status;
    }
#endif
    /* EXP2800 process fix: no firmware boot at device start unless the bench
     * armed this start (one-shot).  Unarmed, the device starts inert: no ISP
     * power, no firmware, no filter. */
    if (!AispArmConsume(dev)) {
        AispWriteReceipt(dev, L"start-unarmed", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    /* Boot, prove the firmware answers and the sensor has a table entry, then
     * suspend and power down (Asahi apple_isp_detect_camera at probe).  Every
     * boot/shutdown runs under StateLock (R4); the KS calls below run outside
     * it (R5: never StateLock -> KS internal mutex). */
    AispStateLock(dev);
    status = AispHwDetect(dev);
    AispStateUnlock(dev);
    AispWriteReceipt(dev, NT_SUCCESS(status) ? L"detect-ok" : L"detect", status);
#if AISP_STAGE >= 2
    /* One filter factory per device lifetime: a STOP/START rebalance only
     * re-enables its interfaces (finding 4). */
    if (NT_SUCCESS(status))
        status = dev->Factory == NULL ? AispCreateFilter(dev) /* formats from the sensor presets */
                                      : KsFilterFactorySetDeviceClassesState(dev->Factory, TRUE);
    if (NT_SUCCESS(status))
        AispWriteReceipt(dev, L"stage2-ready", status);
#endif
    if (!NT_SUCCESS(status)) {
        AispStateLock(dev);
        AispHwSetRegsLive(dev, FALSE);
        AispStateUnlock(dev);
#if AISP_CONNECT_IRQ
        AispDisconnectIrq(dev);
#endif
        AispHwUnmapWindows(dev);
    }
    return status;
#endif
}

static void AispStop(PKSDEVICE Device, PIRP Irp)
{
    PAISP_DEVICE dev = Device->Context;
    UNREFERENCED_PARAMETER(Irp);
#if AISP_STAGE >= 1
#if AISP_STAGE >= 2
    /* R5: KS call before StateLock (never StateLock -> KS internal mutex). */
    if (dev->Factory != NULL)
        (void)KsFilterFactorySetDeviceClassesState(dev->Factory, FALSE);
#endif
    AispStateLock(dev);
    dev->InD0 = FALSE; /* a queued resume restart re-checks this and does nothing */
    AispHwStopStream(dev);
    AispHwShutdown(dev); /* quiesces ISR/DPC/work item before DMA is freed */
    AispHwSetRegsLive(dev, FALSE); /* no ISR touches a DART register from here on */
    AispDisconnectIrq(dev);
    {
        /* Core: unmap only in OFF.  WEDGED keeps the windows mapped for the
         * still-live work item (third review N2). */
        KIRQL irql;
        KeAcquireSpinLock(&dev->SvcLock, &irql);
        BOOLEAN unmap = aisp_svc_may_unmap(&dev->Svc);
        KeReleaseSpinLock(&dev->SvcLock, irql);
        if (unmap)
            AispHwUnmapWindows(dev);
    }
    AispStateUnlock(dev);
#else
    UNREFERENCED_PARAMETER(dev);
#endif
}

static void AispRemove(PKSDEVICE Device, PIRP Irp)
{
    AispStop(Device, Irp);
    if (Device->Context != NULL) {
        PAISP_DEVICE dev = Device->Context;
        /* AispStop -> AispHwShutdown -> HwQuiesce drained the DPC and the
         * service work item, or left the core WEDGED with a live item.  A
         * queued resume restart found InD0 FALSE and only has to return. */
        /* 30 s deadline in interrupt time (a 1 ms delay lasts a whole tick). */
        for (ULONG64 t0 = KeQueryInterruptTime(); (InterlockedCompareExchange(&dev->ResumeOutstanding, 0, 0) != 0 ||
                                                   InterlockedCompareExchange(&dev->FaultOutstanding, 0, 0) != 0 ||
                                                   InterlockedCompareExchange(&dev->StormOutstanding, 0, 0) != 0) &&
                                                  KeQueryInterruptTime() - t0 < 300000000ull;) {
            LARGE_INTEGER t;
            t.QuadPart = -10000;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &t);
        }
        KIRQL irql;
        KeAcquireSpinLock(&dev->SvcLock, &irql);
        int rc = aisp_svc_remove(&dev->Svc);
        KeReleaseSpinLock(&dev->SvcLock, irql);
        if (rc != AISP_OK || InterlockedCompareExchange(&dev->ResumeOutstanding, 0, 0) != 0 ||
            InterlockedCompareExchange(&dev->FaultOutstanding, 0, 0) != 0 ||
            InterlockedCompareExchange(&dev->StormOutstanding, 0, 0) != 0) {
            /* A work item can still run: leak the context and both work items
             * with it (third review N2; DMA and mappings are leaked already). */
            AispWriteReceipt(dev, L"remove-leaked", STATUS_DEVICE_BUSY);
            Device->Context = NULL;
            return;
        }
        AispFreeFilter(dev);
        if (dev->ServiceWork != NULL)
            IoFreeWorkItem(dev->ServiceWork);
        if (dev->ResumeWork != NULL)
            IoFreeWorkItem(dev->ResumeWork);
        if (dev->FaultWork != NULL)
            IoFreeWorkItem(dev->FaultWork);
        if (dev->StormWork != NULL)
            IoFreeWorkItem(dev->StormWork);
        for (ULONG i = 0; i < 2; i++)
            if (dev->Staging[i] != NULL)
                ExFreePoolWithTag(dev->Staging[i], AISP_POOL_TAG);
        ExFreePoolWithTag(dev->Scratch, AISP_POOL_TAG);
        ExFreePoolWithTag(Device->Context, AISP_POOL_TAG);
        Device->Context = NULL;
    }
}

/* Privacy review P3: a DART fault tears the channel down by itself, at
 * PASSIVE under StateLock, exactly like a failed start (core
 * aisp_session_stop); the client loses its acquisition and the pin reports a
 * device error (DeviceFault).  Queued by the DPC once per fault. */
VOID AispFaultWork(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAISP_DEVICE dev = Context;
    BOOLEAN torn = FALSE;
    UNREFERENCED_PARAMETER(DeviceObject);
    if (dev == NULL)
        return;
    AispStateLock(dev);
    /* Round 2, R1: the policy decides inside the common teardown; whichever
     * of fault work, D3 or PnP stop runs first records the fault. */
    ULONG before = dev->FaultTeardowns;
    /* Round 3 G2: a stale item (its stream already torn down, or a newer
     * acquisition since) does nothing (core aisp_policy_fault_work). */
    if (AispHwFaultWorkApplies(dev))
        AispHwStopStream(dev);
    torn = dev->FaultTeardowns != before;
    AispStateUnlock(dev);
    if (torn)
        AispWriteReceipt(dev, L"dart-fault-teardown", STATUS_DEVICE_HARDWARE_ERROR);
    InterlockedExchange(&dev->FaultOutstanding, 0); /* last access to dev */
}

#if AISP_STAGE >= 2
static IO_WORKITEM_ROUTINE AispResumeWork;
static VOID AispResumeWork(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAISP_DEVICE dev = Context;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN started = FALSE;
    UNREFERENCED_PARAMETER(DeviceObject);
    if (dev == NULL)
        return;
    AispStateLock(dev);
    if (AispHwResumeShouldRestart(dev)) { /* core aisp_policy_resume_restart */
        status = AispHwStartStream(dev);
        if (!NT_SUCCESS(status))
            dev->ClientAcquired = FALSE;
        started = TRUE;
    }
    AispStateUnlock(dev);
    if (started)
        AispWriteReceipt(dev, NT_SUCCESS(status) ? L"stream-resumed" : L"stream-resume", status);
    InterlockedExchange(&dev->ResumeOutstanding, 0); /* last access to dev */
}
#endif

static void AispSetPower(PKSDEVICE Device, PIRP Irp, DEVICE_POWER_STATE To, DEVICE_POWER_STATE From)
{
    UNREFERENCED_PARAMETER(Irp);
#if AISP_STAGE >= 1
    PAISP_DEVICE dev = Device->Context;
    AispStateLock(dev);
    /* Leaving D0 always stops the sensor channel and the ASC; the next stream
     * boots the firmware again (DESIGN.md "Power"). */
    dev->InD0 = To == PowerDeviceD0;
    if (To != PowerDeviceD0) {
        AispHwStopStream(dev);
        AispHwShutdown(dev);
        AispHwSetRegsLive(dev, FALSE); /* before Mu _PS3 lowers ps_isp_sys (DART) */
    } else if (dev->WindowVa[1] != NULL) { /* window 1 = first ISP DART (hw.c WIN_DART) */
        AispHwSetRegsLive(dev, TRUE); /* ps_isp_sys is up again (Mu _PS0 ran below us) */
    }
#if AISP_STAGE >= 2
    /* Back in D0 with a client still holding the pin (KS does not replay
     * STOP->ACQUIRE after resume): restart the stream from a work item, never
     * inside the D0 IRP (R2: firmware boot + setfile read would stall system
     * resume).  The work item re-checks everything under StateLock; the
     * privacy gate is unchanged (CH_START still requires ClientAcquired). */
    if (To == PowerDeviceD0 && From != PowerDeviceD0 && AispHwResumeShouldRestart(dev) /* aisp_policy_resume_restart */ &&
        InterlockedCompareExchange(&dev->ResumeOutstanding, 1, 0) == 0)
        IoQueueWorkItem(dev->ResumeWork, AispResumeWork, DelayedWorkQueue, dev);
#else
    UNREFERENCED_PARAMETER(From);
#endif
    AispStateUnlock(dev);
#else
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(To);
    UNREFERENCED_PARAMETER(From);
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
