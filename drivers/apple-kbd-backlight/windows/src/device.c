#include "kbdbl_device.h"

/*
 * AppleKbdBacklight KMDF function driver for ACPI\APPL0005 (FPWM1 channel 0).
 *
 * Ownership (docs/drivers/kbd-backlight/DESIGN.md):
 *   ACPI _PS0/_PS3  PMGR power domain FPWM1 (Mu)
 *   this driver     FPWM CONTROL/ON/OFF registers, level policy,
 *                   display/idle policy, HID LampArray, persistence
 * The driver keeps the device in D0 only while light is wanted; at level 0
 * KMDF S0-idle powers it down and ACPI power-gates FPWM1, which mirrors
 * macOS AppleS5L8920XFPWM::stopPWM releasing the clock/power.
 */

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, KbdblEvtDeviceAdd)
#pragma alloc_text(PAGE, KbdblEvtPrepareHardware)
#pragma alloc_text(PAGE, KbdblEvtReleaseHardware)
#endif

static const WCHAR KbdblLevelValueName[] = L"UserLevel";
static const WCHAR KbdblIdleValueName[] = L"IdleTimeoutSeconds";
static const WCHAR KbdblOutputValueName[] = L"OutputEnable";

static ULONG KbdblRead32(PKBDBL_DEVICE_CONTEXT Context, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)Context->Fpwm + Offset));
}

static VOID KbdblWrite32(PKBDBL_DEVICE_CONTEXT Context, ULONG Offset, ULONG Value)
{
    /* Read-only bring-up (OutputEnable = 0) never writes the PWM block. */
    if (!Context->OutputEnable)
        return;
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)Context->Fpwm + Offset),
                         Value);
}

/* Register writes come from the PWM IP table (kbdbl_pwm_ip_find), so the
 * driver holds no block layout of its own. */
static VOID KbdblWritePlanLocked(PKBDBL_DEVICE_CONTEXT Context,
                                 const struct kbdbl_program *Plan)
{
    const struct kbdbl_pwm_ip *ip = kbdbl_pwm_ip_find(Context->Config.pwm_ip);
    ULONG i;

    for (i = 0; i < Plan->count; i++) {
        KbdblWrite32(Context, Plan->writes[i].offset, Plan->writes[i].value);
        if (ip && Plan->writes[i].offset == ip->reg_control)
            Context->ProgrammedControl = Plan->writes[i].value;
    }
    if (Plan->count > 1)
        Context->Programmed = Plan->cycles;
}

/* Caller holds Context->Lock.  Programs the hardware so that the level on
 * the wire equals the state machine's effective level. */
VOID KbdblApplyLocked(PKBDBL_DEVICE_CONTEXT Context)
{
    struct kbdbl_program plan;
    ULONG target;

    target = kbdbl_effective_level(&Context->State, &Context->Config);
    if (!Context->Fpwm || Context->HardwareFault || !Context->State.in_d0 ||
        !Context->OutputEnable)
        return;
    if (kbdbl_plan_transition(&Context->Config, Context->ProgrammedLevel,
                              target, &plan) != KBDBL_OK)
        return;
    KbdblWritePlanLocked(Context, &plan);
    Context->ProgrammedLevel = target;
}

/* Caller holds Context->Lock and has verified the block is powered. */
static VOID KbdblStopLocked(PKBDBL_DEVICE_CONTEXT Context)
{
    struct kbdbl_program plan;

    /* "from" = any non-zero level: the plan is the IP's stop write. */
    if (kbdbl_plan_transition(&Context->Config, 1, 0, &plan) == KBDBL_OK)
        KbdblWritePlanLocked(Context, &plan);
}

