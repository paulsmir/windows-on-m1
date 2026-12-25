/* dx-visible, the runner: starts one test process per case and looks at the
 * desktop from outside. It paints a curtain of its own behind the test window:
 *   - a lost picture shows the curtain, not the user's desktop;
 *   - a token on the curtain, painted anew before each capture, proves that the
 *     capture itself works at that moment.
 * Only the area of the curtain is ever read; only the inside of the test window
 * is ever saved, small, and only when no foreign window is in front of it. */
#define COBJMACROS
#define INITGUID
#include "dxv_shared.h"
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <powrprof.h>
#include <powersetting.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wtsapi32.h>

#define TEST_W 1280
#define TEST_H 720
#define MARGIN 96
#define TOKEN_BITS 8
#define CASE_SECONDS 15     /* the hard limit of one case */
#define START_SECONDS 8     /* to the first ten presents */
#define LONG_CASE_SECONDS 30 /* with changes of the display mode, or with the software renderer */
#define LONG_START_SECONDS 22
#define TOKEN_ONE 0xE0E020u
#define TOKEN_ZERO 0x2020E0u

typedef struct { int x, y, w, h; } area;

static FILE *results;
static HANDLE job;
static HWND curtain;
static area curtain_area, screen_area;
static BYTE token;
static int allow_wer, use_dup, verbose_crops, mechanics, fault;
static wchar_t own_dir[MAX_PATH], out_dir[MAX_PATH];
static DEVMODEW saved_mode;
static ULONGLONG deadline;

static void say(const char *format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    puts(line);
    fflush(stdout);
    if (results) {
        fprintf(results, "%s\n", line);
        fflush(results);
    }
}

/* ---- display mode: remember, compare, restore ---- */
static void read_mode(DEVMODEW *m) {
    memset(m, 0, sizeof(*m));
    m->dmSize = sizeof(*m);
    EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, m);
}

static int mode_is_saved(void) {
    DEVMODEW m;
    read_mode(&m);
    return m.dmPelsWidth == saved_mode.dmPelsWidth && m.dmPelsHeight == saved_mode.dmPelsHeight &&
           m.dmBitsPerPel == saved_mode.dmBitsPerPel && m.dmDisplayFrequency == saved_mode.dmDisplayFrequency &&
           m.dmDisplayOrientation == saved_mode.dmDisplayOrientation;
}

static int restore_mode(void) {
    if (!saved_mode.dmPelsWidth || mode_is_saved()) return 1;
    say("DXV NOTE the display mode differs after the case, restoring it");
    ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL); /* the mode of the registry */
    if (!mode_is_saved()) ChangeDisplaySettingsExW(NULL, &saved_mode, NULL, 0, NULL);
    return mode_is_saved();
}

static DWORD WINAPI runner_watchdog(void *unused) {
    (void)unused;
    while (GetTickCount64() < deadline + (LONG_CASE_SECONDS + 5) * 1000ull) Sleep(500);
    say("DXV ABORT runner watchdog");
    TerminateJobObject(job, DXV_EXIT_WATCHDOG);
    restore_mode();
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

static BOOL WINAPI on_console(DWORD event) {
    (void)event;
    TerminateJobObject(job, DXV_EXIT_WATCHDOG);
    restore_mode();
    TerminateProcess(GetCurrentProcess(), 4);
    return TRUE;
}

/* ---- may we run at all ---- */
static volatile LONG display_state = -1;

static ULONG CALLBACK on_power(PVOID context, ULONG type, PVOID setting) {
    const POWERBROADCAST_SETTING *s = (const POWERBROADCAST_SETTING *)setting;
    (void)context;
    if (type == PBT_POWERSETTINGCHANGE && s && s->DataLength >= sizeof(DWORD))
        InterlockedExchange(&display_state, (LONG)*(const DWORD *)s->Data);
    return 0;
}

static const char *session_problem(void) {
    static char text[128];
    DWORD session = 0, bytes = 0;
    WTSINFOEXW *info = NULL;
    HDESK desk;
    wchar_t name[64] = L"";
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS callback;
    HPOWERNOTIFY notify = NULL;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return "session-unknown";
    if (session == 0) return "session-0-is-not-interactive";
    if (GetSystemMetrics(SM_REMOTESESSION)) return "remote-session";
    if (session != WTSGetActiveConsoleSessionId()) return "not-the-console-session";
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSSessionInfoEx, (LPWSTR *)&info, &bytes) || !info)
        return "session-state-unknown";
    if (info->Level != 1 || info->Data.WTSInfoExLevel1.SessionState != WTSActive ||
        info->Data.WTSInfoExLevel1.SessionFlags != WTS_SESSIONSTATE_UNLOCK) {
        snprintf(text, sizeof(text), "locked-or-not-active-state-%d-flags-%ld", (int)info->Data.WTSInfoExLevel1.SessionState,
                 (long)info->Data.WTSInfoExLevel1.SessionFlags);
        WTSFreeMemory(info);
        return text;
    }
    WTSFreeMemory(info);
    desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) return "input-desktop-not-open";
    GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &bytes);
    CloseDesktop(desk);
    if (wcscmp(name, L"Default")) return "secure-desktop";
    callback.Callback = on_power;
    display_state = -1;
    callback.Context = NULL;
    /* the callback is called with the present state at once */
    if (PowerSettingRegisterNotification(&GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_CALLBACK, &callback, &notify) == ERROR_SUCCESS) {
        for (int i = 0; i < 20 && display_state < 0; ++i) Sleep(50);
        PowerSettingUnregisterNotification(notify);
    }
    if (display_state == 0) return "display-off";
    if (GetSystemMetrics(SM_CXSCREEN) < TEST_W + 2 * MARGIN || GetSystemMetrics(SM_CYSCREEN) < TEST_H + 100) return "screen-too-small";
    return NULL;
}

