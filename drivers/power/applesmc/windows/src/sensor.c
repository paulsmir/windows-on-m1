/* SPDX-License-Identifier: MIT */
/*
 * PWR11: thermal-zone temperature sensor role (ACPI\APPL0009), docs/drivers/power/PWR11_THERMAL_ZONE.md.
 *
 * Windows contract (Microsoft thermal design guide; WDK thermal/simsensor sample): a thermal
 * zone's _DSM function 2 returns this device and the zone carries _DEP on it. The thermal
 * manager sends IOCTL_THERMAL_READ_TEMPERATURE with THERMAL_WAIT_READ {Timeout ms, Low, High};
 * the request completes, with the temperature in tenths of a kelvin, when the temperature is
 * strictly below Low or strictly above High, or when Timeout expires (0: at once; -1: never).
 *
 * Every machine value (key, type, size, margin, poll period, fail-safe value) comes from this
 * device's _DSD. The sensor reads the SMC inside this driver: the SMC role (ACPI\APPL0008, same
 * binary) registers itself here at PrepareHardware and unregisters at ReleaseHardware. There is
 * no IOCTL into the SMC role; the read goes through its separate read-only thermal key path.
 * The decisions (fail-safe, CRT debounce, wait completion) are common/smc_thermal.c (host-tested).
 */
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>
#include "applesmc_device.h"
#include "smc_thermal.h"
#include "smc_acpi_props.h"
#include "smc_hwid.h"

#define SENSOR_TICK_MS 250u            /* wait-expiry resolution; the SMC is read every PollMs */
#define SENSOR_RECEIPT_EVERY_READS 30u
#define SENSOR_DSD_BYTES 1024u
#define SENSOR_TAG 'nSSA'

typedef struct _APPLESMC_SENSOR {
    WDFDEVICE Device;
    WDFQUEUE WaitQueue;     /* manual: pending IOCTL_THERMAL_READ_TEMPERATURE */
    WDFTIMER Timer;         /* one-shot passive tick, re-armed by its callback */
    WDFWAITLOCK Lock;       /* guards the state below */
    BOOLEAN TimerStop;
    struct smc_thermal_cfg Cfg;
    struct smc_thermal_state St;
    smc_key Key;
    ULONG Size, Type, PollMs, Uid, ConfigStatus;
    ULONGLONG LastReadMs;
    ULONG ReadOk, ReadRefused, ReadSmcError, ReadNoSmc, ReadUndecoded, LastRefusal;
    ULONG WaitRequests, WaitImmediate, WaitQueued, WaitSatisfied, WaitExpired, WaitBad;
    ULONG ReadsSinceReceipt, LastFailsafeEntries, Writes;
} APPLESMC_SENSOR, *PAPPLESMC_SENSOR;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APPLESMC_SENSOR, AppleSmcGetSensor)

typedef struct _APPLESMC_WAIT {
    ULONG Low, High, Timeout;
    ULONGLONG StartMs;
} APPLESMC_WAIT, *PAPPLESMC_WAIT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APPLESMC_WAIT, AppleSmcGetWait)

C_ASSERT(sizeof(APPLESMC_SENSOR_RECEIPT) == 33 * sizeof(unsigned int));

static EVT_WDF_DEVICE_PREPARE_HARDWARE AppleSmcSensorPrepareHardware;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT AppleSmcSensorIoInit;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_RESTART AppleSmcSensorIoRestart;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_SUSPEND AppleSmcSensorIoSuspend;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP AppleSmcSensorIoCleanup;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL AppleSmcSensorIoDeviceControl;
static EVT_WDF_TIMER AppleSmcSensorTimer;

/* ---------------- in-driver SMC registry ---------------- */

static WDFWAITLOCK g_SmcRegLock;
static PAPPLESMC_DEVICE g_Smc;

_Use_decl_annotations_
NTSTATUS AppleSmcSensorDriverInit(WDFDRIVER Driver)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = Driver;
    return WdfWaitLockCreate(&attrs, &g_SmcRegLock);
}

_Use_decl_annotations_
void AppleSmcRegisterSmc(PAPPLESMC_DEVICE Ctx)
{
    WdfWaitLockAcquire(g_SmcRegLock, NULL);
    if (g_Smc == NULL)
        g_Smc = Ctx; /* one SMC per machine; a second instance is not served */
    WdfWaitLockRelease(g_SmcRegLock);
}

