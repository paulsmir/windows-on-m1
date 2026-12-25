/* dx-visible, the cases "video-": planar video textures (NV12, P010) and the
 * Direct3D 11 video processor, as players, browsers and Media Foundation use
 * them. Every expected value is computed here, from the pattern or from the
 * standards (ITU-R BT.601, BT.709, BT.2020), not taken from another driver:
 * converters differ by more than a wrong matrix does. The texture cases run on
 * WARP too, which proves the case itself; WARP has no video processor.
 * Known differences of AMD's driver (Radeon Graphics, December 2026): "wide":
 * ten-bit BT.601 is off by up to 40 of 255; "state": it runs dispatches and
 * drawings which a predicate skips on WARP.
 * APPLE_AGX_* are switches of the driver under test, set in this process only;
 * other drivers do not know them. */
#define COBJMACROS
#define INITGUID
#include "dxv_shared.h"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)

enum { CS_READ, CS_READ_ARRAY, CS_WRITE_UNORM, CS_WRITE_UINT, CS_APP, CS_COUNT };
enum { W = 64, H = 48, BYTES = 256 * 256 * 3 };

typedef struct {
    ID3D11Device *d;
    ID3D11DeviceContext *c;
    ID3D11VideoDevice *v;
    ID3D11VideoContext *vc;
    ID3D11VideoContext1 *vc1;
    ID3D11ComputeShader *cs[CS_COUNT];
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps_read, *ps_write;
    ID3D11Buffer *cb;
    unsigned checks, wrong;
    char text[280], note[120];
} rig;

static int offline;
static const DXGI_FORMAT planar[2] = {DXGI_FORMAT_NV12, DXGI_FORMAT_P010};
static const char *const planar_name[2] = {"nv12", "p010"};

/* one checked statement; the first wrong ones are named in the result */
static int judge(rig *r, int right, const char *format, ...) {
    ++r->checks;
    if (!right) {
        const size_t used = strlen(r->text);
        va_list a;
        ++r->wrong;
        va_start(a, format);
        if (used + 2 < sizeof(r->text)) {
            r->text[used] = ' ';
            vsnprintf(r->text + used + 1, sizeof(r->text) - used - 1, format, a);
        }
        va_end(a);
        if (offline) {
            va_start(a, format);
            printf("  wrong: ");
            vprintf(format, a);
            printf("\n");
            va_end(a);
        }
    }
    return right;
}

static int alive(rig *r, const char *after) {
    const HRESULT hr = ID3D11Device_GetDeviceRemovedReason(r->d);
    return judge(r, hr == S_OK, "%s-removed-the-device-0x%08lx", after, (unsigned long)hr);
}

static const char hlsl[] =
    "cbuffer c : register(b0) { uint4 p; float4 k; };"
    "Texture2D<float4> f : register(t0); Texture2D<uint4> u : register(t1); Texture2DArray<float4> fa : register(t0); Texture2DArray<uint4> ua : register(t1); SamplerState s : register(s0);"
    "RWTexture2D<float4> of : register(u0); RWTexture2D<unorm float4> on : register(u0); RWTexture2D<uint4> ou : register(u0);"
    "uint2 code(uint2 a) {"
    "  uint2 v = p.y ? uint2(16 + (a.x * 11 + a.y * 5) % 220, 16 + (a.x * 3 + a.y * 17) % 220) : uint2(16 + (a.x * 7 + a.y * 13) % 200, 0);"
    "  return p.z ? (v * 4 + ((a.x + a.y) & 3)) * 64 : v; }"
    "float4 get(uint2 a) { return p.x ? float4(u.Load(int3(a, 0))) : f.Load(int3(a, 0)) * k.x; }"
    "[numthreads(8,8,1)] void cs_read(uint3 i : SV_DispatchThreadID) { of[i.xy] = get(i.xy); }"
    "[numthreads(8,8,1)] void cs_read_array(uint3 i : SV_DispatchThreadID) { of[i.xy] = p.x ? float4(ua.Load(int4(i.xy, 0, 0))) : fa.Load(int4(i.xy, 0, 0)) * k.x; }"
    "[numthreads(8,8,1)] void cs_write_unorm(uint3 i : SV_DispatchThreadID) { on[i.xy] = float4(code(i.xy) / k.x, 0, 0); }"
    "[numthreads(8,8,1)] void cs_write_uint(uint3 i : SV_DispatchThreadID) { uint2 v = code(i.xy); ou[i.xy] = p.w ? uint4(v.x | v.y << 16, 0, 0, 0) : uint4(v, 0, 0); }"
    "[numthreads(8,8,1)] void cs_app(uint3 i : SV_DispatchThreadID) { of[i.xy] = f.SampleLevel(s, (i.xy + 0.5) / 16, 0) * k + float4(p) / 256; }"
    "float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 2 ? 3 : -1, i == 1 ? 3 : -1, 0, 1); }"
    "float4 ps_read(float4 a : SV_Position) : SV_Target { return get(uint2(a.xy)); }"
    "float4 ps_write(float4 a : SV_Position) : SV_Target { return float4(code(uint2(a.xy)) / k.x, 0, 1); }";

static HRESULT shaders(rig *r) {
    static const char *const entry[CS_COUNT] = {"cs_read", "cs_read_array", "cs_write_unorm", "cs_write_uint", "cs_app"};
    pD3DCompile compile = (pD3DCompile)(void *)GetProcAddress(dxv_load(L"d3dcompiler_47.dll"), "D3DCompile");
    const D3D11_BUFFER_DESC cb = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3DBlob *b = NULL;
    HRESULT hr = E_NOINTERFACE;
    if (!compile) return hr;
    for (int i = 0; i < CS_COUNT; ++i) {
        CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, entry[i], "cs_5_0", 0, 0, &b, NULL));
        CHECK(ID3D11Device_CreateComputeShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &r->cs[i]));
        RELEASE(b);
    }
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "vs", "vs_5_0", 0, 0, &b, NULL));
    CHECK(ID3D11Device_CreateVertexShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &r->vs));
    RELEASE(b);
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "ps_read", "ps_5_0", 0, 0, &b, NULL));
    CHECK(ID3D11Device_CreatePixelShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &r->ps_read));
    RELEASE(b);
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "ps_write", "ps_5_0", 0, 0, &b, NULL));
    CHECK(ID3D11Device_CreatePixelShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &r->ps_write));
    CHECK(ID3D11Device_CreateBuffer(r->d, &cb, NULL, &r->cb));
done:
    RELEASE(b);
    return hr;
}

static void constants(rig *r, UINT p0, UINT p1, UINT p2, UINT p3, float k0, float k1, float k2, float k3) {
    struct { UINT p[4]; float k[4]; } v = {{p0, p1, p2, p3}, {k0, k1, k2, k3}};
    ID3D11DeviceContext_UpdateSubresource(r->c, (ID3D11Resource *)r->cb, 0, NULL, &v, 0, 0);
}

/* ---- planar pictures in memory: rows of w * unit bytes, luma then chroma, without padding ---- */

static UINT unit_of(DXGI_FORMAT f) { return f == DXGI_FORMAT_NV12 ? 1u : 2u; }
static UINT size_of(DXGI_FORMAT f, UINT w, UINT h) { return w * h * 3 / 2 * unit_of(f); }

/* the shaders' function code() */
static UINT code_of(DXGI_FORMAT f, UINT plane, UINT x, UINT y, UINT component) {
    const UINT v = !plane ? 16 + (x * 7 + y * 13) % 200 : component ? 16 + (x * 3 + y * 17) % 220 : 16 + (x * 11 + y * 5) % 220;
    return f == DXGI_FORMAT_NV12 ? v : (v * 4 + ((x + y) & 3)) * 64;
}

static void store(DXGI_FORMAT f, uint8_t *at, UINT value) {
    at[0] = (uint8_t)value;
    if (unit_of(f) == 2) at[1] = (uint8_t)(value >> 8);
}

static void pattern(DXGI_FORMAT f, UINT w, UINT h, UINT shift, uint8_t *out) {
    const UINT u = unit_of(f);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) store(f, out + (y * w + x) * u, code_of(f, 0, x + shift, y, 0));
    for (UINT y = 0; y < h / 2; ++y)
        for (UINT x = 0; x < w; ++x) store(f, out + ((h + y) * w + x) * u, code_of(f, 1, x / 2 + shift, y, x & 1));
}

/* 8-bit codes, for P010 the same colour in ten bits */
static void flat(DXGI_FORMAT f, UINT w, UINT h, UINT left, UINT top, UINT right, UINT bottom, const UINT yuv[3], uint8_t *out) {
    const UINT u = unit_of(f), m = u == 1 ? 1 : 256;
    for (UINT y = top; y < bottom; ++y)
        for (UINT x = left; x < right; ++x) {
            store(f, out + (y * w + x) * u, yuv[0] * m);
            store(f, out + ((h + y / 2) * w + x) * u, yuv[1 + (x & 1)] * m);
        }
}

/* one slice between tight memory and memory with a pitch */
static void rows(DXGI_FORMAT f, UINT w, UINT h, uint8_t *to, UINT to_pitch, const uint8_t *from, UINT from_pitch) {
    for (UINT y = 0; y < h * 3 / 2; ++y) memcpy(to + (size_t)y * to_pitch, from + (size_t)y * from_pitch, (size_t)w * unit_of(f));
}

static HRESULT texture(rig *r, DXGI_FORMAT f, UINT w, UINT h, UINT slices, UINT bind, D3D11_USAGE usage, const uint8_t *tight, ID3D11Texture2D **out) {
    D3D11_TEXTURE2D_DESC d = {w, h, 1, slices, f, {1, 0}, usage, bind, usage == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE : 0u, 0};
    D3D11_SUBRESOURCE_DATA init[4] = {0};
    const UINT row = w * unit_of(f), pitch = row + 64; /* not the driver's own pitch */
    uint8_t *padded = NULL;
    HRESULT hr;
    if (tight) {
        padded = (uint8_t *)calloc(slices, (size_t)pitch * h * 3 / 2);
        if (!padded) return E_OUTOFMEMORY;
        for (UINT i = 0; i < slices; ++i) {
            uint8_t *at = padded + (size_t)i * pitch * h * 3 / 2;
            rows(f, w, h, at, pitch, tight + (size_t)i * size_of(f, w, h), row);
            init[i].pSysMem = at; init[i].SysMemPitch = pitch;
        }
    }
    hr = ID3D11Device_CreateTexture2D(r->d, &d, tight ? init : NULL, out);
    free(padded);
    return hr;
}

static HRESULT read_planar(rig *r, ID3D11Texture2D *t, UINT slice, uint8_t *tight) {
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *back = NULL;
    HRESULT hr;
    ID3D11Texture2D_GetDesc(t, &d);
    CHECK(texture(r, d.Format, d.Width, d.Height, 1, 0, D3D11_USAGE_STAGING, NULL, &back));
    ID3D11DeviceContext_CopySubresourceRegion(r->c, (ID3D11Resource *)back, 0, 0, 0, 0, (ID3D11Resource *)t, slice, NULL);
    CHECK(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)back, 0, D3D11_MAP_READ, 0, &m));
    rows(d.Format, d.Width, d.Height, tight, d.Width * unit_of(d.Format), (const uint8_t *)m.pData, m.RowPitch);
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)back, 0);
done:
    RELEASE(back);
    return hr;
}

