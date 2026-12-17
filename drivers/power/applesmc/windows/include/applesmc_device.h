/* SPDX-License-Identifier: MIT */
#ifndef APPLESMC_DEVICE_H
#define APPLESMC_DEVICE_H
/*
 * AppleSmc v1 (PWR1_DESIGN.md section 3.1): ACPI\APPL0008, polled, read-only.
 * One device = SMC owner + battery class miniport. Resources come only from _CRS:
 * memory 0 = ASC mailbox page, memory 1 = SMC SRAM (shared buffer window).
 */
#include <ntddk.h>
#include <wdf.h>
#include <batclass.h>
#include <wmistr.h>
#include <wmilib.h>
#include "smc_client.h"
#include "smc_ring.h"
#include "smc_buttons.h"
#include "smc_keys.h"
#include "smc_hwid.h"
#include "applesmc_ioctl.h"

#define APPLESMC_POOL_TAG 'cmSA'
#define APPLESMC_START_TIMEOUT_US SMC_WAKE_STAGE_US /* per stage; Asahi rtkit.c 1 s, INITIALIZE 500 ms */
#define APPLESMC_LIVE_TIMEOUT_US 500000u
#define APPLESMC_QUIESCE_ACK_US SMC_QUIESCE_ACK_US /* per ack; Asahi apple_rtkit_quiesce 1 s */
#define APPLESMC_TICK_MS 100   /* mailbox service (syslog/ioreport acks) */
#define APPLESMC_POLL_TICKS 50 /* battery refresh every 5 s */
#define APPLESMC_TELEMETRY_EVERY_POLLS 6u
#define APPLESMC_TELEMETRY_TAG 'mTSA' /* telemetry snapshot buffers (v11: 1.3 KB) */
#define APPLESMC_KEY_HOLDOFF_US 30000000u     /* PWR10 diagnostic path: retry after 30 s (EXP2967) */
#define APPLESMC_THERMAL_HOLDOFF_US 30000000u /* registry snapshot at least every 30 s (EXP2787) */

