/* SPDX-License-Identifier: MIT */
/*
 * Battery class miniport (batclass.h). Values come from the cached SMC view; every
 * conversion lives in common/smc_battery.c (host-tested). Read-only: SetInformation
 * refuses every level (no charge control from Windows in v1).
 */
#include "applesmc_device.h"
#include "smc_events.h"

static BCLASS_QUERY_TAG_CALLBACK QueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK QueryInformation;
static BCLASS_QUERY_STATUS_CALLBACK QueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK SetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK DisableStatusNotify;
static BCLASS_SET_INFORMATION_CALLBACK SetInformation;

/* The core mirrors the batclass/poclass values so it builds without the WDK; pin them. */
C_ASSERT(SMC_BATT_POWER_ON_LINE == BATTERY_POWER_ON_LINE);
C_ASSERT(SMC_BATT_DISCHARGING == BATTERY_DISCHARGING);
C_ASSERT(SMC_BATT_CHARGING == BATTERY_CHARGING);
C_ASSERT(SMC_BATT_CRITICAL == BATTERY_CRITICAL);
C_ASSERT(SMC_BATT_CAPACITY_RELATIVE == BATTERY_CAPACITY_RELATIVE);
C_ASSERT(SMC_BATT_SYSTEM_BATTERY == BATTERY_SYSTEM_BATTERY);
C_ASSERT(SMC_BATT_UNKNOWN_CAPACITY == BATTERY_UNKNOWN_CAPACITY);
C_ASSERT(SMC_BATT_UNKNOWN_VOLTAGE == BATTERY_UNKNOWN_VOLTAGE);
C_ASSERT(SMC_BATT_UNKNOWN_RATE == BATTERY_UNKNOWN_RATE);
C_ASSERT(SMC_BATT_UNKNOWN_TIME == BATTERY_UNKNOWN_TIME);
C_ASSERT(SMC_SYS_BUTTON_POWER == SYS_BUTTON_POWER);
C_ASSERT(SMC_SYS_BUTTON_LID == SYS_BUTTON_LID);
C_ASSERT(SMC_SYS_BUTTON_WAKE == SYS_BUTTON_WAKE);
C_ASSERT(SMC_SYS_BUTTON_LID_OPEN == SYS_BUTTON_LID_OPEN);
C_ASSERT(SMC_SYS_BUTTON_LID_CLOSED == SYS_BUTTON_LID_CLOSED);
C_ASSERT(SMC_SYS_BUTTON_LID_INITIAL == SYS_BUTTON_LID_INITIAL);
C_ASSERT(SMC_SYS_BUTTON_LID_CHANGED == SYS_BUTTON_LID_CHANGED);

static const WCHAR DeviceNameFallback[] = L"Apple Internal Battery";
static const WCHAR ManufacturerName[] = L"Apple";

_Use_decl_annotations_
BOOLEAN AppleSmcBatteryRefreshLocked(PAPPLESMC_DEVICE Ctx)
{
    struct smc_battery_view v;
    BOOLEAN changed;
    if (!Ctx->InD0)
        return FALSE; /* out of D0: serve the cached view, keep the tag */
    if (!Ctx->Probed || Ctx->Client.rtk.phase != RTK_READY) {
        changed = Ctx->BatteryTag != BATTERY_TAG_INVALID;
        Ctx->BatteryTag = BATTERY_TAG_INVALID;
        Ctx->ViewValid = FALSE;
        return changed;
    }
    smc_client_set_caller(&Ctx->Client, SMC_CALLER_BATTERY);
    if (smc_client_poll_battery(&Ctx->Client, &Ctx->Raw) != SMC_OK ||
        !SMC_BRAW_HAS(&Ctx->Raw, SMC_BK_B0AV)) {
        /* Asahi: B0AV is fundamental; without it there is no battery. */
        changed = Ctx->BatteryTag != BATTERY_TAG_INVALID;
        Ctx->BatteryTag = BATTERY_TAG_INVALID;
        Ctx->ViewValid = FALSE;
        AppleSmcWriteTelemetry(Ctx);
        return changed;
    }
    smc_battery_derive(&Ctx->Raw, &v);
    Ctx->Polls++;
    changed = !Ctx->ViewValid || smc_battery_status_changed(&Ctx->View, &v);
    if (Ctx->BatteryTag == BATTERY_TAG_INVALID) {
        Ctx->BatteryTag = Ctx->NextTag++;
        if (Ctx->NextTag == BATTERY_TAG_INVALID)
            Ctx->NextTag = 1;
        changed = TRUE;
    }
    Ctx->View = v;
    Ctx->ViewValid = TRUE;
    /* EXP2787: the registry snapshot was written only on a change, so a quiet battery left it
     * at the start values (Polls 1) although the poll ran. Also write it every 30 s. */
    if (changed || ++Ctx->PollsSinceWrite >= APPLESMC_TELEMETRY_EVERY_POLLS)
        AppleSmcWriteTelemetry(Ctx);
    return changed;
}

