/*
 * wlanctl: bench helper for the AppleBcmWlan connect sessions (user mode, Native Wifi API).
 *
 *   wlanctl state                  interface count and the interface state
 *   wlanctl connect [timeout_s]    connect with the one saved profile of the one interface
 *   wlanctl scan [timeout_s]       one WlanScan, wait for scan complete / fail
 *   wlanctl disconnect [timeout_s] WlanDisconnect, wait for the disconnect
 *
 * Privacy contract: it never prints, logs or stores a profile name, SSID, BSSID, MAC or key.
 * It reads no key material: connect uses the saved profile by name (WlanConnect profile mode),
 * so Windows supplies the credentials.  It refuses unless exactly one WLAN interface and (for
 * connect) exactly one profile on it exist, so it can never pick a network by itself.
 *
 * Output: one "WLANCTL <verb> <RESULT> key=value ..." line per event.  Exit: 0 ok, 2 failed
 * (reason printed), 3 timed out, 4 precondition, 5 API error.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wlanapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "wlanapi.lib")

typedef struct WAIT_CTX {
    HANDLE Event;
    GUID Iface;
    DWORD Want1, Want2;      /* ACM codes that end the wait */
    volatile LONG Got;       /* the code that ended it, 0 = none */
    volatile LONG Reason;    /* WLAN_REASON_CODE carried by it */
} WAIT_CTX;

static const char *StateName(WLAN_INTERFACE_STATE s)
{
    switch (s) {
    case wlan_interface_state_not_ready: return "not_ready";
    case wlan_interface_state_connected: return "connected";
    case wlan_interface_state_ad_hoc_network_formed: return "ad_hoc";
    case wlan_interface_state_disconnecting: return "disconnecting";
    case wlan_interface_state_disconnected: return "disconnected";
    case wlan_interface_state_associating: return "associating";
    case wlan_interface_state_discovering: return "discovering";
    case wlan_interface_state_authenticating: return "authenticating";
    default: return "unknown";
    }
}

static VOID WINAPI OnNotify(PWLAN_NOTIFICATION_DATA d, PVOID p)
{
    WAIT_CTX *c = (WAIT_CTX *)p;
    LONG reason = 0;
    if (!d || !c || d->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM)
        return;
    if (memcmp(&d->InterfaceGuid, &c->Iface, sizeof(GUID)) != 0)
        return;
    if (d->NotificationCode != c->Want1 && d->NotificationCode != c->Want2)
        return;
    if (d->NotificationCode == wlan_notification_acm_scan_fail && d->pData && d->dwDataSize >= sizeof(DWORD))
        reason = (LONG)*(const DWORD *)d->pData;
    else if ((d->NotificationCode == wlan_notification_acm_connection_complete ||
              d->NotificationCode == wlan_notification_acm_connection_attempt_fail ||
              d->NotificationCode == wlan_notification_acm_disconnected) &&
             d->pData && d->dwDataSize >= sizeof(WLAN_CONNECTION_NOTIFICATION_DATA))
        reason = (LONG)((const WLAN_CONNECTION_NOTIFICATION_DATA *)d->pData)->wlanReasonCode;
    if (InterlockedCompareExchange(&c->Got, (LONG)d->NotificationCode, 0) == 0) {
        InterlockedExchange(&c->Reason, reason);
        SetEvent(c->Event);
    }
}

static int OneInterface(HANDLE h, GUID *out, WLAN_INTERFACE_STATE *st)
{
    PWLAN_INTERFACE_INFO_LIST l = NULL;
    DWORD r = WlanEnumInterfaces(h, NULL, &l);
    int n;
    if (r != ERROR_SUCCESS) {
        printf("WLANCTL enum ERROR err=%lu\n", r);
        return -1;
    }
    n = (int)l->dwNumberOfItems;
    if (n == 1) {
        *out = l->InterfaceInfo[0].InterfaceGuid;
        *st = l->InterfaceInfo[0].isState;
    }
    WlanFreeMemory(l);
    return n;
}