_Use_decl_annotations_
void AppleSmcUnregisterSmc(PAPPLESMC_DEVICE Ctx)
{
    /* Waits for a sensor read in progress: it holds g_SmcRegLock across the read. */
    WdfWaitLockAcquire(g_SmcRegLock, NULL);
    if (g_Smc == Ctx)
        g_Smc = NULL;
    WdfWaitLockRelease(g_SmcRegLock);
}

/* ---------------- role selection ---------------- */

/* EXP2941: Windows lists "ACPI\VEN_APPL&DEV_0009" FIRST, then "ACPI\APPL0009", "*APPL0009".
 * 0.1.0.17 compared only the first string, so the sensor devnodes took the SMC role and failed
 * PrepareHardware (_CRS check, 0xC0000182). Now every hardware ID is checked, the compatible IDs
 * decide only when the hardware IDs name neither device, and an undecidable devnode fails closed
 * (common/smc_hwid.c). The decision is written to the device key as AppleSmcRole (receipt). */
static WDFMEMORY QueryIds(PWDFDEVICE_INIT DeviceInit, DEVICE_REGISTRY_PROPERTY Property, const smc_u16 **Ids,
                          smc_u32 *Chars)
{
    WDFMEMORY mem = NULL;
    WDF_OBJECT_ATTRIBUTES attrs;
    size_t len = 0;
    *Ids = NULL;
    *Chars = 0;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    if (!NT_SUCCESS(WdfFdoInitAllocAndQueryProperty(DeviceInit, Property, NonPagedPoolNx, &attrs, &mem)))
        return NULL;
    *Ids = (const smc_u16 *)WdfMemoryGetBuffer(mem, &len);
    *Chars = (smc_u32)(len / sizeof(WCHAR));
    return mem;
}

_Use_decl_annotations_
ULONG AppleSmcSelectRole(PWDFDEVICE_INIT DeviceInit)
{
    const smc_u16 *hw, *cid;
    smc_u32 nhw, ncid;
    WDFMEMORY mhw = QueryIds(DeviceInit, DevicePropertyHardwareID, &hw, &nhw);
    WDFMEMORY mcid = QueryIds(DeviceInit, DevicePropertyCompatibleIDs, &cid, &ncid);
    ULONG role = (ULONG)smc_hwid_role(hw, nhw, cid, ncid);
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"AppleSmcRole");
    if (mhw)
        WdfObjectDelete(mhw);
    if (mcid)
        WdfObjectDelete(mcid);
    if (NT_SUCCESS(WdfFdoInitOpenRegistryKey(DeviceInit, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignULong(key, &name, role);
        WdfRegistryClose(key);
    }
    return role;
}

/* ---------------- receipt ---------------- */

static ULONG SensorNowMs(void) { return (ULONG)(KeQueryInterruptTime() / 10000u); }
static ULONGLONG SensorNowMs64(void) { return KeQueryInterruptTime() / 10000u; }

/* Caller holds S->Lock. */
static void SensorWriteReceiptLocked(PAPPLESMC_SENSOR S)
{
    APPLESMC_SENSOR_RECEIPT r;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"SensorReceipt");
    RtlZeroMemory(&r, sizeof(r));
    r.Magic = APPLESMC_SENSOR_RECEIPT_MAGIC;
    r.Version = APPLESMC_SENSOR_RECEIPT_VERSION;
    r.Uid = S->Uid;
    r.Key = S->Key;
    r.Size = S->Size;
    r.Type = S->Type;
    r.PollMs = S->PollMs;
    r.ConfigStatus = S->ConfigStatus;
    r.ReportedDk = S->St.reported_dk;
    r.LastValidDk = S->St.last_valid_dk;
    r.FailsafeDk = S->Cfg.failsafe_dk;
    r.Failsafe = S->St.failsafe ? 1u : 0u;
    r.Ticks = S->St.ticks;
    r.Valid = S->St.valid;
    r.Invalid = S->St.invalid;
    r.FailsafeEntries = S->St.failsafe_entries;
    r.FailsafeTicks = S->St.failsafe_ticks;
    r.CrtSuppressed = S->St.crt_suppressed;
    r.ReadOk = S->ReadOk;
    r.ReadRefused = S->ReadRefused;
    r.ReadSmcError = S->ReadSmcError;
    r.ReadNoSmc = S->ReadNoSmc;
    r.ReadUndecoded = S->ReadUndecoded;
    r.LastRefusal = S->LastRefusal;
    r.WaitRequests = S->WaitRequests;
    r.WaitImmediate = S->WaitImmediate;
    r.WaitQueued = S->WaitQueued;
    r.WaitSatisfied = S->WaitSatisfied;
    r.WaitExpired = S->WaitExpired;
    r.WaitBad = S->WaitBad;
    r.BootId = SharedUserData->BootId;
    r.SinceBootMs = SensorNowMs();
    r.Writes = ++S->Writes;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(S->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(r), &r);
        WdfRegistryClose(key);
    }
}

