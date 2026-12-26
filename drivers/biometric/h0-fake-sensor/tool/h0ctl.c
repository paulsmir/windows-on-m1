/*
 * h0ctl.c - bench tool of the H0 test. Runs elevated, in the test virtual machine only.
 *
 *   h0ctl add <full path of the INF>   create the root device and install the package on it
 *   h0ctl remove                       remove every H0 device
 *   h0ctl units                        list the biometric units Windows accepted
 *   h0ctl touch <finger> [seconds]     touch the fake sensor, after a delay when one is given
 *   h0ctl selftest                     enrol, match, refuse the stranger, delete; without Windows Hello
 *
 * Exit code 0 is success; 1 is a failure; 2 is wrong use or a refused machine.
 */
#include <windows.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <newdev.h>
#include <winbio.h>
#include <winbio_err.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>

#include "h0core.h"
#include "h0names.h"
#include "h0vm.h"

#define SELFTEST_LIMIT_MS 90000u
#define SELFTEST_SUBFACTOR WINBIO_ANSI_381_POS_LH_LITTLE_FINGER

static int fail(const wchar_t *what, unsigned long code)
{
    wprintf(L"FAIL %ls 0x%08lX\n", what, code);
    return 1;
}

static BOOL touch(ULONG finger)
{
    WCHAR name[64];
    HANDLE event;
    BOOL ok;

    (void)StringCchPrintfW(name, ARRAYSIZE(name), H0_TOUCH_EVENT_FORMAT, finger);
    event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    if (event == NULL) {
        return FALSE;
    }
    ok = SetEvent(event);
    CloseHandle(event);
    return ok;
}

static int cmd_touch(int argc, wchar_t **argv)
{
    ULONG finger = wcstoul(argv[2], NULL, 10);
    ULONG delay = argc > 3 ? wcstoul(argv[3], NULL, 10) : 0;

    if (!h0_finger_ok(finger) || delay > 3600) {
        wprintf(L"finger must be 1 to %u, the delay at most 3600 seconds\n", H0_FINGERS);
        return 2;
    }
    Sleep(delay * 1000);
    if (!touch(finger)) {
        return fail(L"touch", GetLastError());
    }
    wprintf(L"touched finger %lu\n", finger);
    return 0;
}

static int cmd_add(const wchar_t *inf)
{
    WCHAR hwid[ARRAYSIZE(H0_HARDWARE_ID) + 1] = H0_HARDWARE_ID; /* double NUL */
    SP_DEVINFO_DATA device = { sizeof(device) };
    HDEVINFO set;
    BOOL reboot = FALSE, registered = FALSE;
    DWORD error = 0;

    set = SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_BIOMETRIC, NULL);
    if (set == INVALID_HANDLE_VALUE) {
        return fail(L"device list", GetLastError());
    }
    if (!SetupDiCreateDeviceInfoW(set, L"H0FakeSensor", &GUID_DEVCLASS_BIOMETRIC, NULL, NULL, DICD_GENERATE_ID,
                                  &device) ||
        !SetupDiSetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, (const BYTE *)hwid, sizeof(hwid)) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &device)) {
        error = GetLastError();
    } else {
        registered = TRUE;
        if (!UpdateDriverForPlugAndPlayDevicesW(NULL, H0_HARDWARE_ID, inf, INSTALLFLAG_FORCE, &reboot)) {
            error = GetLastError();
        }
    }
    if (error != 0 && registered) {
        (void)SetupDiCallClassInstaller(DIF_REMOVE, set, &device); /* leave no half-installed device */
    }
    SetupDiDestroyDeviceInfoList(set);
    if (error != 0) {
        return fail(L"install", error);
    }
    wprintf(L"installed%ls\n", reboot ? L"; a restart is needed" : L"");
    return 0;
}

