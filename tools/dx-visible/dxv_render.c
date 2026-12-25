/* dx-visible, DXV_RENDER: is the drawing right? The same scene on the hardware
 * and on WARP, tile by tile. A difference above the tile's tolerance is WRONG. */
#define COBJMACROS
#define INITGUID
#include "dxv_render.h"
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)

/* Tolerances in steps of 8 bits. 1: rounding. Blending: two roundings. Filtering: Direct3D asks for 8 bits of weight only, and
 * for the level's logarithm less. BC1 to BC3: the specification leaves the interpolated colours open by 3 % of the distance. */
static const struct { const char *name; int tolerance; } tiles[TILE_COUNT] = {
    {"depth", 1}, {"mip", 1}, {"bilinear", 3}, {"trilinear", 10}, {"blend", 2}, {"scissor", 1}, {"instances", 1}, {"index16", 1},
    {"index32", 1}, {"bc1", 8}, {"bc2", 8}, {"bc3", 8}, {"bc4", 2}, {"bc5", 2}, {"bc6h", 2}, {"bc7", 1},
    {"r5g6b5", 1}, {"a1r5g5b5", 1}, {"a4r4g4b4", 1}, {"l8", 1}};

/* ---- the scene ---- */
static scene the_scene;
static uint8_t mips[7][64 * 64 * 4], small_texels[4 * 4 * 4], white[4] = {255, 255, 255, 255}, blocks[7][16 * 16], texels[4][16 * 16 * 2];
static uint32_t seed;

static uint8_t random_byte(void) {
    seed = seed * 1664525u + 1013904223u;
    return (uint8_t)(seed >> 24);
}

unsigned level_pitch(const scene_texture *t, unsigned level) {
    const unsigned w = t->width >> level ? t->width >> level : 1;
    return t->blocks ? (w + 3) / 4 * t->unit : w * t->unit;
}

unsigned level_rows(const scene_texture *t, unsigned level) {
    const unsigned h = t->height >> level ? t->height >> level : 1;
    return t->blocks ? (h + 3) / 4 : h;
}

static void set_bits(uint8_t *block, unsigned at, unsigned count, unsigned value) {
    for (unsigned i = 0; i < count; ++i)
        if (value >> i & 1) block[(at + i) / 8] |= (uint8_t)(1u << (at + i) % 8);
}

static void corner(float x, float y, float z, float u, float v, uint32_t rgba) {
    scene_vertex *o = &the_scene.v[the_scene.vertices++];
    o->x = x; o->y = y; o->z = z; o->w = 1.0f; o->u = u; o->v = v;
    o->r = (float)(rgba >> 24) / 255.0f; o->g = (float)(rgba >> 16 & 255) / 255.0f;
    o->b = (float)(rgba >> 8 & 255) / 255.0f; o->a = (float)(rgba & 255) / 255.0f;
}

static scene_draw *quad(unsigned tile, float left, float top, float size, float z, uint32_t rgba, unsigned index) {
    const float x = (float)(tile % 4 * TILE) + left, y = (float)(tile / 4 * TILE) + top;
    scene_draw *d = &the_scene.draws[the_scene.draw_count++];
    memset(d, 0, sizeof(*d));
    d->index = index;
    d->instances = 1;
    d->scissor[2] = CANVAS;
    d->scissor[3] = CANVAS_H;
    d->count = 6;
    if (index) {
        static const uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        d->first = the_scene.indices;
        d->base = (int)the_scene.vertices - 1; /* the indices begin at one */
        for (int i = 0; i < 6; ++i) {
            the_scene.i16[the_scene.indices] = (uint16_t)(order[i] + 1);
            the_scene.i32[the_scene.indices++] = order[i] + 1u;
        }
    } else d->first = the_scene.vertices;
    corner(x, y, z, 0, 0, rgba);
    corner(x + size, y, z, 1, 0, rgba);
    corner(x, y + size, z, 0, 1, rgba);
    if (!index) {
        corner(x, y + size, z, 0, 1, rgba);
        corner(x + size, y, z, 1, 0, rgba);
    }
    corner(x + size, y + size, z, 1, 1, rgba);
    return d;
}