/* Hold the device in D0 while any light is wanted; release otherwise.
 * Called without the lock: WdfDeviceStopIdle may start a D0 transition.
 * The decision is made under the lock by kbdbl_power_ref_decide, which never
 * releases while an acquire is in flight; the acquirer re-decides after its
 * StopIdle returns, so ResumeIdle never precedes the StopIdle it balances
 * when VHF, IOCTL, timer and display callbacks race.  <= DISPATCH_LEVEL. */
VOID KbdblUpdatePowerReference(PKBDBL_DEVICE_CONTEXT Context)
{
    struct kbdbl_state wanted;
    WDFSPINLOCK lock = Context->Lock;
    NTSTATUS status;
    int action, pass;

    if (!Context->OutputEnable)
        return;                 /* read-only: no S0 idle, device stays in D0 */
    for (pass = 0; pass < 8; pass++) {
        WdfSpinLockAcquire(lock);
        wanted = Context->State;
        wanted.in_d0 = 1;
        action = kbdbl_power_ref_decide(&Context->PowerRef,
            !Context->Removing &&
                kbdbl_effective_level(&wanted, &Context->Config) != 0,
            Context->HardwareFault);
        WdfSpinLockRelease(lock);

        if (action == KBDBL_PREF_ACQUIRE) {
            status = WdfDeviceStopIdle(Context->Device, FALSE);
            WdfSpinLockAcquire(lock);
            (VOID)kbdbl_power_ref_acquired(&Context->PowerRef, NT_SUCCESS(status));
            WdfSpinLockRelease(lock);
            continue;           /* the wanted state may have changed meanwhile */
        }
        if (action == KBDBL_PREF_RELEASE)
            WdfDeviceResumeIdle(Context->Device);
        break;
    }
}

VOID KbdblSchedulePersist(PKBDBL_DEVICE_CONTEXT Context)
{
    BOOLEAN enqueue = FALSE;

    WdfSpinLockAcquire(Context->Lock);
    if (!Context->PersistPending) {
        Context->PersistPending = TRUE;
        enqueue = TRUE;
    }
    WdfSpinLockRelease(Context->Lock);
    if (enqueue)
        WdfWorkItemEnqueue(Context->PersistWork);
}

VOID KbdblEvtPersistWork(WDFWORKITEM WorkItem)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(WdfWorkItemGetParentObject(WorkItem));
    WDFKEY key;
    UNICODE_STRING name;
    ULONG level;

    WdfSpinLockAcquire(context->Lock);
    context->PersistPending = FALSE;
    level = context->State.user_level;
    WdfSpinLockRelease(context->Lock);

    /* Service key: the user's level survives a driver update and a devnode
     * re-creation (architect decision after EXP2491). */
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(context->Device),
            KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, KbdblLevelValueName);
    (VOID)WdfRegistryAssignULong(key, &name, level);
    WdfRegistryClose(key);
}

/* Device-key ULONG with a default and an inclusive upper bound. */
static ULONG KbdblLoadDeviceValue(WDFDEVICE Device, PCWSTR Name, ULONG Default,
                                  ULONG Maximum)
{
    WDFKEY key;
    UNICODE_STRING name;
    ULONG value = Default;

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE,
            KEY_QUERY_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return Default;
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value)) || value > Maximum)
        value = Default;
    WdfRegistryClose(key);
    return value;
}

/*
 * The user's level lives in Services\AppleKbdBacklight\Parameters\UserLevel.
 * Migration, once: a valid level in the device key (packages up to e98288c9)
 * with none in the service key is copied there.  Returns 0x100 when no valid
 * level exists (the user never chose one).  PASSIVE_LEVEL.
 */
static ULONG KbdblLoadUserLevel(WDFDEVICE Device)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG service = 0, device;
    int service_present = 0, migrate = 0;
    uint32_t level;

    RtlInitUnicodeString(&name, KbdblLevelValueName);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device),
            KEY_QUERY_VALUE | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        service_present = NT_SUCCESS(WdfRegistryQueryULong(key, &name, &service));
    device = KbdblLoadDeviceValue(Device, KbdblLevelValueName,
                                  KBDBL_LEVEL_MAX + 1u, KBDBL_LEVEL_MAX);
    level = kbdbl_user_level_select(service_present, service,
                                    device <= KBDBL_LEVEL_MAX, device, &migrate);
    if (key) {
        if (migrate)
            (VOID)WdfRegistryAssignULong(key, &name, level);
        WdfRegistryClose(key);
    }
    return level;
}