static void same(rig *r, const char *what, int p, ID3D11Texture2D *t, UINT slice, const uint8_t *expected) {
    static uint8_t got[BYTES];
    D3D11_TEXTURE2D_DESC d;
    UINT bytes, at = 0;
    HRESULT hr;
    ID3D11Texture2D_GetDesc(t, &d);
    bytes = size_of(d.Format, d.Width, d.Height);
    memset(got, 0xAA, sizeof(got));
    hr = read_planar(r, t, slice, got);
    while (at < bytes && got[at] == expected[at]) ++at;
    judge(r, SUCCEEDED(hr) && at == bytes, "%s-%s:hr=0x%08lx,byte%u=%u-not-%u", planar_name[p], what, (unsigned long)hr, at,
          at < bytes ? got[at] : 0, at < bytes ? expected[at] : 0);
}

static int made(rig *r, const char *what, int p, HRESULT hr) {
    return judge(r, SUCCEEDED(hr), "%s-%s-hr=0x%08lx", planar_name[p], what, (unsigned long)hr);
}

/* ---- video-create: default, staging and array textures, with and without first contents ---- */
static void case_create(rig *r) {
    static uint8_t want[2 * BYTES];
    for (int p = 0; p < 2; ++p) {
        static const UINT binds[] = {0, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
        const DXGI_FORMAT f = planar[p];
        const UINT bytes = size_of(f, W, H);
        ID3D11Texture2D *t = NULL;
        for (UINT i = 0; i < 2; ++i) pattern(f, W, H, 5 * i, want + i * bytes);
        for (int i = 0; i < 3; ++i) {
            if (made(r, "default", p, texture(r, f, W, H, 1, binds[i], D3D11_USAGE_DEFAULT, want, &t))) same(r, "default", p, t, 0, want);
            RELEASE(t);
            made(r, "empty", p, texture(r, f, W, H, 1, binds[i], D3D11_USAGE_DEFAULT, NULL, &t));
            RELEASE(t);
        }
        if (made(r, "staging", p, texture(r, f, W, H, 1, 0, D3D11_USAGE_STAGING, want + bytes, &t))) same(r, "staging", p, t, 0, want + bytes);
        RELEASE(t);
        /* the runtime allows larger arrays of planar textures to decoders only */
        if (made(r, "array", p, texture(r, f, W, H, 2, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, want, &t)))
            for (UINT i = 0; i < 2; ++i) same(r, "array", p, t, i, want + i * bytes);
        RELEASE(t);
        /* two rows: the smallest chroma plane, and a size which is no power of two */
        pattern(f, 2, 2, 3, want);
        if (made(r, "2x2", p, texture(r, f, 2, 2, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, want, &t))) same(r, "2x2", p, t, 0, want);
        RELEASE(t);
        pattern(f, 198, 110, 3, want);
        if (made(r, "198x110", p, texture(r, f, 198, 110, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, want, &t))) same(r, "198x110", p, t, 0, want);
        RELEASE(t);
    }
}

/* the box of one picture put into another, in tight memory */
static void paste(DXGI_FORMAT f, uint8_t *to, UINT x, UINT y, const uint8_t *from, UINT left, UINT top, UINT w, UINT h) {
    const UINT u = unit_of(f);
    for (UINT i = 0; i < h; ++i) memcpy(to + ((y + i) * W + x) * u, from + ((top + i) * W + left) * u, (size_t)w * u);
    for (UINT i = 0; i < h / 2; ++i) memcpy(to + ((H + y / 2 + i) * W + x) * u, from + ((H + top / 2 + i) * W + left) * u, (size_t)w * u);
}

/* ---- video-copy: staging to default and back, whole and a box; UpdateSubresource ---- */
static void case_copy(rig *r) {
    static uint8_t a[BYTES], b[BYTES], want[BYTES], box_data[BYTES];
    for (int p = 0; p < 2; ++p) {
        const DXGI_FORMAT f = planar[p];
        const UINT row = W * unit_of(f);
        const D3D11_BOX box = {16, 8, 0, 42, 30, 1};
        ID3D11Texture2D *stage = NULL, *t = NULL, *second = NULL;
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr;
        pattern(f, W, H, 0, a);
        pattern(f, W, H, 9, b);
        if (!made(r, "staging", p, texture(r, f, W, H, 1, 0, D3D11_USAGE_STAGING, NULL, &stage)) ||
            !made(r, "default", p, texture(r, f, W, H, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, NULL, &t)) ||
            !made(r, "second", p, texture(r, f, W, H, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, a, &second))) goto next;
        hr = ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)stage, 0, D3D11_MAP_WRITE, 0, &m);
        if (!made(r, "map-write", p, hr)) goto next;
        rows(f, W, H, (uint8_t *)m.pData, m.RowPitch, a, row);
        ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)stage, 0);
        ID3D11DeviceContext_CopySubresourceRegion(r->c, (ID3D11Resource *)t, 0, 0, 0, 0, (ID3D11Resource *)stage, 0, NULL);
        same(r, "copy-whole", p, t, 0, a);
        ID3D11DeviceContext_UpdateSubresource(r->c, (ID3D11Resource *)t, 0, NULL, b, row, 0);
        same(r, "update-whole", p, t, 0, b);
        ID3D11DeviceContext_CopySubresourceRegion(r->c, (ID3D11Resource *)t, 0, 4, 10, 0, (ID3D11Resource *)stage, 0, &box);
        memcpy(want, b, sizeof(want));
        paste(f, want, 4, 10, a, box.left, box.top, box.right - box.left, box.bottom - box.top);
        same(r, "copy-box", p, t, 0, want);
        ID3D11DeviceContext_CopyResource(r->c, (ID3D11Resource *)second, (ID3D11Resource *)t);
        same(r, "copy-resource", p, second, 0, want);
        { /* UpdateSubresource of a box: its rows, then its chroma rows, with one pitch */
            const UINT bw = box.right - box.left, bh = box.bottom - box.top, pitch = bw * unit_of(f) + 32;
            for (UINT y = 0; y < bh; ++y) memcpy(box_data + y * pitch, a + ((box.top + y) * W + box.left) * unit_of(f), (size_t)bw * unit_of(f));
            for (UINT y = 0; y < bh / 2; ++y)
                memcpy(box_data + (bh + y) * pitch, a + ((H + box.top / 2 + y) * W + box.left) * unit_of(f), (size_t)bw * unit_of(f));
            ID3D11DeviceContext_UpdateSubresource(r->c, (ID3D11Resource *)t, 0, &box, box_data, pitch, 0);
            paste(f, want, box.left, box.top, a, box.left, box.top, bw, bh);
            same(r, "update-box", p, t, 0, want);
        }
    next:
        RELEASE(stage); RELEASE(t); RELEASE(second);
    }
}

/* ---- video-views, video-target ---- */

/* the floats which a shader read from a plane */
static void same_floats(rig *r, const char *what, int p, ID3D11Texture2D *t, UINT plane) {
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *back = NULL;
    HRESULT hr;
    UINT bad = 0, bx = 0, by = 0;
    float worst = 0, got = 0;
    ID3D11Texture2D_GetDesc(t, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(r->d, &d, NULL, &back));
    ID3D11DeviceContext_CopyResource(r->c, (ID3D11Resource *)back, (ID3D11Resource *)t);
    CHECK(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)back, 0, D3D11_MAP_READ, 0, &m));
    for (UINT y = 0; y < (plane ? H / 2u : H); ++y)
        for (UINT x = 0; x < (plane ? W / 2u : W); ++x)
            for (UINT c = 0; c <= plane; ++c) {
                const float v = ((const float *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch))[x * 4 + c];
                const float e = (float)fabs(v - (float)code_of(planar[p], plane, x, y, c));
                if (!(e < 0.1f) && !bad++) { bx = x; by = y; worst = e; got = v; }
            }
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)back, 0);
done:
    judge(r, SUCCEEDED(hr) && !bad, "%s-%s:hr=0x%08lx,%u-texels,at(%u,%u)=%.1f-off-by-%.1f", planar_name[p], what, (unsigned long)hr, bad, bx, by, got, worst);
    RELEASE(back);
}

static void unbind(rig *r) {
    ID3D11ShaderResourceView *no_srv[2] = {0};
    ID3D11UnorderedAccessView *no_uav = NULL;
    ID3D11DeviceContext_CSSetShaderResources(r->c, 0, 2, no_srv);
    ID3D11DeviceContext_PSSetShaderResources(r->c, 0, 2, no_srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &no_uav, NULL);
    ID3D11DeviceContext_OMSetRenderTargets(r->c, 0, NULL, NULL);
}