const scene *build_scene(unsigned mask, int nine) {
    static const uint8_t level_rgb[7][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {0, 255, 255}, {255, 0, 255}, {255, 255, 255}};
    static const scene_texture format[TEX_COUNT] = {{1, 1, 1, 0, 4}, {64, 64, 7, 0, 4}, {4, 4, 1, 0, 4}, {16, 16, 1, 1, 8}, {16, 16, 1, 1, 16},
        {16, 16, 1, 1, 16}, {16, 16, 1, 1, 8}, {16, 16, 1, 1, 16}, {16, 16, 1, 1, 16}, {16, 16, 1, 1, 16},
        {16, 16, 1, 0, 2}, {16, 16, 1, 0, 2}, {16, 16, 1, 0, 2}, {16, 16, 1, 0, 1}};
    scene *s = &the_scene;
    scene_draw *d;
    memset(s, 0, sizeof(*s));
    memset(blocks, 0, sizeof(blocks));
    memcpy(s->textures, format, sizeof(format));
    seed = 20261225u;
    for (int level = 0; level < 7; ++level) {
        s->data[TEX_MIPS][level] = mips[level];
        for (unsigned i = 0; i < (64u >> level) * (64u >> level); ++i) {
            memcpy(&mips[level][i * 4], level_rgb[level], 3);
            mips[level][i * 4 + 3] = 255;
        }
    }
    for (unsigned i = 0; i < sizeof(small_texels); ++i) small_texels[i] = i % 4 == 3 ? 255 : random_byte();
    s->data[TEX_WHITE][0] = white;
    s->data[TEX_SMALL][0] = small_texels;
    for (int f = 0; f < 7; ++f) {
        s->data[TEX_BC1 + f][0] = blocks[f];
        for (unsigned i = 0; i < 16 * format[TEX_BC1 + f].unit; ++i) blocks[f][i] = random_byte();
    }
    memset(blocks[TEX_BC6H - TEX_BC1], 0, 256);
    for (int b = 0; b < 16; ++b) { /* BC6H, the mode with one region and 10 bits: values below 1.0 */
        uint8_t *block = &blocks[TEX_BC6H - TEX_BC1][b * 16];
        set_bits(block, 0, 5, 3);
        for (unsigned i = 0; i < 6; ++i) set_bits(block, 5 + i * 10, 10, (random_byte() * 256u + random_byte()) % 480u);
        for (unsigned i = 65; i < 128; ++i) set_bits(block, i, 1, random_byte() >> 7);
    }
    for (int f = 0; f < 4; ++f) { /* the 16-bit and grey textures of old games */
        s->data[TEX_565 + f][0] = texels[f];
        for (unsigned i = 0; i < sizeof(texels[f]); ++i) texels[f][i] = random_byte();
    }
    for (int i = 0; i < 4; ++i) {
        s->offsets[i][0] = (float)(i % 2 * 32);
        s->offsets[i][1] = (float)(i / 2 * 32);
    }
#define DRAW(tile) if (mask >> (tile) & 1)
    DRAW(TILE_DEPTH) {
        quad(TILE_DEPTH, 16, 16, 24, 0.25f, 0x00C800FFu, 0)->depth = 1;
        quad(TILE_DEPTH, 8, 8, 48, 0.5f, 0xC80000FFu, 0)->depth = 1;  /* behind the first */
        quad(TILE_DEPTH, 32, 32, 16, 0.125f, 0x0000C8FFu, 0)->depth = 1; /* before both */
    }
    DRAW(TILE_MIP) for (int i = 0; i < 3; ++i) quad(TILE_MIP, (float)(4 + 40 * (i > 0)), (float)(4 + 24 * (i > 1)), (float)(32 >> i), 0.5f, 0xFFFFFFFFu, 0)->texture = TEX_MIPS;
    DRAW(TILE_BILINEAR) { d = quad(TILE_BILINEAR, 8, 8, 48, 0.5f, 0xFFFFFFFFu, 0); d->texture = TEX_SMALL; d->sampler = SAMPLE_LINEAR; }
    DRAW(TILE_TRILINEAR) { d = quad(TILE_TRILINEAR, 20, 20, 24, 0.5f, 0xFFFFFFFFu, 0); d->texture = TEX_MIPS; d->sampler = SAMPLE_TRILINEAR; }
    DRAW(TILE_BLEND) {
        quad(TILE_BLEND, 8, 8, 32, 0.5f, 0x2060E0FFu, 0);
        quad(TILE_BLEND, 24, 24, 32, 0.5f, 0xF0A01080u, 0)->blend = 1;
    }
    DRAW(TILE_SCISSOR) {
        d = quad(TILE_SCISSOR, 0, 0, 64, 0.5f, 0xE0E020FFu, 0);
        d->scissor[0] = TILE_SCISSOR % 4 * TILE + 13; d->scissor[1] = TILE_SCISSOR / 4 * TILE + 7;
        d->scissor[2] = TILE_SCISSOR % 4 * TILE + 50; d->scissor[3] = TILE_SCISSOR / 4 * TILE + 41;
    }
    DRAW(TILE_INSTANCES) {
        if (nine) { d = quad(TILE_ALPHA_TEST, 8, 8, 48, 0.5f, 0xFFFFFFFFu, 0); d->texture = TEX_5551; d->alpha_test = 1; }
        else quad(TILE_INSTANCES, 8, 8, 16, 0.5f, 0x20E0E0FFu, 0)->instances = 4;
    }
    DRAW(TILE_INDEX16) quad(TILE_INDEX16, 8, 8, 40, 0.5f, 0xE020E0FFu, 16);
    DRAW(TILE_INDEX32) quad(TILE_INDEX32, 16, 16, 40, 0.5f, 0x60E060FFu, 32);
    for (unsigned f = 0; f < 7; ++f) DRAW(TILE_BC1 + f) quad(TILE_BC1 + f, 8, 8, 48, 0.5f, 0xFFFFFFFFu, 0)->texture = TEX_BC1 + f;
    for (unsigned f = 0; f < 4; ++f) DRAW(TILE_565 + f) quad(TILE_565 + f, 8, 8, 48, 0.5f, 0xFFFFFFFFu, 0)->texture = TEX_565 + f;
    return s;
}

/* ---- Direct3D 10, 11 and 12 ---- */
typedef struct { float x, y, z, w, u, v, r, g, b, a; } gpu_vertex;
static gpu_vertex gpu_v[MAX_V];
static float gpu_offsets[4][2];
static ID3DBlob *vs, *ps;
static IDXGIFactory4 *factory;
static IDXGIAdapter1 *adapter;
static const DXGI_FORMAT formats[TEX_COUNT] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_BC1_UNORM,
    DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC7_UNORM,
    DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_R8_UNORM};
static const float clear_colour[4] = {0.2f, 0.2f, 0.2f, 1.0f};
static const char hlsl[] =
    "struct V { float4 p : SV_Position; float2 t : TEXCOORD; float4 c : COLOR; };\n"
    "V vs(float4 p : POSITION, float2 t : TEXCOORD, float4 c : COLOR, float2 o : OFFSET) { V v; v.p = p + float4(o, 0, 0); v.t = t; v.c = c; return v; }\n"
    "Texture2D<float4> t : register(t0); SamplerState s : register(s0);\n"
    "float4 ps(V v) : SV_Target { return t.Sample(s, v.t) * v.c; }\n";

static FARPROC entry(const wchar_t *dll, const char *name) {
    HMODULE m = dxv_load(dll);
    return m ? GetProcAddress(m, name) : NULL;
}

