/* SPDX-License-Identifier: MIT */
/*
 * bcmsaetest: console tool for the U-FW bench probe (AppleBcmWlan TEST package only).
 *
 * Run elevated on the guest:  bcmsaetest.exe [auth 3|0] [hold seconds 0..30]
 * Pavel types the temporary WPA3 network's name (shown while typed) and its password (not
 * shown), on the machine's own local console only.  Neither comes from a file, an argument, the
 * environment or a saved profile; neither is printed back, written to a file or the
 * registry.  Both live only in one locked page
 * (VirtualLock), are sent once to the driver's control device (SYSTEM / Administrators only)
 * and are zeroed right after the call, on every path.  The driver's answer is codes only.
 *
 * Build (ARM64, MSVC):  cl /nologo /W4 /WX /O2 /GS /sdl bcmsaetest.c
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <conio.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "../../../common/bcm_sae.h"

#define IOCTL_BCM_SAE_TEST CTL_CODE(FILE_DEVICE_UNKNOWN, 0x9A0, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

typedef struct BLOCK {
    bcm_sae_req req;
    bcm_sae_res res;
} BLOCK;

/* typed input, echoed only when echo is set; printable ASCII only, into dst (cap bytes).
 * 0 ok, 1 invalid character / too long, 2 cancelled (Ctrl-C / Esc) */
static int read_typed(const wchar_t *prompt, uint8_t *dst, size_t cap, uint32_t *len, int echo)
{
    wint_t c;
    size_t n = 0;
    int rc = 0;
    wprintf(L"%ls", prompt);
    fflush(stdout);
    for (;;) {
        c = _getwch();
        if (c == L'\r' || c == L'\n')
            break;
        if (c == 0x03 || c == 0x1b) {
            rc = 2;
            break;
        }
        if (c == 0x08) {
            if (n) {
                dst[--n] = 0;
                if (echo)
                    _cputws(L"\b \b");
            }
            continue;
        }
        if (c == 0 || c == 0xe0) {          /* function / arrow key: second code follows */
            (void)_getwch();
            continue;
        }
        if (c < 0x20 || c > 0x7e || n >= cap) {
            rc = rc ? rc : 1;
            continue;
        }
        dst[n++] = (uint8_t)c;
        if (echo)
            _putwch((wchar_t)c);
    }
    c = 0;
    (void)c;
    wprintf(L"\n");
    *len = (uint32_t)n;
    return rc;
}

static const wchar_t *verdict_name(uint32_t v)
{
    switch (v) {
    case BCM_SAE_V_PASS: return L"PASS: SAE + 4-way completed in the firmware, peer authorized";
    case BCM_SAE_V_FW_DONE: return L"FW_DONE: SET_SSID 0 + PSK_SUP 6, sta_info not authorized/unreadable";
    case BCM_SAE_V_REFUSED: return L"REFUSED: a firmware iovar was refused (see step)";
    case BCM_SAE_V_ASSOC_FAIL: return L"ASSOC_FAIL: SET_SSID status != 0 (SAE or association failed)";
    case BCM_SAE_V_SUP_FAIL: return L"SUP_FAIL: PSK_SUP status != 6 (firmware 4-way failed)";
    case BCM_SAE_V_DROPPED: return L"DROPPED: deauth/disassoc before completion";
    case BCM_SAE_V_TIMEOUT: return L"TIMEOUT: no outcome event within 15 s";
    case BCM_SAE_V_REJECTED: return L"REJECTED by the driver before any firmware access (see reject)";
    default: return L"NONE";
    }
}

