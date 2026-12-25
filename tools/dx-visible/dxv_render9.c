/* dx-visible, DXV_RENDER for Direct3D 9: the fixed-function pipeline of old games.
 * The reference is the same runtime (D3D9On12) on Microsoft's software renderer. */
#define COBJMACROS
#define INITGUID
#include "dxv_render.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3d9.h>
#include <d3d9on12.h>
#include <stdio.h>
#include <string.h>

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)
typedef struct { float x, y, z, rhw; D3DCOLOR color; float u, v; } vertex9;
static vertex9 vertices[MAX_V];

static HRESULT on_twelve(dxv_context *x, HMODULE dll, BOOL warp, IDirect3D9 **d3d) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    HMODULE dxgi = dxv_load(L"dxgi.dll"), twelve = dxv_load(L"d3d12.dll");
    create_factory factory_of = dxgi ? (create_factory)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
    PFN_D3D12_CREATE_DEVICE device_of = twelve ? (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(twelve, "D3D12CreateDevice") : NULL;
    PFN_Direct3DCreate9On12 create = (PFN_Direct3DCreate9On12)(void *)GetProcAddress(dll, "Direct3DCreate9On12");
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    ID3D12Device *device = NULL;
    D3D9ON12_ARGS args = {0};
    HRESULT hr = E_NOINTERFACE;
    if (!factory_of || !device_of || !create) return hr;
    CHECK(factory_of(&IID_IDXGIFactory4, (void **)&factory));
    if (warp) CHECK(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void **)&adapter));
    else {
        DXGI_ADAPTER_DESC1 desc;
        char name[128];
        CHECK(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter));
        CHECK(IDXGIAdapter1_GetDesc1(adapter, &desc));
        snprintf(name, sizeof(name), "%ls (9on12, no display: run the case in the desktop session)", desc.Description);
        dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    }
    CHECK(device_of((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device));
    args.Enable9On12 = TRUE;
    args.pD3D12Device = (IUnknown *)device;
    *d3d = create(D3D_SDK_VERSION, &args, 1);
    hr = *d3d ? S_OK : E_NOINTERFACE;
    /* Direct3D 9 counts displays, not adapters: without one CreateDevice has no
     * adapter 0 and says INVALIDCALL (EXP3302), which looks like a refusal of the driver */
    if (*d3d && !IDirect3D9_GetAdapterCount(*d3d)) hr = HRESULT_FROM_WIN32(ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION);
done:
    RELEASE(device); RELEASE(adapter); RELEASE(factory);
    return hr;
}

HRESULT open_nine(dxv_context *x, HMODULE dll, BOOL warp, IDirect3D9 **d3d) {
    typedef IDirect3D9 *(WINAPI *create9)(UINT);
    create9 create = (create9)(void *)GetProcAddress(dll, "Direct3DCreate9");
    D3DADAPTER_IDENTIFIER9 id;
    HRESULT hr;
    if (warp) return on_twelve(x, dll, TRUE, d3d);
    *d3d = create ? create(D3D_SDK_VERSION) : NULL;
    if (!*d3d) return E_NOINTERFACE;
    if (!IDirect3D9_GetAdapterCount(*d3d)) { /* a session without a display, as a service has it */
        RELEASE(*d3d);
        return on_twelve(x, dll, FALSE, d3d);
    }
    hr = IDirect3D9_GetAdapterIdentifier(*d3d, 0, 0, &id);
    if (SUCCEEDED(hr)) dxv_adapter(x, id.Description, id.VendorId, id.DeviceId, 0);
    return hr;
}

