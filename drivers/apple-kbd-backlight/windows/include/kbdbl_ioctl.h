/*
 * AppleKbdBacklight private control interface (user mode and the AppleInput
 * hotkey path).  Windows Dynamic Lighting talks to the driver through the
 * HID LampArray collection instead; this interface carries the user level,
 * hotkey steps and keyboard activity for the idle policy.
 */
#ifndef KBDBL_IOCTL_H
#define KBDBL_IOCTL_H

/* {42D97006-2386-42C6-B76B-643F9DEF874F} */
DEFINE_GUID(GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT,
    0x42d97006, 0x2386, 0x42c6, 0xb7, 0x6b, 0x64, 0x3f, 0x9d, 0xef, 0x87, 0x4f);

#define KBDBL_IOCTL_TYPE 0x8B1Cu

/* in: none; out: KBDBL_STATUS */
#define IOCTL_KBDBL_GET_STATUS \
    CTL_CODE(KBDBL_IOCTL_TYPE, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)
/* in: ULONG level 0..255 (persisted) */
#define IOCTL_KBDBL_SET_LEVEL \
    CTL_CODE(KBDBL_IOCTL_TYPE, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
/* in: LONG direction (+1 brighter, -1 dimmer) */
#define IOCTL_KBDBL_STEP_LEVEL \
    CTL_CODE(KBDBL_IOCTL_TYPE, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)
/* in: none.  Any keyboard event: restarts the idle timer. */
#define IOCTL_KBDBL_KEYBOARD_ACTIVITY \
    CTL_CODE(KBDBL_IOCTL_TYPE, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct _KBDBL_STATUS {
    ULONG Version;            /* 5 */
    ULONG UserLevel;
    ULONG HostLevel;
    ULONG HostControlled;
    ULONG EffectiveLevel;     /* level currently programmed */
    ULONG DisplayState;       /* MONITOR_DISPLAY_STATE */
    ULONG KeyboardIdle;
    ULONG PowerState;         /* last PSTA value, 0xF = active */
    ULONG OnCycles;
    ULONG OffCycles;
    ULONG Control;
    ULONG HardwareFault;      /* non-zero: MMIO disabled, see DESIGN */
    ULONG OutputEnable;       /* 0 = read-only bring-up */
    ULONG ObservedValid;      /* registers below read at the last D0 entry */
    ULONG ObservedControl;
    ULONG ObservedOffCycles;
    ULONG ObservedOnCycles;
    ULONG ConfigClockHz;      /* KCFG as read from ACPI */
    ULONG ConfigPwmHz;
    ULONG ConfigMaxDutyPermille;
    ULONG PsBeforePs0;        /* raw PMGR PS register before the last _PS0 */
    ULONG PsAfterPs0;         /* ... and after it (ACTUAL in bits 7:4) */
    ULONG Ps0Count;           /* _PS0 calls since boot */
    ULONG PsRawAtD0Entry;     /* raw register when the driver checked it */
    ULONG LiveValid;          /* registers below read now (D0, no fault) */
    ULONG LiveControl;
    ULONG LiveOffCycles;
    ULONG LiveOnCycles;
    ULONG LastReportId;       /* last LampMulti(4)/LampRange(5)Update seen */
    ULONG LastRed, LastGreen, LastBlue, LastIntensity;  /* raw channels */
    ULONG ReportCount;
} KBDBL_STATUS, *PKBDBL_STATUS;

#endif