/* ---- the curtain ---- */
static void paint_token(HDC dc) {
    for (int i = 0; i < TOKEN_BITS; ++i) {
        const uint32_t c = (token >> i) & 1 ? TOKEN_ONE : TOKEN_ZERO;
        RECT r;
        HBRUSH b = CreateSolidBrush(RGB(c >> 16, (c >> 8) & 255, c & 255));
        SetRect(&r, 8, 16 + i * 64, 48, 16 + i * 64 + 48); /* clear of the test window's shadow */
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
}

static LRESULT CALLBACK curtain_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT r;
        HDC dc = BeginPaint(hwnd, &ps);
        HBRUSH b = CreateSolidBrush(RGB(DXV_RGB_CURTAIN >> 16, (DXV_RGB_CURTAIN >> 8) & 255, DXV_RGB_CURTAIN & 255));
        GetClientRect(hwnd, &r);
        FillRect(dc, &r, b);
        DeleteObject(b);
        paint_token(dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

static int raise_curtain(int whole_screen) {
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = curtain_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"DxVisibleCurtain";
    RegisterClassW(&wc);
    screen_area.w = GetSystemMetrics(SM_CXSCREEN);
    screen_area.h = GetSystemMetrics(SM_CYSCREEN);
    if (whole_screen) {
        curtain_area = screen_area;
    } else {
        curtain_area.w = TEST_W + 2 * MARGIN;
        curtain_area.h = TEST_H + 100;
        curtain_area.x = (screen_area.w - curtain_area.w) / 2;
        curtain_area.y = (screen_area.h - curtain_area.h) / 2;
    }
    curtain = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"dx-visible curtain", WS_POPUP,
                              curtain_area.x, curtain_area.y, curtain_area.w, curtain_area.h, NULL, NULL, wc.hInstance, NULL);
    if (!curtain) return 0;
    ShowWindow(curtain, SW_SHOW);
    UpdateWindow(curtain);
    dxv_pump();
    return 1;
}

static void drop_curtain(void) {
    if (curtain) DestroyWindow(curtain);
    curtain = NULL;
    dxv_pump();
}

static void new_token(void) {
    HDC dc;
    token = (BYTE)(token * 5u + 83u); /* walks through all 256 values */
    dc = GetDC(curtain);
    if (dc) {
        paint_token(dc);
        ReleaseDC(curtain, dc);
    }
    GdiFlush();
}

/* ---- pictures of the curtain's area ---- */
typedef struct {
    int ok, w, h;
    uint32_t *px;           /* top row first, 0x..RRGGBB */
    HDC dc;                 /* GDI only */
    HBITMAP bitmap;
} picture;
static picture gdi_picture, dup_picture;

static uint32_t picture_at(const picture *p, int x, int y) {
    if (!p->ok || x < 0 || y < 0 || x >= p->w || y >= p->h) return 0xFFFFFFFFu;
    return p->px[(size_t)y * (size_t)p->w + (size_t)x] & 0xFFFFFFu;
}

static int token_seen(const picture *p) {
    for (int i = 0; i < TOKEN_BITS; ++i)
        if (!p->ok || !dxv_near(picture_at(p, 24, 40 + i * 64), (token >> i) & 1 ? TOKEN_ONE : TOKEN_ZERO)) return 0;
    return 1;
}

static void picture_free(picture *p) {
    if (p->dc) DeleteDC(p->dc);
    if (p->bitmap) DeleteObject(p->bitmap);
    else free(p->px);
    memset(p, 0, sizeof(*p));
}

/* GDI: the screen DC, that is what the desktop composition gives out. */
static void capture_gdi(picture *p) {
    HDC screen = GetDC(NULL);
    HGDIOBJ old;
    p->ok = 0;
    if (!screen) return;
    if (p->w != curtain_area.w || p->h != curtain_area.h) {
        BITMAPINFO bi = {0};
        picture_free(p);
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = curtain_area.w;
        bi.bmiHeader.biHeight = -curtain_area.h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        p->dc = CreateCompatibleDC(screen);
        p->bitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void **)&p->px, NULL, 0);
        p->w = curtain_area.w;
        p->h = curtain_area.h;
    }
    if (p->dc && p->bitmap) {
        old = SelectObject(p->dc, p->bitmap);
        p->ok = BitBlt(p->dc, 0, 0, p->w, p->h, screen, curtain_area.x, curtain_area.y, SRCCOPY | CAPTUREBLT) != 0;
        GdiFlush();
        SelectObject(p->dc, old);
    }
    ReleaseDC(NULL, screen);
}

/* Desktop duplication: the image Windows sends to the display, taken with a
 * D3D11 device of the runner. Off by default: --dup. */
static struct {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGIOutput1 *output;
    IDXGIOutputDuplication *dup;
    ID3D11Texture2D *staging;
    D3D11_TEXTURE2D_DESC staging_desc;
    HRESULT hr;
} dd;