static NTSTATUS CopyOut(PVOID Buffer, ULONG BufferLength, const void *Src, ULONG Size,
                        PULONG Returned)
{
    *Returned = Size;
    if (Size > BufferLength)
        return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(Buffer, Src, Size);
    return STATUS_SUCCESS;
}

/* ch8* key into a NUL-terminated wide string; 0 when the key is absent/unreadable. */
static ULONG ReadStringKey(PAPPLESMC_DEVICE Ctx, const char *Key, WCHAR *Out, ULONG OutChars)
{
    struct smc_key_info info;
    smc_u8 raw[64];
    ULONG i, n;
    smc_key k = smc_key_from_str(Key);
    /* No SMC I/O out of D0 (review-applesmc-0105 #5): fall back like a missing key. */
    if (!Ctx->InD0)
        return 0;
    smc_client_set_caller(&Ctx->Client, SMC_CALLER_BATTERY);
    if (OutChars == 0 || smc_client_key_info(&Ctx->Client, k, &info) != SMC_OK ||
        !(info.flags & SMC_KEYFLAG_READ) || (info.flags & SMC_KEYFLAG_FUNCTION) ||
        info.size == 0 || info.size > sizeof(raw))
        return 0;
    if (smc_client_read(&Ctx->Client, k, raw, info.size) != SMC_OK)
        return 0;
    n = 0;
    for (i = 0; i < info.size && raw[i] && n + 1 < OutChars; i++)
        if (raw[i] >= 0x20 && raw[i] < 0x7f)
            Out[n++] = (WCHAR)raw[i];
    Out[n] = 0;
    return n;
}

static NTSTATUS CheckTag(PAPPLESMC_DEVICE Ctx, ULONG Tag)
{
    if (Tag == BATTERY_TAG_INVALID || Tag != Ctx->BatteryTag || !Ctx->ViewValid)
        return STATUS_NO_SUCH_DEVICE;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS QueryTag(PVOID Context, PULONG BatteryTag)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)Context;
    NTSTATUS status = STATUS_NO_SUCH_DEVICE;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->BatteryTag == BATTERY_TAG_INVALID)
        (void)AppleSmcBatteryRefreshLocked(ctx);
    *BatteryTag = ctx->BatteryTag;
    if (ctx->BatteryTag != BATTERY_TAG_INVALID)
        status = STATUS_SUCCESS;
    WdfWaitLockRelease(ctx->Lock);
    return status;
}