static void triangle(rig *r, ID3D11PixelShader *ps, UINT w, UINT h) {
    const D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_RSSetViewports(r->c, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(r->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(r->c, r->vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(r->c, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(r->c, 0, 1, &r->cb);
    ID3D11DeviceContext_Draw(r->c, 3, 0);
}

static const DXGI_FORMAT view_format[2][2][2] = { /* format, plane, unorm or uint */
    {{DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT}, {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UINT}},
    {{DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT}, {DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT}}};

static void case_views(rig *r) {
    static uint8_t want[2 * BYTES], empty[2 * BYTES];
    const D3D11_TEXTURE2D_DESC fd = {W, H, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *result = NULL;
    ID3D11UnorderedAccessView *result_uav = NULL;
    ID3D11RenderTargetView *result_rtv = NULL;
    HRESULT hr;
    CHECK(ID3D11Device_CreateTexture2D(r->d, &fd, NULL, &result));
    CHECK(ID3D11Device_CreateUnorderedAccessView(r->d, (ID3D11Resource *)result, NULL, &result_uav));
    CHECK(ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)result, NULL, &result_rtv));
    for (int p = 0; p < 2; ++p) {
        const DXGI_FORMAT f = planar[p];
        const UINT bytes = size_of(f, W, H);
        for (UINT slices = 1; slices <= 2; ++slices) { /* in the array the second slice */
            ID3D11Texture2D *t = NULL;
            pattern(f, W, H, 7, want);
            pattern(f, W, H, 0, want + (slices - 1) * bytes);
            if (!made(r, "texture", p, texture(r, f, W, H, slices, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, want, &t))) continue;
            for (UINT plane = 0; plane < 2; ++plane)
                for (UINT is_uint = 0; is_uint < 2; ++is_uint) {
                    D3D11_SHADER_RESOURCE_VIEW_DESC d = {0};
                    ID3D11ShaderResourceView *v = NULL;
                    static const float grey[4] = {0.5f, 0.5f, 0.5f, 0.5f};
                    d.Format = view_format[p][plane][is_uint];
                    d.ViewDimension = slices > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DARRAY : D3D11_SRV_DIMENSION_TEXTURE2D;
                    d.Texture2D.MipLevels = 1; /* the same place in both */
                    if (slices > 1) { d.Texture2DArray.FirstArraySlice = 1; d.Texture2DArray.ArraySize = 1; }
                    if (!made(r, "srv", p, ID3D11Device_CreateShaderResourceView(r->d, (ID3D11Resource *)t, &d, &v))) continue;
                    constants(r, is_uint, 0, 0, 0, p ? 65535.0f : 255.0f, 0, 0, 0);
                    ID3D11DeviceContext_ClearRenderTargetView(r->c, result_rtv, grey);
                    ID3D11DeviceContext_CSSetShader(r->c, r->cs[slices > 1 ? CS_READ_ARRAY : CS_READ], NULL, 0);
                    ID3D11DeviceContext_CSSetConstantBuffers(r->c, 0, 1, &r->cb);
                    ID3D11DeviceContext_CSSetShaderResources(r->c, is_uint, 1, &v);
                    ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &result_uav, NULL);
                    ID3D11DeviceContext_Dispatch(r->c, W / 8, H / 8, 1);
                    unbind(r);
                    same_floats(r, plane ? is_uint ? "cs-chroma-uint" : "cs-chroma" : is_uint ? "cs-luma-uint" : "cs-luma", p, result, plane);
                    if (slices > 1) { RELEASE(v); continue; }
                    ID3D11DeviceContext_ClearRenderTargetView(r->c, result_rtv, grey);
                    ID3D11DeviceContext_OMSetRenderTargets(r->c, 1, &result_rtv, NULL);
                    ID3D11DeviceContext_PSSetShaderResources(r->c, is_uint, 1, &v);
                    triangle(r, r->ps_read, W, H);
                    unbind(r);
                    same_floats(r, plane ? is_uint ? "ps-chroma-uint" : "ps-chroma" : is_uint ? "ps-luma-uint" : "ps-luma", p, result, plane);
                    RELEASE(v);
                }
            RELEASE(t);
        }
        for (UINT kind = 0; kind < (p ? 3u : 2u); ++kind) { /* unorm, uint; P010's chroma also as R32_UINT */
            ID3D11Texture2D *t = NULL;
            memset(empty, 0, bytes);
            pattern(f, W, H, 0, want);
            if (!made(r, "uav-texture", p, texture(r, f, W, H, 1, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, empty, &t))) continue;
            for (UINT plane = 0; plane < 2; ++plane) {
                D3D11_UNORDERED_ACCESS_VIEW_DESC d = {0};
                ID3D11UnorderedAccessView *v = NULL;
                d.Format = kind == 2 && plane ? DXGI_FORMAT_R32_UINT : view_format[p][plane][kind != 0];
                d.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                if (!made(r, kind == 2 ? "uav-r32" : "uav", p, ID3D11Device_CreateUnorderedAccessView(r->d, (ID3D11Resource *)t, &d, &v))) continue;
                constants(r, 0, plane, (UINT)p, kind == 2 && plane, p ? 65535.0f : 255.0f, 0, 0, 0);
                ID3D11DeviceContext_CSSetShader(r->c, r->cs[kind ? CS_WRITE_UINT : CS_WRITE_UNORM], NULL, 0);
                ID3D11DeviceContext_CSSetConstantBuffers(r->c, 0, 1, &r->cb);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &v, NULL);
                ID3D11DeviceContext_Dispatch(r->c, W / 8, H / 8, 1);
                unbind(r);
                RELEASE(v);
                if (!plane) { /* only the luma is written so far */
                    static uint8_t half[BYTES];
                    memset(half, 0, sizeof(half));
                    memcpy(half, want, (size_t)W * H * unit_of(f));
                    same(r, "uav-luma-only", p, t, 0, half);
                }
            }
            same(r, kind == 2 ? "uav-write-r32" : kind ? "uav-write-uint" : "uav-write", p, t, 0, want);
            RELEASE(t);
        }
    }
done:
    judge(r, SUCCEEDED(hr), "result-hr=0x%08lx", (unsigned long)hr);
    RELEASE(result_rtv); RELEASE(result_uav); RELEASE(result);
}

static void case_target(rig *r) {
    static uint8_t want[BYTES];
    for (int p = 0; p < 2; ++p) {
        const DXGI_FORMAT f = planar[p];
        const UINT grey[3] = {80, 160, 48};
        ID3D11Texture2D *t = NULL;
        ID3D11RenderTargetView *v[2] = {NULL, NULL};
        if (!made(r, "target-texture", p, texture(r, f, W, H, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, NULL, &t))) continue;
        for (UINT plane = 0; plane < 2; ++plane) {
            D3D11_RENDER_TARGET_VIEW_DESC d = {0};
            const float s = p ? 256.0f / 65535.0f : 1.0f / 255.0f;
            const float colour[4] = {(float)(plane ? grey[1] : grey[0]) * s, (float)grey[2] * s, 0, 1};
            d.Format = view_format[p][plane][0];
            d.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (made(r, "rtv", p, ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)t, &d, &v[plane])))
                ID3D11DeviceContext_ClearRenderTargetView(r->c, v[plane], colour);
        }
        flat(f, W, H, 0, 0, W, H, grey, want);
        same(r, "clear", p, t, 0, want);
        for (UINT plane = 0; plane < 2 && v[0] && v[1]; ++plane) {
            constants(r, 0, plane, (UINT)p, 0, p ? 65535.0f : 255.0f, 0, 0, 0);
            ID3D11DeviceContext_OMSetRenderTargets(r->c, 1, &v[plane], NULL);
            triangle(r, r->ps_write, W >> plane, H >> plane);
            unbind(r);
        }
        pattern(f, W, H, 0, want);
        same(r, "draw", p, t, 0, want);
        RELEASE(v[0]); RELEASE(v[1]); RELEASE(t);
    }
}

/* ---- video-shared: a planar texture in two devices, of this process and of another one ---- */

static HRESULT open_rig(rig *r, IDXGIAdapter1 *adapter);
static void close_rig(rig *r);
static HRESULT open_adapter(int warp, IDXGIAdapter1 **out);

enum { SHARE_LEGACY, SHARE_KEYED, SHARE_NT, SHARE_KINDS };
static const char *const share_name[SHARE_KINDS] = {"legacy", "keyed", "nt"};
static const UINT share_misc[SHARE_KINDS] = {D3D11_RESOURCE_MISC_SHARED, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX,
                                            D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
static int on_warp;

/* OpenSharedResource: whoever updates a shared texture without a keyed mutex must flush; that the work is done, only a query tells */
static HRESULT finish(rig *r) {
    const D3D11_QUERY_DESC d = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *q = NULL;
    HRESULT hr;
    CHECK(ID3D11Device_CreateQuery(r->d, &d, &q));
    ID3D11DeviceContext_End(r->c, (ID3D11Asynchronous *)q);
    ID3D11DeviceContext_Flush(r->c);
    for (int i = 0; i < 3000 && (hr = ID3D11DeviceContext_GetData(r->c, (ID3D11Asynchronous *)q, NULL, 0, 0)) == S_FALSE; ++i) Sleep(1);
    if (hr == S_FALSE) hr = E_FAIL;
done:
    RELEASE(q);
    return hr;
}

/* key 0: before the peer, 1: the peer's turn, 2: after it */
static HRESULT take(IDXGIKeyedMutex *k, UINT64 key) {
    const HRESULT hr = k ? IDXGIKeyedMutex_AcquireSync(k, key, 5000) : S_OK;
    return hr == S_OK ? S_OK : FAILED(hr) ? hr : E_FAIL; /* a timeout is a success code */
}
static HRESULT give(rig *r, IDXGIKeyedMutex *k, UINT64 key) { return k ? IDXGIKeyedMutex_ReleaseSync(k, key) : finish(r); }

/* both planes by a compute shader: the pattern without a shift */
static HRESULT write_planes(rig *r, int p, ID3D11Texture2D *t) {
    HRESULT hr = S_OK;
    for (UINT plane = 0; plane < 2; ++plane) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC d = {0};
        ID3D11UnorderedAccessView *v = NULL;
        d.Format = view_format[p][plane][0];
        d.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        CHECK(ID3D11Device_CreateUnorderedAccessView(r->d, (ID3D11Resource *)t, &d, &v));
        constants(r, 0, plane, (UINT)p, 0, p ? 65535.0f : 255.0f, 0, 0, 0);
        ID3D11DeviceContext_CSSetShader(r->c, r->cs[CS_WRITE_UNORM], NULL, 0);
        ID3D11DeviceContext_CSSetConstantBuffers(r->c, 0, 1, &r->cb);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &v, NULL);
        ID3D11DeviceContext_Dispatch(r->c, W / 8, H / 8, 1);
        unbind(r);
        RELEASE(v);
    }
done:
    return hr;
}

/* The peer: opens the texture, finds the creator's picture in it (shift 5), and
 * writes another one; first a box through the CPU, then all of it by a shader.
 * 0, or the step that failed. */
static int peer(rig *r, int p, int kind, HANDLE handle, HRESULT *hr) {
    static uint8_t want[BYTES], got[BYTES];
    const UINT bytes = size_of(planar[p], W, H);
    ID3D11Device1 *d1 = NULL;
    ID3D11Texture2D *t = NULL;
    IDXGIKeyedMutex *k = NULL;
    D3D11_TEXTURE2D_DESC d;
    int step = 1;
    if (kind == SHARE_NT) {
        *hr = ID3D11Device_QueryInterface(r->d, &IID_ID3D11Device1, (void **)&d1);
        if (SUCCEEDED(*hr)) *hr = ID3D11Device1_OpenSharedResource1(d1, handle, &IID_ID3D11Texture2D, (void **)&t);
    } else *hr = ID3D11Device_OpenSharedResource(r->d, handle, &IID_ID3D11Texture2D, (void **)&t);
    if (FAILED(*hr)) goto done;
    step = 2;
    ID3D11Texture2D_GetDesc(t, &d);
    if (d.Format != planar[p] || d.Width != W || d.Height != H) goto done;
    step = 3;
    if (kind != SHARE_LEGACY && FAILED(*hr = ID3D11Texture2D_QueryInterface(t, &IID_IDXGIKeyedMutex, (void **)&k))) goto done;
    if (FAILED(*hr = take(k, 1))) goto done;
    step = 4;
    pattern(planar[p], W, H, 5, want);
    if (FAILED(*hr = read_planar(r, t, 0, got)) || memcmp(got, want, bytes)) goto done;
    step = 5;
    memset(want, 0x40, bytes);
    ID3D11DeviceContext_UpdateSubresource(r->c, (ID3D11Resource *)t, 0, NULL, want, W * unit_of(planar[p]), 0);
    if (FAILED(*hr = read_planar(r, t, 0, got)) || memcmp(got, want, bytes)) goto done;
    step = 6;
    if (FAILED(*hr = write_planes(r, p, t)) || FAILED(*hr = give(r, k, 2))) goto done;
    step = 0;
done:
    RELEASE(k); RELEASE(t); RELEASE(d1);
    return step;
}