VOID KbdblKeyboardActivity(PKBDBL_DEVICE_CONTEXT Context)
{
    BOOLEAN was_idle;
    ULONG timeout_s;

    WdfSpinLockAcquire(Context->Lock);
    Context->ActivitySourceSeen = TRUE;
    was_idle = Context->State.keyboard_idle != 0;
    Context->State.keyboard_idle = 0;
    timeout_s = Context->Config.idle_timeout_s;
    KbdblApplyLocked(Context);
    WdfSpinLockRelease(Context->Lock);
    if (timeout_s)
        WdfTimerStart(Context->IdleTimer, WDF_REL_TIMEOUT_IN_SEC(timeout_s));
    if (was_idle)
        KbdblUpdatePowerReference(Context);
}

VOID KbdblEvtIdleTimer(WDFTIMER Timer)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(WdfTimerGetParentObject(Timer));

    WdfSpinLockAcquire(context->Lock);
    if (context->ActivitySourceSeen)
        context->State.keyboard_idle = 1;
    KbdblApplyLocked(context);
    WdfSpinLockRelease(context->Lock);
    KbdblUpdatePowerReference(context);
}

static NTSTATUS KbdblDisplayStateCallback(LPCGUID SettingGuid, PVOID Value,
                                          ULONG ValueLength, PVOID Ctx)
{
    PKBDBL_DEVICE_CONTEXT context = (PKBDBL_DEVICE_CONTEXT)Ctx;
    ULONG state;

    if (!context || !IsEqualGUID(SettingGuid, &GUID_CONSOLE_DISPLAY_STATE) ||
        !Value || ValueLength < sizeof(ULONG))
        return STATUS_SUCCESS;
    state = *(PULONG)Value;
    WdfSpinLockAcquire(context->Lock);
    switch (state) {
    case PowerMonitorOff: context->State.display = KBDBL_DISPLAY_OFF; break;
    case PowerMonitorDim: context->State.display = KBDBL_DISPLAY_DIMMED; break;
    default:              context->State.display = KBDBL_DISPLAY_ON; break;
    }
    KbdblApplyLocked(context);
    WdfSpinLockRelease(context->Lock);
    KbdblUpdatePowerReference(context);
    return STATUS_SUCCESS;
}

NTSTATUS KbdblEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_TIMER_CONFIG timer;
    WDF_WORKITEM_CONFIG work;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS idle;
    PKBDBL_DEVICE_CONTEXT context;
    WDFDEVICE device;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = KbdblEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = KbdblEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = KbdblEvtD0Entry;
    pnp.EvtDeviceD0Exit = KbdblEvtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit = KbdblEvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = KbdblEvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, KBDBL_DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    context = KbdblGetContext(device);
    RtlZeroMemory(context, sizeof(*context));
    context->Device = device;

    /* Machine data (KCFG) is read in PrepareHardware; until then the state
     * machine stays dark. */
    context->State.in_d0 = 0;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfSpinLockCreate(&attributes, &context->Lock);
    if (!NT_SUCCESS(status))
        return status;

    WDF_TIMER_CONFIG_INIT(&timer, KbdblEvtIdleTimer);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfTimerCreate(&timer, &attributes, &context->IdleTimer);
    if (!NT_SUCCESS(status))
        return status;

    WDF_WORKITEM_CONFIG_INIT(&work, KbdblEvtPersistWork);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWorkItemCreate(&work, &attributes, &context->PersistWork);
    if (!NT_SUCCESS(status))
        return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.EvtIoDeviceControl = KbdblEvtIoDeviceControl;
    queue.PowerManaged = WdfFalse;  /* IOCTLs must work while powered down */
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfDeviceCreateDeviceInterface(device,
                                            &GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT, NULL);
    if (!NT_SUCCESS(status))
        return status;

    /* Runtime power: D3 (ACPI _PS3 power-gates FPWM1) whenever no light is
     * wanted; the device never wakes the system. */
    /* Bring-up gate: device key OutputEnable (INF default 0).  Read-only
     * mode keeps the device in D0 for its whole start (one _PS0, no
     * _PS3 cycling) and never writes the PWM block. */
    context->OutputEnable = KbdblLoadDeviceValue(device, KbdblOutputValueName, 0, 1) != 0;
    if (!context->OutputEnable)
        return STATUS_SUCCESS;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idle, IdleCannotWakeFromS0);
    idle.IdleTimeout = 2000;
    idle.UserControlOfIdleSettings = IdleDoNotAllowUserControl;
    idle.Enabled = WdfTrue;
    return WdfDeviceAssignS0IdleSettings(device, &idle);
}