_Use_decl_annotations_
static NTSTATUS QueryInformation(PVOID Context, ULONG BatteryTag,
                                 BATTERY_QUERY_INFORMATION_LEVEL Level, LONG AtRate,
                                 PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)Context;
    NTSTATUS status;
    *ReturnedLength = 0;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    status = CheckTag(ctx, BatteryTag);
    if (!NT_SUCCESS(status))
        goto out;
    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION bi;
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = ctx->View.capabilities;
        bi.Technology = 1; /* rechargeable */
        RtlCopyMemory(bi.Chemistry, "LION", 4);
        bi.DesignedCapacity = ctx->View.designed_capacity;
        bi.FullChargedCapacity = ctx->View.full_charged_capacity;
        bi.DefaultAlert1 = ctx->View.default_alert1;
        bi.DefaultAlert2 = ctx->View.default_alert2;
        bi.CriticalBias = 0;
        bi.CycleCount = ctx->View.cycle_count;
        status = CopyOut(Buffer, BufferLength, &bi, sizeof(bi), ReturnedLength);
        break;
    }
    case BatteryGranularityInformation: {
        BATTERY_REPORTING_SCALE scale;
        scale.Granularity = ctx->View.granularity;
        scale.Capacity = ctx->View.designed_capacity;
        status = CopyOut(Buffer, BufferLength, &scale, sizeof(scale), ReturnedLength);
        break;
    }
    case BatteryTemperature:
        if (!ctx->View.temperature_dK) {
            status = STATUS_INVALID_DEVICE_REQUEST;
            break;
        }
        status = CopyOut(Buffer, BufferLength, &ctx->View.temperature_dK, sizeof(ULONG),
                         ReturnedLength);
        break;
    case BatteryEstimatedTime: {
        /* AtRate != 0 asks for the time at that (negative = discharge) rate. */
        ULONG t = smc_battery_time_at(&ctx->View, AtRate);
        status = CopyOut(Buffer, BufferLength, &t, sizeof(ULONG), ReturnedLength);
        break;
    }
    case BatteryDeviceName: {
        WCHAR name[33];
        ULONG n = ReadStringKey(ctx, "BMDN", name, RTL_NUMBER_OF(name));
        if (!n) {
            status = CopyOut(Buffer, BufferLength, DeviceNameFallback, sizeof(DeviceNameFallback),
                             ReturnedLength);
            break;
        }
        status = CopyOut(Buffer, BufferLength, name, (n + 1) * sizeof(WCHAR), ReturnedLength);
        break;
    }
    case BatterySerialNumber:
    case BatteryUniqueID: {
        WCHAR serial[33];
        ULONG n = ReadStringKey(ctx, "BMSN", serial, RTL_NUMBER_OF(serial));
        if (!n) {
            /* EXP2787 (live mode, no shared buffer: BMSN unreadable): WMI BatteryStaticData and
             * Win32_Battery stayed empty while W0 (BMSN readable) had both. The unique id comes
             * from the battery's own design keys; the serial number is reported empty, as an
             * ACPI battery with an empty _BIF serial string is. */
            char id[RTL_NUMBER_OF(serial)];
            int m = Level == BatteryUniqueID ? smc_battery_unique_id(&ctx->Raw, id, sizeof(id)) : 0;
            int i;
            if (Level == BatteryUniqueID && m <= 0) {
                status = STATUS_INVALID_DEVICE_REQUEST;
                break;
            }
            for (i = 0; i < m; i++)
                serial[i] = (WCHAR)id[i];
            serial[m > 0 ? m : 0] = 0;
            n = m > 0 ? (ULONG)m : 0;
            if (Level == BatteryUniqueID)
                ctx->IdFallback = TRUE;
        }
        status = CopyOut(Buffer, BufferLength, serial, (n + 1) * sizeof(WCHAR), ReturnedLength);
        break;
    }
    case BatteryManufactureName:
        status = CopyOut(Buffer, BufferLength, ManufacturerName, sizeof(ManufacturerName),
                         ReturnedLength);
        break;
    case BatteryManufactureDate: {
        WCHAR w[17];
        char d[17];
        ULONG n = ReadStringKey(ctx, "BMDT", w, RTL_NUMBER_OF(w)), i;
        BATTERY_MANUFACTURE_DATE md;
        smc_u16 y;
        smc_u8 m, day;
        for (i = 0; i < n; i++)
            d[i] = (char)w[i];
        if (!n || !smc_battery_parse_date(d, n, &y, &m, &day)) {
            status = STATUS_INVALID_DEVICE_REQUEST;
            break;
        }
        md.Day = day;
        md.Month = m;
        md.Year = y;
        status = CopyOut(Buffer, BufferLength, &md, sizeof(md), ReturnedLength);
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
out:
    WdfWaitLockRelease(ctx->Lock);
    return status;
}

_Use_decl_annotations_
static NTSTATUS QueryStatus(PVOID Context, ULONG BatteryTag, PBATTERY_STATUS BatteryStatus)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)Context;
    NTSTATUS status;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    (void)AppleSmcBatteryRefreshLocked(ctx); /* a query is a fresh reading */
    status = CheckTag(ctx, BatteryTag);
    if (NT_SUCCESS(status)) {
        BatteryStatus->PowerState = ctx->View.power_state;
        BatteryStatus->Capacity = ctx->View.capacity;
        BatteryStatus->Voltage = ctx->View.voltage;
        BatteryStatus->Rate = ctx->View.rate;
    }
    WdfWaitLockRelease(ctx->Lock);
    return status;
}

