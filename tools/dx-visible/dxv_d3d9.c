/* dx-visible: Direct3D 9 and 9Ex. No shaders: pre-transformed coloured
 * vertices, as the existing agx_d3d9_probe.c draws them. */
#define COBJMACROS
#define INITGUID
#include "dxv_shared.h"
#include "dxv_render.h"
#include <d3d9.h>

typedef struct { float x, y, z, rhw; D3DCOLOR color; } vertex9;
static struct {
    IDirect3D9 *d3d;
    IDirect3D9Ex *d3dex;
    IDirect3DDevice9 *device;
    IDirect3DDevice9Ex *deviceex;
    D3DPRESENT_PARAMETERS pp;
    IDirect3DSwapChain9 *extra;  /* DXV_TWO_CHAINS: ours; the device's own chain has the second window */
    D3DDISPLAYMODEEX modeex;
    vertex9 v[DXV_MAX_VERTICES];
} g;

/* The display mode of a full-screen game: its own size if the adapter lists it, as games check it. */
static HRESULT pick_mode(dxv_context *x, D3DDISPLAYMODE *mode) {
    UINT w = mode->Width, h = mode->Height, count, best = 0;
    dxv_full_size(x->c, &w, &h);
    if (w == mode->Width && h == mode->Height) return S_OK;
    count = IDirect3D9_GetAdapterModeCount(g.d3d, D3DADAPTER_DEFAULT, mode->Format);
    for (UINT i = 0; i < count; ++i) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(IDirect3D9_EnumAdapterModes(g.d3d, D3DADAPTER_DEFAULT, mode->Format, i, &m)) && m.Width == w && m.Height == h &&
            m.RefreshRate >= best) {
            best = m.RefreshRate;
            *mode = m;
        }
    }
    return best ? S_OK : D3DERR_NOTAVAILABLE;
}

/* The exclusive R5G6B5 cases: what the runtime lists, whether the case passes or not. */
static void note_modes9(dxv_context *x) {
    static const struct { D3DFORMAT format; const char *name; } all[] = {
        {D3DFMT_X8R8G8B8, "x8r8g8b8"}, {D3DFMT_X1R5G5B5, "x1r5g5b5"}, {D3DFMT_R5G6B5, "r5g6b5"}};
    for (unsigned f = 0; f < ARRAYSIZE(all); ++f) {
        const UINT count = IDirect3D9_GetAdapterModeCount(g.d3d, D3DADAPTER_DEFAULT, all[f].format);
        dxv_mode_word(x, " %s=%u", all[f].name, count);
        for (UINT i = 0; i < count && all[f].format == D3DFMT_R5G6B5; ++i) {
            D3DDISPLAYMODE m;
            const HRESULT hr = IDirect3D9_EnumAdapterModes(g.d3d, D3DADAPTER_DEFAULT, all[f].format, i, &m);
            if (FAILED(hr)) dxv_mode_word(x, "%c0x%08lx", i ? ',' : ':', (unsigned long)hr);
            else dxv_mode_word(x, "%c%ux%u@%u", i ? ',' : ':', m.Width, m.Height, m.RefreshRate);
        }
    }
}

static HRESULT failed9(dxv_context *x, const char *call, HRESULT hr) {
    if (x->s->modes[0] && FAILED(hr)) dxv_mode_word(x, " failed-call=%s", call);
    return hr;
}

/* A window whose back buffer format is refused before a device exists: which
 * question says no, and what the same runtime says for Microsoft's software
 * renderer. The same answer there: not a matter of this driver. */
