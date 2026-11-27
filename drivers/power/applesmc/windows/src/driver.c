/* SPDX-License-Identifier: MIT */
/* AppleSmc v1: SMC owner + battery miniport (PWR1_DESIGN.md 3.1). Read-only, polled. */
#include <ntddk.h>
#include <initguid.h> /* instantiates GUID_DEVICE_BATTERY (poclass.h) in this unit */
#include "applesmc_device.h"

C_ASSERT(sizeof(((APPLESMC_TELEMETRY *)0)->Raw) / sizeof(long long) == SMC_BK_COUNT);
/* EXP2794: the bench reads the same field in user mode at 0x7FFE0000 + 0x2c4. */
C_ASSERT(FIELD_OFFSET(KUSER_SHARED_DATA, BootId) == 0x2c4);
C_ASSERT(sizeof(((APPLESMC_TELEMETRY *)0)->KeyInfo) / sizeof(((APPLESMC_TELEMETRY *)0)->KeyInfo[0]) ==
         SMC_BK_COUNT);

DRIVER_INITIALIZE DriverEntry;

static void AppleSmcBeginStartReceipt(PAPPLESMC_DEVICE ctx);
static void AppleSmcFinishStartReceipt(PAPPLESMC_DEVICE ctx, enum smc_status cs);

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    NTSTATUS status;
    WDF_DRIVER_CONFIG_INIT(&config, AppleSmcEvtDeviceAdd);
    config.DriverPoolTag = APPLESMC_POOL_TAG;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status))
        return status;
    return AppleSmcSensorDriverInit(driver); /* PWR11 in-driver SMC registry */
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
    BOOLEAN buttons = FALSE;
    UNREFERENCED_PARAMETER(Driver);

    /* PWR11: the same binary serves the thermal-zone sensors (ACPI\APPL0009). The role comes from
     * every hardware ID (EXP2941); a devnode that names neither device, or both, fails closed with
     * its own status and never reaches the SMC/battery role. */
    {
        ULONG role = AppleSmcSelectRole(DeviceInit);
        if (role == SMC_ROLE_SENSOR)
            return AppleSmcSensorDeviceAdd(DeviceInit);
        if (role != SMC_ROLE_SMC)
            return STATUS_NOT_SUPPORTED;
    }

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BATTERY);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AppleSmcEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AppleSmcEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AppleSmcEvtD0Entry;
    pnp.EvtDeviceD0Exit = AppleSmcEvtD0Exit;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = AppleSmcEvtD0EntryPostInterruptsEnabled;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = AppleSmcEvtD0ExitPreInterruptsDisabled;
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
    /* Battery class WMI: battc owns these IRPs too (BatteryClassSystemControl). */
    status = WdfDeviceInitAssignWdmIrpPreprocessCallback(DeviceInit, AppleSmcWdmSystemControl,
                                                         IRP_MJ_SYSTEM_CONTROL, NULL, 0);
    if (!NT_SUCCESS(status))
        return status;

    status = AppleSmcButtonsCreate(DeviceInit, &buttons);
    if (!NT_SUCCESS(status))
        return status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, APPLESMC_DEVICE);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = AppleSmcGetDevice(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->ButtonsEnabled = buttons;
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
    {
        WDF_WORKITEM_CONFIG work;
        WDF_WORKITEM_CONFIG_INIT(&work, AppleSmcEvtEventWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
        attrs.ParentObject = device;
        status = WdfWorkItemCreate(&work, &attrs, &ctx->EventWork);
        if (!NT_SUCCESS(status))
            return status;
    }
    status = AppleSmcButtonsCreateObjects(ctx);
    if (!NT_SUCCESS(status))
        return status;

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVICE_BATTERY, NULL);
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    ULONG i, memories = 0, interrupts = 0;

    /* EXP2788: before anything else, replace the previous start's receipt with STARTED for this
     * boot and this start. A start that dies before D0Entry's result leaves "started, no
     * result", never the previous start's success. */
    AppleSmcBeginStartReceipt(ctx);
    AppleSmcKeyPathReset(ctx); /* PWR10: counters only, no SMC message */

    for (i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d && d->Type == CmResourceTypeInterrupt && interrupts++ == 0) {
            /* PWR-E1: the Mu J313_SMC_IRQ variant adds the mailbox recv-not-empty line (GSIV
             * 962, level). Created once; KMDF connects it after D0Entry. Without this resource
             * the driver polls exactly as 0.1.0.4. */
            WDF_INTERRUPT_CONFIG ic;
            NTSTATUS st;
            WDF_INTERRUPT_CONFIG_INIT(&ic, AppleSmcEvtInterruptIsr, AppleSmcEvtInterruptDpc);
            ic.InterruptRaw = WdfCmResourceListGetDescriptor(Raw, i);
            ic.InterruptTranslated = d;
            /* No attributes: MS Learn WdfInterruptCreate requires AutomaticSerialization=TRUE
             * when a parent is given; the device is the parent anyway. Created in Prepare, so
             * KMDF deletes it after ReleaseHardware (WDF FxInterrupt::OnPostReleaseHardware)
             * and the next Prepare re-creates it with the new descriptors. */
            /* The ring is NOT reset here (re-review N2): messages captured before a
             * rebalance may include RTKit requests that must be acked; the next session's
             * sweep (smc_client) or the service pump handles them. It is zero-initialised
             * (empty) with the device context in AddDevice. */
            ctx->IrqLocked = FALSE;
            st = WdfInterruptCreate(Device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
            if (!NT_SUCCESS(st)) {
                ctx->Interrupt = NULL;
                return st;
            }
            continue;
        }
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
    {
        WDFKEY key;
        ULONG v = 0;
        DECLARE_CONST_UNICODE_STRING(name, L"AllowRtkitWake");
        DECLARE_CONST_UNICODE_STRING(mode, L"SmcStartMode");
        DECLARE_CONST_UNICODE_STRING(qor, L"QuiesceOnRelease");
        DECLARE_CONST_UNICODE_STRING(wfb, L"SmcWakeFallback");
        ctx->AllowRtkitWake = FALSE;
        /* PWR-B0: standing mode unless the kill switch SmcStartMode=0 is present. */
        ctx->StartMode = APPLESMC_MODE_STANDING;
        ctx->QuiesceOnRelease = FALSE;
        ctx->WakeFallback = FALSE;
        ctx->BringUpTried = FALSE;
        if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                                WDF_NO_OBJECT_ATTRIBUTES, &key))) {
            if (NT_SUCCESS(WdfRegistryQueryULong(key, &mode, &v)) && v == 0)
                ctx->StartMode = APPLESMC_MODE_LEGACY;
            v = 0;
            if (NT_SUCCESS(WdfRegistryQueryULong(key, &qor, &v)))
                ctx->QuiesceOnRelease = v == 1;
            v = 0;
            if (NT_SUCCESS(WdfRegistryQueryULong(key, &wfb, &v)))
                ctx->WakeFallback = v == 1;
            v = 0;
            if (NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
                ctx->AllowRtkitWake = v == 1;
            /* One-shot (wake review D5): armed only by a 1 present now; consumed (written 0)
             * before the first management message; never re-armed by the driver. */
            ctx->WakeArmed = ctx->StartMode == APPLESMC_MODE_LEGACY && ctx->AllowRtkitWake &&
                             !smc_client_owns_session(&ctx->Client);
            WdfRegistryClose(key);
        }
    }
    AppleSmcRegisterSmc(ctx); /* PWR11: thermal sensors read through this device from now on */
    return STATUS_SUCCESS;
}