/* v1 has no event source (NTAP not enabled): the 5 s poll calls BatteryClassStatusNotify on
 * any change, which satisfies every notify request; the thresholds are recorded only. */
_Use_decl_annotations_
static NTSTATUS SetStatusNotify(PVOID Context, ULONG BatteryTag, PBATTERY_NOTIFY BatteryNotify)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)Context;
    NTSTATUS status;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    status = CheckTag(ctx, BatteryTag);
    if (NT_SUCCESS(status)) {
        ctx->Notify = *BatteryNotify;
        ctx->NotifyArmed = TRUE;
    }
    WdfWaitLockRelease(ctx->Lock);
    return status;
}

_Use_decl_annotations_
static NTSTATUS DisableStatusNotify(PVOID Context)
{
    PAPPLESMC_DEVICE ctx = (PAPPLESMC_DEVICE)Context;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->NotifyArmed = FALSE;
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

/* Charge / discharge / critical-bias / charger levels would be SMC writes: refused (v1). */
_Use_decl_annotations_
static NTSTATUS SetInformation(PVOID Context, ULONG BatteryTag,
                               BATTERY_SET_INFORMATION_LEVEL Level, PVOID Buffer)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BatteryTag);
    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Buffer);
    /* Not STATUS_NOT_SUPPORTED: that value means "not a battery IOCTL" to the dispatch path. */
    return STATUS_INVALID_DEVICE_REQUEST;
}

static WMI_QUERY_REGINFO_CALLBACK WmiQueryRegInfo;
static WMI_QUERY_DATABLOCK_CALLBACK WmiQueryDataBlock;

_Use_decl_annotations_
static NTSTATUS WmiQueryRegInfo(PDEVICE_OBJECT DeviceObject, PULONG RegFlags,
                                PUNICODE_STRING InstanceName, PUNICODE_STRING *RegistryPath,
                                PUNICODE_STRING MofResourceName, PDEVICE_OBJECT *Pdo)
{
    WDFDEVICE device = WdfWdmDeviceGetWdfDeviceHandle(DeviceObject);
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(device);
    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);
    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &ctx->WmiRegPath;
    *Pdo = WdfDeviceWdmGetPhysicalDevice(device);
    return STATUS_SUCCESS;
}

/* Runs inside AppleSmcWdmSystemControl, which already holds ClassLock: no lock here. */
_Use_decl_annotations_
static NTSTATUS WmiQueryDataBlock(PDEVICE_OBJECT DeviceObject, PIRP Irp, ULONG GuidIndex,
                                  ULONG InstanceIndex, ULONG InstanceCount,
                                  PULONG InstanceLengthArray, ULONG BufferAvail, PUCHAR Buffer)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(WdfWdmDeviceGetWdfDeviceHandle(DeviceObject));
    NTSTATUS status = STATUS_WMI_GUID_NOT_FOUND;
    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(InstanceCount);
    if (ctx->ClassHandle && InstanceLengthArray)
        status = BatteryClassQueryWmiDataBlock(ctx->ClassHandle, DeviceObject, Irp, GuidIndex,
                                               InstanceLengthArray, BufferAvail, Buffer);
    /* Any other status: battc handled and completed the request (MS Learn). */
    if (status == STATUS_WMI_GUID_NOT_FOUND)
        status = WmiCompleteRequest(DeviceObject, Irp, STATUS_WMI_GUID_NOT_FOUND, 0,
                                    IO_NO_INCREMENT);
    return status;
}

