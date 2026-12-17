/* SPDX-License-Identifier: MIT */
/*
 * swdevgate: AppleSmc add-path gate (PWR11, after EXP2941). Creates a software devnode whose
 * hardware-ID list has exactly the given strings IN THE GIVEN ORDER (SwDeviceCreate), lets the
 * installed AppleSmc package bind to it, reads what the driver decided, then removes the devnode.
 *
 *   swdevgate <expect: sensor|smc|none> <seconds> <hwid1> [hwid2 ...]
 *
 * The devnode has no ACPI parent and no resources, so nothing behind it can be touched:
 *   - sensor role: AddDevice succeeds, PrepareHardware fails at the _DSD evaluation (no ACPI
 *     namespace node); SensorReceipt shows ConfigStatus 1 (dsd-eval);
 *   - SMC role: AddDevice succeeds, PrepareHardware fails at the _CRS check before any mapping;
 *   - undecidable: AddDevice fails closed (STATUS_NOT_SUPPORTED), problem code 31.
 * PASS = the device key's AppleSmcRole equals the expected role (and, for "sensor", a v1
 * SensorReceipt exists and no StartReceipt does). Each case has its own instance id
 * (SWD\AppleSmcGate\gate-<expect>); a stale record of that id (phantom devnode and its device
 * key, left by an earlier run) is uninstalled BEFORE the create, and the record of this run is
 * uninstalled after the handle is closed, so receipts never carry over between cases or runs
 * (EXP2946 tool note). Run elevated, on an ARM64 Windows that trusts
 * the package signer, with the package installed (pnputil /add-driver).
 */
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <devpkey.h>
#include <swdevice.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* SwDeviceCreate/SwDeviceClose live in cfgmgr32.dll; resolved at run time because the SDK
 * import library on the builder does not carry them. */
typedef HRESULT(WINAPI *pfn_create)(PCWSTR, PCWSTR, const SW_DEVICE_CREATE_INFO *, ULONG,
                                    const DEVPROPERTY *, SW_DEVICE_CREATE_CALLBACK, PVOID, PHSWDEVICE);
typedef void(WINAPI *pfn_close)(HSWDEVICE);
typedef CONFIGRET(WINAPI *pfn_uninstall)(DEVINST, ULONG);

/* Uninstalls the (phantom or live) devnode with this instance id, deleting its device key.
 * Returns 1 when a record existed and is gone, 0 when there was none, -1 on failure. */