static int cmd_remove(void)
{
    SP_DEVINFO_DATA device = { sizeof(device) };
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_BIOMETRIC, NULL, NULL, 0);
    WCHAR hwid[256];
    DWORD i, removed = 0;
    BOOL reboot = FALSE, need;

    if (set == INVALID_HANDLE_VALUE) {
        return fail(L"device list", GetLastError());
    }
    for (i = 0; SetupDiEnumDeviceInfo(set, i, &device); i++) {
        ZeroMemory(hwid, sizeof(hwid));
        if (!SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, NULL, (BYTE *)hwid,
                                               sizeof(hwid) - 2 * sizeof(WCHAR), NULL) ||
            _wcsicmp(hwid, H0_HARDWARE_ID) != 0) {
            continue;
        }
        need = FALSE;
        if (!DiUninstallDevice(NULL, set, &device, 0, &need)) {
            DWORD error = GetLastError();
            SetupDiDestroyDeviceInfoList(set);
            return fail(L"remove", error);
        }
        reboot |= need;
        removed++;
    }
    SetupDiDestroyDeviceInfoList(set);
    wprintf(L"removed %lu device(s)%ls\n", removed, reboot ? L"; a restart is needed" : L"");
    return 0;
}

/* Finds the unit of the fake sensor; 0 when Windows did not accept it. */
static WINBIO_UNIT_ID list_units(BOOL print)
{
    WINBIO_UNIT_SCHEMA *units = NULL;
    WINBIO_UNIT_ID mine = 0;
    SIZE_T count = 0, i;
    HRESULT hr = WinBioEnumBiometricUnits(WINBIO_TYPE_FINGERPRINT, &units, &count);

    if (print) {
        wprintf(L"units %Iu hr=0x%08lX\n", count, (unsigned long)hr);
    }
    for (i = 0; SUCCEEDED(hr) && i < count; i++) {
        if (print) {
            wprintf(L"  unit %lu pool=%lu capabilities=0x%lX model=%ls\n", units[i].UnitId, units[i].PoolType,
                    units[i].Capabilities, units[i].Model);
        }
        if (wcsncmp(units[i].Model, L"H0 FAKE sensor", 14) == 0) {
            mine = units[i].UnitId;
        }
    }
    if (units != NULL) {
        WinBioFree(units);
    }
    return mine;
}

typedef struct TOUCHER {
    volatile LONG Finger; /* 0 pauses it */
    HANDLE Stop;
    WINBIO_SESSION_HANDLE Session;
} TOUCHER;

/* Touches once a second, and cancels the session when the self test takes too long. */
static DWORD WINAPI toucher(void *context)
{
    TOUCHER *t = context;
    ULONGLONG start = GetTickCount64();
    BOOL cancelled = FALSE;
    LONG finger;

    while (WaitForSingleObject(t->Stop, 1000) == WAIT_TIMEOUT) {
        finger = InterlockedCompareExchange(&t->Finger, 0, 0);
        if (finger != 0) {
            (void)touch((ULONG)finger);
        }
        if (!cancelled && GetTickCount64() - start > SELFTEST_LIMIT_MS) {
            cancelled = TRUE;
            wprintf(L"time limit reached, cancelling\n");
            (void)WinBioCancel(t->Session);
        }
    }
    return 0;
}

