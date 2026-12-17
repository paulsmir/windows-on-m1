/*
 * kbdblctl: user-mode control and receipt tool for AppleKbdBacklight.
 *
 *   kbdblctl status            print KBDBL_STATUS as key=value lines
 *   kbdblctl set <0..255>      set and persist the user level
 *   kbdblctl step <+1|-1>      one hotkey step
 *   kbdblctl activity          report keyboard activity (idle timer)
 *
 * Exit code 0 on success, 2 when the device interface is absent, 1 on any
 * other error.  Opens the first GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT.
 */
#include <windows.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kbdbl_ioctl.h"

#define KBDBL_CTRL_UPDATE 0x20u   /* self-clearing strobe (kbdbl_core.h) */

static HANDLE open_device(void)
{
    WCHAR list[1024];
    CONFIGRET cr;

    list[0] = 0;
    cr = CM_Get_Device_Interface_ListW((LPGUID)&GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT,
                                       NULL, list, (ULONG)(sizeof(list) / sizeof(list[0])),
                                       CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS || list[0] == 0)
        return INVALID_HANDLE_VALUE;
    return CreateFileW(list, GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

static int ioctl_in(HANDLE h, DWORD code, LONG value)
{
    DWORD returned = 0;

    if (!DeviceIoControl(h, code, &value, sizeof(value), NULL, 0, &returned, NULL)) {
        fprintf(stderr, "DeviceIoControl 0x%08lx failed: %lu\n", code, GetLastError());
        return 1;
    }
    return 0;
}

static int print_status(HANDLE h)
{
    KBDBL_STATUS s;
    DWORD returned = 0;

    memset(&s, 0, sizeof(s));
    if (!DeviceIoControl(h, IOCTL_KBDBL_GET_STATUS, NULL, 0, &s, sizeof(s), &returned, NULL) ||
        returned < sizeof(s)) {
        fprintf(stderr, "GET_STATUS failed: %lu (returned %lu)\n", GetLastError(), returned);
        return 1;
    }
    printf("version=%lu\nhardware_fault=%lu\npower_state=0x%lx\noutput_enable=%lu\n"
           "observed_valid=%lu\nobserved_control=0x%08lx\nobserved_off_cycles=%lu\n"
           "observed_on_cycles=%lu\nuser_level=%lu\nhost_level=%lu\nhost_controlled=%lu\n"
           "effective_level=%lu\non_cycles=%lu\noff_cycles=%lu\ncontrol=0x%08lx\n"
           "display_state=%lu\nkeyboard_idle=%lu\nclock_hz=%lu\npwm_hz=%lu\n"
           "max_duty_permille=%lu\nps_before_ps0=0x%08lx\nps_after_ps0=0x%08lx\n"
           "ps0_count=%lu\nps_raw_at_d0_entry=0x%08lx\nlive_valid=%lu\n"
           "live_control=0x%08lx\nlive_off_cycles=%lu\nlive_on_cycles=%lu\n",
           s.Version, s.HardwareFault, s.PowerState, s.OutputEnable, s.ObservedValid,
           s.ObservedControl, s.ObservedOffCycles, s.ObservedOnCycles, s.UserLevel,
           s.HostLevel, s.HostControlled, s.EffectiveLevel, s.OnCycles, s.OffCycles,
           s.Control, s.DisplayState, s.KeyboardIdle, s.ConfigClockHz, s.ConfigPwmHz,
           s.ConfigMaxDutyPermille, s.PsBeforePs0, s.PsAfterPs0, s.Ps0Count,
           s.PsRawAtD0Entry, s.LiveValid, s.LiveControl, s.LiveOffCycles,
           s.LiveOnCycles);
    printf("last_report_id=%lu\nlast_rgbi=%lu,%lu,%lu,%lu\nreport_count=%lu\n",
           s.LastReportId, s.LastRed, s.LastGreen, s.LastBlue, s.LastIntensity,
           s.ReportCount);
    /* 0x4021 written reads back 0x4001: UPDATE is a latch strobe. */
    if (s.LiveValid)
        printf("live_consistent=%u\n",
               (s.LiveControl == (s.Control & ~KBDBL_CTRL_UPDATE) &&
                s.LiveOnCycles == s.OnCycles && s.LiveOffCycles == s.OffCycles) ? 1u : 0u);
    return 0;
}

int main(int argc, char **argv)
{
    HANDLE h;
    int rc = 1;
    long value;
    char *end = NULL;

    if (argc < 2) {
        fprintf(stderr, "usage: kbdblctl status | set <0..255> | step <+1|-1> | activity\n");
        return 1;
    }
    h = open_device();
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "AppleKbdBacklight device interface not present\n");
        return 2;
    }
    if (strcmp(argv[1], "status") == 0) {
        rc = print_status(h);
    } else if ((strcmp(argv[1], "set") == 0 || strcmp(argv[1], "step") == 0) && argc == 3) {
        value = strtol(argv[2], &end, 10);
        if (!end || *end)
            fprintf(stderr, "bad number: %s\n", argv[2]);
        else if (strcmp(argv[1], "set") == 0)
            rc = (value < 0 || value > 255) ? 1 : ioctl_in(h, IOCTL_KBDBL_SET_LEVEL, value);
        else
            rc = (value != 1 && value != -1) ? 1 : ioctl_in(h, IOCTL_KBDBL_STEP_LEVEL, value);
        if (rc == 0)
            rc = print_status(h);       /* show the resulting levels */
        else
            fprintf(stderr, "%s %s failed\n", argv[1], argv[2]);
    } else if (strcmp(argv[1], "activity") == 0) {
        rc = ioctl_in(h, IOCTL_KBDBL_KEYBOARD_ACTIVITY, 0);
    } else {
        fprintf(stderr, "unknown command: %s\n", argv[1]);
    }
    CloseHandle(h);
    return rc;
}