static HRESULT prepare(dxv_context *x, const scene *s) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    create_factory create = (create_factory)(void *)entry(L"dxgi.dll", "CreateDXGIFactory1");
    pD3DCompile compile = (pD3DCompile)(void *)entry(L"d3dcompiler_47.dll", "D3DCompile");
    DXGI_ADAPTER_DESC1 desc;
    char name[128];
    HRESULT hr;
    if (!create || !compile) return E_NOINTERFACE;
    CHECK(create(&IID_IDXGIFactory4, (void **)&factory));
    CHECK(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter));
    CHECK(IDXGIAdapter1_GetDesc1(adapter, &desc));
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
    dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "vs", "vs_4_0", 0, 0, &vs, NULL));
    CHECK(compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "ps", "ps_4_0", 0, 0, &ps, NULL));
    for (unsigned i = 0; i < s->vertices; ++i) {
        memcpy(&gpu_v[i], &s->v[i], sizeof(gpu_v[i]));
        gpu_v[i].x = s->v[i].x / (CANVAS / 2) - 1.0f;
        gpu_v[i].y = 1.0f - s->v[i].y / (CANVAS_H / 2);
    }
    for (int i = 0; i < 4; ++i) {
        gpu_offsets[i][0] = s->offsets[i][0] / (CANVAS / 2);
        gpu_offsets[i][1] = -s->offsets[i][1] / (CANVAS_H / 2);
    }
done:
    return hr;
}

static void copy_rows(uint8_t *out, const void *from, size_t pitch) {
    for (int y = 0; y < CANVAS_H; ++y) memcpy(out + y * CANVAS * 4, (const uint8_t *)from + y * pitch, CANVAS * 4);
}

static HRESULT render11(const scene *s, BOOL warp, uint8_t *out) {
    static const D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
    PFN_D3D11_CREATE_DEVICE create = (PFN_D3D11_CREATE_DEVICE)(void *)entry(L"d3d11.dll", "D3D11CreateDevice");
    const D3D11_VIEWPORT vp = {0, 0, CANVAS, CANVAS_H, 0, 1};
    const UINT strides[2] = {sizeof(gpu_vertex), 8}, zero[2] = {0, 0};
    ID3D11Device *d = NULL;
    ID3D11DeviceContext *c = NULL;
    ID3D11Texture2D *target = NULL, *depth = NULL, *staging = NULL, *t = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11ShaderResourceView *srv[TEX_COUNT] = {0};
    ID3D11SamplerState *samplers[SAMPLERS] = {0};
    ID3D11BlendState *blend[2] = {0};
    ID3D11DepthStencilState *ds[2] = {0};
    ID3D11RasterizerState *raster = NULL;
    ID3D11Buffer *vb[2] = {0}, *ib[2] = {0};
    ID3D11VertexShader *v = NULL;
    ID3D11PixelShader *p = NULL;
    ID3D11InputLayout *il = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_TEXTURE2D_DESC td = {CANVAS, CANVAS_H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    HRESULT hr = E_NOINTERFACE;
    if (!create) return hr;
    CHECK(create(NULL, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, NULL, &c));
    CHECK(ID3D11Device_CreateTexture2D(d, &td, NULL, &target));
    CHECK(ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)target, NULL, &rtv));
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    CHECK(ID3D11Device_CreateTexture2D(d, &td, NULL, &depth));
    CHECK(ID3D11Device_CreateDepthStencilView(d, (ID3D11Resource *)depth, NULL, &dsv));
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(d, &td, NULL, &staging));
    for (unsigned i = 0; i < TEX_COUNT; ++i) {
        const scene_texture *x = &s->textures[i];
        const D3D11_TEXTURE2D_DESC desc = {x->width, x->height, x->levels, 1, formats[i], {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA data[8] = {0};
        for (unsigned l = 0; l < x->levels; ++l) { data[l].pSysMem = s->data[i][l]; data[l].SysMemPitch = level_pitch(x, l); }
        CHECK(ID3D11Device_CreateTexture2D(d, &desc, data, &t));
        CHECK(ID3D11Device_CreateShaderResourceView(d, (ID3D11Resource *)t, NULL, &srv[i]));
        RELEASE(t);
    }
    for (int i = 0; i < SAMPLERS; ++i) {
        const D3D11_SAMPLER_DESC desc = {i == SAMPLE_POINT ? D3D11_FILTER_MIN_MAG_MIP_POINT : i == SAMPLE_LINEAR ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR,
            D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, D3D11_FLOAT32_MAX};
        CHECK(ID3D11Device_CreateSamplerState(d, &desc, &samplers[i]));
    }
    for (int i = 0; i < 2; ++i) {
        D3D11_BLEND_DESC bd = {0};
        D3D11_DEPTH_STENCIL_DESC dd = {0};
        D3D11_BUFFER_DESC ibd = {0};
        D3D11_SUBRESOURCE_DATA data = {0};
        bd.RenderTarget[0].BlendEnable = i;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        CHECK(ID3D11Device_CreateBlendState(d, &bd, &blend[i]));
        dd.DepthEnable = i; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
        CHECK(ID3D11Device_CreateDepthStencilState(d, &dd, &ds[i]));
        ibd.ByteWidth = i ? sizeof(gpu_offsets) : sizeof(gpu_v); ibd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        data.pSysMem = i ? (const void *)gpu_offsets : gpu_v;
        CHECK(ID3D11Device_CreateBuffer(d, &ibd, &data, &vb[i]));
        ibd.ByteWidth = i ? sizeof(s->i32) : sizeof(s->i16); ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        data.pSysMem = i ? (const void *)s->i32 : s->i16;
        CHECK(ID3D11Device_CreateBuffer(d, &ibd, &data, &ib[i]));
    }
    {
        D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_BACK, FALSE, 0, 0, 0, TRUE, TRUE, FALSE, FALSE};
        CHECK(ID3D11Device_CreateRasterizerState(d, &rd, &raster));
    }
    CHECK(ID3D11Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), NULL, &v));
    CHECK(ID3D11Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(ps), ID3D10Blob_GetBufferSize(ps), NULL, &p));
    CHECK(ID3D11Device_CreateInputLayout(d, layout, 4, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), &il));
    ID3D11DeviceContext_ClearRenderTargetView(c, rtv, clear_colour);
    ID3D11DeviceContext_ClearDepthStencilView(c, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &rtv, dsv);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetState(c, raster);
    ID3D11DeviceContext_VSSetShader(c, v, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, p, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(c, il);
    ID3D11DeviceContext_IASetVertexBuffers(c, 0, 2, vb, strides, zero);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (unsigned i = 0; i < s->draw_count; ++i) {
        const scene_draw *n = &s->draws[i];
        const D3D11_RECT r = {n->scissor[0], n->scissor[1], n->scissor[2], n->scissor[3]};
        ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &srv[n->texture]);
        ID3D11DeviceContext_PSSetSamplers(c, 0, 1, &samplers[n->sampler]);
        ID3D11DeviceContext_OMSetBlendState(c, blend[n->blend], NULL, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(c, ds[n->depth], 0);
        ID3D11DeviceContext_RSSetScissorRects(c, 1, &r);
        if (n->index) {
            ID3D11DeviceContext_IASetIndexBuffer(c, ib[n->index == 32], n->index == 32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
            ID3D11DeviceContext_DrawIndexed(c, n->count, n->first, n->base);
        } else ID3D11DeviceContext_DrawInstanced(c, n->count, n->instances, n->first, 0);
    }
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)staging, (ID3D11Resource *)target);
    CHECK(ID3D11DeviceContext_Map(c, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map));
    copy_rows(out, map.pData, map.RowPitch);
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)staging, 0);
    hr = ID3D11Device_GetDeviceRemovedReason(d);