NTSTATUS KbdblEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw,
                                 WDFCMRESLIST Translated)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);
    ULONG count = WdfCmResourceListGetCount(Translated), index, memories = 0;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR descriptor;

    ULONG words[KBDBL_KCFG_WORDS];
    ULONG word_count = 0;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Raw);
    PAGED_CODE();
    /* Per-machine contract from ACPI (generated per machine). */
    status = KbdblEvaluatePackage(Device, "KCFG", words, KBDBL_KCFG_WORDS, &word_count);
    if (!NT_SUCCESS(status))
        return status;
    if (kbdbl_config_from_words((const uint32_t *)words, word_count,
                                &context->Config, &context->Geometry) != KBDBL_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* macOS: "turn keyboard backlight off after inactivity" is a user
     * setting (Never/5 s/10 s/30 s/1 min/5 min).  Windows has no UI for it
     * here, so IdleTimeoutSeconds is a bench/admin override in the device key
     * (0 = never); it moves next to UserLevel once a user-facing control
     * exists. */
    context->Config.idle_timeout_s = KbdblLoadDeviceValue(Device,
        KbdblIdleValueName, context->Config.idle_timeout_s, 3600);
    kbdbl_state_init(&context->State, &context->Config);
    context->HardwareFault = FALSE;     /* a new start may retry once */
    {
        /* 0x100 = absent or invalid: the user never chose a level. */
        ULONG persisted = KbdblLoadUserLevel(Device);
        context->State.user_level_explicit = persisted <= KBDBL_LEVEL_MAX;
        context->State.user_level = context->State.user_level_explicit ?
            persisted : context->Config.default_level;
    }

    ULONG pwm_windows = 0, ps_windows = 0;

    for (index = 0; index < count; index++) {
        descriptor = WdfCmResourceListGetDescriptor(Translated, index);
        if (!descriptor || descriptor->Type != CmResourceTypeMemory)
            continue;
        memories++;
        if (descriptor->u.Memory.Length == context->Config.mmio_size) {
            pwm_windows++;
            context->FpwmPhysical = descriptor->u.Memory.Start;
            context->FpwmLength = descriptor->u.Memory.Length;
        } else if (descriptor->u.Memory.Length == sizeof(ULONG)) {
            ps_windows++;
            context->PsPhysical = descriptor->u.Memory.Start;
        }
    }
    /* ACPI-owned power: exactly the PWM window.  Driver-owned power: the PWM
     * window plus the 4-byte PMGR PS word.  Addresses are the machine's
     * business (ACPI _CRS); the shape must match KCFG. */
    if (pwm_windows != 1 ||
        (context->Config.power_owner == KBDBL_POWER_OWNER_ACPI &&
         (memories != 1 || ps_windows != 0)) ||
        (context->Config.power_owner == KBDBL_POWER_OWNER_DRIVER &&
         (memories != 2 || ps_windows != 1)))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    context->Fpwm = (volatile ULONG *)MmMapIoSpaceEx(context->FpwmPhysical,
        context->FpwmLength, PAGE_READWRITE | PAGE_NOCACHE);
    if (!context->Fpwm)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (ps_windows) {
        context->PsReg = (volatile ULONG *)MmMapIoSpaceEx(context->PsPhysical,
            sizeof(ULONG), PAGE_READWRITE | PAGE_NOCACHE);
        if (!context->PsReg)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

NTSTATUS KbdblEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);

    UNREFERENCED_PARAMETER(Translated);
    PAGED_CODE();
    if (context->Fpwm) {
        MmUnmapIoSpace((PVOID)context->Fpwm, context->FpwmLength);
        context->Fpwm = NULL;
    }
    if (context->PsReg) {
        MmUnmapIoSpace((PVOID)context->PsReg, sizeof(ULONG));
        context->PsReg = NULL;
    }
    return STATUS_SUCCESS;
}

