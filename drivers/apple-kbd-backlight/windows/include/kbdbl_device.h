#ifndef KBDBL_DEVICE_H
#define KBDBL_DEVICE_H

#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>
#include <vhf.h>

#include "kbdbl_core.h"
#include "kbdbl_ioctl.h"

#define KBDBL_POOL_TAG 'lBbK'

typedef struct _KBDBL_DEVICE_CONTEXT {
    WDFDEVICE Device;
    WDFSPINLOCK Lock;               /* state + MMIO; VHF calls at <= DISPATCH */
    WDFTIMER IdleTimer;
    WDFWORKITEM PersistWork;

    volatile ULONG *Fpwm;           /* FPWM1 MMIO, mapped in PrepareHardware */
    PHYSICAL_ADDRESS FpwmPhysical;
    SIZE_T FpwmLength;
    volatile ULONG *PsReg;          /* PMGR PS word, driver-owned power only */
    PHYSICAL_ADDRESS PsPhysical;
    ULONG DriverPs0Count;

    struct kbdbl_config Config;
    struct kbdbl_geometry Geometry;
    struct kbdbl_state State;
    struct kbdbl_cycles Programmed;
    ULONG ProgrammedLevel;          /* level on the wire, 0 = stopped */
    ULONG ProgrammedControl;
    ULONG PowerState;               /* last PSTA */
    BOOLEAN HardwareFault;          /* sticky until restart: never touch MMIO */
    ULONG PsBeforePs0, PsAfterPs0, Ps0Count, PsRawAtStart; /* ACPI PSTH receipt */
    BOOLEAN OutputEnable;           /* 0 = read-only bring-up: no PWM writes */
    BOOLEAN ObservedValid;          /* registers read at the last D0 entry */
    ULONG ObservedControl, ObservedOff, ObservedOn;
    struct kbdbl_power_ref PowerRef;  /* WdfDeviceStopIdle outstanding (core) */
    BOOLEAN Removing;               /* set in SelfManagedIoCleanup: no light wanted */
    BOOLEAN ActivitySourceSeen;     /* idle policy armed */
    BOOLEAN PersistPending;

    VHFHANDLE Vhf;
    USHORT RequestedLampId;
    PVOID DisplayCallback;          /* PoRegisterPowerSettingCallback handle */
} KBDBL_DEVICE_CONTEXT, *PKBDBL_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(KBDBL_DEVICE_CONTEXT, KbdblGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD KbdblEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE KbdblEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE KbdblEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY KbdblEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT KbdblEvtD0Exit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT KbdblEvtSelfManagedIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP KbdblEvtSelfManagedIoCleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL KbdblEvtIoDeviceControl;
EVT_WDF_TIMER KbdblEvtIdleTimer;
EVT_WDF_WORKITEM KbdblEvtPersistWork;

/* device.c */
VOID KbdblApplyLocked(PKBDBL_DEVICE_CONTEXT Context);
VOID KbdblUpdatePowerReference(PKBDBL_DEVICE_CONTEXT Context);
VOID KbdblSchedulePersist(PKBDBL_DEVICE_CONTEXT Context);
VOID KbdblKeyboardActivity(PKBDBL_DEVICE_CONTEXT Context);

/* acpi.c */
NTSTATUS KbdblEvaluatePsta(WDFDEVICE Device, PULONG Value);
NTSTATUS KbdblEvaluatePackage(WDFDEVICE Device, const CHAR Method[4],
                              PULONG Words, ULONG Capacity, PULONG Count);

/* vhf_lamparray.c */
NTSTATUS KbdblLampArrayStart(PKBDBL_DEVICE_CONTEXT Context);
VOID KbdblLampArrayStop(PKBDBL_DEVICE_CONTEXT Context);

#endif