done:
    if (c) ID3D11DeviceContext_ClearState(c);
    RELEASE(t); RELEASE(staging); RELEASE(depth); RELEASE(target); RELEASE(rtv); RELEASE(dsv); RELEASE(raster); RELEASE(il); RELEASE(p); RELEASE(v);
    for (int i = 0; i < TEX_COUNT; ++i) RELEASE(srv[i]);
    for (int i = 0; i < SAMPLERS; ++i) RELEASE(samplers[i]);
    for (int i = 0; i < 2; ++i) { RELEASE(blend[i]); RELEASE(ds[i]); RELEASE(vb[i]); RELEASE(ib[i]); }
    RELEASE(c);
    RELEASE(d);
    return hr;
}

static HRESULT render10(const scene *s, BOOL warp, uint8_t *out) {
    static const D3D10_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D10_INPUT_PER_INSTANCE_DATA, 1}};
    typedef HRESULT (WINAPI *create10)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT, ID3D10Device **);
    create10 create = (create10)(void *)entry(L"d3d10.dll", "D3D10CreateDevice");
    const D3D10_VIEWPORT vp = {0, 0, CANVAS, CANVAS_H, 0, 1};
    const UINT strides[2] = {sizeof(gpu_vertex), 8}, zero[2] = {0, 0};
    ID3D10Device *d = NULL;
        ID3D10Texture2D *target = NULL, *depth = NULL, *staging = NULL, *t = NULL;
    ID3D10RenderTargetView *rtv = NULL;
    ID3D10DepthStencilView *dsv = NULL;
    ID3D10ShaderResourceView *srv[TEX_COUNT] = {0};
    ID3D10SamplerState *samplers[SAMPLERS] = {0};
    ID3D10BlendState *blend[2] = {0};
    ID3D10DepthStencilState *ds[2] = {0};
    ID3D10RasterizerState *raster = NULL;
    ID3D10Buffer *vb[2] = {0}, *ib[2] = {0};
    ID3D10VertexShader *v = NULL;
    ID3D10PixelShader *p = NULL;
    ID3D10InputLayout *il = NULL;
    D3D10_MAPPED_TEXTURE2D map;
    D3D10_TEXTURE2D_DESC td = {CANVAS, CANVAS_H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D10_USAGE_DEFAULT, D3D10_BIND_RENDER_TARGET, 0, 0};
    HRESULT hr = E_NOINTERFACE;
    if (!create) return hr;
    CHECK(create(NULL, warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &d));
    CHECK(ID3D10Device_CreateTexture2D(d, &td, NULL, &target));
    CHECK(ID3D10Device_CreateRenderTargetView(d, (ID3D10Resource *)target, NULL, &rtv));
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; td.BindFlags = D3D10_BIND_DEPTH_STENCIL;
    CHECK(ID3D10Device_CreateTexture2D(d, &td, NULL, &depth));
    CHECK(ID3D10Device_CreateDepthStencilView(d, (ID3D10Resource *)depth, NULL, &dsv));
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.BindFlags = 0; td.Usage = D3D10_USAGE_STAGING; td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(ID3D10Device_CreateTexture2D(d, &td, NULL, &staging));
    for (unsigned i = 0; i < TEX_COUNT; ++i) {
        if (i >= TEX_BC6H && i < TEX_L8) continue; /* not in Direct3D 10.0 */
        const scene_texture *x = &s->textures[i];
        const D3D10_TEXTURE2D_DESC desc = {x->width, x->height, x->levels, 1, formats[i], {1, 0}, D3D10_USAGE_IMMUTABLE, D3D10_BIND_SHADER_RESOURCE, 0, 0};
        D3D10_SUBRESOURCE_DATA data[8] = {0};
        for (unsigned l = 0; l < x->levels; ++l) { data[l].pSysMem = s->data[i][l]; data[l].SysMemPitch = level_pitch(x, l); }
        CHECK(ID3D10Device_CreateTexture2D(d, &desc, data, &t));
        CHECK(ID3D10Device_CreateShaderResourceView(d, (ID3D10Resource *)t, NULL, &srv[i]));
        RELEASE(t);
    }
    for (int i = 0; i < SAMPLERS; ++i) {
        const D3D10_SAMPLER_DESC desc = {i == SAMPLE_POINT ? D3D10_FILTER_MIN_MAG_MIP_POINT : i == SAMPLE_LINEAR ? D3D10_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D10_FILTER_MIN_MAG_MIP_LINEAR,
            D3D10_TEXTURE_ADDRESS_CLAMP, D3D10_TEXTURE_ADDRESS_CLAMP, D3D10_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D10_COMPARISON_NEVER, {0}, 0, D3D10_FLOAT32_MAX};
        CHECK(ID3D10Device_CreateSamplerState(d, &desc, &samplers[i]));
    }
    for (int i = 0; i < 2; ++i) {
        D3D10_BLEND_DESC bd = {0};
        D3D10_DEPTH_STENCIL_DESC dd = {0};
        D3D10_BUFFER_DESC ibd = {0};
        D3D10_SUBRESOURCE_DATA data = {0};
        bd.BlendEnable[0] = i;
        bd.SrcBlend = D3D10_BLEND_SRC_ALPHA; bd.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        bd.SrcBlendAlpha = D3D10_BLEND_ONE; bd.DestBlendAlpha = D3D10_BLEND_ZERO;
        bd.BlendOp = bd.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        for (int k = 0; k < 8; ++k) bd.RenderTargetWriteMask[k] = D3D10_COLOR_WRITE_ENABLE_ALL;
        CHECK(ID3D10Device_CreateBlendState(d, &bd, &blend[i]));
        dd.DepthEnable = i; dd.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D10_COMPARISON_LESS;
        CHECK(ID3D10Device_CreateDepthStencilState(d, &dd, &ds[i]));
        ibd.ByteWidth = i ? sizeof(gpu_offsets) : sizeof(gpu_v); ibd.BindFlags = D3D10_BIND_VERTEX_BUFFER;
        data.pSysMem = i ? (const void *)gpu_offsets : gpu_v;
        CHECK(ID3D10Device_CreateBuffer(d, &ibd, &data, &vb[i]));
        ibd.ByteWidth = i ? sizeof(s->i32) : sizeof(s->i16); ibd.BindFlags = D3D10_BIND_INDEX_BUFFER;
        data.pSysMem = i ? (const void *)s->i32 : s->i16;
        CHECK(ID3D10Device_CreateBuffer(d, &ibd, &data, &ib[i]));
    }
    {
        D3D10_RASTERIZER_DESC rd = {D3D10_FILL_SOLID, D3D10_CULL_BACK, FALSE, 0, 0, 0, TRUE, TRUE, FALSE, FALSE};
        CHECK(ID3D10Device_CreateRasterizerState(d, &rd, &raster));
    }
    CHECK(ID3D10Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), &v));
    CHECK(ID3D10Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(ps), ID3D10Blob_GetBufferSize(ps), &p));
    CHECK(ID3D10Device_CreateInputLayout(d, layout, 4, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), &il));
    ID3D10Device_ClearRenderTargetView(d, rtv, clear_colour);
    ID3D10Device_ClearDepthStencilView(d, dsv, D3D10_CLEAR_DEPTH | D3D10_CLEAR_STENCIL, 1.0f, 0);
    ID3D10Device_OMSetRenderTargets(d, 1, &rtv, dsv);
    ID3D10Device_RSSetViewports(d, 1, &vp);
    ID3D10Device_RSSetState(d, raster);
    ID3D10Device_VSSetShader(d, v);
    ID3D10Device_PSSetShader(d, p);
    ID3D10Device_IASetInputLayout(d, il);
    ID3D10Device_IASetVertexBuffers(d, 0, 2, vb, strides, zero);
    ID3D10Device_IASetPrimitiveTopology(d, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (unsigned i = 0; i < s->draw_count; ++i) {
        const scene_draw *n = &s->draws[i];
        const D3D10_RECT r = {n->scissor[0], n->scissor[1], n->scissor[2], n->scissor[3]};
        ID3D10Device_PSSetShaderResources(d, 0, 1, &srv[n->texture]);
        ID3D10Device_PSSetSamplers(d, 0, 1, &samplers[n->sampler]);
        ID3D10Device_OMSetBlendState(d, blend[n->blend], NULL, 0xFFFFFFFFu);
        ID3D10Device_OMSetDepthStencilState(d, ds[n->depth], 0);
        ID3D10Device_RSSetScissorRects(d, 1, &r);
        if (n->index) {
            ID3D10Device_IASetIndexBuffer(d, ib[n->index == 32], n->index == 32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
            ID3D10Device_DrawIndexed(d, n->count, n->first, n->base);
        } else ID3D10Device_DrawInstanced(d, n->count, n->instances, n->first, 0);
    }
    ID3D10Device_CopyResource(d, (ID3D10Resource *)staging, (ID3D10Resource *)target);
    CHECK(ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map));
    copy_rows(out, map.pData, map.RowPitch);
    ID3D10Texture2D_Unmap(staging, 0);
    hr = ID3D10Device_GetDeviceRemovedReason(d);
done:
    if (d) ID3D10Device_ClearState(d);
    RELEASE(t); RELEASE(staging); RELEASE(depth); RELEASE(target); RELEASE(rtv); RELEASE(dsv); RELEASE(raster); RELEASE(il); RELEASE(p); RELEASE(v);
    for (int i = 0; i < TEX_COUNT; ++i) RELEASE(srv[i]);
    for (int i = 0; i < SAMPLERS; ++i) RELEASE(samplers[i]);
    for (int i = 0; i < 2; ++i) { RELEASE(blend[i]); RELEASE(ds[i]); RELEASE(vb[i]); RELEASE(ib[i]); }
    RELEASE(d);
    return hr;
}