/* ---------------- _DSD configuration ---------------- */

static NTSTATUS SensorReadDsd(PAPPLESMC_SENSOR S)
{
    ACPI_EVAL_INPUT_BUFFER in;
    PACPI_EVAL_OUTPUT_BUFFER out;
    WDF_MEMORY_DESCRIPTOR inD, outD;
    ULONG_PTR info = 0;
    NTSTATUS status;
    const UCHAR *args;
    ULONG len, count, v = 0;
    char key[8], type[8];
    int missing = 0;

    out = (PACPI_EVAL_OUTPUT_BUFFER)ExAllocatePool2(POOL_FLAG_PAGED, SENSOR_DSD_BYTES, SENSOR_TAG);
    if (!out)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(&in, sizeof(in));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = (ULONG)'DSD_';
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inD, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outD, out, SENSOR_DSD_BYTES);
    status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(S->Device), NULL, IOCTL_ACPI_EVAL_METHOD,
                                               &inD, &outD, NULL, &info);
    if (!NT_SUCCESS(status) || out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        out->Length > SENSOR_DSD_BYTES || out->Length < (ULONG)FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument)) {
        S->ConfigStatus = APPLESMC_SENSOR_CFG_DSD_EVAL;
        ExFreePoolWithTag(out, SENSOR_TAG);
        return NT_SUCCESS(status) ? STATUS_DEVICE_CONFIGURATION_ERROR : status;
    }
    args = (const UCHAR *)out->Argument;
    len = out->Length - (ULONG)FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument);
    count = out->Count;

    RtlZeroMemory(&S->Cfg, sizeof(S->Cfg));
    if (smc_acpi_prop_str(args, len, count, "apple,sensor-key", key, sizeof(key)) || key[4] != 0 ||
        key[3] == 0)
        missing = 1;
    if (smc_acpi_prop_str(args, len, count, "apple,sensor-type", type, sizeof(type)) || type[4] != 0 ||
        type[3] == 0)
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-size", &S->Size))
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-margin-mc", &v))
        missing = 1;
    S->Cfg.margin_mc = (smc_s32)v;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-poll-ms", &S->PollMs))
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-failsafe-after", &S->Cfg.failsafe_after))
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-failsafe-dk", &S->Cfg.failsafe_dk))
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-crt-dk", &S->Cfg.crt_dk))
        missing = 1;
    if (smc_acpi_prop_u32(args, len, count, "apple,sensor-crt-debounce", &S->Cfg.crt_debounce))
        missing = 1;
    ExFreePoolWithTag(out, SENSOR_TAG);
    if (missing) {
        S->ConfigStatus = APPLESMC_SENSOR_CFG_MISSING;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    S->Key = smc_key_from_str(key);
    S->Type = smc_key_from_str(type); /* FourCC, same byte order as a key */
    if (S->Size < 1 || S->Size > 4 || S->PollMs < 100 || S->PollMs > 60000 ||
        S->Cfg.margin_mc < 0 || !smc_key_read_allowed(S->Key) || smc_thermal_cfg_check(&S->Cfg)) {
        S->ConfigStatus = APPLESMC_SENSOR_CFG_INVALID;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    S->ConfigStatus = APPLESMC_SENSOR_CFG_OK;
    return STATUS_SUCCESS;
}

/* ---------------- device ---------------- */

_Use_decl_annotations_
NTSTATUS AppleSmcSensorDeviceAdd(PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_TIMER_CONFIG timer;
    WDFDEVICE device;
    PAPPLESMC_SENSOR s;
    NTSTATUS status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AppleSmcSensorPrepareHardware;
    pnp.EvtDeviceSelfManagedIoInit = AppleSmcSensorIoInit;
    pnp.EvtDeviceSelfManagedIoRestart = AppleSmcSensorIoRestart;
    pnp.EvtDeviceSelfManagedIoSuspend = AppleSmcSensorIoSuspend;
    pnp.EvtDeviceSelfManagedIoCleanup = AppleSmcSensorIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, APPLESMC_WAIT);
    WdfDeviceInitSetRequestAttributes(DeviceInit, &attrs);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, APPLESMC_SENSOR);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
        return status;
    s = AppleSmcGetSensor(device);
    RtlZeroMemory(s, sizeof(*s));
    s->Device = device;
    s->TimerStop = TRUE;
    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &s->Lock);
    if (!NT_SUCCESS(status))
        return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.EvtIoDeviceControl = AppleSmcSensorIoDeviceControl;
    queue.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
    queue.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, &s->WaitQueue);
    if (!NT_SUCCESS(status))
        return status;

    WDF_TIMER_CONFIG_INIT(&timer, AppleSmcSensorTimer);
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timer, &attrs, &s->Timer);
}