static ULONG AppleSmcQueryDeviceULong(PAPPLESMC_DEVICE ctx, PCUNICODE_STRING name, ULONG dflt)
{
    WDFKEY key;
    ULONG v = dflt;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, name, &v)))
            v = dflt;
        WdfRegistryClose(key);
    }
    return v;
}

static void AppleSmcAssignDeviceULong(PAPPLESMC_DEVICE ctx, PCUNICODE_STRING name, ULONG v)
{
    WDFKEY key;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (void)WdfRegistryAssignULong(key, name, v);
    WdfRegistryClose(key);
}

/* PWR-B0: the stop receipt (APPLESMC_QUIESCE_*), read back by the next start receipt. */
static void AppleSmcWriteQuiesceReceipt(PAPPLESMC_DEVICE ctx)
{
    DECLARE_CONST_UNICODE_STRING(name, L"QuiesceReceipt");
    AppleSmcAssignDeviceULong(ctx, &name, ctx->QuiesceResult);
}

/* PWR-B0: one start receipt per start attempt (codes and counts only). */
static void AppleSmcWriteStartReceipt(PAPPLESMC_DEVICE ctx, enum smc_status cs)
{
    APPLESMC_START_RECEIPT r;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"StartReceipt");
    DECLARE_CONST_UNICODE_STRING(prev, L"QuiesceReceipt");
    RtlZeroMemory(&r, sizeof(r));
    r.Magic = APPLESMC_START_RECEIPT_MAGIC;
    r.Version = 4;
    r.StartCount = ctx->StartCount;
    r.BootTimeUnix = ctx->BootTimeUnix;
    r.BootId = ctx->BootId;
    r.SinceBootMs = ctx->SinceBootMs;
    r.State = APPLESMC_RECEIPT_RESULT;
    r.Mode = ctx->StartMode;
    r.Path = ctx->BringUpPath;
    r.ClientStatus = (int)cs;
    r.NtStatus = ctx->LastStartStatus;
    r.DurationUs = ctx->StartDurationUs;
    r.RtkPhase = (unsigned)ctx->Client.rtk.phase;
    r.RtkFault = (unsigned)ctx->Client.rtk.fault;
    r.RtkFlags = ctx->Client.rtk.flags;
    r.Commands = ctx->Client.stats.commands;
    r.Timeouts = ctx->Client.stats.timeouts;
    r.KeysUsable = ctx->Client.stats.keys_usable;
    r.BatteryUsable = ctx->Client.battery_usable;
    r.PrevQuiesce = AppleSmcQueryDeviceULong(ctx, &prev, APPLESMC_QUIESCE_NONE);
    r.WakeFallback = ctx->WakeFallback;
    r.SentMgmt = ctx->Client.stats.sent_mgmt;
    r.SentSystem = ctx->Client.stats.sent_system;
    r.SentSmc = ctx->Client.stats.sent_smc;
    if (ctx->ViewValid) {
        r.PowerState = ctx->View.power_state;
        r.Capacity = ctx->View.capacity;
        r.FullCapacity = ctx->View.full_charged_capacity;
        r.DesignCapacity = ctx->View.designed_capacity;
        r.ChargeState = (unsigned)ctx->View.state;
        r.Percent = ctx->View.percent;
    }
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(r), &r);
    WdfRegistryClose(key);
}