static int cmd_selftest(void)
{
    TOUCHER t = { 0 };
    HANDLE thread = NULL;
    WINBIO_UNIT_ID unit = list_units(TRUE), seen = 0;
    WINBIO_IDENTITY enrolled, who;
    WINBIO_BIOMETRIC_SUBTYPE sub = 0;
    WINBIO_REJECT_DETAIL reject = 0;
    BOOLEAN isNew = FALSE, committed = FALSE;
    HRESULT hr;
    int samples = 0, result = 1;

    if (unit == 0) {
        return fail(L"selftest: Windows did not accept the sensor", 0);
    }
    hr = WinBioOpenSession(WINBIO_TYPE_FINGERPRINT, WINBIO_POOL_SYSTEM, WINBIO_FLAG_DEFAULT, NULL, 0,
                           WINBIO_DB_DEFAULT, &t.Session);
    if (FAILED(hr)) {
        return fail(L"selftest: session", (unsigned long)hr);
    }
    t.Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    thread = t.Stop != NULL ? CreateThread(NULL, 0, toucher, &t, 0, NULL) : NULL;
    if (thread == NULL) {
        result = fail(L"selftest: thread", GetLastError());
        goto done;
    }

    InterlockedExchange(&t.Finger, 1);
    hr = WinBioEnrollBegin(t.Session, SELFTEST_SUBFACTOR, unit);
    if (FAILED(hr)) {
        result = fail(L"selftest: enrolment begin", (unsigned long)hr);
        goto done;
    }
    do {
        hr = WinBioEnrollCapture(t.Session, &reject);
        samples++;
    } while (hr == WINBIO_I_MORE_DATA && samples < 4 * (int)H0_SAMPLES_NEEDED);
    if (hr != S_OK) {
        (void)WinBioEnrollDiscard(t.Session);
        result = fail(L"selftest: enrolment capture", (unsigned long)hr);
        goto done;
    }
    hr = WinBioEnrollCommit(t.Session, &enrolled, &isNew);
    if (FAILED(hr)) {
        (void)WinBioEnrollDiscard(t.Session);
        result = fail(L"selftest: enrolment commit", (unsigned long)hr);
        goto done;
    }
    committed = TRUE;
    wprintf(L"enrolled after %d samples\n", samples);

    hr = WinBioIdentify(t.Session, &seen, &who, &sub, &reject);
    if (FAILED(hr) || sub != SELFTEST_SUBFACTOR || who.Type != enrolled.Type) {
        result = fail(L"selftest: finger 1 must match", (unsigned long)hr);
        goto done;
    }
    InterlockedExchange(&t.Finger, 2);
    Sleep(2000); /* let the last touch of finger 1 pass */
    hr = WinBioIdentify(t.Session, &seen, &who, &sub, &reject);
    if (hr != WINBIO_E_NO_MATCH && hr != WINBIO_E_UNKNOWN_ID) {
        result = fail(L"selftest: finger 2 must not match", (unsigned long)hr);
        goto done;
    }
    result = 0;

done:
    InterlockedExchange(&t.Finger, 0);
    if (committed) {
        hr = WinBioDeleteTemplate(t.Session, unit, &enrolled, SELFTEST_SUBFACTOR);
        if (FAILED(hr)) {
            result = fail(L"selftest: delete", (unsigned long)hr);
        }
    }
    if (thread != NULL) {
        SetEvent(t.Stop);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    if (t.Stop != NULL) {
        CloseHandle(t.Stop);
    }
    WinBioCloseSession(t.Session);
    wprintf(result == 0 ? L"SELFTEST OK\n" : L"SELFTEST FAILED\n");
    return result;
}

int wmain(int argc, wchar_t **argv)
{
    if (!H0InKnownVm()) {
        wprintf(L"refused: this is not a known virtual machine\n");
        return 2;
    }
    if (argc == 3 && wcscmp(argv[1], L"add") == 0) {
        return cmd_add(argv[2]);
    }
    if (argc == 2 && wcscmp(argv[1], L"remove") == 0) {
        return cmd_remove();
    }
    if (argc == 2 && wcscmp(argv[1], L"units") == 0) {
        return list_units(TRUE) != 0 ? 0 : 1;
    }
    if ((argc == 3 || argc == 4) && wcscmp(argv[1], L"touch") == 0) {
        return cmd_touch(argc, argv);
    }
    if (argc == 2 && wcscmp(argv[1], L"selftest") == 0) {
        return cmd_selftest();
    }
    wprintf(L"h0ctl add <inf> | remove | units | touch <finger> [seconds] | selftest\n");
    return 2;
}