static void dup_open(void) {
    HMODULE dll = dxv_load(L"d3d11.dll");
    PFN_D3D11_CREATE_DEVICE create = dll ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(dll, "D3D11CreateDevice") : NULL;
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIOutput *output = NULL;
    dd.hr = create ? create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dd.device, NULL, &dd.context) : E_NOINTERFACE;
    if (SUCCEEDED(dd.hr)) dd.hr = ID3D11Device_QueryInterface(dd.device, &IID_IDXGIDevice, (void **)&dxgi);
    if (SUCCEEDED(dd.hr)) dd.hr = IDXGIDevice_GetAdapter(dxgi, &adapter);
    if (SUCCEEDED(dd.hr)) dd.hr = IDXGIAdapter_EnumOutputs(adapter, 0, &output);
    if (SUCCEEDED(dd.hr)) dd.hr = IDXGIOutput_QueryInterface(output, &IID_IDXGIOutput1, (void **)&dd.output);
    if (SUCCEEDED(dd.hr)) dd.hr = IDXGIOutput1_DuplicateOutput(dd.output, (IUnknown *)dd.device, &dd.dup);
    if (output) IDXGIOutput_Release(output);
    if (adapter) IDXGIAdapter_Release(adapter);
    if (dxgi) IDXGIDevice_Release(dxgi);
    say("DXV DUPLICATION open hr=0x%08lx", (unsigned long)dd.hr);
}

static void capture_dup(picture *p) {
    DXGI_OUTDUPL_FRAME_INFO info;
    IDXGIResource *resource = NULL;
    ID3D11Texture2D *texture = NULL;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_MAPPED_SUBRESOURCE map = {0};
    D3D11_BOX box;
    if (dd.hr == DXGI_ERROR_ACCESS_LOST || (!dd.dup && dd.output)) {
        if (dd.dup) IDXGIOutputDuplication_Release(dd.dup);
        dd.dup = NULL;
        dd.hr = IDXGIOutput1_DuplicateOutput(dd.output, (IUnknown *)dd.device, &dd.dup);
    }
    if (!dd.dup) { p->ok = 0; return; }
    if (p->w != curtain_area.w || p->h != curtain_area.h) {
        picture_free(p);
        p->w = curtain_area.w;
        p->h = curtain_area.h;
        p->px = (uint32_t *)calloc((size_t)p->w * (size_t)p->h, 4);
    }
    /* take the newest frame: drain what has queued up; a timeout keeps the last picture */
    for (int i = 0; i < 4 && p->px; ++i) {
        HRESULT hr = IDXGIOutputDuplication_AcquireNextFrame(dd.dup, i ? 0 : 100, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) break;
        dd.hr = hr;
        if (FAILED(hr)) { p->ok = 0; return; }
        if (info.LastPresentTime.QuadPart) {
            hr = IDXGIResource_QueryInterface(resource, &IID_ID3D11Texture2D, (void **)&texture);
            if (SUCCEEDED(hr)) {
                ID3D11Texture2D_GetDesc(texture, &desc);
                if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.Width != (UINT)screen_area.w || desc.Height != (UINT)screen_area.h)
                    hr = E_NOTIMPL; /* rotated or wide-colour desktop */
            }
            if (SUCCEEDED(hr) && (!dd.staging || dd.staging_desc.Width != (UINT)p->w || dd.staging_desc.Height != (UINT)p->h)) {
                if (dd.staging) ID3D11Texture2D_Release(dd.staging);
                dd.staging = NULL;
                desc.Width = (UINT)p->w;
                desc.Height = (UINT)p->h;
                desc.MipLevels = desc.ArraySize = 1;
                desc.Usage = D3D11_USAGE_STAGING;
                desc.BindFlags = desc.MiscFlags = 0;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                dd.staging_desc = desc;
                hr = ID3D11Device_CreateTexture2D(dd.device, &desc, NULL, &dd.staging);
            }
            if (SUCCEEDED(hr)) {
                box.left = (UINT)curtain_area.x;
                box.top = (UINT)curtain_area.y;
                box.right = (UINT)(curtain_area.x + p->w);
                box.bottom = (UINT)(curtain_area.y + p->h);
                box.front = 0;
                box.back = 1;
                ID3D11DeviceContext_CopySubresourceRegion(dd.context, (ID3D11Resource *)dd.staging, 0, 0, 0, 0, (ID3D11Resource *)texture, 0, &box);
                hr = ID3D11DeviceContext_Map(dd.context, (ID3D11Resource *)dd.staging, 0, D3D11_MAP_READ, 0, &map);
            }
            if (SUCCEEDED(hr)) {
                for (int y = 0; y < p->h; ++y)
                    memcpy(p->px + (size_t)y * (size_t)p->w, (const BYTE *)map.pData + (size_t)y * map.RowPitch, (size_t)p->w * 4);
                ID3D11DeviceContext_Unmap(dd.context, (ID3D11Resource *)dd.staging, 0);
            }
            p->ok = SUCCEEDED(hr);
            if (texture) ID3D11Texture2D_Release(texture);
            texture = NULL;
        }
        IDXGIResource_Release(resource);
        resource = NULL;
        IDXGIOutputDuplication_ReleaseFrame(dd.dup);
    }
}

/* ---- the test window inside a picture ---- */
typedef struct { const picture *p; area client; } window_view; /* client in curtain coordinates */