static int peer_process(int p, int kind, HANDLE handle) {
    wchar_t exe[MAX_PATH], command[MAX_PATH + 100];
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION pi = {0};
    DWORD code = 100;
    si.cb = sizeof(si);
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf_s(command, MAX_PATH + 100, L"\"%ls\" video-peer %d %d %llu %d", exe, p, kind, (unsigned long long)(ULONG_PTR)handle, on_warp);
    if (!CreateProcessW(exe, command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 101;
    if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 102);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return (int)code;
}

int dxv_video_peer_main(int argc, wchar_t **argv) {
    static rig r;
    IDXGIAdapter1 *adapter = NULL;
    HRESULT hr;
    int step = 90;
    if (argc != 6 || _wtoi(argv[2]) > 1 || _wtoi(argv[3]) >= SHARE_KINDS) return 91;
    SetEnvironmentVariableA("APPLE_AGX_D3D11_PLANAR", "1");
    SetEnvironmentVariableA("APPLE_AGX_D3D11_PLANAR_SHARED", "1");
    hr = open_adapter(_wtoi(argv[5]), &adapter);
    if (SUCCEEDED(hr)) hr = open_rig(&r, adapter);
    if (SUCCEEDED(hr)) step = peer(&r, _wtoi(argv[2]), _wtoi(argv[3]), (HANDLE)(ULONG_PTR)_wcstoui64(argv[4], NULL, 10), &hr);
    close_rig(&r);
    RELEASE(adapter);
    return step;
}

static void case_shared(rig *r) {
    static uint8_t want[BYTES], after[BYTES];
    static rig other;
    IDXGIAdapter1 *adapter = NULL;
    HRESULT hr;
    CHECK(open_adapter(on_warp, &adapter));
    CHECK(open_rig(&other, adapter));
    for (int p = 0; p < 2; ++p)
        for (int kind = 0; kind < SHARE_KINDS; ++kind)
            for (int process = 0; process < 2; ++process) {
                const D3D11_TEXTURE2D_DESC d = {W, H, 1, 1, planar[p], {1, 0}, D3D11_USAGE_DEFAULT,
                                                D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, share_misc[kind]};
                const D3D11_SUBRESOURCE_DATA init = {want, W * unit_of(planar[p]), 0};
                SECURITY_ATTRIBUTES inherit = {sizeof(inherit), NULL, TRUE};
                ID3D11Texture2D *t = NULL;
                IDXGIKeyedMutex *k = NULL;
                IDXGIResource1 *shared = NULL;
                HANDLE handle = NULL;
                char what[48];
                int step = -1;
                snprintf(what, sizeof(what), "%s-%s", share_name[kind], process ? "process" : "device");
                pattern(planar[p], W, H, 5, want);
                pattern(planar[p], W, H, 0, after);
                if (!made(r, what, p, ID3D11Device_CreateTexture2D(r->d, &d, &init, &t))) goto next;
                if (kind != SHARE_LEGACY && FAILED(hr = ID3D11Texture2D_QueryInterface(t, &IID_IDXGIKeyedMutex, (void **)&k))) goto next;
                if (FAILED(hr = ID3D11Texture2D_QueryInterface(t, &IID_IDXGIResource1, (void **)&shared))) goto next;
                hr = kind == SHARE_NT ? IDXGIResource1_CreateSharedHandle(shared, &inherit, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &handle) :
                                        IDXGIResource1_GetSharedHandle(shared, &handle);
                if (FAILED(hr) || FAILED(hr = take(k, 0))) goto next;
                same(r, what, p, t, 0, want); /* without the mutex its contents are undefined */
                if (FAILED(hr = give(r, k, 1))) goto next;
                step = process ? peer_process(p, kind, handle) : peer(&other, p, kind, handle, &hr);
                if (!step && SUCCEEDED(hr = take(k, 2))) same(r, what, p, t, 0, after);
            next:
                judge(r, !step && SUCCEEDED(hr), "%s-%s:step%d,hr=0x%08lx", planar_name[p], what, step, (unsigned long)hr);
                if (kind == SHARE_NT && handle) CloseHandle(handle);
                RELEASE(shared); RELEASE(k); RELEASE(t);
                hr = S_OK;
                if (!alive(r, what) || !judge(r, ID3D11Device_GetDeviceRemovedReason(other.d) == S_OK, "%s-removed-the-peer", what)) goto done;
            }
done:
    judge(r, SUCCEEDED(hr), "peer-device-hr=0x%08lx", (unsigned long)hr);
    close_rig(&other);
    RELEASE(adapter);
}

/* ---- video-refuse: what a driver need not support must fail, or work, and leave the device alive ---- */
static void case_refuse(rig *r) {
    static uint8_t want[BYTES];
    static const struct { const char *name; UINT w, mips, bind, misc; } odd[] = {
        {"odd-width", 65, 1, D3D11_BIND_SHADER_RESOURCE, 0}, {"mips", 64, 2, D3D11_BIND_SHADER_RESOURCE, 0},
        {"shared", 64, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED},
        {"keyed-mutex", 64, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX},
        {"nt-handle", 64, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE},
        {"target", 64, 1, D3D11_BIND_RENDER_TARGET, 0}, {"decoder", 64, 1, D3D11_BIND_DECODER, 0},
        {"decoder-srv", 64, 1, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, 0}, {"encoder", 64, 1, D3D11_BIND_VIDEO_ENCODER, 0}};
    static const DXGI_FORMAT all[] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UINT,
        DXGI_FORMAT_R8G8_SINT, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT,
        DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_NV12, DXGI_FORMAT_UNKNOWN};
    unsigned refused = 0, worked = 0;
    for (int p = 0; p < 2; ++p) {
        ID3D11Texture2D *t = NULL;
        char what[40];
        for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); ++i) {
            const D3D11_TEXTURE2D_DESC d = {odd[i].w, 64, odd[i].mips, 1, planar[p], {1, 0}, D3D11_USAGE_DEFAULT, odd[i].bind, 0, odd[i].misc};
            const HRESULT hr = ID3D11Device_CreateTexture2D(r->d, &d, NULL, &t);
            if (SUCCEEDED(hr)) ++worked; else ++refused;
            RELEASE(t);
            snprintf(what, sizeof(what), "%s-%s", planar_name[p], odd[i].name);
            if (!alive(r, what)) return;
        }
        if (!made(r, "texture", p, texture(r, planar[p], W, H, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, NULL, &t))) continue;
        for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {0};
            ID3D11ShaderResourceView *sv = NULL;
            ID3D11UnorderedAccessView *uv = NULL;
            sd.Format = ud.Format = all[i];
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(r->d, (ID3D11Resource *)t, &sd, &sv))) ++worked; else ++refused;
            RELEASE(sv);
            snprintf(what, sizeof(what), "%s-srv-format-%d", planar_name[p], (int)all[i]);
            if (!alive(r, what)) break;
            if (SUCCEEDED(ID3D11Device_CreateUnorderedAccessView(r->d, (ID3D11Resource *)t, &ud, &uv))) ++worked; else ++refused;
            RELEASE(uv);
            snprintf(what, sizeof(what), "%s-uav-format-%d", planar_name[p], (int)all[i]);
            if (!alive(r, what)) break;
        }
        RELEASE(t);
        pattern(planar[p], W, H, 1, want); /* and the device still works */
        if (made(r, "afterwards", p, texture(r, planar[p], W, H, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, want, &t))) same(r, "afterwards", p, t, 0, want);
        RELEASE(t);
    }
    snprintf(r->note, sizeof(r->note), "refused %u, worked %u", refused, worked);
}

/* ---- the video processor ---- */

typedef struct {
    ID3D11VideoProcessorEnumerator *e;
    ID3D11VideoProcessor *p;
    D3D11_VIDEO_PROCESSOR_CAPS caps;
} processor;

static HRESULT open_processor(rig *r, UINT iw, UINT ih, UINT ow, UINT oh, processor *o) {
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC d = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {30, 1}, iw, ih, {30, 1}, ow, oh, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    const D3D11_VIDEO_PROCESSOR_COLOR_SPACE full = {0};
    HRESULT hr;
    memset(o, 0, sizeof(*o));
    CHECK(ID3D11VideoDevice_CreateVideoProcessorEnumerator(r->v, &d, &o->e));
    CHECK(ID3D11VideoProcessorEnumerator_GetVideoProcessorCaps(o->e, &o->caps));
    CHECK(ID3D11VideoDevice_CreateVideoProcessor(r->v, o->e, 0, &o->p));
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(r->vc, o->p, &full);
    for (UINT i = 0; i < o->caps.MaxStreamStates && i < 4; ++i) {
        ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(r->vc, o->p, i, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(r->vc, o->p, i, FALSE); /* no enhancement of the vendor's */
    }
done:
    return hr;
}

static void close_processor(processor *o) { RELEASE(o->p); RELEASE(o->e); }

static HRESULT input_view(rig *r, processor *o, ID3D11Texture2D *t, ID3D11VideoProcessorInputView **out) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC d = {0};
    d.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    return ID3D11VideoDevice_CreateVideoProcessorInputView(r->v, (ID3D11Resource *)t, o->e, &d, out);
}

static HRESULT output_view(rig *r, processor *o, ID3D11Texture2D *t, ID3D11VideoProcessorOutputView **out) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC d = {0};
    d.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    return ID3D11VideoDevice_CreateVideoProcessorOutputView(r->v, (ID3D11Resource *)t, o->e, &d, out);
}

static HRESULT blt(rig *r, processor *o, ID3D11VideoProcessorOutputView *out, UINT count, ID3D11VideoProcessorInputView *const *in) {
    D3D11_VIDEO_PROCESSOR_STREAM s[4] = {0};
    for (UINT i = 0; i < count; ++i) { s[i].Enable = TRUE; s[i].pInputSurface = in[i]; }
    return ID3D11VideoContext_VideoProcessorBlt(r->vc, o->p, out, 0, count, s);
}

static HRESULT rgb_texture(rig *r, DXGI_FORMAT f, UINT w, UINT h, UINT bind, const void *data, ID3D11Texture2D **out) {
    const D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
    const D3D11_SUBRESOURCE_DATA s = {data, w * 4, 0};
    return ID3D11Device_CreateTexture2D(r->d, &d, data ? &s : NULL, out);
}

/* red, green, blue in steps of 8 bits, whatever the format */
static float picture[256 * 256][3];
static HRESULT read_rgb(rig *r, ID3D11Texture2D *t, UINT slice) {
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *back = NULL;
    HRESULT hr;
    UINT w;
    ID3D11Texture2D_GetDesc(t, &d);
    w = d.Width;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.ArraySize = 1;
    memset(picture, 0, sizeof(picture));
    CHECK(ID3D11Device_CreateTexture2D(r->d, &d, NULL, &back));
    ID3D11DeviceContext_CopySubresourceRegion(r->c, (ID3D11Resource *)back, 0, 0, 0, 0, (ID3D11Resource *)t, slice, NULL);
    CHECK(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)back, 0, D3D11_MAP_READ, 0, &m));
    for (UINT y = 0; y < d.Height && y < 256; ++y)
        for (UINT x = 0; x < w && x < 256; ++x) {
            const uint32_t v = ((const uint32_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch))[x];
            const int ten = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM, swap = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM;
            for (int k = 0; k < 3; ++k)
                picture[y * 256 + x][swap ? 2 - k : k] = ten ? (float)(v >> 10 * k & 1023) * 255.0f / 1023.0f : (float)(v >> 8 * k & 255);
        }
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)back, 0);
done:
    RELEASE(back);
    return hr;
}

static void near_rgb(rig *r, const char *what, UINT x, UINT y, const float want[3], float tolerance) {
    const float *got = picture[y * 256 + x];
    float worst = 0;
    for (int k = 0; k < 3; ++k) worst = fmaxf(worst, fabsf(got[k] - want[k]));
    judge(r, worst <= tolerance, "%s(%u,%u)=%.0f,%.0f,%.0f-not-%.0f,%.0f,%.0f", what, x, y, got[0], got[1], got[2], want[0], want[1], want[2]);
}

/* The standards: Kr and Kb; E'Y, E'Cb, E'Cr from R'G'B' and back. Codes of 8 bits; those of 10 bits are four times these. */
static const double luma_of[3][2] = {{0.299, 0.114}, {0.2126, 0.0722}, {0.2627, 0.0593}};
static void to_yuv(int matrix, int limited, const double rgb[3], UINT yuv[3]) {
    const double kr = luma_of[matrix][0], kb = luma_of[matrix][1], y = kr * rgb[0] + (1 - kr - kb) * rgb[1] + kb * rgb[2];
    const double cb = (rgb[2] - y) / (2 * (1 - kb)), cr = (rgb[0] - y) / (2 * (1 - kr));
    yuv[0] = (UINT)((limited ? 16 + 219 * y : 255 * y) + 0.5);
    yuv[1] = (UINT)(128 + (limited ? 224 : 255) * cb + 0.5);
    yuv[2] = (UINT)(128 + (limited ? 224 : 255) * cr + 0.5);
}

static void to_rgb(int matrix, int limited, int ten, const UINT yuv[3], float rgb[3]) {
    const double kr = luma_of[matrix][0], kb = luma_of[matrix][1], codes = ten ? 1024 : 256, one = codes / 256, full = codes - 1;
    const double y = limited ? (yuv[0] * one - 16 * one) / (219 * one) : yuv[0] * one / full;
    const double cb = (yuv[1] * one - 128 * one) / (limited ? 224 * one : full), cr = (yuv[2] * one - 128 * one) / (limited ? 224 * one : full);
    const double r = y + 2 * (1 - kr) * cr, b = y + 2 * (1 - kb) * cb, g = (y - kr * r - kb * b) / (1 - kr - kb);
    const double v[3] = {r, g, b};
    for (int k = 0; k < 3; ++k) rgb[k] = (float)(v[k] < 0 ? 0 : v[k] > 1 ? 255 : v[k] * 255);
}

