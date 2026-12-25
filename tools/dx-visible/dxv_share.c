/* dx-visible, the case "share-d3d11": one BGRA8 texture (D3D11_RESOURCE_MISC_SHARED)
 * and two devices. What one device drew must stay when the other one draws,
 * copies or writes only a part of it for the first time, and both must read the
 * same picture. Every expected value is computed here. Before the other device
 * goes on, the first one has finished (event query), as programs must do it. */
#define COBJMACROS
#define INITGUID
#include "dxv_shared.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <string.h>

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)

enum { W = 320, H = 200, LEFT = 96, TOP = 64, RIGHT = 160, BOTTOM = 96 };

typedef struct {
    ID3D11Device *d;
    ID3D11DeviceContext *c;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11Buffer *cb;
    ID3D11RasterizerState *scissor;
    ID3D11Query *finished;
} side;

typedef struct { unsigned checks, wrong; char text[440]; } result;

static const char hlsl[] =
    "cbuffer c : register(b0) { uint seed; uint3 unused; };"
    "float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 2 ? 3 : -1, i == 1 ? 3 : -1, 0, 1); }"
    "float4 ps(float4 a : SV_Position) : SV_Target { uint2 p = uint2(a.xy);"
    "  return float4((p.x * 7 + p.y * 3 + seed) & 255, (p.x + p.y * 5 + seed * 3) & 255, (p.x * 3 + p.y + seed * 5) & 255, 255) / 255; }";

/* the shader's value, blue in the lowest byte */
static uint32_t code(unsigned x, unsigned y, unsigned seed) {
    return 0xff000000u | ((x * 7 + y * 3 + seed) & 255) << 16 | ((x + y * 5 + seed * 3) & 255) << 8 | ((x * 3 + y + seed * 5) & 255);
}

static void close_side(side *s) {
    RELEASE(s->finished); RELEASE(s->scissor); RELEASE(s->cb); RELEASE(s->ps); RELEASE(s->vs); RELEASE(s->c); RELEASE(s->d);
}

static HRESULT open_side(side *s, IDXGIAdapter1 *adapter) {
    static const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const D3D11_BUFFER_DESC cb = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    const D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
    D3D11_RASTERIZER_DESC raster;
    PFN_D3D11_CREATE_DEVICE create = (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(dxv_load(L"d3d11.dll"), "D3D11CreateDevice");
    pD3DCompile compile = (pD3DCompile)(void *)GetProcAddress(dxv_load(L"d3dcompiler_47.dll"), "D3DCompile");
    ID3DBlob *b = NULL;
    HRESULT hr = E_NOINTERFACE;
    memset(s, 0, sizeof(*s));
    if (!create || !compile) return hr;
    CHECK(create((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &s->d, NULL, &s->c));
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "vs", "vs_5_0", 0, 0, &b, NULL));
    CHECK(ID3D11Device_CreateVertexShader(s->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s->vs));
    RELEASE(b);
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "ps", "ps_5_0", 0, 0, &b, NULL));
    CHECK(ID3D11Device_CreatePixelShader(s->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s->ps));
    CHECK(ID3D11Device_CreateBuffer(s->d, &cb, NULL, &s->cb));
    memset(&raster, 0, sizeof(raster));
    raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE; raster.ScissorEnable = TRUE;
    CHECK(ID3D11Device_CreateRasterizerState(s->d, &raster, &s->scissor));
    CHECK(ID3D11Device_CreateQuery(s->d, &query, &s->finished));
done:
    RELEASE(b);
    return hr;
}

static HRESULT finish(side *s) {
    const ULONGLONG until = GetTickCount64() + 5000;
    HRESULT hr;
    ID3D11DeviceContext_End(s->c, (ID3D11Asynchronous *)s->finished);
    ID3D11DeviceContext_Flush(s->c);
    while ((hr = ID3D11DeviceContext_GetData(s->c, (ID3D11Asynchronous *)s->finished, NULL, 0, 0)) == S_FALSE) {
        if (GetTickCount64() > until) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        Sleep(1);
    }
    return hr;
}

static HRESULT texture(side *s, UINT width, UINT height, int shared, int staging, ID3D11Texture2D **out) {
    const D3D11_TEXTURE2D_DESC d = {width, height, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT,
        staging ? 0u : (UINT)(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE), staging ? (UINT)D3D11_CPU_ACCESS_READ : 0u,
        shared ? (UINT)D3D11_RESOURCE_MISC_SHARED : 0u};
    return ID3D11Device_CreateTexture2D(s->d, &d, NULL, out);
}