static void note_refused_format(dxv_context *x, HMODULE dll, D3DFORMAT display, D3DFORMAT format) {
    IDirect3D9 *warp = NULL;
    const HRESULT opened = open_nine(x, dll, TRUE, &warp);
    if (FAILED(opened)) dxv_mode_word(x, " reference=0x%08lx", (unsigned long)opened);
    for (int i = 0; i < 2; ++i) {
        IDirect3D9 *d = i ? warp : g.d3d;
        if (!d) continue;
        dxv_mode_word(x, " %s:type=0x%08lx,target=0x%08lx,convert=0x%08lx,r5g6b5=0x%08lx", i ? "reference" : "adapter",
                      (unsigned long)IDirect3D9_CheckDeviceType(d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display, format, TRUE),
                      (unsigned long)IDirect3D9_CheckDeviceFormat(d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display, D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, format),
                      (unsigned long)IDirect3D9_CheckDeviceFormatConversion(d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, format, display),
                      (unsigned long)IDirect3D9_CheckDeviceType(d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display, D3DFMT_R5G6B5, TRUE));
    }
    if (warp) IDirect3D9_Release(warp);
}

static void fill_modeex(const D3DDISPLAYMODE *mode) {
    g.modeex.Size = sizeof(g.modeex);
    g.modeex.Width = mode->Width;
    g.modeex.Height = mode->Height;
    g.modeex.RefreshRate = mode->RefreshRate;
    g.modeex.Format = mode->Format;
    g.modeex.ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE;
}

static HRESULT reset9(void) {
    return g.deviceex ? IDirect3DDevice9Ex_ResetEx(g.deviceex, &g.pp, g.pp.Windowed ? NULL : &g.modeex) : IDirect3DDevice9_Reset(g.device, &g.pp);
}

/* window <-> full screen on a living device */
static HRESULT switch9(dxv_context *x, BOOL full) {
    HRESULT hr;
    dxv_stage_set(x, DXV_STAGE_FULLSCREEN);
    if (full) {
        D3DDISPLAYMODE mode;
        hr = IDirect3D9_GetAdapterDisplayMode(g.d3d, D3DADAPTER_DEFAULT, &mode);
        if (SUCCEEDED(hr)) hr = pick_mode(x, &mode);
        if (FAILED(hr)) return hr;
        fill_modeex(&mode);
        SetWindowLongW(x->hwnd, GWL_STYLE, (LONG)(WS_POPUP | WS_VISIBLE)); /* as games do before the reset */
        dxv_foreground(x->hwnd);
        g.pp.BackBufferWidth = mode.Width;
        g.pp.BackBufferHeight = mode.Height;
        g.pp.FullScreen_RefreshRateInHz = mode.RefreshRate;
    } else {
        g.pp.BackBufferWidth = (UINT)x->s->width;
        g.pp.BackBufferHeight = (UINT)x->s->height;
        g.pp.FullScreen_RefreshRateInHz = 0;
    }
    g.pp.Windowed = !full;
    hr = reset9();
    if (SUCCEEDED(hr)) {
        ++x->s->resets;
        x->width = g.pp.BackBufferWidth;
        x->height = g.pp.BackBufferHeight;
        if (full) dxv_note_mode(x);
        else dxv_window_back(x);
    }
    return hr;
}