static uint32_t window_pixel(void *user, double nx, double ny) {
    const window_view *v = (const window_view *)user;
    return picture_at(v->p, v->client.x + (int)(nx * v->client.w), v->client.y + (int)(ny * v->client.h));
}

static int client_area(HWND hwnd, area *a) {
    RECT r;
    POINT o = {0, 0};
    if (!hwnd || !GetClientRect(hwnd, &r) || !ClientToScreen(hwnd, &o)) return 0;
    a->x = o.x;
    a->y = o.y;
    a->w = r.right;
    a->h = r.bottom;
    return a->w > 0 && a->h > 0;
}

/* Is another window in front of a cell centre? */
static int covered(HWND hwnd, const area *a) {
    for (int row = 0; row < DXV_ROWS; ++row)
        for (int col = 0; col < DXV_COLS; ++col) {
            POINT p;
            p.x = a->x + (int)((col + 0.5) / DXV_COLS * a->w);
            p.y = a->y + (int)((row + 0.5) / DXV_ROWS * a->h);
            if (GetAncestor(WindowFromPoint(p), GA_ROOT) != hwnd) return 1;
        }
    return 0;
}

/* 320 x 180, 24 bit, 173 KB: enough to see what stood there instead */
static void save_crop(const window_view *v, const char *arch, const char *name, const char *method) {
    wchar_t path[MAX_PATH];
    BITMAPFILEHEADER fh = {0};
    BITMAPINFOHEADER ih = {0};
    FILE *f;
    if (!v->p->ok) return;
    swprintf_s(path, MAX_PATH, L"%ls\\%hs-%hs-%hs.bmp", out_dir, arch, name, method);
    if (_wfopen_s(&f, path, L"wb") || !f) return;
    ih.biSize = sizeof(ih);
    ih.biWidth = 320;
    ih.biHeight = -180;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biSizeImage = 320 * 180 * 3;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    for (int y = 0; y < 180; ++y)
        for (int x = 0; x < 320; ++x) {
            const uint32_t c = window_pixel((void *)v, (x + 0.5) / 320, (y + 0.5) / 180);
            const BYTE bgr[3] = {(BYTE)c, (BYTE)(c >> 8), (BYTE)(c >> 16)};
            fwrite(bgr, 3, 1, f);
        }
    fclose(f);
}

/* ---- what the display driver counted (evidence only, no verdict uses it) ---- */
#define RECEIPT_KEY L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\APPL0002\\0\\Device Parameters"
typedef struct { int mpo_ok, blt_ok; LONG set3, two_plane, v2; DWORD blt_calls, blt_refused, blt_pid; } receipts;

static receipts read_receipts(void) {
    static LONG mpo[1024];
    DWORD blt[64];
    DWORD bytes = sizeof(mpo);
    receipts r = {0};
    /* ADMISSION_MPO_RECEIPT version 9: 13 words, 40 reasons, then the Set3 counters */
    if (RegGetValueW(HKEY_LOCAL_MACHINE, RECEIPT_KEY, L"Wom1MpoReceipt", RRF_RT_REG_BINARY, NULL, mpo, &bytes) == ERROR_SUCCESS &&
        bytes >= 60 * sizeof(LONG) && mpo[0] == 9) {
        r.mpo_ok = 1;
        r.set3 = mpo[53];
        r.two_plane = mpo[54];
        r.v2 = mpo[56];
    }
    bytes = sizeof(blt);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, RECEIPT_KEY, L"Wom1G2PresentDdi", RRF_RT_REG_BINARY, NULL, blt, &bytes) == ERROR_SUCCESS &&
        bytes >= 7 * sizeof(DWORD) && blt[0] == 1) {
        r.blt_ok = 1;
        r.blt_calls = blt[1];
        r.blt_refused = blt[2];
        r.blt_pid = blt[5];
    }
    return r;
}

/* ---- one case ---- */
static int child_gone(HANDLE process) { return WaitForSingleObject(process, 0) == WAIT_OBJECT_0; }

static void rest(DWORD ms) { /* waits, but answers messages: the curtain must not be called hung */
    const ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        dxv_pump();
        if (now >= end) return;
        MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(end - now), QS_ALLINPUT);
    }
}

static void take(dxv_method *gdi, dxv_method *dup, unsigned slot, HWND hwnd, uint16_t nonce, int whole_screen, area *client) {
    window_view v;
    dxv_method *m[2];
    const picture *p[2];
    m[0] = gdi; m[1] = dup;
    p[0] = &gdi_picture; p[1] = &dup_picture;
    if (!whole_screen) {
        new_token();
        DwmFlush();
        DwmFlush();
    }
    capture_gdi(&gdi_picture);
    if (use_dup) capture_dup(&dup_picture);
    if (!client_area(hwnd, client)) return;
    for (int i = 0; i < 2; ++i) {
        if (!m[i]->used) continue;
        if (!whole_screen && token_seen(p[i])) m[i]->alive = 1;
        v.p = p[i];
        v.client = *client;
        v.client.x -= curtain_area.x;
        v.client.y -= curtain_area.y;
        if (p[i]->ok) m[i]->sample[slot] = dxv_decode(window_pixel, &v, nonce);
    }
}