static const double patches[8][3] = {{0, 0, 0}, {1, 1, 1}, {0.5, 0.5, 0.5}, {0.75, 0.1, 0.1}, {0.1, 0.75, 0.1}, {0.1, 0.1, 0.75}, {0.8, 0.6, 0.4}, {0.1, 0.7, 0.7}};

/* eight flat patches of 32 x 32, their centres compared */
static void one_colour(rig *r, int p, int matrix, int limited, int by_dxgi) {
    static const char *const matrix_name[3] = {"601", "709", "2020"};
    static uint8_t data[BYTES];
    const DXGI_FORMAT f = planar[p];
    ID3D11Texture2D *in = NULL, *out = NULL;
    ID3D11VideoProcessorInputView *iv = NULL;
    ID3D11VideoProcessorOutputView *ov = NULL;
    processor o = {0};
    UINT yuv[8][3];
    char what[40];
    HRESULT hr;
    snprintf(what, sizeof(what), "%s-%s-%s", planar_name[p], matrix_name[matrix], limited ? "studio" : "full");
    for (UINT i = 0; i < 8; ++i) {
        to_yuv(matrix, limited, patches[i], yuv[i]);
        flat(f, 128, 64, i % 4 * 32, i / 4 * 32, i % 4 * 32 + 32, i / 4 * 32 + 32, yuv[i], data);
    }
    CHECK(texture(r, f, 128, 64, 1, 0, D3D11_USAGE_DEFAULT, data, &in));
    CHECK(rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 128, 64, D3D11_BIND_RENDER_TARGET, NULL, &out));
    CHECK(open_processor(r, 128, 64, 128, 64, &o));
    CHECK(input_view(r, &o, in, &iv));
    CHECK(output_view(r, &o, out, &ov));
    if (by_dxgi) {
        static const DXGI_COLOR_SPACE_TYPE space[3][2] = {{DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601},
            {DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709},
            {DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020}};
        if (!r->vc1) { hr = E_NOINTERFACE; goto done; }
        ID3D11VideoContext1_VideoProcessorSetStreamColorSpace1(r->vc1, o.p, 0, space[matrix][limited]);
        /* the same primaries on both sides: the matrix alone is under test */
        ID3D11VideoContext1_VideoProcessorSetOutputColorSpace1(r->vc1, o.p, matrix == 2 ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE space = {0};
        space.YCbCr_Matrix = (UINT)matrix;
        space.Nominal_Range = limited ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        ID3D11VideoContext_VideoProcessorSetStreamColorSpace(r->vc, o.p, 0, &space);
    }
    CHECK(blt(r, &o, ov, 1, &iv));
    CHECK(read_rgb(r, out, 0));
    for (UINT i = 0; i < 8; ++i) {
        float want[3];
        to_rgb(matrix, limited, p, yuv[i], want);
        near_rgb(r, what, i % 4 * 32 + 16, i / 4 * 32 + 16, want, 3.5f);
    }
done:
    judge(r, SUCCEEDED(hr), "%s-hr=0x%08lx", what, (unsigned long)hr);
    RELEASE(iv); RELEASE(ov); close_processor(&o); RELEASE(in); RELEASE(out);
}

static void case_colour(rig *r) {
    for (int matrix = 0; matrix < 2; ++matrix)
        for (int limited = 0; limited < 2; ++limited)
            for (int by_dxgi = 0; by_dxgi < 2; ++by_dxgi) one_colour(r, 0, matrix, limited, by_dxgi);
    one_colour(r, 1, 1, 1, 0);
    one_colour(r, 1, 1, 1, 1);
}

static void case_wide(rig *r) {
    for (int limited = 0; limited < 2; ++limited) {
        one_colour(r, 1, 0, limited, 1);
        one_colour(r, 1, 2, limited, 1);
        one_colour(r, 0, 2, limited, 1);
    }
    one_colour(r, 1, 1, 0, 1);
}

/* four quadrants of 32 x 32: A B / C D */
static const UINT quarter_yuv[4][3] = {{60, 100, 180}, {180, 60, 120}, {110, 190, 90}, {210, 128, 128}};
static HRESULT quarters(rig *r, UINT bind, ID3D11Texture2D **out) {
    static uint8_t data[BYTES];
    for (UINT i = 0; i < 4; ++i) flat(DXGI_FORMAT_NV12, 64, 64, i % 2 * 32, i / 2 * 32, i % 2 * 32 + 32, i / 2 * 32 + 32, quarter_yuv[i], data);
    return texture(r, DXGI_FORMAT_NV12, 64, 64, 1, bind, D3D11_USAGE_DEFAULT, data, out);
}

static void video_709(rig *r, processor *o, UINT stream) {
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE space = {0};
    space.YCbCr_Matrix = 1; space.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(r->vc, o->p, stream, &space);
}

/* the quarter numbers expected in the four quarters of a square, -1 the background, -2 what was there */
static const float cleared[4] = {0.8f, 0.2f, 0.6f, 1.0f}, behind[3] = {51, 102, 204};
static void expect_quarters(rig *r, const char *what, UINT left, UINT top, UINT size, const int want[4]) {
    for (UINT i = 0; i < 4; ++i) {
        float rgb[3];
        if (want[i] == -1) memcpy(rgb, behind, sizeof(rgb));
        else if (want[i] == -2) for (int k = 0; k < 3; ++k) rgb[k] = cleared[k] * 255;
        else to_rgb(1, 1, 0, quarter_yuv[want[i]], rgb);
        near_rgb(r, what, left + size / 4 + i % 2 * size / 2, top + size / 4 + i / 2 * size / 2, rgb, 4.0f);
    }
}

/* ---- video-rects: stretching, source, destination and target rectangle, background, rotation ---- */
static void case_rects(rig *r) {
    static const int whole[4] = {0, 1, 2, 3}, last[4] = {3, 3, 3, 3}, back[4] = {-1, -1, -1, -1}, kept[4] = {-2, -2, -2, -2};
    static const int turned[4][4] = {{0, 1, 2, 3}, {2, 0, 3, 1}, {3, 2, 1, 0}, {1, 3, 0, 2}}; /* clockwise */
    const RECT source = {32, 32, 64, 64}, dest = {64, 64, 192, 192}, target = {0, 0, 128, 256}, inner = {0, 64, 128, 192};
    const D3D11_VIDEO_COLOR colour = {{{0.2f, 0.4f, 0.8f, 1.0f}}};
    ID3D11Texture2D *in = NULL;
    HRESULT hr;
    CHECK(quarters(r, 0, &in));
    for (int i = 0; i < 9; ++i) {
        const UINT size = i == 1 ? 32 : 256;
        static const char *const name[9] = {"up", "down", "source", "dest", "target", "turn0", "turn90", "turn180", "turn270"};
        ID3D11Texture2D *out = NULL;
        ID3D11RenderTargetView *clear = NULL;
        ID3D11VideoProcessorInputView *iv = NULL;
        ID3D11VideoProcessorOutputView *ov = NULL;
        processor o = {0};
        hr = rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, size, size, D3D11_BIND_RENDER_TARGET, NULL, &out);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)out, NULL, &clear);
        if (SUCCEEDED(hr)) hr = open_processor(r, 64, 64, size, size, &o);
        if (SUCCEEDED(hr)) hr = input_view(r, &o, in, &iv);
        if (SUCCEEDED(hr)) hr = output_view(r, &o, out, &ov);
        if (SUCCEEDED(hr)) {
            ID3D11DeviceContext_ClearRenderTargetView(r->c, clear, cleared);
            video_709(r, &o, 0);
            ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(r->vc, o.p, FALSE, &colour);
            if (i == 2) ID3D11VideoContext_VideoProcessorSetStreamSourceRect(r->vc, o.p, 0, TRUE, &source);
            if (i == 3) ID3D11VideoContext_VideoProcessorSetStreamDestRect(r->vc, o.p, 0, TRUE, &dest);
            if (i == 4) { /* a destination beyond the target is cut by one vendor and scaled into it by another: not asked */
                ID3D11VideoContext_VideoProcessorSetOutputTargetRect(r->vc, o.p, TRUE, &target);
                ID3D11VideoContext_VideoProcessorSetStreamDestRect(r->vc, o.p, 0, TRUE, &inner);
            }
            if (i >= 5) {
                if (!(o.caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION)) snprintf(r->note, sizeof(r->note), "no rotation reported");
                else ID3D11VideoContext_VideoProcessorSetStreamRotation(r->vc, o.p, 0, TRUE, (D3D11_VIDEO_PROCESSOR_ROTATION)(i - 5));
            }
            hr = blt(r, &o, ov, 1, &iv);
        }
        if (SUCCEEDED(hr)) hr = read_rgb(r, out, 0);
        if (judge(r, SUCCEEDED(hr), "%s-hr=0x%08lx", name[i], (unsigned long)hr)) {
            if (i == 3) {
                expect_quarters(r, name[i], 64, 64, 128, whole);
                expect_quarters(r, name[i], 0, 0, 56, back);
                expect_quarters(r, name[i], 200, 100, 56, back);
            } else if (i == 4) {
                expect_quarters(r, name[i], 0, 64, 128, whole);
                expect_quarters(r, name[i], 0, 0, 56, back);
                expect_quarters(r, name[i], 0, 200, 56, back);
                expect_quarters(r, name[i], 128, 0, 128, kept);
                expect_quarters(r, name[i], 128, 128, 128, kept);
            } else if (i < 5 || o.caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION)
                expect_quarters(r, name[i], 0, 0, size, i == 2 ? last : i >= 5 ? turned[i - 5] : whole);
        }
        RELEASE(iv); RELEASE(ov); close_processor(&o); RELEASE(clear); RELEASE(out);
    }
    hr = S_OK;
done:
    judge(r, SUCCEEDED(hr), "input-hr=0x%08lx", (unsigned long)hr);
    RELEASE(in);
}

