/* dx-visible: Direct3D 8 through d3d8.dll, which exists for 32-bit programs only.
 * The Windows SDK has no d3d8.h any more. What is declared here is the binary
 * interface, by the position of each method in the interface's table; only the
 * methods used have a type. */
#include "dxv_shared.h"
#include <d3d9.h> /* the formats, render states and error codes kept their values */

typedef struct object8 { void **table; } object8;
#define CALL(o, index, type) ((type)((o)->table[index]))
typedef struct { UINT w, h, hz; D3DFORMAT format; } mode8;
typedef struct {
    UINT width, height;
    D3DFORMAT format;
    UINT count, samples, effect;
    HWND window;
    BOOL windowed, depth;
    D3DFORMAT depth_format;
    DWORD flags;
    UINT hz, interval;
} parameters8;
typedef struct {
    char driver[512], description[512];
    LARGE_INTEGER version;
    DWORD vendor, device, subsystem, revision;
    GUID id;
    DWORD whql;
} identifier8;
typedef struct { float x, y, z, rhw; D3DCOLOR color; } vertex8;

typedef ULONG (WINAPI *release_fn)(object8 *);
/* IDirect3D8 */
#define D3D8_IDENTIFIER 5
#define D3D8_MODE_COUNT 6
#define D3D8_ENUM_MODES 7
#define D3D8_DISPLAY_MODE 8
#define D3D8_CHECK_TYPE 9
#define D3D8_CREATE_DEVICE 15
typedef HRESULT (WINAPI *identifier_fn)(object8 *, UINT, DWORD, identifier8 *);
typedef UINT (WINAPI *mode_count_fn)(object8 *, UINT);
typedef HRESULT (WINAPI *enum_modes_fn)(object8 *, UINT, UINT, mode8 *);
typedef HRESULT (WINAPI *display_mode_fn)(object8 *, UINT, mode8 *);
typedef HRESULT (WINAPI *check_type_fn)(object8 *, UINT, UINT, D3DFORMAT, D3DFORMAT, BOOL);
typedef HRESULT (WINAPI *create_device_fn)(object8 *, UINT, UINT, HWND, DWORD, parameters8 *, object8 **);
/* IDirect3DDevice8 */
#define DEVICE8_COOPERATIVE 3
#define DEVICE8_RESET 14
#define DEVICE8_PRESENT 15
#define DEVICE8_BACK_BUFFER 16
#define DEVICE8_CREATE_IMAGE 27
#define DEVICE8_COPY_RECTS 28
#define DEVICE8_BEGIN 34
#define DEVICE8_END 35
#define DEVICE8_CLEAR 36
#define DEVICE8_RENDER_STATE 50
#define DEVICE8_DRAW_UP 72
#define DEVICE8_VERTEX_SHADER 76
typedef HRESULT (WINAPI *plain_fn)(object8 *);
typedef HRESULT (WINAPI *reset_fn)(object8 *, parameters8 *);
typedef HRESULT (WINAPI *present_fn)(object8 *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT (WINAPI *back_buffer_fn)(object8 *, UINT, UINT, object8 **);
typedef HRESULT (WINAPI *create_image_fn)(object8 *, UINT, UINT, D3DFORMAT, object8 **);
typedef HRESULT (WINAPI *copy_rects_fn)(object8 *, object8 *, const RECT *, UINT, object8 *, const POINT *);
typedef HRESULT (WINAPI *clear_fn)(object8 *, DWORD, const void *, DWORD, D3DCOLOR, float, DWORD);
typedef HRESULT (WINAPI *render_state_fn)(object8 *, DWORD, DWORD);
typedef HRESULT (WINAPI *draw_up_fn)(object8 *, DWORD, UINT, const void *, UINT);
typedef HRESULT (WINAPI *vertex_shader_fn)(object8 *, DWORD);
/* IDirect3DSurface8 */
#define SURFACE8_LOCK 9
#define SURFACE8_UNLOCK 10
typedef HRESULT (WINAPI *lock_fn)(object8 *, D3DLOCKED_RECT *, const RECT *, DWORD);

static struct {
    object8 *d3d, *device;
    parameters8 pp;
    vertex8 v[DXV_MAX_VERTICES];
} g;

static void release8(object8 **o) {
    if (*o) CALL(*o, 2, release_fn)(*o);
    *o = NULL;
}

/* The exclusive R5G6B5 case: Direct3D 8 lists the modes of all formats together. */
static void note_modes8(dxv_context *x) {
    const UINT count = CALL(g.d3d, D3D8_MODE_COUNT, mode_count_fn)(g.d3d, 0);
    UINT listed = 0, wide = 0, other = 0;
    mode8 m;
    for (UINT i = 0; i < count; ++i) {
        if (FAILED(CALL(g.d3d, D3D8_ENUM_MODES, enum_modes_fn)(g.d3d, 0, i, &m))) continue;
        if (m.format == D3DFMT_R5G6B5) dxv_mode_word(x, "%s%ux%u@%u", listed++ ? "," : " r5g6b5:", m.w, m.h, m.hz);
        else if (m.format == D3DFMT_X8R8G8B8) ++wide;
        else ++other;
    }
    dxv_mode_word(x, " all=%u r5g6b5=%u x8r8g8b8=%u other=%u", count, listed, wide, other);
}

static HRESULT failed8(dxv_context *x, const char *call, HRESULT hr) {
    if (x->s->modes[0] && FAILED(hr)) dxv_mode_word(x, " failed-call=%s", call);
    return hr;
}

static HRESULT open8(dxv_context *x) {
    typedef object8 *(WINAPI *create8)(UINT);
    const BOOL exclusive = x->c->screen == DXV_EXCLUSIVE;
    HMODULE dll;
    create8 create;
    identifier8 id;
    mode8 mode, m;
    UINT width = x->width, height = x->height, best = 0;
    HRESULT hr;
    dxv_stage_set(x, DXV_STAGE_LOAD);
    dll = dxv_load(L"d3d8.dll");
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    create = (create8)(void *)GetProcAddress(dll, "Direct3DCreate8");
    g.d3d = create ? create(220) : NULL; /* D3D_SDK_VERSION of DirectX 8.1 */
    if (!g.d3d) return E_NOINTERFACE;
    dxv_stage_set(x, DXV_STAGE_CHECK);
    hr = CALL(g.d3d, D3D8_IDENTIFIER, identifier_fn)(g.d3d, 0, 2 /* D3DENUM_NO_WHQL_LEVEL */, &id);
    if (FAILED(hr)) return hr;
    dxv_adapter(x, id.description, id.vendor, id.device, 0);
    hr = CALL(g.d3d, D3D8_DISPLAY_MODE, display_mode_fn)(g.d3d, 0, &mode);
    if (FAILED(hr)) return hr;
    if (exclusive) {
        const D3DFORMAT want = x->c->format == DXV_R5G6B5 ? D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;
        const UINT count = CALL(g.d3d, D3D8_MODE_COUNT, mode_count_fn)(g.d3d, 0);
        if (want == D3DFMT_R5G6B5) note_modes8(x);
        dxv_full_size(x->c, &width, &height);
        for (UINT i = 0; i < count; ++i)
            if (SUCCEEDED(CALL(g.d3d, D3D8_ENUM_MODES, enum_modes_fn)(g.d3d, 0, i, &m)) && m.w == width && m.h == height &&
                m.format == want && m.hz >= best) {
                best = m.hz;
                mode = m;
            }
        if (!best) return failed8(x, "none:size-not-listed", D3DERR_NOTAVAILABLE);
    }
    hr = CALL(g.d3d, D3D8_CHECK_TYPE, check_type_fn)(g.d3d, 0, 1 /* HAL */, mode.format, mode.format, !exclusive);
    if (FAILED(failed8(x, "CheckDeviceType", hr))) return hr;
    g.pp.width = width;
    g.pp.height = height;
    g.pp.format = mode.format; /* Direct3D 8: a windowed back buffer has the desktop's format */
    g.pp.count = 1;
    g.pp.effect = x->c->present == DXV_BLT_COPY ? 3 : 1;
    g.pp.window = x->hwnd;
    g.pp.windowed = !exclusive;
    g.pp.hz = exclusive ? mode.hz : 0;
    g.pp.interval = exclusive ? 1u : 0u; /* a window: the default only */
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    for (int attempt = 0; attempt < 5; ++attempt) {
        hr = CALL(g.d3d, D3D8_CREATE_DEVICE, create_device_fn)(g.d3d, 0, 1, x->hwnd, 0x40u /* hardware vertices */, &g.pp, &g.device);
        if (!exclusive || (hr != D3DERR_DEVICELOST && hr != D3DERR_NOTAVAILABLE)) break;
        Sleep(200);
        dxv_foreground(x->hwnd);
    }
    if (FAILED(failed8(x, "CreateDevice", hr))) return hr;
    x->width = width;
    x->height = height;
    x->s->fullscreen = exclusive;
    if (exclusive) dxv_note_mode(x);
    return S_OK;
}

static HRESULT draw8(dxv_context *x) {
    HRESULT hr;
    for (unsigned i = 0; i < x->vertex_count; ++i) {
        g.v[i].x = x->vertices[i].x * (float)x->width - 0.5f;
        g.v[i].y = x->vertices[i].y * (float)x->height - 0.5f;
        g.v[i].z = 0.5f;
        g.v[i].rhw = 1.0f;
        g.v[i].color = 0xFF000000u | x->vertices[i].rgb;
    }
    hr = CALL(g.device, DEVICE8_CLEAR, clear_fn)(g.device, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u | DXV_RGB_CLEAR, 1.0f, 0);
    if (SUCCEEDED(hr)) hr = CALL(g.device, DEVICE8_BEGIN, plain_fn)(g.device);
    if (FAILED(hr)) return hr;
    CALL(g.device, DEVICE8_RENDER_STATE, render_state_fn)(g.device, D3DRS_LIGHTING, FALSE);
    CALL(g.device, DEVICE8_RENDER_STATE, render_state_fn)(g.device, D3DRS_CULLMODE, D3DCULL_NONE);
    CALL(g.device, DEVICE8_RENDER_STATE, render_state_fn)(g.device, D3DRS_ZENABLE, D3DZB_FALSE);
    hr = CALL(g.device, DEVICE8_VERTEX_SHADER, vertex_shader_fn)(g.device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    if (SUCCEEDED(hr)) hr = CALL(g.device, DEVICE8_DRAW_UP, draw_up_fn)(g.device, D3DPT_TRIANGLELIST, x->vertex_count / 3, g.v, sizeof(vertex8));
    {
        const HRESULT end = CALL(g.device, DEVICE8_END, plain_fn)(g.device);
        return FAILED(hr) ? hr : end;
    }
}

static HRESULT present8(dxv_context *x) {
    HRESULT hr = CALL(g.device, DEVICE8_PRESENT, present_fn)(g.device, NULL, NULL, NULL, NULL);
    if (hr == D3DERR_DEVICELOST && x->s->resets < 3) {
        for (int i = 0; i < 20; ++i) {
            hr = CALL(g.device, DEVICE8_COOPERATIVE, plain_fn)(g.device);
            if (hr != D3DERR_DEVICELOST) break;
            Sleep(50);
            dxv_foreground(x->hwnd);
        }
        if (hr == D3DERR_DEVICENOTRESET) {
            ++x->s->resets;
            hr = CALL(g.device, DEVICE8_RESET, reset_fn)(g.device, &g.pp);
        }
        if (SUCCEEDED(hr)) hr = S_FALSE;
    }
    if (g.pp.windowed) Sleep(10); /* a window's present does not wait for the display */
    return hr;
}

static HRESULT readback8(dxv_context *x) {
    object8 *back = NULL, *image = NULL;
    D3DLOCKED_RECT lock = {0};
    HRESULT hr = CALL(g.device, DEVICE8_BACK_BUFFER, back_buffer_fn)(g.device, 0, 0, &back);
    if (SUCCEEDED(hr)) hr = CALL(g.device, DEVICE8_CREATE_IMAGE, create_image_fn)(g.device, x->width, x->height, g.pp.format, &image);
    if (SUCCEEDED(hr)) hr = CALL(g.device, DEVICE8_COPY_RECTS, copy_rects_fn)(g.device, back, NULL, 0, image, NULL);
    if (SUCCEEDED(hr)) hr = CALL(image, SURFACE8_LOCK, lock_fn)(image, &lock, NULL, D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {
        for (UINT y = 0; y < x->height; ++y)
            for (UINT i = 0; i < x->width; ++i) {
                const BYTE *row = (const BYTE *)lock.pBits + (size_t)y * lock.Pitch;
                const uint32_t p = g.pp.format == D3DFMT_R5G6B5 ? ((const uint16_t *)row)[i] : ((const uint32_t *)row)[i];
                x->pixels[(size_t)y * x->width + i] = g.pp.format != D3DFMT_R5G6B5 ? p & 0xFFFFFFu
                    : (p & 0xF800u) << 8 | (p & 0xE000u) << 3 | (p & 0x7E0u) << 5 | (p & 0x600u) >> 1 | (p & 31u) << 3 | (p & 0x1Cu) >> 2;
            }
        CALL(image, SURFACE8_UNLOCK, plain_fn)(image);
    }
    release8(&image);
    release8(&back);
    return hr;
}

static void stats8(dxv_context *x, LONG phase) {
    InterlockedOr(&x->s->mode[phase], DXV_MODE_COMPOSED);
    x->s->stats_hr = (LONG)E_NOTIMPL;
}

static void close8(dxv_context *x) {
    (void)x;
    release8(&g.device);
    release8(&g.d3d);
}

const dxv_module dxv_module_d3d8 = {open8, draw8, present8, readback8, stats8, close8};