/* Full screen hides the curtain: the methods are tried before the test window comes. */
static void check_methods(dxv_method *gdi, dxv_method *dup) {
    for (int i = 0; i < 3; ++i) {
        new_token();
        DwmFlush();
        DwmFlush();
        capture_gdi(&gdi_picture);
        if (token_seen(&gdi_picture)) gdi->alive = 1;
        if (use_dup) {
            capture_dup(&dup_picture);
            if (token_seen(&dup_picture)) dup->alive = 1;
        }
        if (gdi->alive && (!use_dup || dup->alive)) return;
        rest(50);
    }
}

static const char *mode_text(LONG m) {
    static const char *const t[8] = {"none", "composed", "overlay", "composed+overlay", "unknown", "composed+unknown", "overlay+unknown", "mixed"};
    return t[m & 7];
}

static const char *const stage_text[DXV_STAGE_COUNT] = {"start", "window", "load", "device", "check", "shaders", "swapchain",
    "fullscreen", "targets", "draw", "present", "readback", "close", "done"};

/* DXV_ALT_TAB: the curtain is the other program */
static void serve(dxv_shared *s, const dxv_case *c, LONG seen[2]) {
    if (s->focus == 1) {
        SetForegroundWindow(curtain);
        dxv_pump();
        if (GetForegroundWindow() == curtain) InterlockedExchange(&s->focus, 2);
    }
    if (dxv_goes_full(c)) { /* the mode as another process sees it; the child may be told a story */
        DEVMODEW m;
        read_mode(&m);
        if (!seen[0] || m.dmPelsWidth != saved_mode.dmPelsWidth || m.dmPelsHeight != saved_mode.dmPelsHeight) {
            seen[0] = (LONG)m.dmPelsWidth;
            seen[1] = (LONG)m.dmPelsHeight;
        }
    }
    rest(20);
}

/* d3d9-rects-win: each frame is two presents, and between them the window rightly shows
 * halves of two frames. The child stops after the second one until the picture is taken. */
static int two_presents(const dxv_case *c) { return c->special == DXV_RECTS && c->api == DXV_D3D9; }

static void ask_whole_frame(dxv_shared *s, HANDLE process) {
    const ULONGLONG end = GetTickCount64() + 1000;
    InterlockedExchange(&s->hold, 1);
    while (s->hold == 1 && !child_gone(process) && GetTickCount64() < end) rest(5);
    if (s->hold == 2) rest(100); /* the present is queued: the device and the composition finish it */
    else if (!child_gone(process)) say("DXV NOTE no whole frame within a second; this picture may show two frames");
}