static ULONG SensorQueryUid(PAPPLESMC_SENSOR S)
{
    ULONG uid = 0, len = 0;
    if (!NT_SUCCESS(WdfDeviceQueryProperty(S->Device, DevicePropertyUINumber, sizeof(uid), &uid, &len)))
        uid = 0;
    return uid;
}

static NTSTATUS AppleSmcSensorPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PAPPLESMC_SENSOR s = AppleSmcGetSensor(Device);
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);
    s->Uid = SensorQueryUid(s);
    status = SensorReadDsd(s);
    WdfWaitLockAcquire(s->Lock, NULL);
    if (NT_SUCCESS(status))
        smc_thermal_init(&s->St, &s->Cfg); /* reports the fail-safe value until the first reading */
    s->LastFailsafeEntries = 0;
    SensorWriteReceiptLocked(s);
    WdfWaitLockRelease(s->Lock);
    return status; /* no usable configuration: the device does not start (receipt says why) */
}

static void SensorStartTimer(PAPPLESMC_SENSOR S)
{
    WdfWaitLockAcquire(S->Lock, NULL);
    S->TimerStop = FALSE;
    S->LastReadMs = 0;
    WdfWaitLockRelease(S->Lock);
    WdfTimerStart(S->Timer, WDF_REL_TIMEOUT_IN_MS(1));
}

static void SensorStopTimer(PAPPLESMC_SENSOR S)
{
    WdfWaitLockAcquire(S->Lock, NULL);
    S->TimerStop = TRUE;
    WdfWaitLockRelease(S->Lock);
    WdfTimerStop(S->Timer, TRUE);
}

static NTSTATUS AppleSmcSensorIoInit(WDFDEVICE Device)
{
    SensorStartTimer(AppleSmcGetSensor(Device));
    return STATUS_SUCCESS;
}

static NTSTATUS AppleSmcSensorIoRestart(WDFDEVICE Device)
{
    SensorStartTimer(AppleSmcGetSensor(Device));
    return STATUS_SUCCESS;
}

static NTSTATUS AppleSmcSensorIoSuspend(WDFDEVICE Device)
{
    SensorStopTimer(AppleSmcGetSensor(Device));
    return STATUS_SUCCESS;
}

static void AppleSmcSensorIoCleanup(WDFDEVICE Device)
{
    PAPPLESMC_SENSOR s = AppleSmcGetSensor(Device);
    SensorStopTimer(s);
    WdfWaitLockAcquire(s->Lock, NULL);
    SensorWriteReceiptLocked(s);
    WdfWaitLockRelease(s->Lock);
}

/* ---------------- reads and waits ---------------- */

static void SensorCompleteWait(PAPPLESMC_SENSOR S, WDFREQUEST Request, ULONG TempDk)
{
    PULONG out;
    size_t len = 0;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&out, &len);
    UNREFERENCED_PARAMETER(S);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    *out = TempDk;
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
}

/* Completes every pending wait whose bounds are crossed or whose timeout has expired. */
static void SensorServiceWaits(PAPPLESMC_SENSOR S)
{
    WDFREQUEST prev = NULL, found = NULL;
    ULONG temp;
    ULONGLONG now = SensorNowMs64();
    WdfWaitLockAcquire(S->Lock, NULL);
    temp = S->St.reported_dk;
    WdfWaitLockRelease(S->Lock);
    while (NT_SUCCESS(WdfIoQueueFindRequest(S->WaitQueue, prev, NULL, NULL, &found))) {
        PAPPLESMC_WAIT w = AppleSmcGetWait(found);
        BOOLEAN satisfied = smc_thermal_wait_satisfied(temp, w->Low, w->High) != 0;
        BOOLEAN expired = smc_thermal_wait_expired(w->Timeout, now - w->StartMs) != 0;
        if (prev)
            WdfObjectDereference(prev);
        prev = found;
        if (satisfied || expired) {
            WDFREQUEST req;
            NTSTATUS st = WdfIoQueueRetrieveFoundRequest(S->WaitQueue, found, &req);
            WdfObjectDereference(found);
            prev = NULL; /* restart from the head: the queue changed */
            if (NT_SUCCESS(st)) {
                WdfWaitLockAcquire(S->Lock, NULL);
                if (satisfied)
                    S->WaitSatisfied++;
                else
                    S->WaitExpired++;
                WdfWaitLockRelease(S->Lock);
                SensorCompleteWait(S, req, temp);
            }
        }
    }
    if (prev)
        WdfObjectDereference(prev);
}