/* EXP2788: the result receipt of this start, exactly once per PrepareHardware, from whichever
 * D0Entry branch finishes the start (fresh bring-up, kept live session, kept owned session). */
static void AppleSmcFinishStartReceipt(PAPPLESMC_DEVICE ctx, enum smc_status cs)
{
    if (!ctx->ResultPending)
        return;
    ctx->ResultPending = FALSE;
    AppleSmcWriteStartReceipt(ctx, cs);
}

/* EXP2788: boot identity + start number, and a STARTED receipt in place of the previous one. */
static void AppleSmcBeginStartReceipt(PAPPLESMC_DEVICE ctx)
{
    APPLESMC_START_RECEIPT r;
    WDFKEY key;
    LARGE_INTEGER now;
    DECLARE_CONST_UNICODE_STRING(name, L"StartReceipt");
    DECLARE_CONST_UNICODE_STRING(cnt, L"StartCount");
    DECLARE_CONST_UNICODE_STRING(prev, L"QuiesceReceipt");
    KeQuerySystemTimePrecise(&now);
    {
        ULONGLONG since = KeQueryInterruptTime();
        /* Informative only: on a cold boot the clock is corrected after this driver starts. */
        ctx->BootTimeUnix = smc_boot_time_unix((smc_u64)now.QuadPart, (smc_u64)since);
        ctx->SinceBootMs = (ULONG)(since / 10000u);
    }
    /* EXP2794: the identity is the OS loader's boot sequence number, not the wall clock. */
    ctx->BootId = SharedUserData->BootId;
    ctx->StartCount = AppleSmcQueryDeviceULong(ctx, &cnt, 0) + 1u;
    ctx->ResultPending = TRUE;
    AppleSmcAssignDeviceULong(ctx, &cnt, ctx->StartCount);
    RtlZeroMemory(&r, sizeof(r));
    r.Magic = APPLESMC_START_RECEIPT_MAGIC;
    r.Version = 4;
    r.StartCount = ctx->StartCount;
    r.BootTimeUnix = ctx->BootTimeUnix;
    r.BootId = ctx->BootId;
    r.SinceBootMs = ctx->SinceBootMs;
    r.State = APPLESMC_RECEIPT_STARTED;
    r.NtStatus = STATUS_PENDING;
    r.ClientStatus = (int)SMC_E_RESULT;
    r.PrevQuiesce = AppleSmcQueryDeviceULong(ctx, &prev, APPLESMC_QUIESCE_NONE);
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(r), &r);
    WdfRegistryClose(key);
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(Translated);
    AppleSmcUnregisterSmc(ctx); /* PWR11: waits out a sensor read; sensors go fail-safe after 5 s */
    /* Device removal (not system shutdown, not Dx): hand back a session this driver woke, as
     * Asahi macsmc does on unbind (apple_smc_rtkit_shutdown -> apple_rtkit_quiesce) and m1n1
     * smc_shutdown does after its own use. A live-attached session is left exactly as found. */
    WdfWaitLockAcquire(ctx->Lock, NULL);
    /* Wake review D1: whenever the session was woken by this driver and is still running, also
     * after a client or handshake fault (Asahi macsmc.c:394-401: quiesce if RTKit is running). */
    /* PWR-B0 standing mode: EXP2414 identified the RTKit quiesce (SET_AP_PWR/SET_IOP_PWR 0x10)
     * as the cause of the EXP2410 SoC reset, and m1n1 never quiesces its own SMC session
     * (pcie_wlan.c). The session is left running unless QuiesceOnRelease=1; the kill switch
     * (legacy) keeps the reviewed 0.1.0.10 behaviour. */
    if (ctx->Mbox && smc_client_owns_session(&ctx->Client)) {
        if (ctx->StartMode == APPLESMC_MODE_LEGACY || ctx->QuiesceOnRelease)
            ctx->QuiesceResult = smc_client_quiesce(&ctx->Client, APPLESMC_QUIESCE_ACK_US) == SMC_OK
                                     ? APPLESMC_QUIESCE_OK
                                     : APPLESMC_QUIESCE_FAILED;
        else
            ctx->QuiesceResult = APPLESMC_QUIESCE_SKIPPED;
    } else {
        ctx->QuiesceResult = APPLESMC_QUIESCE_NOT_OWNED;
    }
    AppleSmcWriteQuiesceReceipt(ctx);
    AppleSmcWriteTelemetry(ctx);
    WdfWaitLockRelease(ctx->Lock);
    /* The framework deletes a Prepare-created interrupt right after this callback. */
    ctx->Interrupt = NULL;
    ctx->IrqLocked = FALSE;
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
/* Wake review D5: consume the one-shot arm before the first management message. Returns FALSE
 * (and nothing is sent) if the registry cannot be written, so a failing write can never turn
 * into a wake on every boot. */