typedef struct _APPLESMC_DEVICE {
    WDFDEVICE Device;
    PHYSICAL_ADDRESS MboxPhysical;
    SIZE_T MboxLength;
    volatile UCHAR *Mbox;
    PHYSICAL_ADDRESS SramPhysical;
    SIZE_T SramLength;
    volatile UCHAR *Sram;

    WDFWAITLOCK Lock;          /* serializes every SMC transaction */
    struct smc_client Client;
    struct smc_battery_raw Raw;
    struct smc_battery_view View;
    BOOLEAN ViewValid;
    BOOLEAN Probed;
    BOOLEAN InD0;
    BOOLEAN AllowRtkitWake;  /* telemetry: the arm was present at the last PrepareHardware */
    BOOLEAN WakeArmed;       /* one-shot: AllowRtkitWake=1 read, not yet consumed (wake review D5) */
    ULONG StartMode;         /* APPLESMC_MODE_*, read at PrepareHardware (SmcStartMode) */
    BOOLEAN QuiesceOnRelease;/* standing mode: RTKit quiesce at ReleaseHardware only if 1 */
    BOOLEAN WakeFallback;    /* standing mode: W0 wake without a live answer, only if 1 */
    BOOLEAN BringUpTried;    /* standing mode: one bring-up per PrepareHardware, no retry */
    ULONG BringUpPath;       /* enum smc_bringup */
    ULONG StartDurationUs;
    ULONG QuiesceResult;     /* APPLESMC_QUIESCE_* of the last ReleaseHardware */
    ULONG Ticks;
    ULONG BatteryTag;          /* BATTERY_TAG_INVALID (0) while no valid reading */
    ULONG NextTag;
    NTSTATUS LastStartStatus;
    ULONG Polls;
    ULONG TelemetryWrites;
    ULONG BootTimeUnix;      /* EXP2788 receipt identity */
    ULONG StartCount;        /* this start's number (persisted StartCount) */
    ULONG BootId;            /* EXP2794: SharedUserData->BootId (no wall clock) */
    ULONG SinceBootMs;       /* interrupt time at PrepareHardware, ms */
    BOOLEAN ResultPending;   /* PrepareHardware wrote STARTED; D0Entry writes the result */
    ULONG PollsSinceWrite;  /* battery polls since the last registry snapshot */
    BOOLEAN IdFallback;

    WDFWAITLOCK ClassLock;
    PVOID ClassHandle;
    WDFTIMER PollTimer;
    BOOLEAN PollStop;
    BOOLEAN NotifyArmed;
    BATTERY_NOTIFY Notify;
    /* Battery class WMI (MS Learn: miniclass drivers must support WMI through
     * BatteryClassSystemControl; the QueryWmiDataBlock callback must call
     * BatteryClassQueryWmiDataBlock). */
    WMILIB_CONTEXT WmiLib;
    UNICODE_STRING WmiRegPath;
    BOOLEAN WmiRegistered;

    /* PWR-E1 / B3: SMC mailbox recv-not-empty interrupt. Created only when _CRS carries it
     * (Mu J313_SMC_IRQ variant); otherwise the driver polls exactly as 0.1.0.4. */
    WDFINTERRUPT Interrupt;    /* deleted by KMDF after ReleaseHardware (created in Prepare) */
    /* TRUE only between D0EntryPostInterruptsEnabled and D0ExitPreInterruptsDisabled (set
     * under Lock): the only window in which WdfInterruptAcquireLock is allowed. Outside it the
     * line is disabled or not connected, the ISR cannot run, and the receive path drains the
     * FIFO without the interrupt lock. */
    BOOLEAN IrqLocked;
    struct smc_ring Ring;      /* producer: ISR; consumer: client recv; both under the interrupt lock */
    ULONG IsrCalls, IsrMessages, IsrSpurious;
    WDFWORKITEM EventWork;
    ULONG EventsSeen, EventsUnknown;

    /* Lid / power key (B1 poll of MSLD/bHLD, read-only). Device key ButtonsEnabled=1,
     * read at AddDevice; default 0 = no interface, no extra SMC message. */
    BOOLEAN ButtonsEnabled;
    BOOLEAN ButtonsProbed;
    struct smc_buttons Buttons; /* guarded by Lock */
    ULONG ButtonReadErrors;
    ULONG LidReported, PwrReported;
    WDFQUEUE LidWaitQueue, PwrWaitQueue;

    /* PWR10: read-only key path for the sensor tool (IOCTL_APPLESMC_KEY). Guarded by Lock;
     * re-initialised at every PrepareHardware. A timeout holds it off for
     * APPLESMC_KEY_HOLDOFF_US, then it retries (EXP2967; before: disabled for the start). */
    struct smc_keypath KeyPath;
    ULONG KeyAccess;           /* SmcKeyAccess as read at the last key request */
    /* PWR11: the thermal sensors' own read-only key path (guarded by Lock). A timeout holds it
     * off for APPLESMC_THERMAL_HOLDOFF_US, then it retries: a sensor's fail-safe never latches. */
    struct smc_keypath ThermalPath;
} APPLESMC_DEVICE, *PAPPLESMC_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APPLESMC_DEVICE, AppleSmcGetDevice)

EVT_WDF_DRIVER_DEVICE_ADD AppleSmcEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE AppleSmcEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AppleSmcEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AppleSmcEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AppleSmcEvtD0Exit;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED AppleSmcEvtD0EntryPostInterruptsEnabled;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED AppleSmcEvtD0ExitPreInterruptsDisabled;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT AppleSmcEvtSelfManagedIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP AppleSmcEvtSelfManagedIoCleanup;
EVT_WDF_DEVICE_SELF_MANAGED_IO_SUSPEND AppleSmcEvtSelfManagedIoSuspend;
EVT_WDF_DEVICE_SELF_MANAGED_IO_RESTART AppleSmcEvtSelfManagedIoRestart;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL AppleSmcEvtIoDeviceControl;
EVT_WDF_TIMER AppleSmcEvtPollTimer;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS AppleSmcWdmDeviceControl;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS AppleSmcWdmSystemControl;
EVT_WDF_INTERRUPT_ISR AppleSmcEvtInterruptIsr;
EVT_WDF_INTERRUPT_DPC AppleSmcEvtInterruptDpc;
EVT_WDF_WORKITEM AppleSmcEvtEventWork;