static dxv_verdict run_one(const char *label, const dxv_case *c, unsigned arch, uint16_t nonce) {
    const dxv_verdict not_run = {DXV_NOT_RUN, ""};
    const int whole = c->screen != DXV_WINDOWED;
    const int slow = dxv_goes_full(c) || c->special == DXV_RENDER;
    const ULONGLONG limit = (slow ? LONG_CASE_SECONDS : CASE_SECONDS) * 1000ull, start = (slow ? LONG_START_SECONDS : START_SECONDS) * 1000ull;
    LONG seen[2] = {0, 0};
    const ULONGLONG begin = GetTickCount64();
    const char *arch_name = dxv_arch_name(arch);
    wchar_t command[1024], exe[MAX_PATH], map_name[64];
    HANDLE map;
    dxv_shared *s;
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION pi = {0};
    dxv_evidence e;
    dxv_verdict v;
    area client = {0};
    HWND hwnd = NULL;
    DWORD exit_code = STILL_ACTIVE;
    receipts before, after;
    int restored;
    char gdi_text[96] = "", dup_text[32] = "off";
    memset(&e, 0, sizeof(e));
    e.c = c;
    e.gdi.used = 1;
    e.dup.used = use_dup;
    memset(&dup_picture.ok, 0, sizeof(dup_picture.ok));
    swprintf_s(exe, MAX_PATH, L"%ls\\agx_dx_visible_%hs.exe", own_dir, arch_name);
    swprintf_s(map_name, 64, L"Local\\DxVisible-%lu-%u", GetCurrentProcessId(), nonce);
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(dxv_shared), map_name);
    s = map ? (dxv_shared *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(dxv_shared)) : NULL;
    if (!s || !raise_curtain(whole)) {
        say("DXV %s %s %s NOT_RUN reason=runner-setup-failed-%lu", label, arch_name, c->name, GetLastError());
        drop_curtain();
        if (s) UnmapViewOfFile((void *)s);
        if (map) CloseHandle(map);
        return not_run;
    }
    memset((void *)s, 0, sizeof(*s));
    s->magic = (LONG)DXV_MAGIC;
    s->bytes = (LONG)sizeof(*s);
    rest(100);
    if (whole) check_methods(&e.gdi, &e.dup);
    before = read_receipts();
    swprintf_s(command, 1024, L"\"%ls\" child --case %hs --nonce %u --map %ls --parent %lu --watchdog %d --x %d --y %d --width %d --height %d --fault %d",
               exe, c->name, nonce, map_name, GetCurrentProcessId(), (int)(limit / 1000),
               whole ? 0 : curtain_area.x + MARGIN, whole ? 0 : curtain_area.y + 60, whole ? screen_area.w : TEST_W, whole ? screen_area.h : TEST_H, fault);
    si.cb = sizeof(si);
    if (!CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, out_dir, &si, &pi)) {
        say("DXV %s %s %s NOT_RUN reason=program-does-not-start-%lu", label, arch_name, c->name, GetLastError());
        drop_curtain();
        UnmapViewOfFile((void *)s);
        CloseHandle(map);
        return not_run;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    AllowSetForegroundWindow(pi.dwProcessId);
    ResumeThread(pi.hThread);

    /* phase 0: until the picture has been presented for a while, nobody captures */
    while (!child_gone(pi.hProcess) && s->presents < 10 && GetTickCount64() - begin < start) serve(s, c, seen);
    if (!child_gone(pi.hProcess) && s->presents >= 10) {
        rest(400);
        if (dxv_goes_full(c) && !whole) { /* a smaller desktop may have pushed the curtain about */
            SetWindowPos(curtain, NULL, curtain_area.x, curtain_area.y, curtain_area.w, curtain_area.h, SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(curtain, NULL, FALSE);
            UpdateWindow(curtain);
        }
        hwnd = (HWND)(ULONG_PTR)s->hwnd;
        if (client_area(hwnd, &client)) e.covered = covered(hwnd, &client);
        InterlockedExchange(&s->phase, 1);
        for (unsigned i = 0; i < DXV_SAMPLES && !child_gone(pi.hProcess); ++i) {
            rest(i ? 120 : 60);
            if (two_presents(c)) ask_whole_frame(s, pi.hProcess);
            take(&e.gdi, &e.dup, i, hwnd, nonce, whole, &client);
            InterlockedExchange(&s->hold, 0);
        }
        if (client.w && covered(hwnd, &client)) e.covered = 1;
        e.presents = (uint32_t)s->presents;
    }
    /* phase 2: the child reads its own frame, closes and ends */
    InterlockedExchange(&s->phase, 2);
    while (!child_gone(pi.hProcess) && GetTickCount64() - begin < limit) serve(s, c, seen);
    if (!child_gone(pi.hProcess)) {
        e.child = DXV_CHILD_HUNG;
        TerminateProcess(pi.hProcess, DXV_EXIT_WATCHDOG);
        WaitForSingleObject(pi.hProcess, 3000);
    }
    GetExitCodeProcess(pi.hProcess, &exit_code);
    if (e.child == DXV_CHILD_OK) {
        if (exit_code == DXV_EXIT_WATCHDOG) e.child = DXV_CHILD_HUNG;
        else if (exit_code == DXV_EXIT_REFUSED) e.child = DXV_CHILD_REFUSED;
        else if (exit_code) e.child = DXV_CHILD_CRASHED;
    }
    after = read_receipts();
    e.software_adapter = s->software != 0;
    e.compared = s->compared;
    if (c->size && c->special != DXV_ANY_MODE)
        e.other_mode = seen[0] != (LONG)(c->size >> 16) || seen[1] != (LONG)(c->size & 0xFFFFu);
    e.mode_before = (uint32_t)s->mode[0];
    e.mode_during = (uint32_t)s->mode[1];
    v = dxv_judge(&e);

    if (e.presents && !e.covered && (v.code == DXV_INVISIBLE || v.code == DXV_NOT_PROVABLE || verbose_crops)) {
        window_view view;
        view.client = client;
        view.client.x -= curtain_area.x;
        view.client.y -= curtain_area.y;
        view.p = &gdi_picture;
        save_crop(&view, arch_name, c->name, "gdi");
        view.p = &dup_picture;
        if (use_dup) save_crop(&view, arch_name, c->name, "dup");
    }
    drop_curtain();
    restored = restore_mode();
    for (unsigned i = 0; i < DXV_SAMPLES; ++i) {
        char one[24];
        const dxv_decoded *d = &e.gdi.sample[i];
        if (d->pic == DXV_PIC_VALID) snprintf(one, sizeof(one), "%s%u", i ? "," : "", d->counter);
        else snprintf(one, sizeof(one), "%s%s", i ? "," : "", dxv_pic_name(d->pic));
        strncat_s(gdi_text, sizeof(gdi_text), one, _TRUNCATE);
    }
    if (use_dup) snprintf(dup_text, sizeof(dup_text), "%s%s", e.dup.alive ? "" : "dead-", dxv_pic_name(e.dup.sample[DXV_SAMPLES - 1].pic));
    say("DXV %s %s %s %s hr=0x%08lx reason=%s stage=%s presents=%ld occluded=%ld gdi=%s%s dup=%s path=%s/%s own-frame=%s ms=%llu",
        label, arch_name, c->name, dxv_verdict_name(v.code),
        (unsigned long)(e.child == DXV_CHILD_CRASHED ? exit_code : (DWORD)s->hr), v.reason,
        stage_text[(unsigned)s->stage < DXV_STAGE_COUNT ? s->stage : 0], s->presents, s->occluded, e.gdi.alive || !e.presents ? "" : "dead-",
        gdi_text, dup_text, mode_text(s->mode[0]), mode_text(s->mode[1]),
        FAILED((HRESULT)s->readback_hr) ? "failed" : dxv_pic_name((dxv_pic)s->readback), GetTickCount64() - begin);
    say("DXV DETAIL %s %s adapter=\"%s\" vendor=%08lx size=%ldx%ld resets=%ld fullscreen=%ld stats-hr=0x%08lx frame-count=%ld refresh-count=%ld"
        " full-mode=%ldx%ld full-mode-of-the-process=%ldx%ld lost=%ld hdr10=%s own-frame-hr=0x%08lx kernel-flips=%s%ld kernel-two-plane=%ld kernel-blt=%s mode-restored=%d",
        arch_name, c->name, s->adapter, (unsigned long)s->vendor, s->width, s->height, s->resets, s->fullscreen, (unsigned long)s->stats_hr,
        s->stats_count ? s->present_count_last - s->present_count_first : 0L, s->stats_count ? s->refresh_last - s->refresh_first : 0L,
        seen[0], seen[1], s->full_mode[0], s->full_mode[1], s->lost, s->hdr10 == 1 ? "no" : s->hdr10 ? "yes" : "not-asked",
        (unsigned long)s->readback_hr, after.mpo_ok && before.mpo_ok ? "" : "no-receipt-", after.set3 - before.set3,
        after.two_plane - before.two_plane,
        after.blt_ok && (!before.blt_ok || after.blt_calls != before.blt_calls) ? (after.blt_pid == pi.dwProcessId ? "this-process" : "other-process") : "none",
        restored);
    if (s->tiles[0]) {
        s->tiles[sizeof(s->tiles) - 1] = 0;
        say("DXV TILES %s %s %s", arch_name, c->name, s->tiles);
    }
    if (s->modes[0]) {
        s->modes[sizeof(s->modes) - 1] = 0;
        say("DXV MODES %s %s%s", arch_name, c->name, s->modes);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    UnmapViewOfFile((void *)s);
    CloseHandle(map);
    return v;
}

#if defined(_M_ARM64)
#define OWN_ARCH DXV_ARM64
#elif defined(_M_X64)
#define OWN_ARCH DXV_X64
#else
#define OWN_ARCH DXV_X86
#endif

/* The suite proves its own eyes first. 1 = the results of this run count. */
static int controls_hold(void) {
    static const struct { int fault; dxv_verdict_code code; const char *reason; } want[3] = {
        {0, DXV_PASS, "counter-advances"}, {4, DXV_INVISIBLE, "frozen"}, {5, DXV_INVISIBLE, "transparent"}};
    const int chosen = fault;
    int good = 1;
    for (int i = 0; i < 3; ++i) {
        dxv_verdict v;
        fault = want[i].fault;
        v = run_one("CONTROL", dxv_find_case("control-gdi-win"), OWN_ARCH, (uint16_t)(0x5A00 + i));
        if (v.code != want[i].code || strcmp(v.reason, want[i].reason)) {
            good = 0;
            say("DXV CONTROL_FAIL wanted %s %s, got %s %s", dxv_verdict_name(want[i].code), want[i].reason, dxv_verdict_name(v.code), v.reason);
        }
        rest(100);
    }
    fault = chosen;
    return good;
}

/* ---- command line ---- */
static const wchar_t *option(int argc, wchar_t **argv, const wchar_t *name) {
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], name)) return argv[i + 1];
    return NULL;
}

