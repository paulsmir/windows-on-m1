/* dx-visible, the test process: one window, one device, one case. It draws the
 * counting picture until the runner says stop. It judges nothing about its own
 * visibility; it only reads back its last frame, so that a wrong drawing can be
 * told from a lost present. */
#include "dxv_shared.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <dxgi.h>

HMODULE dxv_load(const wchar_t *name) { return LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); }

void dxv_adapter(dxv_context *x, const char *name, DWORD vendor, DWORD device, int software) {
    strncpy_s(x->s->adapter, sizeof(x->s->adapter), name, _TRUNCATE);
    InterlockedExchange(&x->s->vendor, (LONG)vendor);
    InterlockedExchange(&x->s->device, (LONG)device);
    if (software || vendor == 0x1414u || strstr(name, "Basic Render") || strstr(name, "GDI Generic"))
        InterlockedExchange(&x->s->software, 1);
}

void dxv_count_stats(dxv_context *x, HRESULT hr, UINT presents, UINT refreshes) {
    x->s->stats_hr = (LONG)hr;
    if (FAILED(hr)) return;
    if (!x->s->stats_count) {
        x->s->present_count_first = (LONG)presents;
        x->s->refresh_first = (LONG)refreshes;
    }
    x->s->present_count_last = (LONG)presents;
    x->s->refresh_last = (LONG)refreshes;
    ++x->s->stats_count;
}

void dxv_pump(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void dxv_foreground(HWND hwnd) {
    /* the runner allowed it (AllowSetForegroundWindow); the Alt tap is the
     * fallback the existing full screen probe uses */
    if (SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    keybd_event(VK_MENU, 0, 0, 0);
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    SetForegroundWindow(hwnd);
    dxv_pump();
}

void dxv_wait(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    do {
        dxv_pump();
        Sleep(10);
    } while (GetTickCount64() < end);
}

void dxv_focus_away(dxv_context *x) {
    if (x->offline) return;
    AllowSetForegroundWindow(ASFW_ANY);
    InterlockedExchange(&x->s->focus, 1);
    for (int i = 0; i < 150 && x->s->focus == 1; ++i) dxv_wait(10);
    dxv_wait(300);
}

void dxv_focus_back(dxv_context *x) {
    if (x->offline) return;
    InterlockedExchange(&x->s->focus, 3);
    if (IsIconic(x->hwnd)) ShowWindow(x->hwnd, SW_RESTORE);
    dxv_foreground(x->hwnd);
    dxv_wait(200);
}

void dxv_note_mode(dxv_context *x) {
    DEVMODEW m;
    memset(&m, 0, sizeof(m));
    m.dmSize = sizeof(m);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &m)) return;
    x->s->full_mode[0] = (LONG)m.dmPelsWidth;
    x->s->full_mode[1] = (LONG)m.dmPelsHeight;
}

void dxv_mode_word(dxv_context *x, const char *format, ...) {
    const size_t used = strnlen_s(x->s->modes, sizeof(x->s->modes));
    va_list list;
    if (used + 1 >= sizeof(x->s->modes)) return;
    va_start(list, format);
    _vsnprintf_s(x->s->modes + used, sizeof(x->s->modes) - used, _TRUNCATE, format, list);
    va_end(list);
}

/* The runner photographs a frame which takes two presents only when both are done. */
static void hold_frame(dxv_context *x) {
    const ULONGLONG end = GetTickCount64() + 1500;
    if (InterlockedCompareExchange(&x->s->hold, 2, 1) != 1) return;
    while (x->s->hold == 2 && x->s->phase < 2 && GetTickCount64() < end) {
        dxv_pump();
        Sleep(2);
    }
}