static void SensorReadOnce(PAPPLESMC_SENSOR S)
{
    LONGLONG milli = 0;
    ULONG refusal = SMC_KR_NOT_READY;
    BOOLEAN ok = FALSE, haveSmc = FALSE;
    WdfWaitLockAcquire(g_SmcRegLock, NULL);
    if (g_Smc) {
        haveSmc = TRUE;
        ok = AppleSmcThermalRead(g_Smc, S->Key, S->Size, S->Type, &milli, &refusal);
    }
    WdfWaitLockRelease(g_SmcRegLock);

    WdfWaitLockAcquire(S->Lock, NULL);
    if (!haveSmc)
        S->ReadNoSmc++;
    else if (ok)
        S->ReadOk++;
    else if (refusal == SMC_KR_SMC)
        S->ReadSmcError++;
    else if (refusal == SMC_KR_OK)
        S->ReadUndecoded++;
    else
        S->ReadRefused++;
    if (!ok)
        S->LastRefusal = haveSmc ? refusal : 0xffffffffu;
    smc_thermal_tick(&S->St, &S->Cfg, ok ? 1 : 0, milli);
    if (S->St.failsafe_entries != S->LastFailsafeEntries ||
        ++S->ReadsSinceReceipt >= SENSOR_RECEIPT_EVERY_READS) {
        S->LastFailsafeEntries = S->St.failsafe_entries;
        S->ReadsSinceReceipt = 0;
        SensorWriteReceiptLocked(S);
    }
    WdfWaitLockRelease(S->Lock);
}

static void AppleSmcSensorTimer(WDFTIMER Timer)
{
    PAPPLESMC_SENSOR s = AppleSmcGetSensor(WdfTimerGetParentObject(Timer));
    ULONGLONG now = SensorNowMs64();
    BOOLEAN read, stop;
    WdfWaitLockAcquire(s->Lock, NULL);
    stop = s->TimerStop;
    read = !stop && (s->LastReadMs == 0 || now - s->LastReadMs >= s->PollMs);
    if (read)
        s->LastReadMs = now ? now : 1;
    WdfWaitLockRelease(s->Lock);
    if (stop)
        return;
    if (read)
        SensorReadOnce(s);
    SensorServiceWaits(s);
    WdfWaitLockAcquire(s->Lock, NULL);
    stop = s->TimerStop;
    WdfWaitLockRelease(s->Lock);
    if (!stop)
        WdfTimerStart(s->Timer, WDF_REL_TIMEOUT_IN_MS(SENSOR_TICK_MS));
}

static void AppleSmcSensorIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputBufferLength,
                                          size_t InputBufferLength, ULONG IoControlCode)
{
    PAPPLESMC_SENSOR s = AppleSmcGetSensor(WdfIoQueueGetDevice(Queue));
    PTHERMAL_WAIT_READ in;
    PAPPLESMC_WAIT w;
    size_t len = 0;
    ULONG temp;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode != IOCTL_THERMAL_READ_TEMPERATURE) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, &len);
    if (NT_SUCCESS(status) && OutputBufferLength < sizeof(ULONG))
        status = STATUS_BUFFER_TOO_SMALL;
    WdfWaitLockAcquire(s->Lock, NULL);
    s->WaitRequests++;
    if (!NT_SUCCESS(status))
        s->WaitBad++;
    temp = s->St.reported_dk;
    WdfWaitLockRelease(s->Lock);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    w = AppleSmcGetWait(Request);
    w->Timeout = in->Timeout; /* METHOD_BUFFERED: copy the input before the output is written */
    w->Low = in->LowTemperature;
    w->High = in->HighTemperature;
    w->StartMs = SensorNowMs64();
    if (smc_thermal_wait_satisfied(temp, w->Low, w->High) || smc_thermal_wait_expired(w->Timeout, 0)) {
        WdfWaitLockAcquire(s->Lock, NULL);
        s->WaitImmediate++;
        WdfWaitLockRelease(s->Lock);
        SensorCompleteWait(s, Request, temp);
        return;
    }
    status = WdfRequestForwardToIoQueue(Request, s->WaitQueue);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    WdfWaitLockAcquire(s->Lock, NULL);
    s->WaitQueued++;
    WdfWaitLockRelease(s->Lock);
}