/*
 * Driver-owned power (KCFG power_owner = driver): set TARGET[3:0] of the
 * PMGR PS word, merged into a trusted read, and poll ACTUAL.  Writes nothing
 * if the read is untrusted (all-ones, undocumented bits, RESET/DEV_DISABLE).
 * PASSIVE_LEVEL, no lock held.  Returns TRUE when ACTUAL == Target.
 */
static BOOLEAN KbdblDriverPowerSet(PKBDBL_DEVICE_CONTEXT Context, ULONG Target,
                                   PULONG Before, PULONG After)
{
    LARGE_INTEGER delay;
    uint32_t value = 0;
    ULONG raw, i;

    raw = READ_REGISTER_ULONG(Context->PsReg);
    *Before = raw;
    *After = raw;
    if (kbdbl_pmgr_ps_target_write(raw, Target, &value) != KBDBL_OK)
        return FALSE;
    WRITE_REGISTER_ULONG(Context->PsReg, value);
    delay.QuadPart = -10000;            /* 1 ms */
    for (i = 0; i <= Context->Config.ps_poll_ms; i++) {
        raw = READ_REGISTER_ULONG(Context->PsReg);
        *After = raw;
        if (!kbdbl_pmgr_ps_raw_valid(raw))
            return FALSE;
        if (kbdbl_pmgr_ps_actual(raw) == Target)
            return TRUE;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return FALSE;
}

NTSTATUS KbdblEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);
    ULONG psta = 0;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);
    /* Non-paged: takes the spin lock. */
    /* _PS0 already ran.  Confirm PMGR ACTUAL == active before any MMIO. */
    ULONG receipt[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0xFFFFFFFFu };
    ULONG receipt_count = 0;

    if (context->Config.power_owner == KBDBL_POWER_OWNER_DRIVER) {
        /* The driver powers its own leaf domain; never retry after a fault. */
        status = STATUS_SUCCESS;
        psta = KBDBL_PS_INVALID;
        if (!context->HardwareFault && context->PsReg) {
            (VOID)KbdblDriverPowerSet(context, KBDBL_PMGR_PS_ACTIVE,
                                      &receipt[0], &receipt[1]);
            receipt[2] = ++context->DriverPs0Count;
            receipt[3] = receipt[1];
            receipt_count = 4;
            if (kbdbl_pmgr_ps_raw_valid(receipt[1]))
                psta = kbdbl_pmgr_ps_actual(receipt[1]);
        }
    } else {
        status = KbdblEvaluatePsta(Device, &psta);
        /* Power-up receipt recorded by _PS0 itself (raw PS before/after). */
        if (!NT_SUCCESS(KbdblEvaluatePackage(Device, "PSTH", receipt, 4, &receipt_count)) ||
            receipt_count != 4)
            receipt[0] = receipt[1] = receipt[3] = 0xFFFFFFFFu;
    }
    WdfSpinLockAcquire(context->Lock);
    context->PowerState = psta;
    context->PsBeforePs0 = receipt[0];
    context->PsAfterPs0 = receipt[1];
    context->Ps0Count = receipt[2];
    context->PsRawAtStart = receipt[3];
    /* Sticky: once the block failed to power up, or its PS register could
     * not be read trustworthily (EXP2429: all-ones), this start stays inert
     * (no MMIO) even if a later D0 entry reports active. */
    if (!NT_SUCCESS(status) ||
        !kbdbl_power_ok(psta, receipt_count == 4, receipt[3]))
        context->HardwareFault = TRUE;
    context->State.in_d0 = 1;
    /* FPWM state after _PS0 is not assumed: force a full reprogram. */
    context->ProgrammedLevel = 0;
    context->ObservedValid = FALSE;
    if (!context->HardwareFault) {
        const struct kbdbl_pwm_ip *ip = kbdbl_pwm_ip_find(context->Config.pwm_ip);
        if (ip) {
            context->ObservedControl = KbdblRead32(context, ip->reg_control);
            context->ObservedOff = KbdblRead32(context, ip->reg_off_cycles);
            context->ObservedOn = KbdblRead32(context, ip->reg_on_cycles);
            context->ObservedValid = TRUE;
        }
        KbdblStopLocked(context);       /* no-op when OutputEnable = 0 */
    }
    KbdblApplyLocked(context);
    WdfSpinLockRelease(context->Lock);
    /* A power fault is reported, not fatal: the keyboard keeps working. */
    return STATUS_SUCCESS;
}