void dxv_window_back(dxv_context *x) {
    if (IsIconic(x->hwnd)) ShowWindow(x->hwnd, SW_RESTORE);
    SetWindowLongW(x->hwnd, GWL_STYLE, x->style | WS_VISIBLE);
    SetWindowPos(x->hwnd, HWND_TOPMOST, x->place.left, x->place.top, x->place.right - x->place.left, x->place.bottom - x->place.top,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    dxv_foreground(x->hwnd);
    dxv_pump();
}

void dxv_full_size(const dxv_case *c, UINT *width, UINT *height) {
    if (!c->size) return;
    *width = c->size >> 16;
    *height = c->size & 0xFFFFu;
}

int dxv_goes_full(const dxv_case *c) {
    return c->screen == DXV_EXCLUSIVE || (c->special & (DXV_TOGGLE | DXV_ALT_TAB | DXV_ALT_ENTER)) != 0;
}

void dxv_raster(const dxv_context *x, void *bits, size_t pitch, UINT width, UINT height, int swap) {
    const uint32_t alpha = 0xFF000000u;
    for (UINT y = 0; y < height; ++y)
        for (UINT i = 0; i < width; ++i) ((uint32_t *)((BYTE *)bits + y * pitch))[i] = alpha | DXV_RGB_CLEAR; /* grey: no order */
    for (unsigned n = 0; n + 2 < x->vertex_count; n += 3) {
        const dxv_vertex *v = &x->vertices[n];
        float px[3], py[3], left = 1e9f, top = 1e9f, right = 0, bottom = 0;
        const uint32_t c = alpha | (swap ? (v->rgb & 255) << 16 | (v->rgb & 0xFF00) | v->rgb >> 16 : v->rgb);
        for (int k = 0; k < 3; ++k) {
            px[k] = v[k].x * (float)width; py[k] = v[k].y * (float)height;
            if (px[k] < left) left = px[k];
            if (px[k] > right) right = px[k];
            if (py[k] < top) top = py[k];
            if (py[k] > bottom) bottom = py[k];
        }
        for (UINT y = (UINT)top; y < height && (float)y < bottom; ++y)
            for (UINT i = (UINT)left; i < width && (float)i < right; ++i) {
                const float cx = (float)i + 0.5f, cy = (float)y + 0.5f;
                int inside = 1;
                for (int k = 0; k < 3 && inside; ++k) {
                    const int m = (k + 1) % 3;
                    inside = (px[m] - px[k]) * (cy - py[k]) - (py[m] - py[k]) * (cx - px[k]) >= 0.0f;
                }
                if (inside) ((uint32_t *)((BYTE *)bits + y * pitch))[i] = c;
            }
    }
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_SETCURSOR) { SetCursor(NULL); return TRUE; }
    return DefWindowProcW(hwnd, msg, w, l);
}

static uint32_t read_pixel(void *user, double nx, double ny) {
    const dxv_context *x = (const dxv_context *)user;
    UINT px = (UINT)((x->view[0] + nx * x->view[2]) * x->width), py = (UINT)((x->view[1] + ny * x->view[3]) * x->height);
    if (px >= x->width) px = x->width - 1;
    if (py >= x->height) py = x->height - 1;
    return x->pixels[(size_t)py * x->width + px];
}

static HANDLE parent_process;

static DWORD WINAPI watchdog(void *seconds) {
    /* ends the process when the runner dies, or when the case takes too long */
    const DWORD ms = (DWORD)(ULONG_PTR)seconds * 1000u;
    const DWORD r = parent_process ? WaitForSingleObject(parent_process, ms) : (Sleep(ms), WAIT_TIMEOUT);
    TerminateProcess(GetCurrentProcess(), r == WAIT_OBJECT_0 ? DXV_EXIT_ORPHAN : DXV_EXIT_WATCHDOG);
    return 0;
}

static HRESULT make_window(dxv_context *x, int left, int top) {
    WNDCLASSW wc = {0};
    RECT r;
    /* a game window has a frame; a borderless or exclusive one has not */
    const DWORD style = x->c->screen == DXV_WINDOWED ? (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX) : WS_POPUP;
    wc.style = x->c->api == DXV_GL ? CS_OWNDC : 0; /* CS_OWNDC and WS_EX_LAYERED (the control) exclude each other */
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"DxVisibleTest";
    RegisterClassW(&wc);
    SetRect(&r, left, top, left + (int)x->width, top + (int)x->height);
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, GetDpiForSystem());
    x->hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"dx-visible", style, r.left, r.top,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (!x->hwnd) return HRESULT_FROM_WIN32(GetLastError());
    x->place = r;
    x->style = (LONG)style;
    ShowWindow(x->hwnd, SW_SHOW);
    dxv_foreground(x->hwnd);
    dxv_pump();
    GetClientRect(x->hwnd, &r);
    x->width = (UINT)r.right;
    x->height = (UINT)r.bottom;
    x->s->width = r.right;
    x->s->height = r.bottom;
    InterlockedExchange64(&x->s->hwnd, (LONG64)(ULONG_PTR)x->hwnd);
    return x->width && x->height ? S_OK : E_UNEXPECTED;
}