static int uninstall_record(pfn_uninstall un, const WCHAR *instance)
{
    DEVINST d;
    int tries;
    if (CM_Locate_DevNodeW(&d, (DEVINSTID_W)instance, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS)
        return 0;
    for (tries = 0; tries < 20; tries++) {
        CONFIGRET cr = un(d, 0);
        if (cr == CR_SUCCESS)
            return 1;
        Sleep(250);
        if (CM_Locate_DevNodeW(&d, (DEVINSTID_W)instance, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS)
            return 1;
    }
    return -1;
}

static HANDLE g_done;
static HRESULT g_hr = E_PENDING;
static WCHAR g_instance[512];

static VOID WINAPI created(HSWDEVICE dev, HRESULT hr, PVOID ctx, PCWSTR id)
{
    (void)dev;
    (void)ctx;
    g_hr = hr;
    if (id)
        wcsncpy_s(g_instance, 512, id, _TRUNCATE);
    SetEvent(g_done);
}

static int expect_role(const wchar_t *s)
{
    if (wcscmp(s, L"sensor") == 0)
        return 2;
    if (wcscmp(s, L"smc") == 0)
        return 1;
    if (wcscmp(s, L"none") == 0)
        return 0;
    return -1;
}

int wmain(int argc, wchar_t **argv)
{
    WCHAR ids[1024], inst_id[64], full_id[128];
    int r;
    size_t used = 0;
    int i, expect, pass;
    DWORD seconds;
    SW_DEVICE_CREATE_INFO ci;
    HSWDEVICE dev = NULL;
    HRESULT hr;
    DEVINST di;
    ULONG status = 0, problem = 0;
    HKEY hk = NULL;
    DWORD role = 0xffffffffu, len, type, sensor_magic = 0, sensor_cfg = 0xffffffffu;
    BYTE receipt[256];
    BOOL have_sensor = FALSE, have_start = FALSE;
    LONG pstatus = 0; /* DEVPKEY_Device_ProblemStatus (an NTSTATUS) */
    DEVPROPTYPE pt;
    ULONG psize;
    pfn_create sw_create;
    pfn_close sw_close;
    pfn_uninstall cm_uninstall;

    if (argc < 4 || (expect = expect_role(argv[1])) < 0) {
        printf("usage: swdevgate <sensor|smc|none> <seconds> <hwid1> [hwid2 ...]\n");
        return 1;
    }
    seconds = (DWORD)wcstoul(argv[2], NULL, 10);
    for (i = 3; i < argc; i++) {
        size_t n = wcslen(argv[i]) + 1;
        if (used + n + 1 > sizeof(ids) / sizeof(ids[0]))
            return printf("GATE_FAIL id list too long\n"), 1;
        memcpy(ids + used, argv[i], n * sizeof(WCHAR));
        used += n;
        printf("HWID[%d] %ls\n", i - 3, argv[i]);
    }
    ids[used] = 0;

    {
        HMODULE cm = LoadLibraryExW(L"cfgmgr32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        sw_create = cm ? (pfn_create)GetProcAddress(cm, "SwDeviceCreate") : NULL;
        sw_close = cm ? (pfn_close)GetProcAddress(cm, "SwDeviceClose") : NULL;
        cm_uninstall = cm ? (pfn_uninstall)GetProcAddress(cm, "CM_Uninstall_DevNode") : NULL;
        if (!sw_create || !sw_close || !cm_uninstall)
            return printf("GATE_FAIL SwDeviceCreate not available\n"), 2;
    }
    swprintf_s(inst_id, 64, L"gate-%ls", argv[1]);
    swprintf_s(full_id, 128, L"SWD\\AppleSmcGate\\%ls", inst_id);
    r = uninstall_record(cm_uninstall, full_id);
    if (r < 0)
        return printf("GATE_FAIL stale record %ls not removable\n", full_id), 2;
    if (r > 0)
        printf("STALE_REMOVED %ls\n", full_id);
    g_done = CreateEventW(NULL, TRUE, FALSE, NULL);
    ZeroMemory(&ci, sizeof(ci));
    ci.cbSize = sizeof(ci);
    ci.pszInstanceId = inst_id;
    ci.pszzHardwareIds = ids;
    ci.pszDeviceDescription = L"AppleSmc add-path gate";
    ci.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesSilentInstall |
                         SWDeviceCapabilitiesDriverRequired;
    hr = sw_create(L"AppleSmcGate", L"HTREE\\ROOT\\0", &ci, 0, NULL, created, NULL, &dev);
    if (FAILED(hr))
        return printf("GATE_FAIL SwDeviceCreate 0x%08lx\n", (unsigned long)hr), 2;
    if (WaitForSingleObject(g_done, 30000) != WAIT_OBJECT_0 || FAILED(g_hr)) {
        printf("GATE_FAIL create callback hr=0x%08lx\n", (unsigned long)g_hr);
        sw_close(dev);
        uninstall_record(cm_uninstall, full_id);
        return 2;
    }
    printf("DEVNODE %ls\n", g_instance);
    Sleep(seconds * 1000u);

    if (CM_Locate_DevNodeW(&di, g_instance, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
        CM_Get_DevNode_Status(&status, &problem, di, 0);
        psize = sizeof(pstatus);
        if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_ProblemStatus, &pt, (PBYTE)&pstatus, &psize, 0) !=
            CR_SUCCESS)
            pstatus = 0;
        if (CM_Open_DevNode_Key(di, KEY_READ, 0, RegDisposition_OpenExisting, &hk, CM_REGISTRY_HARDWARE) ==
            CR_SUCCESS) {
            len = sizeof(role);
            if (RegQueryValueExW(hk, L"AppleSmcRole", NULL, &type, (LPBYTE)&role, &len) != ERROR_SUCCESS ||
                type != REG_DWORD)
                role = 0xffffffffu;
            len = sizeof(receipt);
            if (RegQueryValueExW(hk, L"SensorReceipt", NULL, &type, receipt, &len) == ERROR_SUCCESS &&
                type == REG_BINARY && len >= 32) {
                have_sensor = TRUE;
                memcpy(&sensor_magic, receipt, 4);
                memcpy(&sensor_cfg, receipt + 28, 4); /* APPLESMC_SENSOR_RECEIPT.ConfigStatus */
            }
            len = sizeof(receipt);
            have_start = RegQueryValueExW(hk, L"StartReceipt", NULL, &type, receipt, &len) == ERROR_SUCCESS;
            RegCloseKey(hk);
        }
    } else {
        printf("GATE_WARN devnode not found by instance id\n");
    }
    printf("STATUS 0x%08lx PROBLEM %lu PROBLEM_STATUS 0x%08lx\n", status, problem, (unsigned long)pstatus);
    printf("ROLE %ld SENSOR_RECEIPT %s magic=0x%08lx config=%ld START_RECEIPT %s\n",
           role == 0xffffffffu ? -1L : (long)role, have_sensor ? "yes" : "no", sensor_magic,
           sensor_cfg == 0xffffffffu ? -1L : (long)sensor_cfg, have_start ? "yes" : "no");

    pass = role == (DWORD)expect;
    if (expect == 2)
        pass = pass && have_sensor && sensor_magic == 0x52534D53u && !have_start;
    printf(pass ? "GATE_PASS role %d\n" : "GATE_FAIL expected role %d\n", expect);
    sw_close(dev); /* lifetime = this handle: the devnode is removed, its record stays a phantom */
    r = uninstall_record(cm_uninstall, g_instance[0] ? g_instance : full_id);
    if (r < 0) {
        printf("GATE_WARN record not uninstalled\n");
        printf("REMOVED\n");
        return pass ? 0 : 3;
    }
    printf("REMOVED\nUNINSTALLED\n");
    return pass ? 0 : 3;
}