/* events.c */
_IRQL_requires_(PASSIVE_LEVEL) BOOLEAN AppleSmcDrainEventsLocked(_Inout_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcButtonsProbeLocked(_Inout_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcButtonsPollLocked(_Inout_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcCompleteButtonWaits(_Inout_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcButtonIoctl(_Inout_ PAPPLESMC_DEVICE Ctx, _In_ WDFREQUEST Request,
                                                       _In_ ULONG IoControlCode);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS AppleSmcButtonsCreate(_Inout_ PWDFDEVICE_INIT DeviceInit,
                                                              _Out_ PBOOLEAN Enabled);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS AppleSmcButtonsCreateObjects(_Inout_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcButtonsSetInterfaces(_Inout_ PAPPLESMC_DEVICE Ctx);

/* keys.c (PWR10) */
/* Caller context (WDM preprocess): elevated administrator and SmcKeyAccess=1, else an error. */
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS AppleSmcKeyPreprocess(_Inout_ PAPPLESMC_DEVICE Ctx, _In_ PIRP Irp);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcKeyIoctl(_Inout_ PAPPLESMC_DEVICE Ctx, _In_ WDFREQUEST Request);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcKeyPathReset(_Inout_ PAPPLESMC_DEVICE Ctx);

/* keys.c (PWR11): one read of a sensor key for a thermal sensor. Returns TRUE and the decoded
 * value when the read and its decode succeeded; *Refusal gets enum smc_krefusal otherwise
 * (SMC_KR_NOT_READY when the device is not in D0). Takes Ctx->Lock. */
_IRQL_requires_(PASSIVE_LEVEL) BOOLEAN AppleSmcThermalRead(_Inout_ PAPPLESMC_DEVICE Ctx, _In_ smc_key Key,
                                                           _In_ ULONG Size, _In_ ULONG Type,
                                                           _Out_ LONGLONG *Milli, _Out_ PULONG Refusal);

/* sensor.c (PWR11): thermal-zone sensor role (ACPI\APPL0009) and the in-driver SMC registry. */
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS AppleSmcSensorDriverInit(_In_ WDFDRIVER Driver);
/* enum smc_role (common/smc_hwid.h) from every hardware ID, then the compatible IDs; also written
 * to the device key as AppleSmcRole. SMC_ROLE_NONE: the caller fails AddDevice (fail closed). */
_IRQL_requires_(PASSIVE_LEVEL) ULONG AppleSmcSelectRole(_In_ PWDFDEVICE_INIT DeviceInit);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS AppleSmcSensorDeviceAdd(_Inout_ PWDFDEVICE_INIT DeviceInit);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcRegisterSmc(_In_ PAPPLESMC_DEVICE Ctx);
_IRQL_requires_(PASSIVE_LEVEL) void AppleSmcUnregisterSmc(_In_ PAPPLESMC_DEVICE Ctx);

/* platform.c */
void AppleSmcPlatformInit(_In_ PAPPLESMC_DEVICE Ctx, _Out_ struct smc_platform *Platform);
void AppleSmcPlatformSetRecv(_In_ PAPPLESMC_DEVICE Ctx, _Inout_ struct smc_platform *Platform);
/* battery.c */
NTSTATUS AppleSmcBatteryRegister(_In_ PAPPLESMC_DEVICE Ctx);
void AppleSmcBatteryUnregister(_In_ PAPPLESMC_DEVICE Ctx);
/* Caller holds Ctx->Lock. Re-reads the battery; returns TRUE when Windows must be notified. */
BOOLEAN AppleSmcBatteryRefreshLocked(_In_ PAPPLESMC_DEVICE Ctx);
void AppleSmcFillTelemetry(_In_ PAPPLESMC_DEVICE Ctx, _Out_ APPLESMC_TELEMETRY *T);
void AppleSmcWriteTelemetry(_In_ PAPPLESMC_DEVICE Ctx);

#endif