static BOOLEAN AppleSmcConsumeWakeArm(PAPPLESMC_DEVICE ctx)
{
    WDFKEY key;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"AllowRtkitWake");
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    status = WdfRegistryAssignULong(key, &name, 0);
    WdfRegistryClose(key);
    return NT_SUCCESS(status);
}

/* One receipt per wake attempt: the telemetry snapshot right after it, plus the client status. */
static void AppleSmcWriteWakeReceipt(PAPPLESMC_DEVICE ctx, enum smc_status ws)
{
    APPLESMC_TELEMETRY *t;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"RtkitWakeReceipt");
    DECLARE_CONST_UNICODE_STRING(st, L"RtkitWakeStatus");
    t = (APPLESMC_TELEMETRY *)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*t), APPLESMC_TELEMETRY_TAG);
    if (!t)
        return;
    AppleSmcFillTelemetry(ctx, t);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(*t), t);
        (void)WdfRegistryAssignULong(key, &st, (ULONG)ws);
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(t, APPLESMC_TELEMETRY_TAG);
}

_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    struct smc_platform platform;
    enum smc_status receipt_status = SMC_E_RESULT;
    UNREFERENCED_PARAMETER(PreviousState);

    WdfWaitLockAcquire(ctx->Lock, NULL);
    /* The interrupt is not connected yet: the receive path runs lock-free here. The ring keeps
     * what the ISR captured before the last disable (re-review N2): RTKit requests in it must
     * still be acked; stale SMC replies are dropped by the client's pre-command sweep. */
    ctx->IrqLocked = FALSE;
    ctx->InD0 = TRUE;
    if (ctx->Client.rtk.phase == RTK_READY && ctx->Probed) {
        /* Back from Dx with the session untouched (D0Exit sends nothing): no messages. */
        AppleSmcPlatformSetRecv(ctx, &ctx->Client.p);
        (void)AppleSmcBatteryRefreshLocked(ctx);
        AppleSmcFinishStartReceipt(ctx, SMC_OK); /* restart-device over a kept session */
        if (ctx->Interrupt)
            ctx->InD0 = FALSE; /* SMC I/O resumes at D0EntryPostInterruptsEnabled */
        AppleSmcWriteTelemetry(ctx);
        WdfWaitLockRelease(ctx->Lock);
        return STATUS_SUCCESS;
    }
    /* Wake review D5: a session this driver woke (faulted, not yet quiesced) is never
     * re-initialised: the client keeps servicing it and ReleaseHardware quiesces it. No new
     * attach or wake in this boot. */
    if (smc_client_owns_session(&ctx->Client)) {
        AppleSmcPlatformSetRecv(ctx, &ctx->Client.p);
        AppleSmcFinishStartReceipt(ctx, ctx->Client.rtk.phase == RTK_READY ? SMC_OK : SMC_E_RESULT);
        if (ctx->Interrupt)
            ctx->InD0 = FALSE;
        AppleSmcWriteTelemetry(ctx);
        WdfWaitLockRelease(ctx->Lock);
        return STATUS_SUCCESS;
    }
    AppleSmcPlatformInit(ctx, &platform);
    smc_client_init(&ctx->Client, &platform, (smc_u64)ctx->SramPhysical.QuadPart,
                    (smc_u64)ctx->SramLength);
    ctx->Probed = FALSE;
    smc_client_set_caller(&ctx->Client, SMC_CALLER_START);
    /*
     * Default (not armed): live attach only, one SMC READ_KEY "#KEY", no management message.
     * Armed (device key AllowRtkitWake=1, one-shot): the Asahi wake directly, without a live
     * probe first (wake review D2: Asahi never sends to an unstarted endpoint, rtkit.c:618-623,
     * and a late probe reply could be taken for the INITIALIZE buffer address). The arm is
     * consumed in the registry before the first management message; a receipt is written
     * after the attempt, success or failure; the driver never retries by itself.
     * The battery tag survives D0 cycles (same battery); it is dropped only when a read fails.
     */
    if (ctx->StartMode == APPLESMC_MODE_STANDING) {
        /* PWR-B0 standing mode: live attach only (the standing m1n1 has booted the SMC for the
         * Wi-Fi rail, EXP2753). W0's wake when the endpoint gives no answer only with the
         * opt-in SmcWakeFallback=1 (architect condition 1): by default no RTKit management
         * message can be sent. Never the RTKit quiesce on failure (EXP2414). One attempt per
         * PrepareHardware: a failure leaves the device loaded and inert until the next start. */
        enum smc_status bs = SMC_E_RESULT;
        enum smc_bringup path = SMC_BU_NONE;
        LARGE_INTEGER freq;
        LARGE_INTEGER t0 = KeQueryPerformanceCounter(&freq);
        if (!ctx->BringUpTried) {
            ctx->BringUpTried = TRUE;
            ctx->Client.quiesce_on_fail = 0;
            bs = smc_client_bring_up(&ctx->Client, ctx->WakeFallback ? 1 : 0,
                                     APPLESMC_LIVE_TIMEOUT_US, APPLESMC_START_TIMEOUT_US, &path);
        }
        ctx->BringUpPath = (ULONG)path;
        /* EXP2787: KeQueryInterruptTime's tick (~15.6 ms) gave 0; the probe is far shorter. */
        ctx->StartDurationUs = freq.QuadPart
            ? (ULONG)((KeQueryPerformanceCounter(NULL).QuadPart - t0.QuadPart) * 1000000 / freq.QuadPart)
            : 0;
        if (bs != SMC_OK)
            ctx->LastStartStatus = ctx->Client.rtk.phase == RTK_FAULT ? STATUS_DEVICE_HARDWARE_ERROR
                                                                       : STATUS_DEVICE_NOT_CONNECTED;
        else if (smc_client_probe_battery(&ctx->Client) != SMC_OK)
            ctx->LastStartStatus = STATUS_DEVICE_PROTOCOL_ERROR;
        else
            ctx->LastStartStatus = STATUS_SUCCESS;
        receipt_status = bs;
    } else if (ctx->WakeArmed) {
        enum smc_status ws = SMC_E_RESULT;
        ctx->WakeArmed = FALSE;
        if (AppleSmcConsumeWakeArm(ctx))
            ws = smc_client_start(&ctx->Client, APPLESMC_START_TIMEOUT_US);
        if (ws != SMC_OK)
            ctx->LastStartStatus = ctx->Client.rtk.phase == RTK_IDLE ? STATUS_ACCESS_DENIED
                                   : STATUS_DEVICE_HARDWARE_ERROR;
        else if (smc_client_probe_battery(&ctx->Client) != SMC_OK)
            ctx->LastStartStatus = STATUS_DEVICE_PROTOCOL_ERROR;
        else
            ctx->LastStartStatus = STATUS_SUCCESS;
        AppleSmcWriteWakeReceipt(ctx, ws);
    } else if (smc_client_attach_live(&ctx->Client, APPLESMC_LIVE_TIMEOUT_US) != SMC_OK) {
        /* A crash report waiting before the session faults it (re-review N1a): report that,
         * not a time-out; RtkFault in the telemetry says which fault. */
        ctx->LastStartStatus = ctx->Client.rtk.phase == RTK_FAULT ? STATUS_DEVICE_HARDWARE_ERROR
                                                                   : STATUS_DEVICE_NOT_CONNECTED;
    } else if (smc_client_probe_battery(&ctx->Client) != SMC_OK) {
        ctx->LastStartStatus = STATUS_DEVICE_PROTOCOL_ERROR;
    } else {
        ctx->LastStartStatus = STATUS_SUCCESS;
    }
    if (ctx->LastStartStatus == STATUS_SUCCESS) {
        ctx->Probed = TRUE;
        (void)AppleSmcBatteryRefreshLocked(ctx);
        AppleSmcButtonsProbeLocked(ctx); /* ButtonsEnabled=1 only: MSLD + bHLD reads */
    }
    /* PWR-B0: the start receipt carries the first battery view (capacity, charge state). */
    /* EXP2788: every start gets its result receipt (any mode, also an inert one). */
    AppleSmcFinishStartReceipt(ctx, receipt_status);
    if (ctx->Interrupt)
        ctx->InD0 = FALSE; /* SMC I/O resumes at D0EntryPostInterruptsEnabled */
    AppleSmcWriteTelemetry(ctx);
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