/* the other device's texture */
static HRESULT opened(ID3D11Texture2D *from, side *to, ID3D11Texture2D **out) {
    IDXGIResource *resource = NULL;
    HANDLE handle = NULL;
    HRESULT hr;
    CHECK(ID3D11Texture2D_QueryInterface(from, &IID_IDXGIResource, (void **)&resource));
    CHECK(IDXGIResource_GetSharedHandle(resource, &handle));
    CHECK(ID3D11Device_OpenSharedResource(to->d, handle, &IID_ID3D11Texture2D, (void **)out));
done:
    RELEASE(resource);
    return hr;
}

static HRESULT draw(side *s, ID3D11Texture2D *t, unsigned seed, int whole) {
    const D3D11_VIEWPORT view = {0, 0, W, H, 0, 1};
    const D3D11_RECT all = {0, 0, W, H}, part = {LEFT, TOP, RIGHT, BOTTOM};
    const UINT constants[4] = {seed, 0, 0, 0};
    ID3D11RenderTargetView *target = NULL;
    const HRESULT hr = ID3D11Device_CreateRenderTargetView(s->d, (ID3D11Resource *)t, NULL, &target);
    if (FAILED(hr)) return hr;
    ID3D11DeviceContext_UpdateSubresource(s->c, (ID3D11Resource *)s->cb, 0, NULL, constants, 0, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(s->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s->c, s->vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s->c, s->ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s->c, 0, 1, &s->cb);
    ID3D11DeviceContext_RSSetState(s->c, s->scissor);
    ID3D11DeviceContext_RSSetViewports(s->c, 1, &view);
    ID3D11DeviceContext_RSSetScissorRects(s->c, 1, whole ? &all : &part);
    ID3D11DeviceContext_OMSetRenderTargets(s->c, 1, &target, NULL);
    ID3D11DeviceContext_Draw(s->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s->c, 0, NULL, NULL);
    ID3D11RenderTargetView_Release(target);
    return S_OK;
}

/* outside the rectangle the pattern of one seed, inside that of another one */
static void same(result *r, side *s, ID3D11Texture2D *t, const char *what, unsigned outside, unsigned inside) {
    ID3D11Texture2D *back = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    unsigned lost[2] = {0, 0}, x0 = 0, y0 = 0;
    uint32_t got = 0, want = 0;
    HRESULT hr;
    ++r->checks;
    CHECK(texture(s, W, H, 0, 1, &back));
    ID3D11DeviceContext_CopyResource(s->c, (ID3D11Resource *)back, (ID3D11Resource *)t);
    CHECK(ID3D11DeviceContext_Map(s->c, (ID3D11Resource *)back, 0, D3D11_MAP_READ, 0, &m));
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x) {
            const int in = x >= LEFT && x < RIGHT && y >= TOP && y < BOTTOM;
            const uint32_t expected = code(x, y, in ? inside : outside), value = ((const uint32_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch))[x];
            if (value == expected) continue;
            if (!lost[0] && !lost[1]) { x0 = x; y0 = y; got = value; want = expected; }
            ++lost[in];
        }
    ID3D11DeviceContext_Unmap(s->c, (ID3D11Resource *)back, 0);
done:
    if (FAILED(hr) || lost[0] || lost[1]) {
        const size_t used = strlen(r->text);
        ++r->wrong;
        snprintf(r->text + used, sizeof(r->text) - used, " %s:hr=0x%08lx,outside=%u,inside=%u,at=%u/%u:%08x-not-%08x", what, (unsigned long)hr,
                 lost[0], lost[1], x0, y0, got, want);
    }
    RELEASE(back);
}