static int flag(int argc, wchar_t **argv, const wchar_t *name) {
    for (int i = 0; i < argc; ++i)
        if (!wcscmp(argv[i], name)) return 1;
    return 0;
}

static int runner_main(int argc, wchar_t **argv) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    const wchar_t *w = option(argc, argv, L"--set");
    char set[16] = "smoke", only[64] = "", exclude[256] = "";
    unsigned archs = 0, counts[DXV_VERDICTS] = {0}, skipped = 0;
    int seconds, code;
    const char *problem;
    wchar_t path[MAX_PATH + 32];
    const ULONGLONG begin = GetTickCount64();
    SYSTEMTIME t;
    if (w) WideCharToMultiByte(CP_ACP, 0, w, -1, set, sizeof(set), NULL, NULL);
    if ((w = option(argc, argv, L"--case")) != NULL) WideCharToMultiByte(CP_ACP, 0, w, -1, only, sizeof(only), NULL, NULL);
    if (!dxv_is_set(set) || (only[0] && !dxv_find_case(only))) {
        puts("DXV USAGE unknown set or case");
        return 2;
    }
    w = option(argc, argv, L"--arch");
    if (!w || wcsstr(w, L"x86")) archs |= DXV_X86;
    if (!w || wcsstr(w, L"x64")) archs |= DXV_X64;
    if (!w || wcsstr(w, L"arm64")) archs |= DXV_ARM64;
    if (flag(argc, argv, L"--exclude")) {
        w = option(argc, argv, L"--exclude");
        if (only[0] || !w || !WideCharToMultiByte(CP_ACP, 0, w, -1, exclude, sizeof(exclude), NULL, NULL) ||
            !dxv_patterns_hit(exclude, set, archs)) {
            puts("DXV USAGE --exclude: a pattern matches no case of this set and architecture (not with --case)");
            return 2;
        }
    }
    w = option(argc, argv, L"--deadline");
    seconds = w ? _wtoi(w) : !strcmp(set, "smoke") && !only[0] ? 120 : 1200;
    use_dup = flag(argc, argv, L"--dup");
    allow_wer = flag(argc, argv, L"--wer");
    verbose_crops = flag(argc, argv, L"--crops");
    /* for the build machine: runs without a visible desktop, see the exit code */
    mechanics = flag(argc, argv, L"--mechanics");
    w = option(argc, argv, L"--fault");
    fault = mechanics && w ? _wtoi(w) : 0;
    GetModuleFileNameW(NULL, own_dir, MAX_PATH);
    if (wcsrchr(own_dir, L'\\')) *wcsrchr(own_dir, L'\\') = 0;
    w = option(argc, argv, L"--out");
    if (!w || !GetFullPathNameW(w, MAX_PATH, out_dir, NULL)) wcscpy_s(out_dir, MAX_PATH, own_dir);
    CreateDirectoryW(out_dir, NULL);
    swprintf_s(path, MAX_PATH + 32, L"%ls\\dx-visible.txt", out_dir);
    (void)_wfopen_s(&results, path, L"w");
    GetSystemTime(&t);
    say("DXV BEGIN set=%s case=%s duplication=%d deadline=%d utc=%04d-%02d-%02dT%02d:%02d:%02dZ", set, only[0] ? only : "all", use_dup, seconds,
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    problem = session_problem();
    if (problem && mechanics) {
        say("DXV NOTE mechanics only, no statement about any picture: %s", problem);
        problem = NULL;
    }
    if (problem) {
        say("DXV REFUSED_TO_RUN %s", problem);
        return 2;
    }
    read_mode(&saved_mode);
    say("DXV DISPLAY %lux%lu %lu bit %lu Hz", saved_mode.dmPelsWidth, saved_mode.dmPelsHeight, saved_mode.dmBitsPerPel, saved_mode.dmDisplayFrequency);
    job = CreateJobObjectW(NULL, NULL);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    deadline = begin + (ULONGLONG)seconds * 1000u;
    CloseHandle(CreateThread(NULL, 0, runner_watchdog, NULL, 0, NULL));
    SetConsoleCtrlHandler(on_console, TRUE);
    if (!allow_wer) SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); /* inherited: a crash must not leave a dialog */
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); /* ends with this process */
    if (use_dup) dup_open();
    token = (BYTE)GetTickCount();
    if (!controls_hold() && !mechanics) {
        restore_mode();
        say("DXV VOID the controls of the suite do not hold, no case was run");
        say("DXV END");
        fclose(results);
        results = NULL;
        TerminateProcess(GetCurrentProcess(), 2);
    }
    for (unsigned arch = DXV_X86; arch <= DXV_ARM64; arch <<= 1)
        for (unsigned i = 0; i < dxv_case_count; ++i) {
            const dxv_case *c = &dxv_cases[i];
            if (!(archs & arch) || (only[0] ? strcmp(only, c->name) || !(c->archs & arch) : !dxv_in_set(c, set, arch))) continue;
            if (exclude[0] && dxv_matches(c->name, exclude)) {
                say("DXV SKIPPED %s %s reason=excluded", dxv_arch_name(arch), c->name);
                ++skipped;
                continue;
            }
            if (GetTickCount64() + (dxv_goes_full(c) ? 12000 : 6000) > deadline) {
                say("DXV RESULT %s %s NOT_RUN reason=deadline", dxv_arch_name(arch), c->name);
                ++counts[DXV_NOT_RUN];
                continue;
            }
            if (!mechanics && (problem = session_problem()) != NULL) {
                say("DXV RESULT %s %s NOT_RUN reason=%s", dxv_arch_name(arch), c->name, problem);
                ++counts[DXV_NOT_RUN];
                continue;
            }
            /* a new nonce for each case: an old picture is never taken for a new one */
            ++counts[run_one("RESULT", c, arch, (uint16_t)(((GetTickCount() >> 4) & 0x3Fu) << 10 | ((i << 2 | (arch >> 1)) & 0x3FFu))).code];
            rest(150);
        }
    code = mechanics ? 5 : dxv_exit_code(counts); /* a mechanics run is never a result */
    say("DXV SUMMARY pass=%u invisible=%u refused=%u crash=%u not-provable=%u not-run=%u wrong=%u skipped=%u mode-restored=%d seconds=%llu exit=%d",
        counts[DXV_PASS], counts[DXV_INVISIBLE], counts[DXV_REFUSED], counts[DXV_CRASH], counts[DXV_NOT_PROVABLE], counts[DXV_NOT_RUN], counts[DXV_WRONG],
        skipped, restore_mode(), (GetTickCount64() - begin) / 1000, code);
    say("DXV END");
    fclose(results);
    results = NULL;
    TerminateProcess(GetCurrentProcess(), (UINT)code); /* no driver unload code after the verdict */
    return code;
}