int wmain(int argc, wchar_t **argv)
{
    BLOCK *b;
    HANDLE h;
    DWORD got = 0, err = 0;
    BOOL ok;
    int rc = 1, r1, r2, i;
    unsigned long auth = BCM_AUTH_SAE, hold = 10;
    if (argc > 1)
        auth = wcstoul(argv[1], NULL, 10);
    if (argc > 2)
        hold = wcstoul(argv[2], NULL, 10);
    if ((auth != BCM_AUTH_SAE && auth != 0) || hold > BCM_SAE_HOLD_MAX) {
        wprintf(L"usage: bcmsaetest [auth 3|0] [hold 0..30]\n");
        return 2;
    }
    b = (BLOCK *)VirtualAlloc(NULL, sizeof(BLOCK), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!b) {
        wprintf(L"VirtualAlloc failed %lu\n", GetLastError());
        return 1;
    }
    if (!VirtualLock(b, sizeof(BLOCK))) {
        wprintf(L"VirtualLock failed %lu\n", GetLastError());
        VirtualFree(b, 0, MEM_RELEASE);
        return 1;
    }
    /* open first: a refusal (not elevated, no TEST driver) costs no typing */
    h = CreateFileW(L"\\\\.\\AppleBcmWlanSaeTest", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wprintf(L"cannot open the TEST control device: %lu (5 = not elevated / not admin, 2 = TEST driver not loaded)\n",
                GetLastError());
        goto out;
    }
    r1 = read_typed(L"Network name: ", b->req.ssid, sizeof(b->req.ssid), &b->req.ssid_len, 1);
    r2 = r1 == 2 ? 2 : read_typed(L"Password (not shown): ", b->req.pass, BCM_SAE_PASS_MAX, &b->req.pass_len, 0);
    if (r1 || r2) {
        wprintf(r1 == 2 || r2 == 2 ? L"cancelled\n" : L"only printable ASCII; name <= 32, password 8..63\n");
        goto out;
    }
    b->req.magic = BCM_SAE_MAGIC_REQ;
    b->req.version = BCM_SAE_VERSION;
    b->req.auth = (uint32_t)auth;
    b->req.hold_s = (uint32_t)hold;
    wprintf(L"attempt: auth %lu, hold %lu s (up to ~%lu s)...\n", auth, hold, hold + 20);
    ok = DeviceIoControl(h, IOCTL_BCM_SAE_TEST, &b->req, sizeof(b->req), &b->res, sizeof(b->res), &got, NULL);
    err = ok ? 0 : GetLastError();
    SecureZeroMemory(&b->req, sizeof(b->req));
    if (!ok || got != sizeof(b->res) || b->res.magic != BCM_SAE_MAGIC_RES) {
        wprintf(L"DeviceIoControl failed: error %lu, %lu bytes\n", err, got);
        goto out;
    }
    wprintf(L"verdict   %lu  %ls\n", b->res.verdict, verdict_name(b->res.verdict));
    wprintf(L"reject    0x%02lx   step %lu\n", b->res.reject, b->res.step);
    wprintf(L"fw/step  ");
    for (i = 1; i <= BCM_SAE_STEPS; i++)
        wprintf(L" %d", b->res.fw[i]);
    wprintf(L"   (wpa_auth auth wsec mfp sup_wpa wpaie pmk join)\n");
    wprintf(L"SET_SSID  status 0x%08lx at %lu ms\n", b->res.assoc_status, b->res.assoc_ms);
    wprintf(L"PSK_SUP   status 0x%08lx at %lu ms\n", b->res.sup_status, b->res.sup_ms);
    wprintf(L"drop      0x%08lx   events %lu\n", b->res.drop_event, b->res.events);
    wprintf(L"sta_info  flags 0x%08lx fw %d, held %lu s, flags at end 0x%08lx\n", b->res.sta_flags,
            b->res.sta_fw, b->res.held_s, b->res.sta_flags_end);
    wprintf(L"disassoc  fw %d   pmk clear fw %d   total %lu ms\n", b->res.disassoc_fw, b->res.clear_fw,
            b->res.total_ms);
    rc = b->res.verdict == BCM_SAE_V_PASS ? 0 : 3;
out:
    SecureZeroMemory(b, sizeof(BLOCK));
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
    VirtualUnlock(b, sizeof(BLOCK));
    VirtualFree(b, 0, MEM_RELEASE);
    wprintf(L"typed input zeroed; nothing was stored\n");
    return rc;
}