/*
 * Final-exit receipt.  Written for D3Final (removal, restart-device, disable,
 * rebalance; WDF_POWER_DEVICE_STATE) and for any exit whose system power
 * action is shutdown/restart/off (WdfDeviceGetSystemPowerAction), because a
 * system shutdown may reach D0Exit as plain D3.  S0-idle exits (action None,
 * D3) never touch the registry.  Stored in the driver's service key
 * (Services\AppleKbdBacklight\Parameters): a devnode removal deletes the
 * device key together with anything written there (EXP2491 L3).  PASSIVE.
 *   FinalExitReceipt = kbdbl_exit_receipt bits | POWER_ACTION << 8 |
 *                      WDF_POWER_DEVICE_STATE << 16
 */
static BOOLEAN KbdblIsFinalExit(WDF_POWER_DEVICE_STATE TargetState, POWER_ACTION Action)
{
    return TargetState == WdfPowerDeviceD3Final || Action == PowerActionShutdown ||
           Action == PowerActionShutdownReset || Action == PowerActionShutdownOff;
}

static VOID KbdblRecordFinalExit(PKBDBL_DEVICE_CONTEXT Context, ULONG Receipt,
                                 ULONG PsAfter)
{
    static const WCHAR receiptName[] = L"FinalExitReceipt";
    static const WCHAR psName[] = L"FinalExitPs";
    static const WCHAR countName[] = L"FinalExitCount";
    WDFKEY key;
    UNICODE_STRING name;
    ULONG count = 0;

    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Context->Device),
            KEY_QUERY_VALUE | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, countName);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &count)))
        count = 0;
    (VOID)WdfRegistryAssignULong(key, &name, count + 1);
    RtlInitUnicodeString(&name, receiptName);
    (VOID)WdfRegistryAssignULong(key, &name, Receipt);
    RtlInitUnicodeString(&name, psName);
    (VOID)WdfRegistryAssignULong(key, &name, PsAfter);
    /* At shutdown the lazy flush may never come; a failure here (hive
     * already closed) only loses the receipt. */
    (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
}