/* ---- video-streams: pictures over a video, with the pixels' alpha and with one alpha for the whole stream ---- */
static void case_streams(rig *r) {
    static uint32_t rgba[64 * 64], opaque[64 * 64];
    const UINT grey[3] = {126, 128, 128};
    static uint8_t data[BYTES];
    ID3D11Texture2D *t[4] = {0}, *out = NULL;
    ID3D11VideoProcessorInputView *iv[4] = {0};
    ID3D11VideoProcessorOutputView *ov = NULL;
    const RECT place[4] = {{0, 0, 256, 256}, {0, 0, 128, 128}, {128, 0, 256, 128}, {64, 128, 192, 256}};
    float base[3], want[3], small_video[3];
    processor o = {0};
    UINT count;
    HRESULT hr;
    /* 0xAARRGGBB: left half with alpha 128, right half opaque; the second picture opaque throughout */
    for (UINT i = 0; i < 64 * 64; ++i) { rgba[i] = (i % 64 < 32 ? 0x80000000u : 0xFF000000u) | 0xC83214u; opaque[i] = 0xFF28A0F0u; }
    flat(DXGI_FORMAT_NV12, 64, 64, 0, 0, 64, 64, grey, data);
    CHECK(texture(r, DXGI_FORMAT_NV12, 64, 64, 1, 0, D3D11_USAGE_DEFAULT, data, &t[0]));
    CHECK(rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, D3D11_BIND_RENDER_TARGET, rgba, &t[1]));
    CHECK(rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, D3D11_BIND_RENDER_TARGET, opaque, &t[2]));
    flat(DXGI_FORMAT_NV12, 64, 64, 0, 0, 64, 64, quarter_yuv[1], data);
    CHECK(texture(r, DXGI_FORMAT_NV12, 64, 64, 1, 0, D3D11_USAGE_DEFAULT, data, &t[3]));
    CHECK(rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 256, 256, D3D11_BIND_RENDER_TARGET, NULL, &out));
    CHECK(open_processor(r, 64, 64, 256, 256, &o));
    CHECK(output_view(r, &o, out, &ov));
    count = o.caps.MaxInputStreams < 4 ? o.caps.MaxInputStreams : 4;
    snprintf(r->note, sizeof(r->note), "%u of %u streams, alpha-stream %d", count, o.caps.MaxInputStreams, (o.caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_STREAM) != 0);
    for (UINT i = 0; i < count; ++i) {
        CHECK(input_view(r, &o, t[i], &iv[i]));
        if (i % 3 == 0) video_709(r, &o, i);
        ID3D11VideoContext_VideoProcessorSetStreamDestRect(r->vc, o.p, i, TRUE, &place[i]);
    }
    CHECK(blt(r, &o, ov, count, iv));
    CHECK(read_rgb(r, out, 0));
    if (count > 1) { /* blending is off until it is asked for: the pixels' alpha counts for nothing */
        static const float over[3] = {0xC8, 0x32, 0x14};
        near_rgb(r, "blending-off", 32, 64, over, 5);
        ID3D11VideoContext_VideoProcessorSetStreamAlpha(r->vc, o.p, 1, TRUE, 1.0f);
    }
    if (count > 2) ID3D11VideoContext_VideoProcessorSetStreamAlpha(r->vc, o.p, 2, TRUE, 0.25f);
    CHECK(blt(r, &o, ov, count, iv));
    CHECK(read_rgb(r, out, 0));
    to_rgb(1, 1, 0, grey, base);
    to_rgb(1, 1, 0, quarter_yuv[1], small_video);
    near_rgb(r, "video", 20, 220, base, 4);
    if (count > 1) {
        static const float over[3] = {0xC8, 0x32, 0x14};
        for (int k = 0; k < 3; ++k) want[k] = base[k] + (over[k] - base[k]) * 128 / 255;
        near_rgb(r, "pixel-alpha", 32, 64, want, 5);
        near_rgb(r, "opaque-pixels", 96, 64, over, 5);
    }
    if (count > 2) {
        static const float over[3] = {0x28, 0xA0, 0xF0};
        for (int k = 0; k < 3; ++k) want[k] = base[k] + (over[k] - base[k]) * 0.25f;
        near_rgb(r, "stream-alpha", 192, 64, want, 5);
    }
    if (count > 3) near_rgb(r, "video-in-video", 128, 192, small_video, 5);
done:
    judge(r, SUCCEEDED(hr), "streams-hr=0x%08lx", (unsigned long)hr);
    for (int i = 0; i < 4; ++i) { RELEASE(iv[i]); RELEASE(t[i]); }
    RELEASE(ov); close_processor(&o); RELEASE(out);
}

/* ---- video-outputs: the formats of players, and the buffers of a swap chain ---- */
static void case_outputs(rig *r) {
    static const DXGI_FORMAT format[3] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM};
    static const int whole[4] = {0, 1, 2, 3};
    ID3D11Texture2D *in = NULL;
    IDXGIDevice *dd = NULL;
    IDXGIAdapter *da = NULL;
    IDXGIFactory2 *factory = NULL;
    HWND window = NULL;
    char what[40];
    HRESULT hr;
    CHECK(quarters(r, 0, &in));
    CHECK(ID3D11Device_QueryInterface(r->d, &IID_IDXGIDevice, (void **)&dd));
    CHECK(IDXGIDevice_GetAdapter(dd, &da));
    CHECK(IDXGIAdapter_GetParent(da, &IID_IDXGIFactory2, (void **)&factory));
    window = CreateWindowExW(0, L"STATIC", L"dx-visible video", WS_POPUP, 0, 0, 256, 256, NULL, NULL, GetModuleHandleW(NULL), NULL); /* never shown */
    for (int i = 0; i < 6; ++i) { /* 0..2 textures; swap chains: blt model, flip model, flip model with ten bits */
        const DXGI_FORMAT f = i < 3 ? format[i] : i == 5 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        IDXGISwapChain1 *chain = NULL;
        processor o = {0};
        UINT support = 0;
        const UINT frames = i < 3 ? 1 : 3;
        snprintf(what, sizeof(what), "%s-format-%d", i < 3 ? "texture" : i == 3 ? "blt-chain" : "flip-chain", (int)f);
        if (i >= 3) {
            const DXGI_SWAP_CHAIN_DESC1 d = {256, 256, f, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, i == 3 ? 1u : 2u, DXGI_SCALING_STRETCH,
                i == 3 ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_UNSPECIFIED, 0};
            hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)r->d, window, &d, NULL, NULL, &chain);
            if (offline && hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) { /* a session without a desktop */
                snprintf(r->note, sizeof(r->note), "swap chains not tested: no desktop");
                break;
            }
            if (!judge(r, SUCCEEDED(hr), "%s-hr=0x%08lx", what, (unsigned long)hr)) continue;
        }
        hr = open_processor(r, 64, 64, 256, 256, &o);
        if (SUCCEEDED(hr)) hr = ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(o.e, f, &support);
        judge(r, SUCCEEDED(hr) && support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT, "%s-not-reported", what);
        for (UINT frame = 0; SUCCEEDED(hr) && frame < frames; ++frame) {
            ID3D11Texture2D *out = NULL;
            ID3D11VideoProcessorInputView *iv = NULL;
            ID3D11VideoProcessorOutputView *ov = NULL;
            hr = chain ? IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&out) : rgb_texture(r, f, 256, 256, D3D11_BIND_RENDER_TARGET, NULL, &out);
            if (SUCCEEDED(hr)) hr = input_view(r, &o, in, &iv);
            if (SUCCEEDED(hr)) hr = output_view(r, &o, out, &ov);
            if (SUCCEEDED(hr)) {
                video_709(r, &o, 0);
                hr = blt(r, &o, ov, 1, &iv);
            }
            if (SUCCEEDED(hr)) hr = read_rgb(r, out, 0);
            if (SUCCEEDED(hr)) expect_quarters(r, what, 0, 0, 256, whole);
            RELEASE(iv); RELEASE(ov); RELEASE(out);
            if (SUCCEEDED(hr) && chain) hr = IDXGISwapChain1_Present(chain, 0, 0);
        }
        judge(r, SUCCEEDED(hr), "%s-frame-hr=0x%08lx", what, (unsigned long)hr);
        close_processor(&o);
        if (chain) { ID3D11DeviceContext_ClearState(r->c); ID3D11DeviceContext_Flush(r->c); }
        RELEASE(chain);
    }
    hr = S_OK;
done:
    judge(r, SUCCEEDED(hr), "outputs-hr=0x%08lx", (unsigned long)hr);
    if (window) DestroyWindow(window);
    RELEASE(factory); RELEASE(da); RELEASE(dd); RELEASE(in);
}

/* ---- video-state: a blit between the program's own dispatches and drawings leaves every binding as it was ---- */
static float app_value(const float base[4], int k, float factor, float constant) { return base[k] * factor + constant; }

static void expect_app(rig *r, const char *what, ID3D11Texture2D *t, float factor, float constant) {
    static const float base[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *back = NULL;
    HRESULT hr;
    unsigned bad = 0;
    float first = -1;
    ID3D11Texture2D_GetDesc(t, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(r->d, &d, NULL, &back));
    ID3D11DeviceContext_CopyResource(r->c, (ID3D11Resource *)back, (ID3D11Resource *)t);
    CHECK(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)back, 0, D3D11_MAP_READ, 0, &m));
    for (UINT y = 0; y < 16; ++y)
        for (UINT i = 0; i < 64; ++i) {
            const float v = ((const float *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch))[i];
            if (!(fabsf(v - app_value(base, (int)(i & 3), factor, constant)) < 0.01f) && !bad++) first = v;
        }
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)back, 0);
done:
    judge(r, SUCCEEDED(hr) && !bad, "%s:hr=0x%08lx,%u-values,first=%.2f", what, (unsigned long)hr, bad, first);
    RELEASE(back);
}

