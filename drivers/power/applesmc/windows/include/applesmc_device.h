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
#include "applesmc_ioctl.h"

#define APPLESMC_POOL_TAG 'cmSA'
#define APPLESMC_START_TIMEOUT_US 1000000u
#define APPLESMC_LIVE_TIMEOUT_US 500000u
#define APPLESMC_QUIESCE_TIMEOUT_US 200000u
#define APPLESMC_TICK_MS 100   /* mailbox service (syslog/ioreport acks) */
#define APPLESMC_POLL_TICKS 50 /* battery refresh every 5 s */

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
    BOOLEAN AllowRtkitWake;  /* device key AllowRtkitWake=1; default FALSE */
    ULONG Ticks;
    ULONG BatteryTag;          /* BATTERY_TAG_INVALID (0) while no valid reading */
    ULONG NextTag;
    NTSTATUS LastStartStatus;
    ULONG Polls;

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
} APPLESMC_DEVICE, *PAPPLESMC_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APPLESMC_DEVICE, AppleSmcGetDevice)

EVT_WDF_DRIVER_DEVICE_ADD AppleSmcEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE AppleSmcEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AppleSmcEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AppleSmcEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AppleSmcEvtD0Exit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT AppleSmcEvtSelfManagedIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP AppleSmcEvtSelfManagedIoCleanup;
EVT_WDF_DEVICE_SELF_MANAGED_IO_SUSPEND AppleSmcEvtSelfManagedIoSuspend;
EVT_WDF_DEVICE_SELF_MANAGED_IO_RESTART AppleSmcEvtSelfManagedIoRestart;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL AppleSmcEvtIoDeviceControl;
EVT_WDF_TIMER AppleSmcEvtPollTimer;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS AppleSmcWdmDeviceControl;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS AppleSmcWdmSystemControl;

/* platform.c */
void AppleSmcPlatformInit(_In_ PAPPLESMC_DEVICE Ctx, _Out_ struct smc_platform *Platform);
/* battery.c */
NTSTATUS AppleSmcBatteryRegister(_In_ PAPPLESMC_DEVICE Ctx);
void AppleSmcBatteryUnregister(_In_ PAPPLESMC_DEVICE Ctx);
/* Caller holds Ctx->Lock. Re-reads the battery; returns TRUE when Windows must be notified. */
BOOLEAN AppleSmcBatteryRefreshLocked(_In_ PAPPLESMC_DEVICE Ctx);
void AppleSmcFillTelemetry(_In_ PAPPLESMC_DEVICE Ctx, _Out_ APPLESMC_TELEMETRY *T);
void AppleSmcWriteTelemetry(_In_ PAPPLESMC_DEVICE Ctx);

#endif