HRESULT render9(dxv_context *x, const scene *s, BOOL warp, uint8_t *out) {
    static const D3DFORMAT formats[TEX_COUNT] = {D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5,
        D3DFMT_UNKNOWN, D3DFMT_UNKNOWN, D3DFMT_UNKNOWN, D3DFMT_UNKNOWN, D3DFMT_R5G6B5, D3DFMT_A1R5G5B5, D3DFMT_A4R4G4B4, D3DFMT_L8};
    HMODULE dll = dxv_load(L"d3d9.dll");
    HWND hwnd = NULL;
    IDirect3D9 *d3d = NULL;
    IDirect3DDevice9 *d = NULL;
    IDirect3DTexture9 *textures[TEX_COUNT] = {0};
    IDirect3DSurface9 *target = NULL, *depth = NULL, *sys = NULL;
    IDirect3DVertexBuffer9 *vb = NULL;
    IDirect3DIndexBuffer9 *ib[2] = {0};
    D3DPRESENT_PARAMETERS pp = {0};
    D3DLOCKED_RECT lock;
    void *p = NULL;
    HRESULT hr = E_NOINTERFACE;
    if (!dll) return hr;
    hwnd = CreateWindowExW(0, L"STATIC", L"dx-visible", WS_POPUP, 0, 0, TILE, TILE, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(open_nine(x, dll, warp, &d3d));
    pp.BackBufferWidth = pp.BackBufferHeight = TILE;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    CHECK(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &d));
    CHECK(IDirect3DDevice9_CreateRenderTarget(d, CANVAS, CANVAS_H, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, NULL));
    CHECK(IDirect3DDevice9_CreateDepthStencilSurface(d, CANVAS, CANVAS_H, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &depth, NULL));
    CHECK(IDirect3DDevice9_CreateOffscreenPlainSurface(d, CANVAS, CANVAS_H, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL));
    for (unsigned i = 0; i < TEX_COUNT; ++i) {
        const scene_texture *t = &s->textures[i];
        if (formats[i] == D3DFMT_UNKNOWN) continue;
        CHECK(IDirect3DDevice9_CreateTexture(d, t->width, t->height, t->levels, 0, formats[i], D3DPOOL_MANAGED, &textures[i], NULL));
        for (unsigned l = 0; l < t->levels; ++l) {
            CHECK(IDirect3DTexture9_LockRect(textures[i], l, &lock, NULL, 0));
            for (unsigned y = 0; y < level_rows(t, l); ++y) {
                uint8_t *to = (uint8_t *)lock.pBits + (size_t)y * lock.Pitch;
                const uint8_t *from = s->data[i][l] + (size_t)y * level_pitch(t, l);
                if (t->unit != 4) memcpy(to, from, level_pitch(t, l));
                else for (unsigned k = 0; k < level_pitch(t, l); k += 4) {
                    to[k] = from[k + 2]; to[k + 1] = from[k + 1]; to[k + 2] = from[k]; to[k + 3] = from[k + 3];
                }
            }
            CHECK(IDirect3DTexture9_UnlockRect(textures[i], l));
        }
    }
    for (unsigned i = 0; i < s->vertices; ++i) {
        const scene_vertex *v = &s->v[i];
        vertices[i].x = v->x - 0.5f; vertices[i].y = v->y - 0.5f; vertices[i].z = v->z; vertices[i].rhw = 1.0f;
        vertices[i].color = D3DCOLOR_ARGB((int)(v->a * 255.0f + 0.5f), (int)(v->r * 255.0f + 0.5f), (int)(v->g * 255.0f + 0.5f), (int)(v->b * 255.0f + 0.5f));
        vertices[i].u = v->u; vertices[i].v = v->v;
    }
    CHECK(IDirect3DDevice9_CreateVertexBuffer(d, sizeof(vertices), D3DUSAGE_WRITEONLY, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, D3DPOOL_MANAGED, &vb, NULL));
    CHECK(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0));
    memcpy(p, vertices, sizeof(vertices));
    CHECK(IDirect3DVertexBuffer9_Unlock(vb));
    for (int i = 0; i < 2; ++i) {
        const UINT bytes = i ? sizeof(s->i32) : sizeof(s->i16);
        CHECK(IDirect3DDevice9_CreateIndexBuffer(d, bytes, D3DUSAGE_WRITEONLY, i ? D3DFMT_INDEX32 : D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib[i], NULL));
        CHECK(IDirect3DIndexBuffer9_Lock(ib[i], 0, 0, &p, 0));
        memcpy(p, i ? (const void *)s->i32 : s->i16, bytes);
        CHECK(IDirect3DIndexBuffer9_Unlock(ib[i]));
    }
    CHECK(IDirect3DDevice9_SetRenderTarget(d, 0, target));
    CHECK(IDirect3DDevice9_SetDepthStencilSurface(d, depth));
    CHECK(IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF000000u | CLEAR_BYTE * 0x010101u, 1.0f, 0));
    CHECK(IDirect3DDevice9_BeginScene(d));
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_CCW);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZFUNC, D3DCMP_LESS);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(d, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHAREF, 128);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    CHECK(IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1));
    CHECK(IDirect3DDevice9_SetStreamSource(d, 0, vb, 0, sizeof(vertex9)));
    for (unsigned i = 0; i < s->draw_count; ++i) {
        const scene_draw *n = &s->draws[i];
        const RECT r = {n->scissor[0], n->scissor[1], n->scissor[2], n->scissor[3]};
        const DWORD filter = n->sampler == SAMPLE_POINT ? D3DTEXF_POINT : D3DTEXF_LINEAR;
        IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, n->depth ? D3DZB_TRUE : D3DZB_FALSE);
        IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, n->blend);
        IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHATESTENABLE, n->alpha_test);
        IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MINFILTER, filter);
        IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MAGFILTER, filter);
        IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MIPFILTER, n->sampler == SAMPLE_TRILINEAR ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        CHECK(IDirect3DDevice9_SetScissorRect(d, &r));
        CHECK(IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)textures[n->texture]));
        if (n->index) {
            CHECK(IDirect3DDevice9_SetIndices(d, ib[n->index == 32]));
            CHECK(IDirect3DDevice9_DrawIndexedPrimitive(d, D3DPT_TRIANGLELIST, n->base, 1, 4, n->first, n->count / 3));
        } else CHECK(IDirect3DDevice9_DrawPrimitive(d, D3DPT_TRIANGLELIST, n->first, n->count / 3));
    }
    CHECK(IDirect3DDevice9_EndScene(d));
    CHECK(IDirect3DDevice9_GetRenderTargetData(d, target, sys));
    CHECK(IDirect3DSurface9_LockRect(sys, &lock, NULL, D3DLOCK_READONLY));
    for (int y = 0; y < CANVAS_H; ++y)
        for (int i = 0; i < CANVAS; ++i) {
            const uint8_t *from = (const uint8_t *)lock.pBits + (size_t)y * lock.Pitch + (size_t)i * 4;
            uint8_t *to = out + ((size_t)y * CANVAS + i) * 4;
            to[0] = from[2]; to[1] = from[1]; to[2] = from[0]; to[3] = from[3];
        }
    IDirect3DSurface9_UnlockRect(sys);
done:
    if (d) IDirect3DDevice9_SetTexture(d, 0, NULL);
    for (int i = 0; i < TEX_COUNT; ++i) RELEASE(textures[i]);
    RELEASE(ib[0]); RELEASE(ib[1]); RELEASE(vb); RELEASE(sys); RELEASE(depth); RELEASE(target); RELEASE(d); RELEASE(d3d);
    if (hwnd) DestroyWindow(hwnd);
    return hr;
}