HWND dxv_second_window(dxv_context *x) {
    if (!x->second) x->second = CreateWindowExW(0, L"DxVisibleTest", L"dx-visible second", WS_POPUP, 0, 0, 640, 360, NULL, NULL,
                                                GetModuleHandleW(NULL), NULL); /* never shown */
    return x->second;
}

static HRESULT run_case(dxv_context *x, int left, int top, int offline_frames) {
    const dxv_module *m = x->c->api == DXV_D3D9 || x->c->api == DXV_D3D9EX ? &dxv_module_d3d9 : x->c->api == DXV_D3D8 ? &dxv_module_d3d8
                        : x->c->api == DXV_GL ? &dxv_module_gl : x->c->api == DXV_GDI ? &dxv_module_gdi : &dxv_module_dxgi;
    HRESULT hr;
    LONG phase;
    uint16_t counter = 0;
    x->view[2] = x->view[3] = 1.0f;
    if (x->c->special == DXV_RENDER) {
        hr = !strncmp(x->c->name, "next-", 5) ? dxv_next(x) : !strncmp(x->c->name, "video-", 6) ? dxv_video(x)
           : !strncmp(x->c->name, "share-", 6) ? dxv_share(x) : !strncmp(x->c->name, "overlay-", 8) ? dxv_overlay9(x) : dxv_render(x);
        x->s->hr = (LONG)hr;
        if (SUCCEEDED(hr)) dxv_stage_set(x, DXV_STAGE_DONE);
        return hr;
    }
    dxv_stage_set(x, DXV_STAGE_WINDOW);
    hr = make_window(x, left, top);
    if (x->c->special == DXV_SMALL_BACK) {
        x->width = x->width * 3 / 4;
        x->height = x->height * 3 / 4;
    }
    if (SUCCEEDED(hr)) hr = m->open(x);
    while (SUCCEEDED(hr) && (phase = x->s->phase) < 2 && !(offline_frames && counter >= offline_frames)) {
        if (x->fault != 4 || counter < 5) ++counter;
        x->vertex_count = dxv_build(counter, x->nonce, x->vertices);
        dxv_stage_set(x, DXV_STAGE_DRAW);
        hr = m->draw(x);
        if (FAILED(hr)) break;
        dxv_stage_set(x, DXV_STAGE_PRESENT);
        hr = m->present(x);
        if (FAILED(hr)) { ++x->s->present_failures; break; }
        InterlockedExchange(&x->s->counter, counter);
        InterlockedIncrement(&x->s->presents);
        if (hr != S_OK) { /* DXGI_STATUS_OCCLUDED, S_PRESENT_OCCLUDED: accepted, not shown, and not paced */
            ++x->s->occluded;
            Sleep(15);
        }
        m->stats(x, phase);
        dxv_pump();
        hold_frame(x);
        if (counter == 5 && x->fault == 1) *(volatile int *)(ULONG_PTR)16 = 1;
        if (counter == 5 && x->fault == 2) Sleep(INFINITE);
        if (counter == 5 && x->fault == 3) hr = DXGI_ERROR_INVALID_CALL;
    }
    if (SUCCEEDED(hr)) {
        HRESULT rb;
        x->vertex_count = dxv_build((uint16_t)(counter + 1), x->nonce, x->vertices);
        dxv_stage_set(x, DXV_STAGE_READBACK);
        x->pixels = (uint32_t *)calloc((size_t)x->width * x->height, sizeof(uint32_t));
        rb = x->pixels ? m->draw(x) : E_OUTOFMEMORY;
        if (SUCCEEDED(rb)) rb = m->readback(x);
        x->s->readback_hr = (LONG)rb;
        if (SUCCEEDED(rb)) x->s->readback = (LONG)dxv_decode(read_pixel, x, x->nonce).pic;
    } else {
        x->s->hr = (LONG)hr; /* the stage stays where it failed */
    }
    {
        const LONG failed_stage = x->s->stage;
        if (SUCCEEDED(hr)) dxv_stage_set(x, DXV_STAGE_CLOSE);
        m->close(x);
        if (x->second) DestroyWindow(x->second);
        if (x->hwnd) DestroyWindow(x->hwnd);
        dxv_stage_set(x, SUCCEEDED(hr) ? DXV_STAGE_DONE : (dxv_stage)failed_stage);
    }
    free(x->pixels);
    return hr;
}