static HRESULT open9(dxv_context *x) {
    typedef IDirect3D9 *(WINAPI *create9)(UINT);
    typedef HRESULT (WINAPI *create9ex)(UINT, IDirect3D9Ex **);
    const BOOL ex = x->c->api == DXV_D3D9EX, exclusive = x->c->screen == DXV_EXCLUSIVE;
    HWND own;
    const D3DFORMAT format = x->c->format == DXV_A8R8G8B8 ? D3DFMT_A8R8G8B8
                           : x->c->format == DXV_X1R5G5B5 ? D3DFMT_X1R5G5B5
                           : x->c->format == DXV_A1R5G5B5 ? D3DFMT_A1R5G5B5
                           : x->c->format == DXV_R5G6B5 ? D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;
    HMODULE dll;
    HRESULT hr;
    D3DADAPTER_IDENTIFIER9 id;
    D3DDISPLAYMODE mode;
    dxv_stage_set(x, DXV_STAGE_LOAD);
    dll = dxv_load(L"d3d9.dll");
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    if (ex) {
        create9ex create = (create9ex)(void *)GetProcAddress(dll, "Direct3DCreate9Ex");
        hr = create ? create(D3D_SDK_VERSION, &g.d3dex) : E_NOINTERFACE;
        if (FAILED(hr)) return hr;
        g.d3d = (IDirect3D9 *)g.d3dex;
    } else {
        create9 create = (create9)(void *)GetProcAddress(dll, "Direct3DCreate9");
        g.d3d = create ? create(D3D_SDK_VERSION) : NULL;
        if (!g.d3d) return E_NOINTERFACE;
    }
    dxv_stage_set(x, DXV_STAGE_CHECK);
    hr = IDirect3D9_GetAdapterIdentifier(g.d3d, D3DADAPTER_DEFAULT, 0, &id);
    if (FAILED(hr)) return hr;
    dxv_adapter(x, id.Description, id.VendorId, id.DeviceId, 0);
    hr = IDirect3D9_GetAdapterDisplayMode(g.d3d, D3DADAPTER_DEFAULT, &mode);
    if (FAILED(hr)) return hr;
    /* exclusive: the display mode has the back buffer's format */
    if (exclusive && format == D3DFMT_R5G6B5) mode.Format = format;
    if (exclusive && format == D3DFMT_R5G6B5) note_modes9(x);
    if (exclusive) {
        hr = failed9(x, "none:size-not-listed", pick_mode(x, &mode));
        if (FAILED(hr)) return hr;
    }
    hr = IDirect3D9_CheckDeviceType(g.d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, mode.Format, format, !exclusive);
    if (FAILED(hr) && !exclusive) note_refused_format(x, dll, mode.Format, format);
    if (FAILED(failed9(x, "CheckDeviceType", hr))) return hr;
    if (x->c->samples > 1) {
        hr = IDirect3D9_CheckDeviceMultiSampleType(g.d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, format, !exclusive,
                                                   (D3DMULTISAMPLE_TYPE)x->c->samples, NULL);
        if (FAILED(hr)) return hr;
    }
    g.pp.BackBufferWidth = exclusive ? mode.Width : x->width;
    g.pp.BackBufferHeight = exclusive ? mode.Height : x->height;
    g.pp.BackBufferFormat = format;
    g.pp.BackBufferCount = x->c->present == DXV_FLIP_EX ? 2 : 1;
    g.pp.MultiSampleType = x->c->samples > 1 ? (D3DMULTISAMPLE_TYPE)x->c->samples : D3DMULTISAMPLE_NONE;
    g.pp.SwapEffect = x->c->present == DXV_FLIP_EX ? D3DSWAPEFFECT_FLIPEX
                    : x->c->present == DXV_BLT_COPY ? D3DSWAPEFFECT_COPY : D3DSWAPEFFECT_DISCARD;
    own = x->c->special & (DXV_OTHER_WINDOW | DXV_TWO_CHAINS) ? dxv_second_window(x) : x->hwnd;
    g.pp.hDeviceWindow = own;
    g.pp.Flags = x->c->special == DXV_LOCKABLE ? D3DPRESENTFLAG_LOCKABLE_BACKBUFFER : 0;
    g.pp.Windowed = !exclusive;
    g.pp.FullScreen_RefreshRateInHz = exclusive ? mode.RefreshRate : 0;
    g.pp.PresentationInterval = x->c->special == DXV_NO_VSYNC ? D3DPRESENT_INTERVAL_IMMEDIATE : D3DPRESENT_INTERVAL_ONE;
    fill_modeex(&mode);
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    for (int attempt = 0; attempt < 5; ++attempt) {
        /* exclusive needs the foreground; ask again if another window took it */
        const DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
        if (ex) hr = IDirect3D9Ex_CreateDeviceEx(g.d3dex, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, own, flags, &g.pp,
                                                 exclusive ? &g.modeex : NULL, &g.deviceex);
        else hr = IDirect3D9_CreateDevice(g.d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, own, flags, &g.pp, &g.device);
        if (!exclusive || (hr != D3DERR_DEVICELOST && hr != D3DERR_NOTAVAILABLE)) break;
        Sleep(200);
        dxv_foreground(x->hwnd);
    }
    if (FAILED(failed9(x, "CreateDevice", hr))) return hr;
    if (ex) g.device = (IDirect3DDevice9 *)g.deviceex;
    x->width = g.pp.BackBufferWidth;
    x->height = g.pp.BackBufferHeight;
    x->s->fullscreen = exclusive;
    if (exclusive) dxv_note_mode(x);
    if (x->c->special == DXV_TWO_CHAINS) {
        D3DPRESENT_PARAMETERS pp = g.pp;
        dxv_stage_set(x, DXV_STAGE_SWAPCHAIN);
        pp.hDeviceWindow = x->hwnd;
        return IDirect3DDevice9_CreateAdditionalSwapChain(g.device, &pp, &g.extra);
    }
    if (x->c->special == DXV_RECTS) { /* the picture lies in a corner of the back buffer */
        x->view[0] = x->view[1] = 0.25f;
        x->view[2] = x->view[3] = 0.75f;
    }
    return S_OK;
}