NTSTATUS KbdblEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);
    BOOLEAN wasLit, stopWritten = FALSE, fault, gated = FALSE;
    BOOLEAN driverPower;
    ULONG before = KBDBL_PS_INVALID, after = 0xFFFFFFFFu;
    POWER_ACTION action = WdfDeviceGetSystemPowerAction(Device);

    /* PASSIVE_LEVEL (EVT_WDF_DEVICE_D0_EXIT); non-paged: takes the spin lock. */
    /* Stop the PWM while the block is still powered; the gate follows.  Same
     * path for every exit: S0 idle (D3), sleep, shutdown and D3Final. */
    WdfSpinLockAcquire(context->Lock);
    fault = context->HardwareFault;
    wasLit = context->ProgrammedLevel != 0;
    if (context->Fpwm && !fault && wasLit && context->OutputEnable) {
        KbdblStopLocked(context);
        stopWritten = TRUE;
    }
    context->ProgrammedLevel = 0;
    context->State.in_d0 = 0;
    WdfSpinLockRelease(context->Lock);
    /* Driver-owned power: gate the leaf domain after the PWM stopped. */
    driverPower = context->Config.power_owner == KBDBL_POWER_OWNER_DRIVER;
    if (driverPower && context->PsReg && !fault)
        gated = KbdblDriverPowerSet(context, KBDBL_PMGR_PS_PWRGATE, &before, &after);
    if (KbdblIsFinalExit(TargetState, action))
        KbdblRecordFinalExit(context,
                             kbdbl_exit_receipt(wasLit, stopWritten, driverPower, gated,
                                                fault, !context->OutputEnable) |
                                 (((ULONG)action & 0xFFu) << 8) |
                                 (((ULONG)TargetState & 0xFFu) << 16),
                             after);
    return STATUS_SUCCESS;
}

NTSTATUS KbdblEvtSelfManagedIoInit(WDFDEVICE Device)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);
    NTSTATUS status;

    /* Non-paged: takes the spin lock. */
    status = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
        &GUID_CONSOLE_DISPLAY_STATE, KbdblDisplayStateCallback, context,
        &context->DisplayCallback);
    if (!NT_SUCCESS(status))
        context->DisplayCallback = NULL;  /* policy degrades to always-on */
    (VOID)KbdblLampArrayStart(context);   /* Dynamic Lighting is optional */
    KbdblUpdatePowerReference(context);
    return STATUS_SUCCESS;
}

VOID KbdblEvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(Device);
    BOOLEAN release;

    /* Non-paged: takes the spin lock. */
    WdfTimerStop(context->IdleTimer, TRUE);
    if (context->DisplayCallback) {
        PoUnregisterPowerSettingCallback(context->DisplayCallback);
        context->DisplayCallback = NULL;
    }
    KbdblLampArrayStop(context);
    /* Timer, display callback and VHF are stopped; the queue is purged at
     * removal.  Release a held reference through the same decision. */
    WdfSpinLockAcquire(context->Lock);
    /* An IOCTL may still be inside StopIdle (the queue is not power-managed):
     * from now on no light is wanted, so that acquirer releases on its
     * re-decide. */
    context->Removing = TRUE;
    release = kbdbl_power_ref_decide(&context->PowerRef, 0, 0) == KBDBL_PREF_RELEASE;
    WdfSpinLockRelease(context->Lock);
    if (release)
        WdfDeviceResumeIdle(Device);
}