static ID3D12GraphicsCommandList *list12;
static void barrier12(ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b = {0};
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    ID3D12GraphicsCommandList_ResourceBarrier(list12, 1, &b);
}

static HRESULT render12(const scene *s, BOOL warp, uint8_t *out) {
    static const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
    enum { UPLOAD = 1 << 20, V_AT = 0, O_AT = 32768, I16_AT = 36864, I32_AT = 40960, T_AT = 65536 };
    PFN_D3D12_CREATE_DEVICE create = (PFN_D3D12_CREATE_DEVICE)(void *)entry(L"d3d12.dll", "D3D12CreateDevice");
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(void *)entry(L"d3d12.dll", "D3D12SerializeRootSignature");
    const D3D12_HEAP_PROPERTIES local = {D3D12_HEAP_TYPE_DEFAULT, 0, 0, 1, 1}, upload = {D3D12_HEAP_TYPE_UPLOAD, 0, 0, 1, 1}, back = {D3D12_HEAP_TYPE_READBACK, 0, 0, 1, 1};
    const D3D12_VIEWPORT vp = {0, 0, CANVAS, CANVAS_H, 0, 1};
    IDXGIAdapter1 *software = NULL;
    ID3D12Device *d = NULL;
    ID3D12CommandQueue *queue = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    ID3D12RootSignature *root = NULL;
    ID3D12PipelineState *pso[2][2] = {{0}};
    ID3D12DescriptorHeap *heaps[4] = {0}; /* by type: textures, samplers, target, depth */
    ID3D12Resource *target = NULL, *depth = NULL, *up = NULL, *read = NULL, *textures[TEX_COUNT] = {0};
    ID3DBlob *blob = NULL;
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu[4];
    D3D12_GPU_DESCRIPTOR_HANDLE gpu[4];
    D3D12_GPU_VIRTUAL_ADDRESS base;
    UINT step[4], at = T_AT;
    uint8_t *mapped = NULL;
    void *p = NULL;
    D3D12_RESOURCE_DESC td = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, CANVAS, CANVAS_H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    D3D12_RESOURCE_DESC bd = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, UPLOAD, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    HRESULT hr = E_NOINTERFACE;
    if (!create || !serialize) goto done;
    if (warp) CHECK(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void **)&software));
    CHECK(create((IUnknown *)(warp ? software : adapter), D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d));
    {
        const D3D12_COMMAND_QUEUE_DESC qd = {0};
        CHECK(ID3D12Device_CreateCommandQueue(d, &qd, &IID_ID3D12CommandQueue, (void **)&queue));
    }
    CHECK(ID3D12Device_CreateCommandAllocator(d, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&allocator));
    CHECK(ID3D12Device_CreateCommandList(d, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&list12));
    CHECK(ID3D12Device_CreateFence(d, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    for (int i = 0; i < 4; ++i) {
        const D3D12_DESCRIPTOR_HEAP_DESC hd = {(D3D12_DESCRIPTOR_HEAP_TYPE)i, i == 0 ? TEX_COUNT : i == 1 ? SAMPLERS : 1,
                                               i < 2 ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        CHECK(ID3D12Device_CreateDescriptorHeap(d, &hd, &IID_ID3D12DescriptorHeap, (void **)&heaps[i]));
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heaps[i], &cpu[i]);
        if (i < 2) ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heaps[i], &gpu[i]);
        step[i] = ID3D12Device_GetDescriptorHandleIncrementSize(d, (D3D12_DESCRIPTOR_HEAP_TYPE)i);
    }
    {
        const D3D12_DESCRIPTOR_RANGE range[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0}};
        D3D12_ROOT_PARAMETER rp[2] = {0};
        D3D12_ROOT_SIGNATURE_DESC rd = {2, rp, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        for (int i = 0; i < 2; ++i) {
            rp[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            rp[i].DescriptorTable.NumDescriptorRanges = 1;
            rp[i].DescriptorTable.pDescriptorRanges = &range[i];
            rp[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        CHECK(serialize(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
        CHECK(ID3D12Device_CreateRootSignature(d, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&root));
    }
    for (int i = 0; i < 4; ++i) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
        D3D12_RENDER_TARGET_BLEND_DESC *b = &pd.BlendState.RenderTarget[0];
        pd.pRootSignature = root;
        pd.VS.pShaderBytecode = ID3D10Blob_GetBufferPointer(vs); pd.VS.BytecodeLength = ID3D10Blob_GetBufferSize(vs);
        pd.PS.pShaderBytecode = ID3D10Blob_GetBufferPointer(ps); pd.PS.BytecodeLength = ID3D10Blob_GetBufferSize(ps);
        b->BlendEnable = i & 1;
        b->SrcBlend = D3D12_BLEND_SRC_ALPHA; b->DestBlend = D3D12_BLEND_INV_SRC_ALPHA; b->SrcBlendAlpha = D3D12_BLEND_ONE; b->DestBlendAlpha = D3D12_BLEND_ZERO;
        b->BlendOp = b->BlendOpAlpha = D3D12_BLEND_OP_ADD; b->LogicOp = D3D12_LOGIC_OP_NOOP; b->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = 0xFFFFFFFFu;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; pd.RasterizerState.CullMode = D3D12_CULL_MODE_BACK; pd.RasterizerState.DepthClipEnable = TRUE;
        pd.DepthStencilState.DepthEnable = i >> 1;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL; pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        pd.InputLayout.pInputElementDescs = layout; pd.InputLayout.NumElements = 4;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1; pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; pd.DSVFormat = DXGI_FORMAT_D32_FLOAT; pd.SampleDesc.Count = 1;
        CHECK(ID3D12Device_CreateGraphicsPipelineState(d, &pd, &IID_ID3D12PipelineState, (void **)&pso[i >> 1][i & 1]));
    }
    {
        D3D12_CLEAR_VALUE cv = {0};
        cv.Format = td.Format; memcpy(cv.Color, clear_colour, sizeof(cv.Color));
        CHECK(ID3D12Device_CreateCommittedResource(d, &local, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, &IID_ID3D12Resource, (void **)&target));
        memset(&cv, 0, sizeof(cv));
        td.Format = cv.Format = DXGI_FORMAT_D32_FLOAT; cv.DepthStencil.Depth = 1.0f; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        CHECK(ID3D12Device_CreateCommittedResource(d, &local, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, &IID_ID3D12Resource, (void **)&depth));
    }
    ID3D12Device_CreateRenderTargetView(d, target, NULL, cpu[2]);
    ID3D12Device_CreateDepthStencilView(d, depth, NULL, cpu[3]);
    CHECK(ID3D12Device_CreateCommittedResource(d, &upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void **)&up));
    CHECK(ID3D12Resource_Map(up, 0, NULL, (void **)&mapped));
    memcpy(mapped + V_AT, gpu_v, sizeof(gpu_v)); memcpy(mapped + O_AT, gpu_offsets, sizeof(gpu_offsets));
    memcpy(mapped + I16_AT, s->i16, sizeof(s->i16)); memcpy(mapped + I32_AT, s->i32, sizeof(s->i32));
    td.Flags = D3D12_RESOURCE_FLAG_NONE;
    for (unsigned i = 0; i < TEX_COUNT; ++i) {
        const scene_texture *t = &s->textures[i];
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpu[0];
        td.Width = t->width; td.Height = t->height; td.MipLevels = (UINT16)t->levels; td.Format = formats[i];
        CHECK(ID3D12Device_CreateCommittedResource(d, &local, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&textures[i]));
        for (unsigned l = 0; l < t->levels; ++l) {
            D3D12_TEXTURE_COPY_LOCATION from = {0}, to = {0};
            UINT64 bytes = 0;
            to.pResource = textures[i]; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; to.SubresourceIndex = l;
            from.pResource = up; from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            ID3D12Device_GetCopyableFootprints(d, &td, l, 1, at, &from.PlacedFootprint, NULL, NULL, &bytes);
            for (unsigned y = 0; y < level_rows(t, l); ++y)
                memcpy(mapped + from.PlacedFootprint.Offset + (size_t)y * from.PlacedFootprint.Footprint.RowPitch, s->data[i][l] + (size_t)y * level_pitch(t, l), level_pitch(t, l));
            at = (UINT)((from.PlacedFootprint.Offset + bytes + 511) & ~(UINT64)511);
            ID3D12GraphicsCommandList_CopyTextureRegion(list12, &to, 0, 0, 0, &from, NULL);
        }
        barrier12(textures[i], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        h.ptr += (SIZE_T)i * step[0];
        ID3D12Device_CreateShaderResourceView(d, textures[i], NULL, h);
    }
    for (int i = 0; i < SAMPLERS; ++i) {
        const D3D12_SAMPLER_DESC desc = {i == SAMPLE_POINT ? D3D12_FILTER_MIN_MAG_MIP_POINT : i == SAMPLE_LINEAR ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 0, 1, D3D12_COMPARISON_FUNC_NEVER, {0}, 0, D3D12_FLOAT32_MAX};
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpu[1];
        h.ptr += (SIZE_T)i * step[1];
        ID3D12Device_CreateSampler(d, &desc, h);
    }
    base = ID3D12Resource_GetGPUVirtualAddress(up);
    {
        const D3D12_VERTEX_BUFFER_VIEW vbv[2] = {{base + V_AT, sizeof(gpu_v), sizeof(gpu_vertex)}, {base + O_AT, sizeof(gpu_offsets), 8}};
        ID3D12GraphicsCommandList_ClearRenderTargetView(list12, cpu[2], clear_colour, 0, NULL);
        ID3D12GraphicsCommandList_ClearDepthStencilView(list12, cpu[3], D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
        ID3D12GraphicsCommandList_OMSetRenderTargets(list12, 1, &cpu[2], FALSE, &cpu[3]);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(list12, root);
        ID3D12GraphicsCommandList_SetDescriptorHeaps(list12, 2, heaps);
        ID3D12GraphicsCommandList_RSSetViewports(list12, 1, &vp);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list12, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_IASetVertexBuffers(list12, 0, 2, vbv);
    }
    for (unsigned i = 0; i < s->draw_count; ++i) {
        const scene_draw *n = &s->draws[i];
        const D3D12_RECT r = {n->scissor[0], n->scissor[1], n->scissor[2], n->scissor[3]};
        D3D12_GPU_DESCRIPTOR_HANDLE t = gpu[0], m = gpu[1];
        t.ptr += (UINT64)n->texture * step[0];
        m.ptr += (UINT64)n->sampler * step[1];
        ID3D12GraphicsCommandList_SetPipelineState(list12, pso[n->depth][n->blend]);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list12, 0, t);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list12, 1, m);
        ID3D12GraphicsCommandList_RSSetScissorRects(list12, 1, &r);
        if (n->index) {
            const D3D12_INDEX_BUFFER_VIEW ibv = {base + (n->index == 32 ? I32_AT : I16_AT), n->index == 32 ? sizeof(s->i32) : sizeof(s->i16),
                                                 n->index == 32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
            ID3D12GraphicsCommandList_IASetIndexBuffer(list12, &ibv);
            ID3D12GraphicsCommandList_DrawIndexedInstanced(list12, n->count, 1, n->first, n->base, 0);
        } else ID3D12GraphicsCommandList_DrawInstanced(list12, n->count, n->instances, n->first, 0);
    }
    bd.Width = CANVAS * CANVAS_H * 4;
    CHECK(ID3D12Device_CreateCommittedResource(d, &back, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&read));
    {
        D3D12_TEXTURE_COPY_LOCATION from = {0}, to = {0};
        ID3D12CommandList *lists[1];
        barrier12(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        from.pResource = target; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.pResource = read; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        to.PlacedFootprint.Footprint.Width = CANVAS; to.PlacedFootprint.Footprint.Height = CANVAS_H;
        to.PlacedFootprint.Footprint.Depth = 1; to.PlacedFootprint.Footprint.RowPitch = CANVAS * 4;
        ID3D12GraphicsCommandList_CopyTextureRegion(list12, &to, 0, 0, 0, &from, NULL);
        CHECK(ID3D12GraphicsCommandList_Close(list12));
        lists[0] = (ID3D12CommandList *)list12;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, lists);
    }
    CHECK(ID3D12CommandQueue_Signal(queue, fence, 1));
    CHECK(ID3D12Fence_SetEventOnCompletion(fence, 1, event));
    if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0) { hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT); goto done; }
    CHECK(ID3D12Device_GetDeviceRemovedReason(d));
    CHECK(ID3D12Resource_Map(read, 0, NULL, &p));
    copy_rows(out, p, CANVAS * 4);
    ID3D12Resource_Unmap(read, 0, NULL);
done:
    for (int i = 0; i < TEX_COUNT; ++i) RELEASE(textures[i]);
    for (int i = 0; i < 4; ++i) { RELEASE(heaps[i]); RELEASE(pso[i >> 1][i & 1]); }
    RELEASE(read); RELEASE(up); RELEASE(depth); RELEASE(target); RELEASE(blob); RELEASE(root); RELEASE(fence); RELEASE(list12); RELEASE(allocator);
    RELEASE(queue); RELEASE(d); RELEASE(software);
    CloseHandle(event);
    return hr;
}

/* ---- comparison ---- */
static void save(const char *name, const char *what, const uint8_t *rgba) { /* into the run's folder */
    char path[128];
    BITMAPFILEHEADER fh = {0};
    BITMAPINFOHEADER ih = {0};
    FILE *f;
    snprintf(path, sizeof(path), "%s-%s-%s.bmp", sizeof(void *) == 4 ? "32bit" : "64bit", name, what);
    if (fopen_s(&f, path, "wb") || !f) return;
    ih.biSize = sizeof(ih); ih.biWidth = CANVAS; ih.biHeight = -CANVAS_H; ih.biPlanes = 1; ih.biBitCount = 24; ih.biSizeImage = CANVAS * CANVAS_H * 3;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    for (int i = 0; i < CANVAS * CANVAS_H; ++i) {
        const uint8_t bgr[3] = {rgba[i * 4 + 2], rgba[i * 4 + 1], rgba[i * 4]};
        fwrite(bgr, 3, 1, f);
    }
    fclose(f);
}

HRESULT dxv_render(dxv_context *x) {
    static uint8_t hardware[CANVAS * CANVAS_H * 4], reference[CANVAS * CANVAS_H * 4];
    const unsigned nine = 1u << TILE_DEPTH | 1u << TILE_MIP | 1u << TILE_BILINEAR | 1u << TILE_TRILINEAR | 1u << TILE_BLEND | 1u << TILE_SCISSOR |
                          1u << TILE_ALPHA_TEST | 1u << TILE_INDEX16 | 1u << TILE_INDEX32 | 7u << TILE_BC1 | 15u << TILE_565;
    const unsigned mask = x->c->api == DXV_D3D9 ? nine : x->c->api == DXV_D3D10 ? 0x3FFFu | 1u << TILE_L8 : 0xFFFFFu;
    const scene *s = build_scene(mask, x->c->api == DXV_D3D9);
    int wrong = 0, blank = 0;
    size_t used = 0;
    HRESULT hr;
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    if (x->c->api != DXV_D3D9) CHECK(prepare(x, s));
    for (int warp = 0; warp < 2; ++warp) {
        uint8_t *out = warp ? reference : hardware;
        dxv_stage_set(x, warp ? DXV_STAGE_CHECK : DXV_STAGE_DRAW);
        hr = x->c->api == DXV_D3D9 ? render9(x, s, warp, out) : x->c->api == DXV_D3D10 ? render10(s, warp, out)
           : x->c->api == DXV_D3D11 ? render11(s, warp, out) : render12(s, warp, out);
        if (FAILED(hr) && warp) { /* no statement about the hardware */
            snprintf(x->s->tiles, sizeof(x->s->tiles), "reference-hr=0x%08lx", (unsigned long)hr);
            hr = S_OK;
            goto done;
        }
        if (FAILED(hr)) goto done;
    }
    for (int t = 0; t < TILE_COUNT; ++t) {
        int worst = 0, drawn = 0;
        if (!(mask >> t & 1)) continue;
        for (int y = 0; y < TILE; ++y)
            for (int i = 0; i < TILE; ++i) {
                const size_t at = ((size_t)(t / 4 * TILE + y) * CANVAS + (size_t)(t % 4 * TILE + i)) * 4;
                for (int k = 0; k < 4; ++k) {
                    const int d = abs((int)hardware[at + k] - (int)reference[at + k]);
                    if (d > worst) worst = d;
                }
                drawn += reference[at] != CLEAR_BYTE || reference[at + 1] != CLEAR_BYTE || reference[at + 2] != CLEAR_BYTE;
            }
        if (worst > tiles[t].tolerance) ++wrong;
        if (drawn < 256) ++blank; /* the reference itself shows nothing there */
        used += (size_t)snprintf(x->s->tiles + used, sizeof(x->s->tiles) - used, "%s%s=%d/%d%s", used ? " " : "", x->c->api == DXV_D3D9 && t == TILE_ALPHA_TEST ? "alphatest" : tiles[t].name, worst, tiles[t].tolerance,
                                 worst > tiles[t].tolerance ? "-WRONG" : drawn < 256 ? "-BLANK-REFERENCE" : "");
        if (used >= sizeof(x->s->tiles)) used = sizeof(x->s->tiles) - 1;
    }
    x->s->compared = wrong ? 2 : blank ? 0 : 1;
    if (wrong) {
        save(x->c->name, "hardware", hardware);
        save(x->c->name, "reference", reference);
    }
done:
    RELEASE(vs); RELEASE(ps); RELEASE(adapter); RELEASE(factory);
    return hr;
}