static HRESULT run(side *a, side *b, result *r) {
    static uint32_t part[(BOTTOM - TOP) * (RIGHT - LEFT)];
    const D3D11_BOX box = {LEFT, TOP, 0, RIGHT, BOTTOM, 1};
    ID3D11Texture2D *at_a = NULL, *at_b = NULL, *own = NULL;
    HRESULT hr;

    /* A draws, B's first drawing is a small rectangle */
    CHECK(texture(a, W, H, 1, 0, &at_a));
    CHECK(draw(a, at_a, 1, 1)); CHECK(finish(a));
    CHECK(opened(at_a, b, &at_b));
    CHECK(draw(b, at_b, 2, 0)); CHECK(finish(b));
    same(r, b, at_b, "draw-b", 1, 2);
    same(r, a, at_a, "draw-a", 1, 2);
    /* A draws all of it again, B the rectangle again */
    CHECK(draw(a, at_a, 3, 1)); CHECK(finish(a));
    CHECK(draw(b, at_b, 4, 0)); CHECK(finish(b));
    same(r, a, at_a, "again-a", 3, 4);
    /* B writes the rectangle by the processor while its own copy of the texture still runs */
    CHECK(texture(b, W, H, 0, 0, &own));
    for (unsigned y = TOP; y < BOTTOM; ++y)
        for (unsigned x = LEFT; x < RIGHT; ++x) part[(y - TOP) * (RIGHT - LEFT) + x - LEFT] = code(x, y, 5);
    ID3D11DeviceContext_CopyResource(b->c, (ID3D11Resource *)own, (ID3D11Resource *)at_b);
    ID3D11DeviceContext_UpdateSubresource(b->c, (ID3D11Resource *)at_b, 0, &box, part, (RIGHT - LEFT) * 4, 0);
    CHECK(finish(b));
    same(r, a, at_a, "write-a", 3, 5);
    same(r, b, own, "write-copy", 3, 4);
    RELEASE(own); RELEASE(at_b); RELEASE(at_a);

    /* the same, B's first use is a copy of the rectangle */
    CHECK(texture(a, W, H, 1, 0, &at_a));
    CHECK(draw(a, at_a, 6, 1)); CHECK(finish(a));
    CHECK(opened(at_a, b, &at_b));
    CHECK(texture(b, W, H, 0, 0, &own));
    CHECK(draw(b, own, 7, 1));
    ID3D11DeviceContext_CopySubresourceRegion(b->c, (ID3D11Resource *)at_b, 0, LEFT, TOP, 0, (ID3D11Resource *)own, 0, &box);
    CHECK(finish(b));
    same(r, a, at_a, "copy-a", 6, 7);
    RELEASE(own); RELEASE(at_b); RELEASE(at_a);

    /* B draws first, then A, who made the texture, a rectangle */
    CHECK(texture(a, W, H, 1, 0, &at_a));
    CHECK(opened(at_a, b, &at_b));
    CHECK(draw(b, at_b, 8, 1)); CHECK(finish(b));
    CHECK(draw(a, at_a, 9, 0)); CHECK(finish(a));
    same(r, b, at_b, "maker-b", 8, 9);
done:
    RELEASE(own); RELEASE(at_b); RELEASE(at_a);
    return hr;
}

HRESULT dxv_share(dxv_context *x) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    create_factory create = (create_factory)(void *)GetProcAddress(dxv_load(L"dxgi.dll"), "CreateDXGIFactory1");
    static result r[2];
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter1 *adapter[2] = {NULL, NULL};
    DXGI_ADAPTER_DESC1 desc;
    char name[128], reference[40] = "none";
    HRESULT hr = E_NOINTERFACE;
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    if (!create) goto done;
    CHECK(create(&IID_IDXGIFactory4, (void **)&factory));
    CHECK(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter[0]));
    CHECK(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void **)&adapter[1]));
    CHECK(IDXGIAdapter1_GetDesc1(adapter[0], &desc));
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
    dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    memset(r, 0, sizeof(r));
    for (int warp = 0; warp < 2; ++warp) {
        side a, b;
        HRESULT ran;
        memset(&b, 0, sizeof(b));
        dxv_stage_set(x, warp ? DXV_STAGE_CHECK : DXV_STAGE_DRAW);
        ran = open_side(&a, adapter[warp]);
        if (SUCCEEDED(ran)) ran = open_side(&b, adapter[warp]);
        if (SUCCEEDED(ran)) ran = run(&a, &b, &r[warp]);
        close_side(&b); close_side(&a);
        if (warp) {
            if (FAILED(ran)) snprintf(reference, sizeof(reference), "hr=0x%08lx", (unsigned long)ran);
            else snprintf(reference, sizeof(reference), "%u of %u wrong", r[1].wrong, r[1].checks);
        } else if (FAILED(ran)) { hr = ran; goto done; }
    }
    snprintf(x->s->tiles, sizeof(x->s->tiles), "share: %u of %u checks wrong%s (reference: %s)", r[0].wrong, r[0].checks, r[0].text, reference);
    /* a statement which the reference does not bear out either says nothing about the driver */
    x->s->compared = r[0].wrong && r[1].wrong ? 0 : r[0].wrong ? 2 : 1;
done:
    RELEASE(adapter[0]); RELEASE(adapter[1]); RELEASE(factory);
    return hr;
}