static void PrintGuid(const GUID *g)
{
    printf("{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", g->Data1, g->Data2, g->Data3,
           g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static int Wait(WAIT_CTX *c, DWORD timeout_ms, ULONGLONG t0, const char *verb, DWORD okCode)
{
    DWORD w = WaitForSingleObject(c->Event, timeout_ms);
    ULONGLONG ms = GetTickCount64() - t0;
    if (w != WAIT_OBJECT_0) {
        printf("WLANCTL %s TIMEOUT ms=%llu\n", verb, ms);
        return 3;
    }
    if ((DWORD)c->Got == okCode) {
        printf("WLANCTL %s OK ms=%llu code=%ld reason=0x%lX\n", verb, ms, c->Got, (unsigned long)c->Reason);
        return 0;
    }
    printf("WLANCTL %s FAIL ms=%llu code=%ld reason=0x%lX\n", verb, ms, c->Got, (unsigned long)c->Reason);
    return 2;
}

int main(int argc, char **argv)
{
    HANDLE h = NULL;
    DWORD ver = 0, r, prev = 0;
    GUID iface;
    WLAN_INTERFACE_STATE st = wlan_interface_state_not_ready;
    WAIT_CTX c;
    const char *verb = argc > 1 ? argv[1] : "state";
    DWORD timeout_ms = (argc > 2 ? (DWORD)strtoul(argv[2], NULL, 10) : 30u) * 1000u;
    ULONGLONG t0;
    int n, rc = 0;

    if (timeout_ms == 0 || timeout_ms > 300000u)
        timeout_ms = 30000u;
    r = WlanOpenHandle(2, NULL, &ver, &h);
    if (r != ERROR_SUCCESS) {
        printf("WLANCTL open ERROR err=%lu\n", r);
        return 5;
    }
    n = OneInterface(h, &iface, &st);
    if (n != 1) {
        printf("WLANCTL %s PRECONDITION interfaces=%d\n", verb, n);
        WlanCloseHandle(h, NULL);
        return n < 0 ? 5 : 4;
    }
    printf("WLANCTL state interfaces=1 guid=");
    PrintGuid(&iface);
    printf(" state=%s\n", StateName(st));
    if (strcmp(verb, "state") == 0) {
        WlanCloseHandle(h, NULL);
        return 0;
    }

    ZeroMemory(&c, sizeof(c));
    c.Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c.Iface = iface;
    if (!c.Event) {
        WlanCloseHandle(h, NULL);
        return 5;
    }
    if (strcmp(verb, "scan") == 0) {
        c.Want1 = wlan_notification_acm_scan_complete;
        c.Want2 = wlan_notification_acm_scan_fail;
    } else if (strcmp(verb, "connect") == 0) {
        c.Want1 = wlan_notification_acm_connection_complete;
        c.Want2 = wlan_notification_acm_connection_attempt_fail;
    } else if (strcmp(verb, "disconnect") == 0) {
        c.Want1 = wlan_notification_acm_disconnected;
        c.Want2 = wlan_notification_acm_disconnected;
    } else {
        printf("WLANCTL %s PRECONDITION unknown_verb\n", verb);
        rc = 4;
        goto out;
    }
    r = WlanRegisterNotification(h, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, OnNotify, &c, NULL, &prev);
    if (r != ERROR_SUCCESS) {
        printf("WLANCTL %s ERROR register err=%lu\n", verb, r);
        rc = 5;
        goto out;
    }

    if (strcmp(verb, "scan") == 0) {
        t0 = GetTickCount64();
        r = WlanScan(h, &iface, NULL, NULL, NULL);
        if (r != ERROR_SUCCESS) {
            printf("WLANCTL scan ERROR err=%lu\n", r);
            rc = 5;
            goto unreg;
        }
        rc = Wait(&c, timeout_ms, t0, "scan", wlan_notification_acm_scan_complete);
    } else if (strcmp(verb, "connect") == 0) {
        PWLAN_PROFILE_INFO_LIST pl = NULL;
        WLAN_CONNECTION_PARAMETERS cp;
        if (st != wlan_interface_state_disconnected) {
            printf("WLANCTL connect PRECONDITION state=%s\n", StateName(st));
            rc = 4;
            goto unreg;
        }
        r = WlanGetProfileList(h, &iface, NULL, &pl);
        if (r != ERROR_SUCCESS) {
            printf("WLANCTL connect ERROR profiles err=%lu\n", r);
            rc = 5;
            goto unreg;
        }
        if (pl->dwNumberOfItems != 1) {
            printf("WLANCTL connect PRECONDITION profiles=%lu\n", pl->dwNumberOfItems);
            WlanFreeMemory(pl);
            rc = 4;
            goto unreg;
        }
        ZeroMemory(&cp, sizeof(cp));
        cp.wlanConnectionMode = wlan_connection_mode_profile;
        cp.strProfile = pl->ProfileInfo[0].strProfileName;   /* passed through, never printed */
        cp.dot11BssType = dot11_BSS_type_infrastructure;
        cp.dwFlags = 0;
        t0 = GetTickCount64();
        r = WlanConnect(h, &iface, &cp, NULL);
        WlanFreeMemory(pl);
        if (r != ERROR_SUCCESS) {
            printf("WLANCTL connect ERROR err=%lu\n", r);
            rc = 5;
            goto unreg;
        }
        rc = Wait(&c, timeout_ms, t0, "connect", wlan_notification_acm_connection_complete);
        if (rc == 0 && c.Reason != 0)
            rc = 2;                                          /* complete with a failure reason */
    } else {
        if (st != wlan_interface_state_connected) {
            printf("WLANCTL disconnect PRECONDITION state=%s\n", StateName(st));
            rc = 4;
            goto unreg;
        }
        t0 = GetTickCount64();
        r = WlanDisconnect(h, &iface, NULL);
        if (r != ERROR_SUCCESS) {
            printf("WLANCTL disconnect ERROR err=%lu\n", r);
            rc = 5;
            goto unreg;
        }
        rc = Wait(&c, timeout_ms, t0, "disconnect", wlan_notification_acm_disconnected);
    }
unreg:
    (VOID)WlanRegisterNotification(h, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, NULL, NULL, NULL, &prev);
    n = OneInterface(h, &iface, &st);
    if (n == 1)
        printf("WLANCTL state after=%s\n", StateName(st));
out:
    CloseHandle(c.Event);
    WlanCloseHandle(h, NULL);
    return rc;
}