_Use_decl_annotations_
NTSTATUS AppleSmcBatteryRegister(PAPPLESMC_DEVICE Ctx)
{
    BATTERY_MINIPORT_INFO_V1_1 info;
    NTSTATUS status;
    RtlZeroMemory(&info, sizeof(info));
    info.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    info.MinorVersion = BATTERY_CLASS_MINOR_VERSION_1;
    info.Context = Ctx;
    info.QueryTag = QueryTag;
    info.QueryInformation = QueryInformation;
    info.SetInformation = SetInformation;
    info.QueryStatus = QueryStatus;
    info.SetStatusNotify = SetStatusNotify;
    info.DisableStatusNotify = DisableStatusNotify;
    info.Pdo = WdfDeviceWdmGetPhysicalDevice(Ctx->Device);
    info.DeviceName = NULL;
    info.Fdo = WdfDeviceWdmGetDeviceObject(Ctx->Device);
    WdfWaitLockAcquire(Ctx->ClassLock, NULL);
    RtlZeroMemory(&Ctx->WmiLib, sizeof(Ctx->WmiLib));
    Ctx->WmiLib.QueryWmiRegInfo = WmiQueryRegInfo;
    Ctx->WmiLib.QueryWmiDataBlock = WmiQueryDataBlock;
    RtlInitUnicodeString(&Ctx->WmiRegPath, WdfDriverGetRegistryPath(WdfGetDriver()));
    status = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&info, &Ctx->ClassHandle);
    if (!NT_SUCCESS(status))
        Ctx->ClassHandle = NULL;
    else
        /* Failure is not fatal: the battery IOCTL path does not depend on WMI. */
        Ctx->WmiRegistered = NT_SUCCESS(IoWMIRegistrationControl(
            WdfDeviceWdmGetDeviceObject(Ctx->Device), WMIREG_ACTION_REGISTER));
    WdfWaitLockRelease(Ctx->ClassLock);
    return status;
}

_Use_decl_annotations_
void AppleSmcBatteryUnregister(PAPPLESMC_DEVICE Ctx)
{
    WdfWaitLockAcquire(Ctx->ClassLock, NULL);
    if (Ctx->WmiRegistered)
        (void)IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(Ctx->Device),
                                       WMIREG_ACTION_DEREGISTER);
    Ctx->WmiRegistered = FALSE;
    if (Ctx->ClassHandle)
        (void)BatteryClassUnload(Ctx->ClassHandle);
    Ctx->ClassHandle = NULL;
    WdfWaitLockRelease(Ctx->ClassLock);
}