static const wchar_t *option(int argc, wchar_t **argv, const wchar_t *name) {
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], name)) return argv[i + 1];
    return NULL;
}

static int number(int argc, wchar_t **argv, const wchar_t *name, int fallback) {
    const wchar_t *v = option(argc, argv, name);
    return v ? _wtoi(v) : fallback;
}

static const dxv_case *case_option(int argc, wchar_t **argv) {
    char name[64] = "";
    const wchar_t *v = option(argc, argv, L"--case");
    if (v) WideCharToMultiByte(CP_ACP, 0, v, -1, name, sizeof(name), NULL, NULL);
    return dxv_find_case(name);
}

int dxv_child_main(int argc, wchar_t **argv) {
    static dxv_context x;
    const wchar_t *map_name = option(argc, argv, L"--map");
    HANDLE map = map_name ? OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, map_name) : NULL;
    x.s = map ? (dxv_shared *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(dxv_shared)) : NULL;
    x.c = case_option(argc, argv);
    if (!x.s || !x.c || x.s->magic != (LONG)DXV_MAGIC || x.s->bytes != (LONG)sizeof(dxv_shared)) return 3;
    parent_process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)number(argc, argv, L"--parent", 0));
    CloseHandle(CreateThread(NULL, 0, watchdog, (void *)(ULONG_PTR)number(argc, argv, L"--watchdog", 15), 0, NULL));
    x.nonce = (uint16_t)number(argc, argv, L"--nonce", 1);
    x.fault = number(argc, argv, L"--fault", 0);
    x.width = (UINT)number(argc, argv, L"--width", 1280);
    x.height = (UINT)number(argc, argv, L"--height", 720);
    return FAILED(run_case(&x, number(argc, argv, L"--x", 0), number(argc, argv, L"--y", 0), 0)) ? DXV_EXIT_REFUSED : 0;
}

/* Without a runner and without a screen: does the case draw what it should?
 * For the build machine; it says nothing about visibility. */
int dxv_offline_main(int argc, wchar_t **argv) {
    static dxv_context x;
    static dxv_shared s;
    x.s = &s;
    x.c = case_option(argc, argv);
    if (!x.c) return 3;
    CloseHandle(CreateThread(NULL, 0, watchdog, (void *)(ULONG_PTR)60, 0, NULL));
    x.nonce = 0xA35C;
    x.offline = 1;
    x.width = 1280;
    x.height = 720;
    (void)run_case(&x, 0, 0, 20);
    if (x.c->special == DXV_RENDER) {
        printf("DXV OFFLINE %s hr=0x%08lx stage=%ld compared=%ld %s adapter=\"%s\"\n", x.c->name, (unsigned long)s.hr, s.stage, s.compared, s.tiles, s.adapter);
        return s.compared == 1 ? 0 : 1;
    }
    printf("DXV OFFLINE %s hr=0x%08lx stage=%ld presents=%ld occluded=%ld own-frame=%s own-frame-hr=0x%08lx software=%ld adapter=\"%s\"\n",
           x.c->name, (unsigned long)s.hr, s.stage, s.presents, s.occluded, dxv_pic_name((dxv_pic)s.readback),
           (unsigned long)s.readback_hr, s.software, s.adapter);
    return s.readback == DXV_PIC_VALID ? 0 : 1;
}