/* Interrupt connected and enabled (EvtInterruptEnable has run): from here until
 * D0ExitPreInterruptsDisabled the receive path takes the interrupt lock. Without an interrupt
 * nothing changes (InD0 was already set by D0Entry). */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0EntryPostInterruptsEnabled(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Interrupt) {
        ctx->IrqLocked = TRUE;
        ctx->InD0 = TRUE;
    }
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

/* Before EvtInterruptDisable: stop SMC I/O and lock use; a work item still queued by the last
 * DPC sees InD0 == FALSE and does nothing. */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0ExitPreInterruptsDisabled(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(TargetState);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Interrupt) {
        ctx->IrqLocked = FALSE;
        ctx->InD0 = FALSE;
    }
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

/* D0Exit sends nothing (no quiesce, no key write); a session this driver woke is quiesced
 * only at removal (ReleaseHardware). */
_Use_decl_annotations_
NTSTATUS AppleSmcEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    UNREFERENCED_PARAMETER(TargetState);
    /* Dx / system shutdown / restart: no SMC message (Asahi macsmc has no suspend or shutdown
     * callback; the SMC keeps running). The poll tick is already stopped (self-managed I/O
     * suspend); the session stays as it is for the next D0Entry. */
    WdfWaitLockAcquire(ctx->Lock, NULL);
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
    AppleSmcButtonsSetInterfaces(ctx);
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