_Use_decl_annotations_
void AppleSmcFillTelemetry(PAPPLESMC_DEVICE Ctx, APPLESMC_TELEMETRY *T)
{
    const struct smc_client *c = &Ctx->Client;
    ULONG i;
    RtlZeroMemory(T, sizeof(*T));
    T->Magic = APPLESMC_TELEMETRY_MAGIC;
    T->Version = APPLESMC_TELEMETRY_VERSION;
    T->LastStartStatus = Ctx->LastStartStatus;
    T->RtkPhase = (unsigned)c->rtk.phase;
    T->RtkFault = (unsigned)c->rtk.fault;
    T->RtkFlags = c->rtk.flags;
    T->RtkVersion = c->rtk.version;
    T->Shmem = c->rtk.shmem;
    T->KeyCount = c->key_count;
    T->BatteryUsable = c->battery_usable;
    T->Bcf0Size = c->bcf0_size;
    T->Polls = Ctx->Polls;
    T->Commands = c->stats.commands;
    T->Timeouts = c->stats.timeouts;
    T->Errors = c->stats.errors;
    T->IdMismatch = c->stats.id_mismatch;
    T->MboxFull = c->stats.mbox_full;
    T->Notifications = c->stats.notifications;
    T->KeysChecked = c->stats.keys_checked;
    T->KeysUsable = c->stats.keys_usable;
    T->KeysMismatch = c->stats.keys_mismatch;
    T->SyslogAcks = c->rtk.syslog_acks;
    T->IoreportAcks = c->rtk.ioreport_acks;
    T->UnknownMsgs = c->rtk.unknown_msgs;
    T->BatteryTag = Ctx->BatteryTag;
    T->AllowRtkitWake = Ctx->AllowRtkitWake;
    T->InD0 = Ctx->InD0;
    if (Ctx->ViewValid) {
        T->PowerState = Ctx->View.power_state;
        T->Capacity = Ctx->View.capacity;
        T->FullCapacity = Ctx->View.full_charged_capacity;
        T->DesignCapacity = Ctx->View.designed_capacity;
        T->Voltage = Ctx->View.voltage;
        T->Rate = Ctx->View.rate;
        T->TemperatureDk = Ctx->View.temperature_dK;
        T->EstimatedTimeS = Ctx->View.estimated_time_s;
        T->CycleCount = Ctx->View.cycle_count;
        T->Percent = Ctx->View.percent;
        T->ChargeState = (unsigned)Ctx->View.state;
        T->ChargeLimitPct = Ctx->View.charge_limit_pct;
        T->Healthy = Ctx->View.healthy;
    }
    T->RawPresent = Ctx->Raw.present;
    for (i = 0; i < SMC_BK_COUNT; i++)
        T->Raw[i] = Ctx->Raw.v[i];
    T->InterruptPresent = Ctx->Interrupt != NULL;
    T->IsrCalls = Ctx->IsrCalls;
    T->IsrMessages = Ctx->IsrMessages;
    T->IsrSpurious = Ctx->IsrSpurious;
    T->RingDropped = Ctx->Ring.dropped;
    T->EventsSeen = Ctx->EventsSeen;
    T->EventsUnknown = Ctx->EventsUnknown;
    T->ButtonsEnabled = Ctx->ButtonsEnabled;
    T->LidPresent = Ctx->Buttons.lid_present;
    T->PwrPresent = Ctx->Buttons.pwr_present;
    T->LidClosed = Ctx->Buttons.lid.closed;
    T->LidChanges = Ctx->Buttons.lid_changes;
    T->PwrPresses = Ctx->Buttons.pwr_presses;
    T->ButtonPolls = Ctx->Buttons.polls;
    T->ButtonReadErrors = Ctx->ButtonReadErrors;
    T->LidReported = Ctx->LidReported;
    T->PwrReported = Ctx->PwrReported;
    T->SweepDiscarded = c->stats.discarded;
    T->SweepMgmt = c->stats.sweep_mgmt;
    T->KeysNegative = c->stats.keys_negative;
    T->BatteryDeclSigned = c->battery_decl_signed;
    for (i = 0; i < SMC_BK_COUNT; i++) {
        T->KeyInfo[i].Type = c->kinfo[i].type;
        T->KeyInfo[i].Size = c->kinfo[i].size;
        T->KeyInfo[i].Flags = c->kinfo[i].flags;
        T->KeyInfo[i].Verdict = c->kinfo[i].verdict;
        T->KeyInfo[i].Result = c->kinfo[i].result;
    }
    T->StartMode = Ctx->StartMode;
    T->BringUpPath = Ctx->BringUpPath;
    T->StartDurationUs = Ctx->StartDurationUs;
    T->QuiesceResult = Ctx->QuiesceResult;
    T->SentMgmt = c->stats.sent_mgmt;
    T->SentSystem = c->stats.sent_system;
    T->SentSmc = c->stats.sent_smc;
    T->WakeFallback = Ctx->WakeFallback;
    T->ProbeMisses = c->stats.probe_misses;
    T->LastResult = c->last_result;
    if (Ctx->ViewValid && Ctx->View.full_charged_capacity &&
        Ctx->View.capacity != SMC_BATT_UNKNOWN_CAPACITY)
        T->CapacityPct = (unsigned)((unsigned long long)Ctx->View.capacity * 100u /
                                    Ctx->View.full_charged_capacity);
    T->TelemetryWrites = Ctx->TelemetryWrites;
    T->IdFallback = Ctx->IdFallback;
    T->BootTimeUnix = Ctx->BootTimeUnix;
    T->StartCount = Ctx->StartCount;
    T->BootId = Ctx->BootId;
    T->SinceBootMs = Ctx->SinceBootMs;
    T->CapacityPermille = Ctx->ViewValid ? smc_battery_permille(&Ctx->View) : 0xffffffffu;
    T->KeyAccess = Ctx->KeyAccess;
    T->KeyRequests = Ctx->KeyPath.requests;
    T->KeyCommands = Ctx->KeyPath.commands;
    T->KeyRefused = Ctx->KeyPath.refused;
    T->KeyTimeouts = Ctx->KeyPath.timeouts;
    T->KeyDisabled = Ctx->KeyPath.disabled ? 1u : 0u;
    T->KeyErrors = Ctx->KeyPath.smc_errors;
    T->RxMessages = c->stats.received;
    T->TimeoutsAbsent = c->stats.timeouts_absent;
    T->TimeoutsTx = c->stats.timeouts_tx;
    T->RetriesOk = c->stats.retries_ok;
    T->RetriesFailed = c->stats.retries_failed;
    T->KeyRetriesOk = Ctx->KeyPath.retries_ok;
    T->ThermalTimeouts = Ctx->ThermalPath.timeouts;
    T->ThermalRetriesOk = Ctx->ThermalPath.retries_ok;
    T->TimeoutRecordCount = c->stats.timeouts;
    {
        ULONG seq, n = 0, first;
        C_ASSERT(SMC_TIMEOUT_RECORDS == RTL_NUMBER_OF(T->TimeoutRecords));
        C_ASSERT(SMC_TIMEOUT_RECORDS == RTL_NUMBER_OF(T->TimeoutDetail));
        first = c->stats.timeouts > SMC_TIMEOUT_RECORDS ? c->stats.timeouts - SMC_TIMEOUT_RECORDS + 1u : 1u;
        for (seq = first; seq <= c->stats.timeouts; seq++) {
            const struct smc_timeout_record *r = smc_client_timeout_record(c, seq);
            if (!r)
                continue;
            T->TimeoutRecords[n].Seq = r->seq;
            T->TimeoutRecords[n].ElapsedUs = r->elapsed_us;
            T->TimeoutRecords[n].MsgType = r->msg_type;
            T->TimeoutRecords[n].KeyClass = r->key_class;
            T->TimeoutRecords[n].TxWritten = r->tx_written;
            T->TimeoutRecords[n].Outcome = r->outcome;
            T->TimeoutRecords[n].A2iBefore = r->a2i_before;
            T->TimeoutRecords[n].A2iAfter = r->a2i_after;
            T->TimeoutRecords[n].A2iAtTimeout = r->a2i_at_timeout;
            T->TimeoutRecords[n].I2aAtTimeout = r->i2a_at_timeout;
            T->TimeoutRecords[n].TxTotal = r->tx_total;
            T->TimeoutRecords[n].RxTotal = r->rx_total;
            T->TimeoutRecords[n].RxSinceSend = r->rx_since_send;
            T->TimeoutRecords[n].IrqSinceSend = r->irq_since_send;
            T->TimeoutRecords[n].LateDrained = r->late_drained;
            T->TimeoutDetail[n].Seq = r->seq;
            T->TimeoutDetail[n].WriteUs = r->write_us;
            T->TimeoutDetail[n].FullWaitUs = r->full_wait_us;
            T->TimeoutDetail[n].A2iPrevOk = r->a2i_prev_ok;
            T->TimeoutDetail[n].I2aPrevOk = r->i2a_prev_ok;
            T->TimeoutDetail[n].PrevOkAgeUs = r->prev_ok_age_us;
            T->TimeoutDetail[n].ProbeA2i = r->probe_a2i;
            T->TimeoutDetail[n].ProbeI2a = r->probe_i2a;
            T->TimeoutDetail[n].ProbeDelayUs = r->probe_delay_us;
            T->TimeoutDetail[n].RetryA2iBefore = r->retry_a2i_before;
            T->TimeoutDetail[n].RetryA2iAfter = r->retry_a2i_after;
            T->TimeoutDetail[n].RetryI2aAfter = r->retry_i2a_after;
            T->TimeoutDetail[n].RetryWriteUs = r->retry_write_us;
            T->TimeoutDetail[n].RetryFullWaitUs = r->retry_full_wait_us;
            T->TimeoutDetail[n].RetryA2iReply = r->retry_a2i_reply;
            T->TimeoutDetail[n].RetryI2aReply = r->retry_i2a_reply;
            T->TimeoutDetail[n].RetryReplyUs = r->retry_reply_us;
            T->TimeoutDetail[n].SendUsLo = (ULONG)(r->send_us & 0xffffffffu);
            T->TimeoutDetail[n].SendUsHi = (ULONG)(r->send_us >> 32);
            T->TimeoutDetail[n].RetryOffsetUs = r->retry_offset_us;
            T->TimeoutDetail[n].Key = r->key;
            T->TimeoutDetail[n].Caller = r->caller;
            n++;
        }
    }
}

_Use_decl_annotations_
void AppleSmcWriteTelemetry(PAPPLESMC_DEVICE Ctx)
{
    APPLESMC_TELEMETRY *t;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"SmcTelemetry");
    Ctx->TelemetryWrites++;
    Ctx->PollsSinceWrite = 0;
    /* v11 is 1.3 KB: from pool, not the kernel stack */
    t = (APPLESMC_TELEMETRY *)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*t), APPLESMC_TELEMETRY_TAG);
    if (!t)
        return;
    AppleSmcFillTelemetry(Ctx, t);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(*t), t);
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(t, APPLESMC_TELEMETRY_TAG);
}