static void case_state(rig *r) {
    static const float zero[4] = {0, 0, 0, 0};
    static const int whole[4] = {0, 1, 2, 3};
    static uint32_t texel[16 * 16];
    const D3D11_TEXTURE2D_DESC fd = {16, 16, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_SAMPLER_DESC sd = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, 0};
    const D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION_PREDICATE, 0};
    ID3D11Texture2D *in = NULL, *out = NULL, *small_texture = NULL, *result = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11RenderTargetView *rtv = NULL, *clear = NULL;
    ID3D11SamplerState *sampler = NULL;
    ID3D11Predicate *predicate = NULL;
    ID3D11VideoProcessorInputView *iv = NULL;
    ID3D11VideoProcessorOutputView *ov = NULL;
    processor o = {0};
    BOOL seen = TRUE;
    HRESULT hr;
    for (UINT i = 0; i < 256; ++i) texel[i] = 0xFFBF8040u; /* 0.25 0.5 0.75 1 */
    CHECK(quarters(r, 0, &in));
    CHECK(rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 256, 256, D3D11_BIND_RENDER_TARGET, NULL, &out));
    CHECK(ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)out, NULL, &clear));
    CHECK(rgb_texture(r, DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, D3D11_BIND_SHADER_RESOURCE, texel, &small_texture));
    CHECK(ID3D11Device_CreateShaderResourceView(r->d, (ID3D11Resource *)small_texture, NULL, &srv));
    CHECK(ID3D11Device_CreateTexture2D(r->d, &fd, NULL, &result));
    CHECK(ID3D11Device_CreateUnorderedAccessView(r->d, (ID3D11Resource *)result, NULL, &uav));
    CHECK(ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)result, NULL, &rtv));
    CHECK(ID3D11Device_CreateSamplerState(r->d, &sd, &sampler));
    CHECK(ID3D11Device_CreatePredicate(r->d, &qd, &predicate));
    if (r->vc) {
        CHECK(open_processor(r, 64, 64, 256, 256, &o));
        CHECK(input_view(r, &o, in, &iv));
        CHECK(output_view(r, &o, out, &ov));
        video_709(r, &o, 0);
    } /* else WARP: the program's part alone */
    /* the program's compute state, set once */
    constants(r, 64, 64, 64, 64, 2, 2, 2, 2); /* value * 2 + 0.25 */
    ID3D11DeviceContext_CSSetShader(r->c, r->cs[CS_APP], NULL, 0);
    ID3D11DeviceContext_CSSetConstantBuffers(r->c, 0, 1, &r->cb);
    ID3D11DeviceContext_CSSetShaderResources(r->c, 0, 1, &srv);
    ID3D11DeviceContext_CSSetSamplers(r->c, 0, 1, &sampler);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &uav, NULL);
    ID3D11DeviceContext_Dispatch(r->c, 2, 2, 1);
    expect_app(r, "dispatch-before", result, 2, 0.25f);
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(r->c, uav, zero);
    if (r->vc) CHECK(blt(r, &o, ov, 1, &iv));
    ID3D11DeviceContext_Dispatch(r->c, 2, 2, 1);
    expect_app(r, "dispatch-after", result, 2, 0.25f);
    CHECK(read_rgb(r, out, 0));
    if (r->vc) expect_quarters(r, "between-dispatches", 0, 0, 256, whole);
    /* a predicate which skips the program's work: Microsoft: the blit does not honour it */
    ID3D11DeviceContext_Begin(r->c, (ID3D11Asynchronous *)predicate);
    { /* a drawing beside its target: no sample passes */
        const D3D11_VIEWPORT beside = {1000, 1000, 8, 8, 0, 1};
        ID3D11UnorderedAccessView *none = NULL;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &none, NULL);
        ID3D11DeviceContext_OMSetRenderTargets(r->c, 1, &rtv, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(r->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(r->c, r->vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(r->c, r->ps_read, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(r->c, 1, &beside);
        ID3D11DeviceContext_Draw(r->c, 3, 0);
    }
    ID3D11DeviceContext_End(r->c, (ID3D11Asynchronous *)predicate);
    for (int i = 0; i < 2000 && (hr = ID3D11DeviceContext_GetData(r->c, (ID3D11Asynchronous *)predicate, &seen, sizeof(seen), 0)) == S_FALSE; ++i) Sleep(1);
    judge(r, hr == S_OK && !seen, "predicate-hr=0x%08lx", (unsigned long)hr);
    ID3D11DeviceContext_OMSetRenderTargets(r->c, 0, NULL, NULL);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &uav, NULL);
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(r->c, uav, zero);
    ID3D11DeviceContext_ClearRenderTargetView(r->c, clear, cleared);
    ID3D11DeviceContext_SetPredication(r->c, predicate, FALSE);
    ID3D11DeviceContext_Dispatch(r->c, 2, 2, 1);
    ID3D11DeviceContext_SetPredication(r->c, NULL, FALSE);
    expect_app(r, "dispatch-predicated", result, 0, 0);
    ID3D11DeviceContext_SetPredication(r->c, predicate, FALSE);
    if (r->vc) CHECK(blt(r, &o, ov, 1, &iv));
    ID3D11DeviceContext_Dispatch(r->c, 2, 2, 1);
    ID3D11DeviceContext_SetPredication(r->c, NULL, FALSE);
    expect_app(r, "dispatch-still-predicated", result, 0, 0);
    CHECK(read_rgb(r, out, 0));
    if (r->vc) expect_quarters(r, "blit-under-predicate", 0, 0, 256, whole);
    ID3D11DeviceContext_Dispatch(r->c, 2, 2, 1);
    expect_app(r, "without-predicate", result, 2, 0.25f);
    { /* and the program's drawing: ps_read over a target, before and after */
        ID3D11UnorderedAccessView *none = NULL;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(r->c, 0, 1, &none, NULL);
        constants(r, 0, 0, 0, 0, 1, 0, 0, 0);
        ID3D11DeviceContext_ClearRenderTargetView(r->c, rtv, zero);
        ID3D11DeviceContext_OMSetRenderTargets(r->c, 1, &rtv, NULL);
        ID3D11DeviceContext_PSSetShaderResources(r->c, 0, 1, &srv);
        triangle(r, r->ps_read, 16, 16);
        ID3D11DeviceContext_ClearRenderTargetView(r->c, rtv, zero);
        if (r->vc) CHECK(blt(r, &o, ov, 1, &iv));
        ID3D11DeviceContext_Draw(r->c, 3, 0);
        expect_app(r, "draw-after", result, 1, 0);
        ID3D11DeviceContext_ClearRenderTargetView(r->c, rtv, zero);
        ID3D11DeviceContext_SetPredication(r->c, predicate, FALSE);
        ID3D11DeviceContext_Draw(r->c, 3, 0);
        if (r->vc) CHECK(blt(r, &o, ov, 1, &iv));
        ID3D11DeviceContext_Draw(r->c, 3, 0);
        ID3D11DeviceContext_SetPredication(r->c, NULL, FALSE);
        expect_app(r, "draw-still-predicated", result, 0, 0);
    }
done:
    judge(r, SUCCEEDED(hr), "state-hr=0x%08lx", (unsigned long)hr);
    unbind(r);
    RELEASE(iv); RELEASE(ov); close_processor(&o); RELEASE(predicate); RELEASE(sampler); RELEASE(clear); RELEASE(rtv); RELEASE(uav); RELEASE(result);
    RELEASE(srv); RELEASE(small_texture); RELEASE(out); RELEASE(in);
}

/* ---- video-media: a small H.264 file through Media Foundation's Source Reader with a device manager ---- */
typedef struct {
    HRESULT (WINAPI *startup)(ULONG, DWORD);
    HRESULT (WINAPI *attributes)(IMFAttributes **, UINT32);
    HRESULT (WINAPI *manager)(UINT *, IMFDXGIDeviceManager **);
    HRESULT (WINAPI *type)(IMFMediaType **);
    HRESULT (WINAPI *sample)(IMFSample **);
    HRESULT (WINAPI *memory)(DWORD, IMFMediaBuffer **);
    HRESULT (WINAPI *reader)(LPCWSTR, IMFAttributes *, IMFSourceReader **);
    HRESULT (WINAPI *writer)(LPCWSTR, IMFByteStream *, IMFAttributes *, IMFSinkWriter **);
} media;

enum { MW = 320, MH = 240, FRAMES = 12 };
static const UINT media_yuv[4][3] = {{60, 100, 180}, {180, 60, 120}, {126, 128, 128}, {210, 128, 128}};

static HRESULT media_type(const media *m, const GUID *format, IMFMediaType **out) {
    HRESULT hr = m->type(out);
    if (FAILED(hr)) return hr;
    IMFMediaType_SetGUID(*out, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(*out, &MF_MT_SUBTYPE, format);
    return S_OK;
}

static HRESULT write_file(const media *m, const wchar_t *path) {
    static uint8_t data[MW * MH * 3 / 2];
    IMFSinkWriter *w = NULL;
    IMFMediaType *types[2] = {NULL, NULL};
    DWORD stream = 0;
    HRESULT hr;
    for (UINT i = 0; i < 4; ++i)
        flat(DXGI_FORMAT_NV12, MW, MH, i % 2 * MW / 2, i / 2 * MH / 2, i % 2 * MW / 2 + MW / 2, i / 2 * MH / 2 + MH / 2, media_yuv[i], data);
    CHECK(m->writer(path, NULL, NULL, &w));
    for (int i = 0; i < 2; ++i) {
        CHECK(media_type(m, i ? &MFVideoFormat_NV12 : &MFVideoFormat_H264, &types[i]));
        IMFMediaType_SetUINT64(types[i], &MF_MT_FRAME_SIZE, (UINT64)MW << 32 | MH);
        IMFMediaType_SetUINT64(types[i], &MF_MT_FRAME_RATE, (UINT64)30 << 32 | 1);
        IMFMediaType_SetUINT64(types[i], &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
        IMFMediaType_SetUINT32(types[i], &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (!i) IMFMediaType_SetUINT32(types[i], &MF_MT_AVG_BITRATE, 4000000);
    }
    CHECK(IMFSinkWriter_AddStream(w, types[0], &stream));
    CHECK(IMFSinkWriter_SetInputMediaType(w, stream, types[1], NULL));
    CHECK(IMFSinkWriter_BeginWriting(w));
    for (int i = 0; i < FRAMES && SUCCEEDED(hr); ++i) {
        IMFMediaBuffer *b = NULL;
        IMFSample *s = NULL;
        BYTE *p = NULL;
        hr = m->memory(sizeof(data), &b);
        if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(b, &p, NULL, NULL);
        if (SUCCEEDED(hr)) {
            memcpy(p, data, sizeof(data));
            IMFMediaBuffer_Unlock(b);
            IMFMediaBuffer_SetCurrentLength(b, sizeof(data));
            hr = m->sample(&s);
        }
        if (SUCCEEDED(hr)) {
            IMFSample_AddBuffer(s, b);
            IMFSample_SetSampleTime(s, i * 333333ll);
            IMFSample_SetSampleDuration(s, 333333);
            hr = IMFSinkWriter_WriteSample(w, stream, s);
        }
        RELEASE(s); RELEASE(b);
    }
    if (SUCCEEDED(hr)) hr = IMFSinkWriter_Finalize(w);
done:
    RELEASE(types[0]); RELEASE(types[1]); RELEASE(w);
    return hr;
}

static void check_frame(rig *r, const char *what, ID3D11Texture2D *t, UINT slice, int is_nv12) {
    D3D11_TEXTURE2D_DESC d;
    HRESULT hr;
    ID3D11Texture2D_GetDesc(t, &d);
    if (is_nv12) { /* the decoder's texture is larger than the picture: whole blocks of 16 */
        uint8_t *got = NULL;
        if (!judge(r, d.Format == DXGI_FORMAT_NV12 && d.Width >= MW && d.Height >= MH, "%s-format-%d-%ux%u", what, (int)d.Format, d.Width, d.Height)) return;
        got = (uint8_t *)malloc(size_of(d.Format, d.Width, d.Height));
        hr = got ? read_planar(r, t, slice, got) : E_OUTOFMEMORY;
        for (UINT i = 0; i < 4 && SUCCEEDED(hr); ++i) {
            const UINT x = MW / 4 + i % 2 * MW / 2, y = MH / 4 + i / 2 * MH / 2;
            const uint8_t *c = got + (size_t)(d.Height + y / 2) * d.Width + x;
            const int v[3] = {got[y * d.Width + x], c[0], c[1]};
            for (int k = 0; k < 3; ++k) judge(r, abs(v[k] - (int)media_yuv[i][k]) <= 6, "%s-quarter%u-component%d=%d-not-%u", what, i, k, v[k], media_yuv[i][k]);
        }
        free(got);
        judge(r, SUCCEEDED(hr), "%s-read-hr=0x%08lx", what, (unsigned long)hr);
        return;
    }
    if (!judge(r, d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM, "%s-format-%d", what, (int)d.Format)) return;
    hr = read_rgb(r, t, slice);
    judge(r, SUCCEEDED(hr), "%s-read-hr=0x%08lx", what, (unsigned long)hr);
    for (UINT i = 0; i < 4; ++i) { /* the file does not say its matrix: BT.601 and BT.709 are both right; the grey ones have one value */
        const UINT x = 60 + i % 2 * 140, y = MH / 4 + i / 2 * MH / 2;
        const float *got = picture[y * 256 + x];
        float distance[2] = {0, 0};
        for (int matrix = 0; matrix < 2; ++matrix) {
            float want[3];
            to_rgb(matrix, 1, 0, media_yuv[i], want);
            for (int k = 0; k < 3; ++k) distance[matrix] = fmaxf(distance[matrix], fabsf(want[k] - got[k]));
        }
        judge(r, fminf(distance[0], distance[1]) <= 8, "%s-quarter%u=%.0f,%.0f,%.0f", what, i, got[0], got[1], got[2]);
    }
}

static void read_file(rig *r, const media *m, const wchar_t *path, int is_nv12) {
    const char *what = is_nv12 ? "nv12" : "argb32";
    IMFAttributes *a = NULL;
    IMFDXGIDeviceManager *manager = NULL;
    IMFSourceReader *reader = NULL;
    IMFMediaType *type = NULL;
    UINT token = 0, frames = 0, textures = 0;
    HRESULT hr;
    CHECK(m->attributes(&a, 4));
    CHECK(m->manager(&token, &manager));
    CHECK(IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)r->d, token));
    IMFAttributes_SetUnknown(a, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)manager);
    IMFAttributes_SetUINT32(a, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    IMFAttributes_SetUINT32(a, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    CHECK(m->reader(path, a, &reader));
    CHECK(media_type(m, is_nv12 ? &MFVideoFormat_NV12 : &MFVideoFormat_ARGB32, &type));
    CHECK(IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type));
    for (int i = 0; i < 100; ++i) {
        DWORD index = 0, flags = 0;
        LONGLONG time = 0;
        IMFSample *s = NULL;
        IMFMediaBuffer *b = NULL;
        IMFDXGIBuffer *x = NULL;
        ID3D11Texture2D *t = NULL;
        UINT slice = 0;
        CHECK(IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &index, &flags, &time, &s));
        if (s) {
            ++frames;
            if (SUCCEEDED(IMFSample_GetBufferByIndex(s, 0, &b)) && SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMFDXGIBuffer, (void **)&x)) &&
                SUCCEEDED(IMFDXGIBuffer_GetResource(x, &IID_ID3D11Texture2D, (void **)&t)) && SUCCEEDED(IMFDXGIBuffer_GetSubresourceIndex(x, &slice))) {
                ++textures;
                if (frames == 2 || frames == FRAMES) check_frame(r, what, t, slice, is_nv12);
            }
        }
        RELEASE(t); RELEASE(x); RELEASE(b); RELEASE(s);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    judge(r, frames == FRAMES && textures == FRAMES, "%s-%u-frames-%u-textures", what, frames, textures);
done:
    judge(r, SUCCEEDED(hr), "%s-hr=0x%08lx", what, (unsigned long)hr);
    RELEASE(type); RELEASE(reader); RELEASE(manager); RELEASE(a);
}