/* No SMC traffic while the device is out of D0 (the session itself is left as it is). */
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
    /* Wake review D1: acks/drain whenever the session needs it, also in a non-crash fault. */
    if (ctx->InD0 && smc_client_needs_service(&ctx->Client)) {
        smc_client_service(&ctx->Client, 32); /* syslog / ioreport acks */
        notify = AppleSmcDrainEventsLocked(ctx);   /* none unless NTAP=1 (W1) */
        if (ctx->Client.rtk.phase == RTK_READY)
            AppleSmcButtonsPollLocked(ctx);        /* ButtonsEnabled=1 only */
    }
    if (++ctx->Ticks >= APPLESMC_POLL_TICKS) {
        ctx->Ticks = 0;
        notify = AppleSmcBatteryRefreshLocked(ctx) || notify;
    }
    WdfWaitLockRelease(ctx->Lock);
    AppleSmcCompleteButtonWaits(ctx);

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

    if (stack->Parameters.DeviceIoControl.IoControlCode == IOCTL_APPLESMC_KEY) {
        /* PWR10: checked here, in the caller's context, before the framework queues it. */
        status = AppleSmcKeyPreprocess(ctx, Irp);
        if (!NT_SUCCESS(status)) {
            Irp->IoStatus.Status = status;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return status;
        }
    } else if (stack->Parameters.DeviceIoControl.IoControlCode != IOCTL_APPLESMC_TELEMETRY) {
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
NTSTATUS AppleSmcWdmSystemControl(WDFDEVICE Device, PIRP Irp)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice(Device);
    SYSCTL_IRP_DISPOSITION disposition = IrpForward;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN handled = FALSE;

    WdfWaitLockAcquire(ctx->ClassLock, NULL);
    if (ctx->ClassHandle) {
        status = BatteryClassSystemControl(ctx->ClassHandle, &ctx->WmiLib,
                                           WdfDeviceWdmGetDeviceObject(Device), Irp,
                                           &disposition);
        handled = TRUE;
    }
    WdfWaitLockRelease(ctx->ClassLock);
    if (handled) {
        switch (disposition) {
        case IrpProcessed:
            return status; /* completed (or pended) by WMILIB */
        case IrpNotCompleted:
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return status;
        case IrpForward:
        case IrpNotWmi:
        default:
            break;
        }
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

    if (IoControlCode == IOCTL_APPLESMC_KEY) {
        UNREFERENCED_PARAMETER(OutputLength);
        AppleSmcKeyIoctl(ctx, Request);
        return;
    }

    if (IoControlCode == IOCTL_GET_SYS_BUTTON_CAPS || IoControlCode == IOCTL_GET_SYS_BUTTON_EVENT) {
        UNREFERENCED_PARAMETER(OutputLength);
        AppleSmcButtonIoctl(ctx, Request, IoControlCode);
        return;
    }
    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
}