static HRESULT back9(IDirect3DSurface9 **back) {
    return g.extra ? IDirect3DSwapChain9_GetBackBuffer(g.extra, 0, D3DBACKBUFFER_TYPE_MONO, back)
                   : IDirect3DDevice9_GetBackBuffer(g.device, 0, 0, D3DBACKBUFFER_TYPE_MONO, back);
}

static HRESULT draw9(dxv_context *x) {
    const D3DCOLOR alpha = (D3DCOLOR)x->c->alpha << 24;
    HRESULT hr;
    if (x->c->special == DXV_LOCKABLE) {
        IDirect3DSurface9 *back = NULL;
        D3DLOCKED_RECT lock = {0};
        hr = back9(&back);
        if (FAILED(hr)) return hr;
        hr = IDirect3DSurface9_LockRect(back, &lock, NULL, 0);
        if (SUCCEEDED(hr)) {
            dxv_raster(x, lock.pBits, (size_t)lock.Pitch, x->width, x->height, 0);
            hr = IDirect3DSurface9_UnlockRect(back);
        }
        IDirect3DSurface9_Release(back);
        return hr;
    }
    if (g.extra) { /* the chain hands out another surface after each present */
        IDirect3DSurface9 *back = NULL;
        hr = back9(&back);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetRenderTarget(g.device, 0, back);
        if (back) IDirect3DSurface9_Release(back);
        if (FAILED(hr)) return hr;
    }
    for (unsigned i = 0; i < x->vertex_count; ++i) {
        g.v[i].x = (x->view[0] + x->vertices[i].x * x->view[2]) * (float)x->width - 0.5f;
        g.v[i].y = (x->view[1] + x->vertices[i].y * x->view[3]) * (float)x->height - 0.5f;
        g.v[i].z = 0.5f;
        g.v[i].rhw = 1.0f;
        g.v[i].color = alpha | x->vertices[i].rgb;
    }
    hr = IDirect3DDevice9_Clear(g.device, 0, NULL, D3DCLEAR_TARGET, alpha | DXV_RGB_CLEAR, 1.0f, 0);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_BeginScene(g.device);
    if (FAILED(hr)) return hr;
    IDirect3DDevice9_SetRenderState(g.device, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(g.device, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(g.device, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice9_SetFVF(g.device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    hr = IDirect3DDevice9_DrawPrimitiveUP(g.device, D3DPT_TRIANGLELIST, x->vertex_count / 3, g.v, sizeof(vertex9));
    {
        const HRESULT end = IDirect3DDevice9_EndScene(g.device);
        return FAILED(hr) ? hr : end;
    }
}

static HRESULT present9(dxv_context *x) {
    HRESULT hr;
    if (g.extra) {
        hr = IDirect3DDevice9_Present(g.device, NULL, NULL, NULL, NULL); /* the unseen window */
        if (SUCCEEDED(hr)) hr = IDirect3DSwapChain9_Present(g.extra, NULL, NULL, NULL, NULL, 0);
        return hr;
    }
    if (x->c->special == DXV_RECTS) { /* two halves, each enlarged by 4/3 */
        const LONG w = (LONG)x->width, h = (LONG)x->height;
        const RECT from[2] = {{w / 4, h / 4, w, h / 4 + h * 3 / 8}, {w / 4, h / 4 + h * 3 / 8, w, h}}, to[2] = {{0, 0, w, h / 2}, {0, h / 2, w, h}};
        hr = IDirect3DDevice9_Present(g.device, &from[0], &to[0], NULL, NULL);
        return FAILED(hr) ? hr : IDirect3DDevice9_Present(g.device, &from[1], &to[1], NULL, NULL);
    }
    hr = g.deviceex ? IDirect3DDevice9Ex_PresentEx(g.deviceex, NULL, NULL, NULL, NULL, 0)
                    : IDirect3DDevice9_Present(g.device, NULL, NULL, x->c->special == DXV_OTHER_WINDOW ? x->hwnd : NULL, NULL);
    if (SUCCEEDED(hr) && (x->c->special & (DXV_TOGGLE | DXV_ALT_TAB))) {
        if (x->s->presents == 2) return switch9(x, TRUE);
        if (x->s->presents == 8) return switch9(x, FALSE);
        if (x->s->presents == 5 && x->c->special == DXV_ALT_TAB) {
            /* another program takes the focus: the device is lost until the game has it again */
            dxv_focus_away(x);
            for (int i = 0; i < 40 && !x->s->lost; ++i) {
                hr = g.deviceex ? IDirect3DDevice9Ex_CheckDeviceState(g.deviceex, x->hwnd) : IDirect3DDevice9_TestCooperativeLevel(g.device);
                if (hr != S_OK) x->s->lost = 1;
                else dxv_wait(50);
            }
            dxv_focus_back(x);
            hr = g.deviceex ? S_OK : IDirect3DDevice9_TestCooperativeLevel(g.device);
            for (int i = 0; i < 40 && hr == D3DERR_DEVICELOST; ++i) {
                dxv_wait(50);
                hr = IDirect3DDevice9_TestCooperativeLevel(g.device);
            }
            if (SUCCEEDED(hr) && !x->s->lost) return hr;
            return hr == D3DERR_DEVICELOST ? hr : switch9(x, TRUE);
        }
    }
    if (SUCCEEDED(hr) && x->c->special == DXV_RESIZE && (x->s->presents == 2 || x->s->presents == 5)) {
        const BOOL shrink = x->s->presents == 2;
        x->width = g.pp.BackBufferWidth = (UINT)x->s->width * (shrink ? 3 : 4) / 4;
        x->height = g.pp.BackBufferHeight = (UINT)x->s->height * (shrink ? 3 : 4) / 4;
        return IDirect3DDevice9_Reset(g.device, &g.pp);
    }
    if (hr == D3DERR_DEVICELOST && x->s->resets < 3) {
        /* a lost device is normal when the focus moves: wait and reset, as games do */
        for (int i = 0; i < 20; ++i) {
            hr = IDirect3DDevice9_TestCooperativeLevel(g.device);
            if (hr != D3DERR_DEVICELOST) break;
            Sleep(50);
            dxv_foreground(x->hwnd);
        }
        if (hr == D3DERR_DEVICENOTRESET) {
            ++x->s->resets;
            hr = reset9();
        }
        if (SUCCEEDED(hr)) hr = S_FALSE; /* this frame was not shown */
    }
    return hr;
}

static HRESULT readback9(dxv_context *x) {
    IDirect3DSurface9 *back = NULL, *plain = NULL, *sys = NULL;
    D3DLOCKED_RECT lock = {0};
    HRESULT hr = back9(&back);
    if (SUCCEEDED(hr) && x->c->samples > 1) {
        hr = IDirect3DDevice9_CreateRenderTarget(g.device, x->width, x->height, g.pp.BackBufferFormat, D3DMULTISAMPLE_NONE,
                                                 0, FALSE, &plain, NULL);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_StretchRect(g.device, back, NULL, plain, NULL, D3DTEXF_NONE);
    }
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateOffscreenPlainSurface(g.device, x->width, x->height, g.pp.BackBufferFormat,
                                                                         D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(g.device, plain ? plain : back, sys);
    if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(sys, &lock, NULL, D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {
        for (UINT y = 0; y < x->height; ++y)
            for (UINT i = 0; i < x->width; ++i) {
                const BYTE *row = (const BYTE *)lock.pBits + (size_t)y * lock.Pitch;
                const int five = x->c->format == DXV_X1R5G5B5 || x->c->format == DXV_A1R5G5B5;
                const uint32_t p = five || x->c->format == DXV_R5G6B5 ? ((const uint16_t *)row)[i] : ((const uint32_t *)row)[i];
                x->pixels[(size_t)y * x->width + i] = five
                    ? (p & 0x7C00u) << 9 | (p & 0x7000u) << 4 | (p & 0x3E0u) << 6 | (p & 0x380u) << 1 | (p & 31u) << 3 | (p & 0x1Cu) >> 2
                    : x->c->format != DXV_R5G6B5 ? p & 0xFFFFFFu
                    : (p & 0xF800u) << 8 | (p & 0xE000u) << 3 | (p & 0x7E0u) << 5 | (p & 0x600u) >> 1 | (p & 31u) << 3 | (p & 0x1Cu) >> 2;
            }
        IDirect3DSurface9_UnlockRect(sys);
    }
    if (sys) IDirect3DSurface9_Release(sys);
    if (plain) IDirect3DSurface9_Release(plain);
    if (back) IDirect3DSurface9_Release(back);
    return hr;
}

static void stats9(dxv_context *x, LONG phase) {
    IDirect3DSwapChain9 *chain = NULL;
    IDirect3DSwapChain9Ex *chainex = NULL;
    /* D3D9 has no word for "composed" or "own plane" */
    InterlockedOr(&x->s->mode[phase], dxv_is_blt(x->c) ? DXV_MODE_COMPOSED : DXV_MODE_UNKNOWN);
    if (!g.deviceex) { x->s->stats_hr = (LONG)E_NOTIMPL; return; }
    if (SUCCEEDED(IDirect3DDevice9_GetSwapChain(g.device, 0, &chain)) &&
        SUCCEEDED(IDirect3DSwapChain9_QueryInterface(chain, &IID_IDirect3DSwapChain9Ex, (void **)&chainex))) {
        D3DPRESENTSTATS st = {0};
        const HRESULT hr = IDirect3DSwapChain9Ex_GetPresentStats(chainex, &st);
        dxv_count_stats(x, hr, st.PresentCount, st.PresentRefreshCount);
    }
    if (chainex) IDirect3DSwapChain9Ex_Release(chainex);
    if (chain) IDirect3DSwapChain9_Release(chain);
}

static void close9(dxv_context *x) {
    (void)x;
    if (g.extra) IDirect3DSwapChain9_Release(g.extra);
    if (g.device) IDirect3DDevice9_Release(g.device);
    if (g.d3d) IDirect3D9_Release(g.d3d);
}

const dxv_module dxv_module_d3d9 = {open9, draw9, present9, readback9, stats9, close9};