static void case_media(rig *r) {
    const HMODULE plat = dxv_load(L"mfplat.dll"), rw = dxv_load(L"mfreadwrite.dll");
    media m = {0};
    wchar_t folder[MAX_PATH], path[MAX_PATH + 40] = L"";
    ID3D11Multithread *lock = NULL;
    HRESULT hr = E_NOINTERFACE;
    if (!plat || !rw || !GetTempPathW(MAX_PATH, folder)) goto done;
    *(FARPROC *)&m.startup = GetProcAddress(plat, "MFStartup");
    *(FARPROC *)&m.attributes = GetProcAddress(plat, "MFCreateAttributes");
    *(FARPROC *)&m.manager = GetProcAddress(plat, "MFCreateDXGIDeviceManager");
    *(FARPROC *)&m.type = GetProcAddress(plat, "MFCreateMediaType");
    *(FARPROC *)&m.sample = GetProcAddress(plat, "MFCreateSample");
    *(FARPROC *)&m.memory = GetProcAddress(plat, "MFCreateMemoryBuffer");
    *(FARPROC *)&m.reader = GetProcAddress(rw, "MFCreateSourceReaderFromURL");
    *(FARPROC *)&m.writer = GetProcAddress(rw, "MFCreateSinkWriterFromURL");
    if (!m.startup || !m.attributes || !m.manager || !m.type || !m.sample || !m.memory || !m.reader || !m.writer) goto done;
    swprintf_s(path, MAX_PATH + 40, L"%lsdxv-video-%lu.mp4", folder, GetCurrentProcessId());
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    CHECK(ID3D11Device_QueryInterface(r->d, &IID_ID3D11Multithread, (void **)&lock));
    ID3D11Multithread_SetMultithreadProtected(lock, TRUE); /* Media Foundation asks for it */
    CHECK(m.startup(MF_VERSION, MFSTARTUP_FULL));
    CHECK(write_file(&m, path));
    read_file(r, &m, path, 1);
    read_file(r, &m, path, 0);
done:
    judge(r, SUCCEEDED(hr), "media-hr=0x%08lx", (unsigned long)hr);
    if (path[0]) DeleteFileW(path);
    RELEASE(lock);
}

/* ---- video-off: the driver's switches: no planar texture, no processor, and nothing else is lost ---- */
static int case_off(rig *r) {
    static uint32_t data[64 * 64];
    ID3D11Texture2D *t = NULL;
    HRESULT hr;
    int known = 1;
    for (int p = 0; p < 2; ++p) {
        hr = texture(r, planar[p], W, H, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, NULL, &t);
        if (SUCCEEDED(hr)) known = 0; /* another driver */
        else judge(r, hr == E_OUTOFMEMORY || hr == E_INVALIDARG, "%s-hr=0x%08lx", planar_name[p], (unsigned long)hr);
        RELEASE(t);
    }
    if (r->v) {
        const D3D11_VIDEO_PROCESSOR_CONTENT_DESC d = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {30, 1}, 64, 64, {30, 1}, 64, 64, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
        ID3D11VideoProcessorEnumerator *e = NULL;
        if (SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(r->v, &d, &e))) known = 0;
        RELEASE(e);
    }
    alive(r, "off");
    for (UINT i = 0; i < 64 * 64; ++i) data[i] = 0xFF204060u;
    hr = rgb_texture(r, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, D3D11_BIND_SHADER_RESOURCE, data, &t);
    if (SUCCEEDED(hr)) hr = read_rgb(r, t, 0);
    if (judge(r, SUCCEEDED(hr), "ordinary-hr=0x%08lx", (unsigned long)hr)) {
        static const float want[3] = {0x20, 0x40, 0x60};
        near_rgb(r, "ordinary", 30, 30, want, 0.5f);
    }
    RELEASE(t);
    return known;
}

/* ---- the frame ---- */

static HRESULT open_adapter(int warp, IDXGIAdapter1 **out) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    create_factory create = (create_factory)(void *)GetProcAddress(dxv_load(L"dxgi.dll"), "CreateDXGIFactory1");
    IDXGIFactory4 *factory = NULL;
    HRESULT hr = E_NOINTERFACE;
    if (!create) goto done;
    CHECK(create(&IID_IDXGIFactory4, (void **)&factory));
    hr = warp ? IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void **)out) : IDXGIFactory4_EnumAdapters1(factory, 0, out);
done:
    RELEASE(factory);
    return hr;
}

static HRESULT open_rig(rig *r, IDXGIAdapter1 *adapter) {
    static const D3D_FEATURE_LEVEL level[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    PFN_D3D11_CREATE_DEVICE create = (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(dxv_load(L"d3d11.dll"), "D3D11CreateDevice");
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr;
    memset(r, 0, sizeof(*r));
    if (!create) return E_NOINTERFACE;
    if (offline && GetEnvironmentVariableA("DXV_DEBUG", NULL, 0)) flags |= D3D11_CREATE_DEVICE_DEBUG; /* its messages go to a debugger */
    hr = create((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, level, 2, D3D11_SDK_VERSION, &r->d, NULL, &r->c);
    if (FAILED(hr)) hr = create((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags & ~D3D11_CREATE_DEVICE_VIDEO_SUPPORT, level, 2, D3D11_SDK_VERSION, &r->d, NULL, &r->c);
    if (FAILED(hr)) return hr;
    if (SUCCEEDED(ID3D11Device_QueryInterface(r->d, &IID_ID3D11VideoDevice, (void **)&r->v)) &&
        SUCCEEDED(ID3D11DeviceContext_QueryInterface(r->c, &IID_ID3D11VideoContext, (void **)&r->vc)))
        (void)ID3D11DeviceContext_QueryInterface(r->c, &IID_ID3D11VideoContext1, (void **)&r->vc1);
    return shaders(r);
}

static void close_rig(rig *r) {
    for (int i = 0; i < CS_COUNT; ++i) RELEASE(r->cs[i]);
    RELEASE(r->vs); RELEASE(r->ps_read); RELEASE(r->ps_write); RELEASE(r->cb);
    RELEASE(r->vc1); RELEASE(r->vc); RELEASE(r->v); RELEASE(r->c); RELEASE(r->d);
}

static void debug_messages(rig *r) {
    ID3D11InfoQueue *q = NULL;
    if (!r->d || !GetEnvironmentVariableA("DXV_DEBUG", NULL, 0) || FAILED(ID3D11Device_QueryInterface(r->d, &IID_ID3D11InfoQueue, (void **)&q))) return;
    for (UINT64 i = 0; i < ID3D11InfoQueue_GetNumStoredMessages(q); ++i) {
        SIZE_T bytes = 0;
        D3D11_MESSAGE *m;
        (void)ID3D11InfoQueue_GetMessage(q, i, NULL, &bytes);
        m = (D3D11_MESSAGE *)malloc(bytes);
        if (m && SUCCEEDED(ID3D11InfoQueue_GetMessage(q, i, m, &bytes)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) printf("DEBUG %s\n", m->pDescription);
        free(m);
    }
    RELEASE(q);
}

HRESULT dxv_video(dxv_context *x) {
    static const struct { const char *name; void (*run)(rig *); int needs_processor; /* 2: WARP does what is left without it */ } cases[] = {
        {"create", case_create, 0}, {"copy", case_copy, 0}, {"views", case_views, 0}, {"target", case_target, 0}, {"shared", case_shared, 0}, {"refuse", case_refuse, 0},
        {"colour", case_colour, 1}, {"wide", case_wide, 1}, {"rects", case_rects, 1}, {"streams", case_streams, 1}, {"outputs", case_outputs, 1},
        {"state", case_state, 2}, {"media", case_media, 0}, {"off", NULL, 0}};
    static rig r[2];
    const char *what = strrchr(x->c->name, '-') + 1;
    IDXGIAdapter1 *adapter[2] = {NULL, NULL};
    DXGI_ADAPTER_DESC1 desc;
    char name[128], reference[32];
    unsigned at = 0;
    int known = 1, ran = 1;
    HRESULT hr = E_NOINTERFACE;
    while (at < sizeof(cases) / sizeof(cases[0]) && strcmp(cases[at].name, what)) ++at;
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    offline = x->offline;
    SetEnvironmentVariableA("APPLE_AGX_D3D11_PLANAR", strcmp(what, "off") ? "1" : "0");
    SetEnvironmentVariableA("APPLE_AGX_D3D11_VIDEO_PROCESSOR", strcmp(what, "off") ? "1" : "0");
    if (!strcmp(what, "target")) SetEnvironmentVariableA("APPLE_AGX_D3D11_PLANAR_TARGET", "1");
    SetEnvironmentVariableA("APPLE_AGX_D3D11_PLANAR_SHARED", "1");
    if (at == sizeof(cases) / sizeof(cases[0])) goto done;
    CHECK(open_adapter(0, &adapter[0]));
    CHECK(open_adapter(1, &adapter[1]));
    CHECK(IDXGIAdapter1_GetDesc1(adapter[0], &desc));
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
    dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    strcpy_s(reference, sizeof(reference), "none");
    for (int warp = 0; warp < 2; ++warp) {
        if (warp && (cases[at].needs_processor == 1 || !cases[at].run)) break; /* WARP has none; the switch is the driver's */
        on_warp = warp;
        dxv_stage_set(x, warp ? DXV_STAGE_CHECK : DXV_STAGE_DRAW);
        hr = open_rig(&r[warp], adapter[warp]);
        if (FAILED(hr)) {
            if (!warp) goto done;
            hr = S_OK;
            break;
        }
        if (cases[at].needs_processor && !warp && !r[warp].vc) { hr = DXGI_ERROR_UNSUPPORTED; goto done; }
        if (cases[at].run) cases[at].run(&r[warp]);
        else known = case_off(&r[warp]);
        alive(&r[warp], what);
        if (warp) snprintf(reference, sizeof(reference), "%u of %u wrong", r[1].wrong, r[1].checks);
        ran = r[0].checks > 1;
    }
    snprintf(x->s->tiles, sizeof(x->s->tiles), "%s: %u of %u checks wrong%s%s%s (reference: %s%s)%s", what, r[0].wrong, r[0].checks, r[0].text,
             r[0].note[0] ? "; " : "", r[0].note, reference, r[1].text, known ? "" : "; the driver does not know the switch");
    /* a statement which the reference does not bear out either says nothing about the driver */
    x->s->compared = !ran || !known || (r[0].wrong && r[1].wrong) ? 0 : r[0].wrong ? 2 : 1;
done:
    for (int i = 0; i < 2; ++i) { if (offline) debug_messages(&r[i]); close_rig(&r[i]); }
    RELEASE(adapter[0]); RELEASE(adapter[1]);
    return hr;
}