VOID KbdblEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                             size_t OutputBufferLength, size_t InputBufferLength,
                             ULONG IoControlCode)
{
    PKBDBL_DEVICE_CONTEXT context = KbdblGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR information = 0;
    PVOID buffer = NULL;
    BOOLEAN persist = FALSE, power = FALSE;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);
    switch (IoControlCode) {
    case IOCTL_KBDBL_GET_STATUS: {
        PKBDBL_STATUS out;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), &buffer, NULL);
        if (!NT_SUCCESS(status))
            break;
        out = (PKBDBL_STATUS)buffer;
        RtlZeroMemory(out, sizeof(*out));
        WdfSpinLockAcquire(context->Lock);
        out->Version = 5;
        out->UserLevel = context->State.user_level;
        out->HostLevel = context->State.host_level;
        out->HostControlled = (ULONG)context->State.host_controlled;
        out->EffectiveLevel = context->ProgrammedLevel;
        out->DisplayState = (ULONG)context->State.display;
        out->KeyboardIdle = (ULONG)context->State.keyboard_idle;
        out->PowerState = context->PowerState;
        out->OnCycles = context->Programmed.on;
        out->OffCycles = context->Programmed.off;
        out->Control = context->ProgrammedControl;
        out->HardwareFault = context->HardwareFault;
        out->OutputEnable = context->OutputEnable;
        out->ObservedValid = context->ObservedValid;
        out->ObservedControl = context->ObservedControl;
        out->ObservedOffCycles = context->ObservedOff;
        out->ObservedOnCycles = context->ObservedOn;
        out->ConfigClockHz = context->Config.clock_hz;
        out->ConfigPwmHz = context->Config.pwm_hz;
        out->ConfigMaxDutyPermille = context->Config.max_duty_permille;
        out->PsBeforePs0 = context->PsBeforePs0;
        out->PsAfterPs0 = context->PsAfterPs0;
        out->Ps0Count = context->Ps0Count;
        out->PsRawAtD0Entry = context->PsRawAtStart;
        out->LastReportId = context->State.last_report_id;
        out->LastRed = context->State.last_rgbi[0];
        out->LastGreen = context->State.last_rgbi[1];
        out->LastBlue = context->State.last_rgbi[2];
        out->LastIntensity = context->State.last_rgbi[3];
        out->ReportCount = context->State.report_count;
        /* Live read-back of the PWM block, only while it is powered. */
        if (context->Fpwm && context->State.in_d0 && !context->HardwareFault) {
            const struct kbdbl_pwm_ip *ip = kbdbl_pwm_ip_find(context->Config.pwm_ip);
            if (ip) {
                out->LiveControl = KbdblRead32(context, ip->reg_control);
                out->LiveOffCycles = KbdblRead32(context, ip->reg_off_cycles);
                out->LiveOnCycles = KbdblRead32(context, ip->reg_on_cycles);
                out->LiveValid = 1;
            }
        }
        WdfSpinLockRelease(context->Lock);
        information = sizeof(*out);
        break;
    }
    case IOCTL_KBDBL_SET_LEVEL:
    case IOCTL_KBDBL_STEP_LEVEL: {
        LONG value;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(LONG), &buffer, NULL);
        if (!NT_SUCCESS(status))
            break;
        value = *(PLONG)buffer;
        if (IoControlCode == IOCTL_KBDBL_SET_LEVEL &&
            (value < 0 || (ULONG)value > KBDBL_LEVEL_MAX)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        WdfSpinLockAcquire(context->Lock);
        /* A step from the Windows-owned full range starts from what is lit. */
        if (!context->State.user_level_explicit && context->State.host_controlled)
            context->State.user_level = KBDBL_LEVEL_MAX;
        context->State.user_level = IoControlCode == IOCTL_KBDBL_SET_LEVEL ?
            (ULONG)value : kbdbl_step_level(context->State.user_level, value);
        context->State.user_level_explicit = 1;
        context->State.keyboard_idle = 0;
        KbdblApplyLocked(context);
        WdfSpinLockRelease(context->Lock);
        persist = power = TRUE;
        break;
    }
    case IOCTL_KBDBL_KEYBOARD_ACTIVITY:
        KbdblKeyboardActivity(context);
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    if (persist)
        KbdblSchedulePersist(context);
    if (power)
        KbdblUpdatePowerReference(context);
    WdfRequestCompleteWithInformation(Request, status, information);
}