int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 && !wcscmp(argv[1], L"child")) return dxv_child_main(argc, argv);
    if (argc > 1 && !wcscmp(argv[1], L"offline")) return dxv_offline_main(argc, argv);
    if (argc > 1 && !wcscmp(argv[1], L"video-peer")) return dxv_video_peer_main(argc, argv);
    if (argc > 1 && !wcscmp(argv[1], L"list")) {
        for (unsigned i = 0; i < dxv_case_count; ++i)
            printf("%s smoke=%u full=%u extra=%u games=%u\n", dxv_cases[i].name, dxv_cases[i].smoke_archs,
                   dxv_cases[i].extra || dxv_cases[i].games ? 0 : dxv_cases[i].archs, dxv_cases[i].extra, dxv_cases[i].games);
        return 0;
    }
    if (argc > 1 && !wcscmp(argv[1], L"run")) return runner_main(argc, argv);
    puts("agx_dx_visible run [--set smoke|games|full|extra] [--case NAME] [--exclude PATTERN,...] [--arch x86,x64,arm64] [--out DIR] [--dup] [--crops] [--wer] [--deadline S]\n"
         "agx_dx_visible list\n"
         "exit: 0 all PASS, 1 a failure or a case not run, 2 refused to run or the controls failed, 3 only NOT_PROVABLE beside PASS, 4 aborted by the watchdog");
    return 2;
}
