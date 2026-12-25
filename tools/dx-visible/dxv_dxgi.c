/* dx-visible: Direct3D 10, 11 and 12 over one DXGI swap chain path. */
#define COBJMACROS
#include "dxv_shared.h"
#include <d3d10_1.h> /* before anything that includes d3d10.h */
#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <stdlib.h>
#include <string.h>

/* The IIDs which this file uses; defined here so that no import library is needed. */
#define IID(name, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
    static const GUID my_##name = {a, b, c, {d0, d1, d2, d3, d4, d5, d6, d7}}
IID(IDXGIFactory2, 0x50c83a1c, 0xe072, 0x4c48, 0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0);
IID(IDXGISwapChain1, 0x790a45f7, 0x0d42, 0x4876, 0x98, 0x3a, 0x0a, 0x55, 0xcf, 0xe6, 0xf4, 0xaa);
IID(IDXGISwapChain3, 0x94d99bdb, 0xf1f8, 0x4ab0, 0xb2, 0x36, 0x7d, 0xa0, 0x17, 0x0e, 0xda, 0xb1);
IID(IDXGISwapChainMedia, 0xdd95b90b, 0xf05f, 0x4f6a, 0xbd, 0x65, 0x25, 0xbf, 0xb2, 0x64, 0xbd, 0x84);
IID(ID3D10Texture2D, 0x9b7e4c04, 0x342c, 0x4106, 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0);
IID(ID3D11Texture2D, 0x6f15aaf2, 0xd208, 0x4e89, 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c);
IID(ID3D12Device, 0x189819f1, 0x1db6, 0x4b57, 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7);
IID(ID3D12CommandQueue, 0x0ec870a6, 0x5d7e, 0x4c22, 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed);
IID(ID3D12CommandAllocator, 0x6102dee4, 0xaf59, 0x4b09, 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24);
IID(ID3D12GraphicsCommandList, 0x5b160d0f, 0xac1b, 0x4185, 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55);
IID(ID3D12DescriptorHeap, 0x8efb471d, 0x616c, 0x4f49, 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51);
IID(ID3D12Resource, 0x696442be, 0xa72e, 0x4059, 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad);
IID(ID3D12RootSignature, 0xc54a6b66, 0x72df, 0x4ee8, 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14);
IID(ID3D12PipelineState, 0x765a30f3, 0xf624, 0x4c6f, 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45);
IID(ID3D12Fence, 0x0a753dcf, 0xc4d8, 0x4b91, 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76);

IID(ID3D11Resource, 0xdc8e63f3, 0xd12b, 0x4952, 0xb4, 0x7b, 0x5e, 0x45, 0x02, 0x6a, 0x86, 0x2d);
IID(ID3D11On12Device, 0x85611e73, 0x70a9, 0x490e, 0x96, 0x14, 0xa9, 0xe3, 0x02, 0x77, 0x79, 0x04);
IID(IDXGISurface1, 0x4ae63092, 0x6327, 0x4c1b, 0x80, 0xae, 0xbf, 0xe1, 0x2e, 0xa3, 0x2b, 0x86);
IID(IDXGIDevice, 0x54ec77fa, 0x1377, 0x44e6, 0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c);
IID(IDCompositionDevice, 0xc37ea93a, 0xe7aa, 0x450d, 0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3);

/* DirectComposition: the header is for C++ only. The four methods used, by their place in the interface. */
typedef struct composition { void **table; } composition;
#define COMPOSITION_COMMIT(o) ((HRESULT (WINAPI *)(composition *))(o)->table[3])(o)
#define COMPOSITION_TARGET(o, hwnd, top, out) ((HRESULT (WINAPI *)(composition *, HWND, BOOL, composition **))(o)->table[6])(o, hwnd, top, out)
#define COMPOSITION_VISUAL(o, out) ((HRESULT (WINAPI *)(composition *, composition **))(o)->table[7])(o, out)
#define COMPOSITION_SET_ROOT(o, visual) ((HRESULT (WINAPI *)(composition *, composition *))(o)->table[3])(o, visual)
#define COMPOSITION_SET_CONTENT(o, content) ((HRESULT (WINAPI *)(composition *, IUnknown *))(o)->table[15])(o, content)

#define ANY_COMPUTE (DXV_COMPUTE | DXV_COMPUTE_ONLY)
typedef struct { float x, y, z, w, r, g, b, a; } vertexc;
#define BUFFERS 2
static const char hlsl[] =
    "struct V { float4 p : SV_Position; float4 c : COLOR; };\n"
    "V vs(float4 p : POSITION, float4 c : COLOR) { V o; o.p = p; o.c = c; return o; }\n"
    "float4 ps(V i) : SV_Target { return i.c; }\n"
    /* DXV_OWN_RESOLVE: one triangle over everything, the mean of the four samples */
    "float4 vr(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }\n"
    "Texture2DMS<float4, 4> t : register(t0);\n"
    "float4 pr(float4 p : SV_Position) : SV_Target { int2 q = int2(p.xy);\n"
    " return (t.Load(q, 0) + t.Load(q, 1) + t.Load(q, 2) + t.Load(q, 3)) / 4; }\n";
/* feature level 9 knows no multisampled texture, not even an unused one */
static const char hlsl9[] =
    "struct V { float4 p : SV_Position; float4 c : COLOR; };\n"
    "V vs(float4 p : POSITION, float4 c : COLOR) { V o; o.p = p; o.c = c; return o; }\n"
    "float4 ps(V i) : SV_Target { return i.c; }\n";
/* DXV_COMPUTE: every texel of the back buffer is an unordered access write */
static const char hlsl_copy[] =
    "Texture2D<float4> t : register(t0); RWTexture2D<UNORM float4> u : register(u0);\n"
    "[numthreads(8, 8, 1)] void cs(uint3 q : SV_DispatchThreadID) { u[q.xy] = t[q.xy]; }\n";

static struct {
    IDXGIFactory2 *factory;
    IDXGIAdapter1 *adapter;
    IDXGISwapChain1 *chain;
    IDXGISwapChain3 *chain3;
    IDXGISwapChainMedia *media;
    DXGI_FORMAT format;
    BOOL exclusive_now;
    UINT flags;             /* of the swap chain */
    ID3DBlob *vs, *ps;
    vertexc v[DXV_MAX_VERTICES];
    ID3D10Device *d10;
    ID3D10RenderTargetView *rtv10;
    ID3D10Buffer *vb10;
    /* Direct3D 10 holds no reference on what is bound: these live until close */
    ID3D10VertexShader *vs10;
    ID3D10PixelShader *ps10;
    ID3D10InputLayout *il10;
    ID3D11Device *d11;
    ID3D11DeviceContext *ctx;
    ID3D11RenderTargetView *rtv11;
    ID3D11Buffer *vb11;
    /* DXV_OWN_RESOLVE */
    ID3D11VertexShader *vs11, *vr11;
    ID3D11PixelShader *ps11, *pr11;
    ID3D11RenderTargetView *hdr_rtv;
    ID3D11ShaderResourceView *hdr_srv;
    /* DXV_COMPUTE: drawn into hdr_rtv (RGBA8 here), copied by the shader */
    ID3D11ComputeShader *cs11;
    ID3D11UnorderedAccessView *uav11;
    ID3D12Device *d12;
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12DescriptorHeap *rtvs;
    ID3D12Resource *back[BUFFERS], *vb12;
    ID3D12RootSignature *root;
    ID3D12PipelineState *pso;
    ID3D12Fence *fence;
    HANDLE event;
    UINT64 fence_value;
    UINT rtv_step;
    void *vb12_cpu;
    /* "offline" on a machine whose session cannot have a swap chain: textures instead */
    BOOL offscreen;
    ID3D11DeviceContext *deferred;
    ID3D11InputLayout *il11;
    /* DXV_ON12 */
    ID3D11On12Device *on12;
    ID3D11Resource *wrap[BUFFERS];
    ID3D11RenderTargetView *wrap_rtv[BUFFERS];
    IDXGISwapChain1 *chain2;    /* DXV_TWO_CHAINS, on a window nobody sees */
    composition *comp, *target, *visual;
    HANDLE waitable;
    UINT32 *paint;              /* DXV_GETDC */
    ID3D10Texture2D *off10;
    ID3D11Texture2D *off11;
} g;

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static HRESULT dll_error(void) {
    const DWORD e = GetLastError();
    return e ? HRESULT_FROM_WIN32(e) : E_NOINTERFACE;
}

static HRESULT wait_idle(void) {
    HRESULT hr;
    if (!g.queue || !g.fence) return S_OK;
    hr = ID3D12CommandQueue_Signal(g.queue, g.fence, ++g.fence_value);
    if (SUCCEEDED(hr) && ID3D12Fence_GetCompletedValue(g.fence) < g.fence_value) {
        hr = ID3D12Fence_SetEventOnCompletion(g.fence, g.fence_value, g.event);
        if (SUCCEEDED(hr) && WaitForSingleObject(g.event, 4000) != WAIT_OBJECT_0) hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    }
    if (SUCCEEDED(hr)) hr = ID3D12Device_GetDeviceRemovedReason(g.d12);
    return hr;
}

/* ---- device ---- */
static HRESULT pick_adapter(dxv_context *x) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    HMODULE dll = dxv_load(L"dxgi.dll");
    create_factory create = dll ? (create_factory)(void *)GetProcAddress(dll, "CreateDXGIFactory1") : NULL;
    DXGI_ADAPTER_DESC1 desc = {0};
    char name[128];
    HRESULT hr = create ? create(&my_IDXGIFactory2, (void **)&g.factory) : dll_error();
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_EnumAdapters1(g.factory, 0, &g.adapter); /* the adapter games get */
    if (SUCCEEDED(hr)) hr = IDXGIAdapter1_GetDesc1(g.adapter, &desc);
    if (FAILED(hr)) return hr;
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
    dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    return S_OK;
}

/* the swap chain description before DXGI 1.2; Windowed = FALSE enters full screen at once */
static DXGI_SWAP_CHAIN_DESC old_desc(dxv_context *x) {
    DXGI_SWAP_CHAIN_DESC d = {0};
    const BOOL exclusive = x->c->screen == DXV_EXCLUSIVE;
    d.BufferDesc.Width = x->width;
    d.BufferDesc.Height = x->height;
    if (exclusive) dxv_full_size(x->c, &d.BufferDesc.Width, &d.BufferDesc.Height);
    d.BufferDesc.Format = g.format;
    d.SampleDesc.Count = x->c->samples;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = dxv_is_blt(x->c) ? 1 : BUFFERS;
    d.OutputWindow = x->hwnd;
    d.Windowed = !exclusive;
    d.SwapEffect = dxv_is_blt(x->c) ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD;
    return d;
}

/* one call for the device and its swap chain, no adapter named; not on a machine without a screen */
static HRESULT create_both(dxv_context *x) {
    DXGI_SWAP_CHAIN_DESC d = old_desc(x);
    IDXGISwapChain *chain = NULL;
    HRESULT hr;
    if (x->c->api == DXV_D3D10) {
        HMODULE dll = dxv_load(L"d3d10.dll");
        typedef HRESULT (WINAPI *create10)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D10Device **);
        create10 create = dll ? (create10)(void *)GetProcAddress(dll, "D3D10CreateDeviceAndSwapChain") : NULL;
        hr = create ? create(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &d, &chain, &g.d10) : dll_error();
    } else {
        HMODULE dll = dxv_load(L"d3d11.dll");
        PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN create = dll ? (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)(void *)GetProcAddress(dll, "D3D11CreateDeviceAndSwapChain") : NULL;
        hr = create ? create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, &chain, &g.d11, NULL, &g.ctx) : dll_error();
    }
    if (SUCCEEDED(hr)) hr = IDXGISwapChain_QueryInterface(chain, &my_IDXGISwapChain1, (void **)&g.chain);
    if (chain) IDXGISwapChain_Release(chain);
    return hr;
}

static HRESULT create_device(dxv_context *x) {
    HRESULT hr;
    if (x->c->special == DXV_OLD_CREATE && x->c->api != DXV_D3D12) {
        hr = create_both(x);
        if (!x->offline || hr != DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) return hr;
        RELEASE(g.ctx); RELEASE(g.d11); RELEASE(g.d10);
    }
    if (x->c->api == DXV_D3D10 && x->c->level) {
        HMODULE dll = dxv_load(L"d3d10_1.dll");
        PFN_D3D10_CREATE_DEVICE1 create = dll ? (PFN_D3D10_CREATE_DEVICE1)(void *)GetProcAddress(dll, "D3D10CreateDevice1") : NULL;
        return create ? create((IDXGIAdapter *)g.adapter, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, (D3D10_FEATURE_LEVEL1)x->c->level,
                               D3D10_1_SDK_VERSION, (ID3D10Device1 **)&g.d10) : dll_error();
    }
    if (x->c->api == DXV_D3D10) {
        HMODULE dll = dxv_load(L"d3d10.dll");
        typedef HRESULT (WINAPI *create10)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT, ID3D10Device **);
        create10 create = dll ? (create10)(void *)GetProcAddress(dll, "D3D10CreateDevice") : NULL;
        return create ? create((IDXGIAdapter *)g.adapter, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &g.d10) : dll_error();
    }
    if (x->c->api == DXV_D3D11) {
        HMODULE dll = dxv_load(L"d3d11.dll");
        PFN_D3D11_CREATE_DEVICE create = dll ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(dll, "D3D11CreateDevice") : NULL;
        const D3D_FEATURE_LEVEL level = (D3D_FEATURE_LEVEL)x->c->level;
        /* driver type UNKNOWN goes with an explicit adapter */
        hr = create ? create((IDXGIAdapter *)g.adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, level ? &level : NULL, level ? 1 : 0, D3D11_SDK_VERSION,
                             &g.d11, NULL, &g.ctx) : dll_error();
        if (SUCCEEDED(hr) && x->c->special == DXV_DEFERRED) hr = ID3D11Device_CreateDeferredContext(g.d11, 0, &g.deferred);
        return hr;
    }
    {
        HMODULE dll = dxv_load(L"d3d12.dll");
        PFN_D3D12_CREATE_DEVICE create = dll ? (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(dll, "D3D12CreateDevice") : NULL;
        D3D12_COMMAND_QUEUE_DESC qd = {0};
        hr = create ? create((IUnknown *)g.adapter, D3D_FEATURE_LEVEL_11_0, &my_ID3D12Device, (void **)&g.d12) : dll_error();
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandQueue(g.d12, &qd, &my_ID3D12CommandQueue, (void **)&g.queue);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateFence(g.d12, 0, D3D12_FENCE_FLAG_NONE, &my_ID3D12Fence, (void **)&g.fence);
        g.event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (SUCCEEDED(hr) && x->c->special == DXV_ON12) {
            HMODULE eleven = dxv_load(L"d3d11.dll");
            PFN_D3D11ON12_CREATE_DEVICE on = eleven ? (PFN_D3D11ON12_CREATE_DEVICE)(void *)GetProcAddress(eleven, "D3D11On12CreateDevice") : NULL;
            IUnknown *queue = (IUnknown *)g.queue;
            hr = on ? on((IUnknown *)g.d12, 0, NULL, 0, &queue, 1, 0, &g.d11, &g.ctx, NULL) : dll_error();
            if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(g.d11, &my_ID3D11On12Device, (void **)&g.on12);
        }
        return hr;
    }
}

/* ---- shaders and fixed state ---- */
/* the fixed state of Direct3D 11: once in the immediate context, for each list in a deferred one */
static void bind11(ID3D11DeviceContext *ctx) {
    const UINT stride = sizeof(vertexc), offset = 0;
    ID3D11DeviceContext_VSSetShader(ctx, g.vs11, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, g.ps11, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, g.il11);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g.vb11, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

static HRESULT create_state11(dxv_context *x, pD3DCompile compile) {
    HRESULT hr;
    static const D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    const D3D11_BUFFER_DESC bd = {sizeof(g.v), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    hr = ID3D11Device_CreateVertexShader(g.d11, ID3D10Blob_GetBufferPointer(g.vs), ID3D10Blob_GetBufferSize(g.vs), NULL, &g.vs11);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g.d11, ID3D10Blob_GetBufferPointer(g.ps), ID3D10Blob_GetBufferSize(g.ps), NULL, &g.ps11);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g.d11, layout, 2, ID3D10Blob_GetBufferPointer(g.vs), ID3D10Blob_GetBufferSize(g.vs), &g.il11);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(g.d11, &bd, NULL, &g.vb11);
    if (SUCCEEDED(hr)) bind11(g.ctx);
    if (SUCCEEDED(hr) && x->c->special == DXV_OWN_RESOLVE) {
        ID3DBlob *b = NULL;
        hr = compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "vr", "vs_4_0", 0, 0, &b, NULL);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(g.d11, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g.vr11);
        RELEASE(b);
        if (SUCCEEDED(hr)) hr = compile(hlsl, sizeof(hlsl) - 1, NULL, NULL, NULL, "pr", "ps_4_0", 0, 0, &b, NULL);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g.d11, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g.pr11);
        RELEASE(b);
    }
    if (SUCCEEDED(hr) && (x->c->special & ANY_COMPUTE)) {
        /* the type in the shader must be that of the view */
        const D3D_SHADER_MACRO unorm[] = {{"UNORM", x->c->format == DXV_RGBA16F ? "" : "unorm"}, {NULL, NULL}};
        ID3DBlob *b = NULL;
        hr = compile(hlsl_copy, sizeof(hlsl_copy) - 1, NULL, unorm, NULL, "cs", "cs_5_0", 0, 0, &b, NULL);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateComputeShader(g.d11, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g.cs11);
        RELEASE(b);
    }
    return hr;
}

static HRESULT create_state(dxv_context *x) {
    HMODULE compiler = dxv_load(L"d3dcompiler_47.dll");
    pD3DCompile compile = compiler ? (pD3DCompile)(void *)GetProcAddress(compiler, "D3DCompile") : NULL;
    const BOOL twelve = x->c->api == DXV_D3D12;
    HRESULT hr = compile ? S_OK : dll_error();
    const BOOL nine = x->c->level && x->c->level < 0xA000u, nine3 = x->c->level == 0x9300u;
    const char *source = nine ? hlsl9 : hlsl;
    const SIZE_T length = nine ? sizeof(hlsl9) - 1 : sizeof(hlsl) - 1;
    if (SUCCEEDED(hr)) hr = compile(source, length, NULL, NULL, NULL, "vs", nine3 ? "vs_4_0_level_9_3" : nine ? "vs_4_0_level_9_1"
                                    : twelve ? "vs_5_0" : "vs_4_0", 0, 0, &g.vs, NULL);
    if (SUCCEEDED(hr)) hr = compile(source, length, NULL, NULL, NULL, "ps", nine3 ? "ps_4_0_level_9_3" : nine ? "ps_4_0_level_9_1"
                                    : twelve ? "ps_5_0" : "ps_4_0", 0, 0, &g.ps, NULL);
    if (FAILED(hr)) return hr;
    if (x->c->api == DXV_D3D10) {
        static const D3D10_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0}};
        const D3D10_BUFFER_DESC bd = {sizeof(g.v), D3D10_USAGE_DYNAMIC, D3D10_BIND_VERTEX_BUFFER, D3D10_CPU_ACCESS_WRITE, 0};
        const UINT stride = sizeof(vertexc), offset = 0;
        hr = ID3D10Device_CreateVertexShader(g.d10, ID3D10Blob_GetBufferPointer(g.vs), ID3D10Blob_GetBufferSize(g.vs), &g.vs10);
        if (SUCCEEDED(hr)) hr = ID3D10Device_CreatePixelShader(g.d10, ID3D10Blob_GetBufferPointer(g.ps), ID3D10Blob_GetBufferSize(g.ps), &g.ps10);
        if (SUCCEEDED(hr)) hr = ID3D10Device_CreateInputLayout(g.d10, layout, 2, ID3D10Blob_GetBufferPointer(g.vs), ID3D10Blob_GetBufferSize(g.vs), &g.il10);
        if (SUCCEEDED(hr)) hr = ID3D10Device_CreateBuffer(g.d10, &bd, NULL, &g.vb10);
        if (SUCCEEDED(hr)) {
            ID3D10Device_VSSetShader(g.d10, g.vs10);
            ID3D10Device_PSSetShader(g.d10, g.ps10);
            ID3D10Device_IASetInputLayout(g.d10, g.il10);
            ID3D10Device_IASetVertexBuffers(g.d10, 0, 1, &g.vb10, &stride, &offset);
            ID3D10Device_IASetPrimitiveTopology(g.d10, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        }
        return hr;
    }
    if (x->c->api == DXV_D3D11) return create_state11(x, compile);
    if (x->c->special == DXV_ON12) {
        hr = create_state11(x, compile);
        if (FAILED(hr)) return hr;
    }
    {
        static const D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(void *)GetProcAddress(
            GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature");
        D3D12_ROOT_SIGNATURE_DESC rd = {0};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
        D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, BUFFERS, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        D3D12_HEAP_PROPERTIES upload = {D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        D3D12_RESOURCE_DESC bd = {0};
        const D3D12_RANGE none = {0, 0};
        ID3DBlob *blob = NULL;
        rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        hr = serialize ? serialize(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL) : E_NOINTERFACE;
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateRootSignature(g.d12, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                                 &my_ID3D12RootSignature, (void **)&g.root);
        RELEASE(blob);
        pd.pRootSignature = g.root;
        pd.VS.pShaderBytecode = ID3D10Blob_GetBufferPointer(g.vs);
        pd.VS.BytecodeLength = ID3D10Blob_GetBufferSize(g.vs);
        pd.PS.pShaderBytecode = ID3D10Blob_GetBufferPointer(g.ps);
        pd.PS.BytecodeLength = ID3D10Blob_GetBufferSize(g.ps);
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = 0xFFFFFFFFu;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.InputLayout.pInputElementDescs = layout;
        pd.InputLayout.NumElements = 2;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = g.format;
        pd.SampleDesc.Count = 1;
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateGraphicsPipelineState(g.d12, &pd, &my_ID3D12PipelineState, (void **)&g.pso);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateDescriptorHeap(g.d12, &hd, &my_ID3D12DescriptorHeap, (void **)&g.rtvs);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(g.d12, D3D12_COMMAND_LIST_TYPE_DIRECT, &my_ID3D12CommandAllocator, (void **)&g.allocator);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(g.d12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocator, g.pso,
                                                               &my_ID3D12GraphicsCommandList, (void **)&g.list);
        if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Close(g.list);
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = sizeof(g.v);
        bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommittedResource(g.d12, &upload, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                                     NULL, &my_ID3D12Resource, (void **)&g.vb12);
        if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(g.vb12, 0, &none, &g.vb12_cpu);
        if (SUCCEEDED(hr)) g.rtv_step = ID3D12Device_GetDescriptorHandleIncrementSize(g.d12, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        return hr;
    }
}

/* ---- back buffers ---- */
static HRESULT back_buffer(UINT i, const GUID *iid, void **out) {
    IUnknown *own = g.off10 ? (IUnknown *)g.off10 : (IUnknown *)g.off11;
    if (!g.offscreen) return IDXGISwapChain1_GetBuffer(g.chain, i, iid, out);
    return IUnknown_QueryInterface(own, iid, out);
}

static UINT back_index(void) { return g.offscreen ? 0 : IDXGISwapChain3_GetCurrentBackBufferIndex(g.chain3); }

/* DXV_ON12: the buffers of the Direct3D 12 chain as Direct3D 11 resources */
static HRESULT wrap_buffers(UINT count) {
    const D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_RENDER_TARGET, 0, 0, 0};
    HRESULT hr = S_OK;
    for (UINT i = 0; SUCCEEDED(hr) && i < count; ++i) {
        hr = ID3D11On12Device_CreateWrappedResource(g.on12, (IUnknown *)g.back[i], &flags, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT,
                                                    &my_ID3D11Resource, (void **)&g.wrap[i]);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g.d11, g.wrap[i], NULL, &g.wrap_rtv[i]);
    }
    return hr;
}

static HRESULT make_offscreen(dxv_context *x) {
    g.offscreen = TRUE;
    if (g.d10) {
        D3D10_TEXTURE2D_DESC d = {0};
        d.Width = x->width; d.Height = x->height; d.MipLevels = d.ArraySize = 1;
        d.Format = g.format; d.SampleDesc.Count = x->c->samples; d.BindFlags = D3D10_BIND_RENDER_TARGET;
        return ID3D10Device_CreateTexture2D(g.d10, &d, NULL, &g.off10);
    }
    if (x->c->api == DXV_D3D11) {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = x->width; d.Height = x->height; d.MipLevels = d.ArraySize = 1;
        /* only a swap chain's typed buffer may have a view of another format */
        d.Format = x->c->special == DXV_SRGB_VIEW ? DXGI_FORMAT_R8G8B8A8_TYPELESS : g.format;
        d.SampleDesc.Count = x->c->samples;
        d.BindFlags = (x->c->special == DXV_COMPUTE_ONLY ? 0 : D3D11_BIND_RENDER_TARGET) | (x->c->special & ANY_COMPUTE ? D3D11_BIND_UNORDERED_ACCESS : 0);
        if (x->c->special == DXV_GETDC) d.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
        return ID3D11Device_CreateTexture2D(g.d11, &d, NULL, &g.off11);
    }
    {
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        D3D12_RESOURCE_DESC d = {0};
        D3D12_CPU_DESCRIPTOR_HANDLE h;
        HRESULT hr;
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = x->width; d.Height = x->height; d.DepthOrArraySize = d.MipLevels = 1;
        d.Format = g.format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        hr = ID3D12Device_CreateCommittedResource(g.d12, &heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PRESENT, NULL,
                                                  &my_ID3D12Resource, (void **)&g.back[0]);
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(g.rtvs, &h);
        if (SUCCEEDED(hr)) ID3D12Device_CreateRenderTargetView(g.d12, g.back[0], NULL, h);
        return SUCCEEDED(hr) && g.on12 ? wrap_buffers(1) : hr;
    }
}

static void drop_targets(void) {
    if (g.d10) ID3D10Device_OMSetRenderTargets(g.d10, 0, NULL, NULL);
    if (g.ctx) ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
    for (int i = 0; i < BUFFERS; ++i) { RELEASE(g.wrap_rtv[i]); RELEASE(g.wrap[i]); }
    if (g.on12) ID3D11DeviceContext_Flush(g.ctx);
    (void)wait_idle();
    RELEASE(g.rtv10);
    RELEASE(g.rtv11);
    RELEASE(g.uav11);
    RELEASE(g.hdr_srv);
    RELEASE(g.hdr_rtv);
    for (int i = 0; i < BUFFERS; ++i) RELEASE(g.back[i]);
    if (g.ctx) ID3D11DeviceContext_Flush(g.ctx);
}

/* what an engine with its own resolve or copy shader creates; a view refused here has no other way to the picture */
static HRESULT make_hdr(dxv_context *x) {
    D3D11_TEXTURE2D_DESC d = {0};
    D3D11_SHADER_RESOURCE_VIEW_DESC v = {0};
    ID3D11Texture2D *t = NULL;
    HRESULT hr;
    d.Width = x->width; d.Height = x->height; d.MipLevels = d.ArraySize = 1;
    d.Format = v.Format = (x->c->special & ANY_COMPUTE) ? g.format : DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = (x->c->special & ANY_COMPUTE) ? 1 : 4;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    v.ViewDimension = (x->c->special & ANY_COMPUTE) ? D3D11_SRV_DIMENSION_TEXTURE2D : D3D11_SRV_DIMENSION_TEXTURE2DMS;
    if ((x->c->special & ANY_COMPUTE)) v.Texture2D.MipLevels = 1;
    hr = ID3D11Device_CreateTexture2D(g.d11, &d, NULL, &t);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g.d11, (ID3D11Resource *)t, NULL, &g.hdr_rtv);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g.d11, (ID3D11Resource *)t, &v, &g.hdr_srv);
    RELEASE(t);
    return hr;
}

static HRESULT make_targets(dxv_context *x) {
    HRESULT hr = S_OK;
    if (x->c->api == DXV_D3D10) {
        ID3D10Texture2D *t = NULL;
        hr = back_buffer(0, &my_ID3D10Texture2D, (void **)&t);
        if (SUCCEEDED(hr)) hr = ID3D10Device_CreateRenderTargetView(g.d10, (ID3D10Resource *)t, NULL, &g.rtv10);
        RELEASE(t);
    } else if (x->c->api == DXV_D3D11) {
        ID3D11Texture2D *t = NULL;
        hr = back_buffer(0, &my_ID3D11Texture2D, (void **)&t);
        if (SUCCEEDED(hr) && x->c->special == DXV_SRGB_VIEW) {
            D3D11_RENDER_TARGET_VIEW_DESC v = {0};
            v.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            hr = ID3D11Device_CreateRenderTargetView(g.d11, (ID3D11Resource *)t, &v, &g.rtv11);
        } else if (SUCCEEDED(hr) && x->c->special != DXV_COMPUTE_ONLY)
            hr = ID3D11Device_CreateRenderTargetView(g.d11, (ID3D11Resource *)t, NULL, &g.rtv11);
        if (SUCCEEDED(hr) && (x->c->special & ANY_COMPUTE))
            hr = ID3D11Device_CreateUnorderedAccessView(g.d11, (ID3D11Resource *)t, NULL, &g.uav11);
        RELEASE(t);
        if (SUCCEEDED(hr) && (x->c->special & (DXV_OWN_RESOLVE | ANY_COMPUTE))) hr = make_hdr(x);
    } else {
        D3D12_CPU_DESCRIPTOR_HANDLE h;
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(g.rtvs, &h);
        for (UINT i = 0; SUCCEEDED(hr) && i < BUFFERS; ++i, h.ptr += g.rtv_step) {
            hr = IDXGISwapChain1_GetBuffer(g.chain, i, &my_ID3D12Resource, (void **)&g.back[i]);
            if (SUCCEEDED(hr)) ID3D12Device_CreateRenderTargetView(g.d12, g.back[i], NULL, h);
        }
        if (SUCCEEDED(hr) && g.on12) hr = wrap_buffers(BUFFERS);
    }
    return hr;
}

/* 0, 0: the size of the window */
static HRESULT resize_buffers(dxv_context *x, UINT width, UINT height) {
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    HRESULT hr;
    drop_targets();
    hr = IDXGISwapChain1_ResizeBuffers(g.chain, 0, width, height, DXGI_FORMAT_UNKNOWN, g.flags);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_GetDesc1(g.chain, &desc);
    if (SUCCEEDED(hr)) {
        x->width = desc.Width;
        x->height = desc.Height;
        hr = make_targets(x);
    }
    return hr;
}

/* ---- full screen ---- */
static HRESULT enter_full(dxv_context *x) {
    UINT w = 0, h = 0;
    DXGI_MODE_DESC mode = {0};
    HRESULT hr = S_OK;
    dxv_stage_set(x, DXV_STAGE_FULLSCREEN);
    dxv_foreground(x->hwnd);
    dxv_full_size(x->c, &w, &h);
    mode.Width = w;
    mode.Height = h;
    mode.Format = g.format;
    if (w) hr = IDXGISwapChain1_ResizeTarget(g.chain, &mode); /* the documented order: size, full screen, size again, buffers */
    for (int attempt = 0; SUCCEEDED(hr) && attempt < 6; ++attempt) {
        hr = IDXGISwapChain1_SetFullscreenState(g.chain, TRUE, NULL);
        if (hr != DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) break;
        dxv_wait(200);
        dxv_foreground(x->hwnd);
        if (attempt < 5) hr = S_OK;
    }
    if (FAILED(hr)) return hr;
    g.exclusive_now = TRUE;
    if (w) hr = IDXGISwapChain1_ResizeTarget(g.chain, &mode);
    if (FAILED(hr)) return hr;
    dxv_pump();
    dxv_note_mode(x);
    dxv_stage_set(x, DXV_STAGE_TARGETS);
    return resize_buffers(x, w, h);
}

static HRESULT leave_full(dxv_context *x) {
    HRESULT hr;
    dxv_stage_set(x, DXV_STAGE_FULLSCREEN);
    hr = IDXGISwapChain1_SetFullscreenState(g.chain, FALSE, NULL);
    if (FAILED(hr)) return hr;
    g.exclusive_now = FALSE;
    dxv_pump();
    dxv_window_back(x);
    return resize_buffers(x, (UINT)x->s->width, (UINT)x->s->height);
}

/* the keys, which DXGI handles in the window's messages; the game only changes its buffers */
static HRESULT alt_enter(dxv_context *x, BOOL want) {
    BOOL now = !want;
    dxv_stage_set(x, DXV_STAGE_FULLSCREEN);
    dxv_foreground(x->hwnd);
    if (GetForegroundWindow() != x->hwnd) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE); /* no keys into a foreign window */
    keybd_event(VK_MENU, 0x38, 0, 0);
    keybd_event(VK_RETURN, 0x1C, 0, 0);
    keybd_event(VK_RETURN, 0x1C, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_MENU, 0x38, KEYEVENTF_KEYUP, 0);
    for (int i = 0; i < 60; ++i) {
        dxv_wait(50);
        IDXGISwapChain1_GetFullscreenState(g.chain, &now, NULL);
        if (now == want) break;
    }
    if (now != want) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    g.exclusive_now = want;
    dxv_wait(100);
    if (want) dxv_note_mode(x);
    else dxv_window_back(x);
    return resize_buffers(x, 0, 0);
}

/* another program takes the focus; DXGI leaves full screen by itself, the game enters it again */
static HRESULT alt_tab(dxv_context *x) {
    BOOL now = TRUE;
    dxv_focus_away(x);
    for (int i = 0; i < 40; ++i) {
        IDXGISwapChain1_GetFullscreenState(g.chain, &now, NULL);
        if (!now || IDXGISwapChain1_Present(g.chain, 0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) { x->s->lost = 1; break; }
        dxv_wait(50);
    }
    dxv_focus_back(x);
    IDXGISwapChain1_GetFullscreenState(g.chain, &now, NULL);
    if (now) return resize_buffers(x, 0, 0);
    g.exclusive_now = FALSE;
    ++x->s->resets;
    return enter_full(x);
}

/* ---- the swap chain ---- */
static HRESULT create_chain(dxv_context *x, IUnknown *device, const DXGI_SWAP_CHAIN_DESC1 *sd) {
    HRESULT hr;
    if (g.chain) return S_OK; /* came with the device */
    if (x->c->special == DXV_OLD_CREATE) {
        DXGI_SWAP_CHAIN_DESC d = old_desc(x);
        IDXGISwapChain *chain = NULL;
        hr = IDXGIFactory2_CreateSwapChain(g.factory, device, &d, &chain);
        if (SUCCEEDED(hr)) hr = IDXGISwapChain_QueryInterface(chain, &my_IDXGISwapChain1, (void **)&g.chain);
        if (chain) IDXGISwapChain_Release(chain);
        return hr;
    }
    if (x->c->special == DXV_COMPOSITION) {
        HMODULE dll = dxv_load(L"dcomp.dll");
        typedef HRESULT (WINAPI *create_composition)(IDXGIDevice *, REFIID, void **);
        create_composition create = dll ? (create_composition)(void *)GetProcAddress(dll, "DCompositionCreateDevice") : NULL;
        IDXGIDevice *dxgi = NULL;
        hr = IDXGIFactory2_CreateSwapChainForComposition(g.factory, device, sd, NULL, &g.chain);
        if (SUCCEEDED(hr)) hr = create ? IUnknown_QueryInterface(device, &my_IDXGIDevice, (void **)&dxgi) : E_NOINTERFACE;
        if (SUCCEEDED(hr)) hr = create(dxgi, &my_IDCompositionDevice, (void **)&g.comp);
        RELEASE(dxgi);
        if (SUCCEEDED(hr)) hr = COMPOSITION_TARGET(g.comp, x->hwnd, TRUE, &g.target);
        if (SUCCEEDED(hr)) hr = COMPOSITION_VISUAL(g.comp, &g.visual);
        if (SUCCEEDED(hr)) hr = COMPOSITION_SET_CONTENT(g.visual, (IUnknown *)g.chain);
        if (SUCCEEDED(hr)) hr = COMPOSITION_SET_ROOT(g.target, g.visual);
        if (SUCCEEDED(hr)) hr = COMPOSITION_COMMIT(g.comp);
        return hr;
    }
    hr = IDXGIFactory2_CreateSwapChainForHwnd(g.factory, device, x->hwnd, sd, NULL, NULL, &g.chain);
    if (SUCCEEDED(hr) && x->c->special == DXV_TWO_CHAINS)
        hr = IDXGIFactory2_CreateSwapChainForHwnd(g.factory, device, dxv_second_window(x), sd, NULL, NULL, &g.chain2);
    return hr;
}

static HRESULT open_dxgi(dxv_context *x) {
    static const DXGI_SWAP_EFFECT effects[] = {DXGI_SWAP_EFFECT_DISCARD, DXGI_SWAP_EFFECT_SEQUENTIAL, DXGI_SWAP_EFFECT_DISCARD,
                                               DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
    DXGI_SWAP_CHAIN_DESC1 sd = {0};
    IUnknown *device;
    HRESULT hr;
    g.format = x->c->format == DXV_BGRA8 ? DXGI_FORMAT_B8G8R8A8_UNORM : x->c->format == DXV_RGB10A2 ? DXGI_FORMAT_R10G10B10A2_UNORM
             : x->c->format == DXV_RGBA16F ? DXGI_FORMAT_R16G16B16A16_FLOAT
             : x->c->format == DXV_RGBA8_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    dxv_stage_set(x, DXV_STAGE_LOAD);
    hr = pick_adapter(x);
    if (FAILED(hr)) return hr;
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    hr = create_device(x);
    if (FAILED(hr)) return hr;
    dxv_stage_set(x, DXV_STAGE_SHADERS);
    hr = create_state(x);
    if (FAILED(hr)) return hr;
    dxv_stage_set(x, DXV_STAGE_SWAPCHAIN);
    sd.Width = x->width;
    sd.Height = x->height;
    sd.Format = g.format;
    sd.SampleDesc.Count = x->c->samples;
    sd.BufferUsage = (x->c->special == DXV_COMPUTE_ONLY ? 0 : DXGI_USAGE_RENDER_TARGET_OUTPUT) | (x->c->special & ANY_COMPUTE ? DXGI_USAGE_UNORDERED_ACCESS : 0);
    sd.Flags = g.flags = x->c->special == DXV_NO_VSYNC && !dxv_is_blt(x->c) ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
                       : x->c->special == DXV_WAITABLE ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT
                       : x->c->special == DXV_GETDC ? DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE
                       : x->c->size ? DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH : 0;
    sd.BufferCount = dxv_is_blt(x->c) ? 1 : BUFFERS;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = effects[x->c->present];
    device = g.d10 ? (IUnknown *)g.d10 : x->c->api == DXV_D3D11 ? (IUnknown *)g.d11 : (IUnknown *)g.queue;
    if (x->c->special == DXV_OLD_CREATE) g.flags = 0;
    hr = create_chain(x, device, &sd);
    if (x->offline && hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) {
        hr = make_offscreen(x);
        return SUCCEEDED(hr) && x->c->api != DXV_D3D12 ? make_targets(x) : hr;
    }
    if (FAILED(hr)) return hr;
    if (!(x->c->special & (DXV_ALT_TAB | DXV_ALT_ENTER))) { /* those two need what DXGI does by itself, as most games leave it */
        IDXGIFactory2 *own = NULL;
        if (SUCCEEDED(IDXGISwapChain1_GetParent(g.chain, &my_IDXGIFactory2, (void **)&own)))
            (void)IDXGIFactory2_MakeWindowAssociation(own, x->hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        RELEASE(own);
    }
    (void)IDXGISwapChain1_QueryInterface(g.chain, &my_IDXGISwapChain3, (void **)&g.chain3);
    (void)IDXGISwapChain1_QueryInterface(g.chain, &my_IDXGISwapChainMedia, (void **)&g.media);
    if (x->c->api == DXV_D3D12 && !g.chain3) return E_NOINTERFACE;
    if (g.chain3 && (x->c->format == DXV_RGB10A2 || x->c->format == DXV_RGBA16F)) {
        /* a yes would make a game send HDR values to a panel which gets SDR */
        UINT support = 0;
        const HRESULT asked = IDXGISwapChain3_CheckColorSpaceSupport(g.chain3, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support);
        x->s->hdr10 = SUCCEEDED(asked) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ? 2 : 1;
    }
    if (x->c->special == DXV_WAITABLE) {
        if (!g.chain3) return E_NOINTERFACE;
        hr = IDXGISwapChain3_SetMaximumFrameLatency(g.chain3, 1);
        g.waitable = IDXGISwapChain3_GetFrameLatencyWaitableObject(g.chain3);
        if (FAILED(hr) || !g.waitable) return FAILED(hr) ? hr : E_HANDLE;
    }
    if (x->c->screen == DXV_EXCLUSIVE) {
        BOOL now = FALSE;
        if (x->c->special == DXV_OLD_CREATE) IDXGISwapChain1_GetFullscreenState(g.chain, &now, NULL);
        if (!now) return enter_full(x);
        g.exclusive_now = TRUE; /* came up in full screen */
        dxv_note_mode(x);
        dxv_full_size(x->c, &x->width, &x->height);
    }
    dxv_stage_set(x, DXV_STAGE_TARGETS);
    return make_targets(x);
}

/* ---- one frame ---- */
static void barrier(ID3D12Resource *r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {0};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(g.list, 1, &b);
}

static HRESULT submit(void) {
    HRESULT hr = ID3D12GraphicsCommandList_Close(g.list);
    if (SUCCEEDED(hr)) {
        ID3D12CommandList *lists[1];
        lists[0] = (ID3D12CommandList *)g.list;
        ID3D12CommandQueue_ExecuteCommandLists(g.queue, 1, lists);
    }
    return hr;
}

static void draw11(dxv_context *x, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv, const float clear[4]) {
    const D3D11_VIEWPORT vp = {0.0f, 0.0f, (float)x->width, (float)x->height, 0.0f, 1.0f};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
    ID3D11DeviceContext_Draw(ctx, x->vertex_count, 0);
}

static HRESULT fill11(ID3D11DeviceContext *ctx, UINT bytes) {
    D3D11_MAPPED_SUBRESOURCE m;
    const HRESULT hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g.vb11, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    memcpy(m.pData, g.v, bytes);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g.vb11, 0);
    return S_OK;
}

/* DXV_GETDC: GDI paints over what Direct3D has just cleared */
static HRESULT paint_gdi(dxv_context *x) {
    static const float magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
    BITMAPINFO bi = {0};
    IDXGISurface1 *surface = NULL;
    HDC dc = NULL;
    HRESULT hr;
    if (!g.paint) g.paint = (UINT32 *)malloc((size_t)x->width * x->height * 4);
    if (!g.paint) return E_OUTOFMEMORY;
    dxv_raster(x, g.paint, (size_t)x->width * 4, x->width, x->height, 0);
    ID3D11DeviceContext_ClearRenderTargetView(g.ctx, g.rtv11, magenta);
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
    hr = back_buffer(0, &my_IDXGISurface1, (void **)&surface);
    if (SUCCEEDED(hr)) hr = IDXGISurface1_GetDC(surface, FALSE, &dc);
    if (SUCCEEDED(hr)) {
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = (LONG)x->width;
        bi.bmiHeader.biHeight = -(LONG)x->height;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        if (!SetDIBitsToDevice(dc, 0, 0, x->width, x->height, 0, 0, 0, x->height, g.paint, &bi, DIB_RGB_COLORS)) hr = E_FAIL;
        GdiFlush();
        {
            const HRESULT back = IDXGISurface1_ReleaseDC(surface, NULL);
            if (SUCCEEDED(hr)) hr = back;
        }
    }
    RELEASE(surface);
    return hr;
}

static HRESULT draw_dxgi(dxv_context *x) {
    const float alpha = (float)x->c->alpha / 255.0f, grey = (float)(DXV_RGB_CLEAR & 255) / 255.0f;
    /* a half-float buffer holds linear values, an sRGB view expects them */
    const BOOL linear = x->c->format == DXV_RGBA16F || x->c->format == DXV_RGBA8_SRGB || x->c->special == DXV_SRGB_VIEW;
    const float back = linear ? dxv_to_linear(grey) : grey, clear[4] = {back, back, back, alpha};
    const UINT bytes = x->vertex_count * (UINT)sizeof(vertexc);
    HRESULT hr;
    if (g.waitable && WaitForSingleObject(g.waitable, 2000) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    for (unsigned i = 0; i < x->vertex_count; ++i) {
        const dxv_vertex *v = &x->vertices[i];
        vertexc *o = &g.v[i];
        o->x = v->x * 2.0f - 1.0f;
        o->y = 1.0f - v->y * 2.0f;
        o->z = 0.0f;
        o->w = 1.0f;
        o->r = (float)((v->rgb >> 16) & 255) / 255.0f;
        o->g = (float)((v->rgb >> 8) & 255) / 255.0f;
        o->b = (float)(v->rgb & 255) / 255.0f;
        o->a = alpha;
        if (linear) { o->r = dxv_to_linear(o->r); o->g = dxv_to_linear(o->g); o->b = dxv_to_linear(o->b); }
    }
    if (x->c->api == DXV_D3D10) {
        const D3D10_VIEWPORT vp = {0, 0, x->width, x->height, 0.0f, 1.0f};
        void *p = NULL;
        hr = ID3D10Buffer_Map(g.vb10, D3D10_MAP_WRITE_DISCARD, 0, &p);
        if (FAILED(hr)) return hr;
        memcpy(p, g.v, bytes);
        ID3D10Buffer_Unmap(g.vb10);
        ID3D10Device_OMSetRenderTargets(g.d10, 1, &g.rtv10, NULL);
        ID3D10Device_RSSetViewports(g.d10, 1, &vp);
        ID3D10Device_ClearRenderTargetView(g.d10, g.rtv10, clear);
        ID3D10Device_Draw(g.d10, x->vertex_count, 0);
        return ID3D10Device_GetDeviceRemovedReason(g.d10);
    }
    if (x->c->api == DXV_D3D11) {
        ID3D11DeviceContext *ctx = g.deferred ? g.deferred : g.ctx;
        if (x->c->special == DXV_GETDC) {
            hr = paint_gdi(x);
            return FAILED(hr) ? hr : ID3D11Device_GetDeviceRemovedReason(g.d11);
        }
        if (g.deferred) bind11(ctx);
        hr = fill11(ctx, bytes);
        if (FAILED(hr)) return hr;
        draw11(x, ctx, g.hdr_rtv ? g.hdr_rtv : g.rtv11, clear);
        if (g.deferred) {
            ID3D11CommandList *commands = NULL;
            hr = ID3D11DeviceContext_FinishCommandList(ctx, FALSE, &commands);
            if (FAILED(hr)) return hr;
            ID3D11DeviceContext_ExecuteCommandList(g.ctx, commands, FALSE);
            RELEASE(commands);
        }
        if (g.uav11) {
            ID3D11ShaderResourceView *none = NULL;
            ID3D11UnorderedAccessView *nothing = NULL;
            ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
            ID3D11DeviceContext_CSSetShader(g.ctx, g.cs11, NULL, 0);
            ID3D11DeviceContext_CSSetShaderResources(g.ctx, 0, 1, &g.hdr_srv);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(g.ctx, 0, 1, &g.uav11, NULL);
            ID3D11DeviceContext_Dispatch(g.ctx, (x->width + 7) / 8, (x->height + 7) / 8, 1);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(g.ctx, 0, 1, &nothing, NULL);
            ID3D11DeviceContext_CSSetShaderResources(g.ctx, 0, 1, &none);
        } else if (g.hdr_rtv) {
            ID3D11ShaderResourceView *none = NULL;
            ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &g.rtv11, NULL);
            ID3D11DeviceContext_VSSetShader(g.ctx, g.vr11, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g.ctx, g.pr11, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &g.hdr_srv);
            ID3D11DeviceContext_Draw(g.ctx, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &none);
            ID3D11DeviceContext_VSSetShader(g.ctx, g.vs11, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g.ctx, g.ps11, NULL, 0);
        }
        return ID3D11Device_GetDeviceRemovedReason(g.d11);
    }
    if (g.on12) {
        const UINT index = back_index();
        hr = wait_idle();
        if (FAILED(hr)) return hr;
        ID3D11On12Device_AcquireWrappedResources(g.on12, &g.wrap[index], 1);
        hr = fill11(g.ctx, bytes);
        if (SUCCEEDED(hr)) draw11(x, g.ctx, g.wrap_rtv[index], clear);
        ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
        ID3D11On12Device_ReleaseWrappedResources(g.on12, &g.wrap[index], 1);
        ID3D11DeviceContext_Flush(g.ctx);
        return FAILED(hr) ? hr : ID3D11Device_GetDeviceRemovedReason(g.d11);
    }
    {
        const UINT index = back_index();
        const D3D12_VIEWPORT vp = {0.0f, 0.0f, (float)x->width, (float)x->height, 0.0f, 1.0f};
        const D3D12_RECT scissor = {0, 0, (LONG)x->width, (LONG)x->height};
        D3D12_VERTEX_BUFFER_VIEW view;
        D3D12_CPU_DESCRIPTOR_HANDLE h;
        hr = wait_idle(); /* one frame at a time: allocator and vertices are free again */
        if (SUCCEEDED(hr)) hr = ID3D12CommandAllocator_Reset(g.allocator);
        if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Reset(g.list, g.allocator, g.pso);
        if (FAILED(hr)) return hr;
        memcpy(g.vb12_cpu, g.v, bytes);
        view.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(g.vb12);
        view.SizeInBytes = bytes;
        view.StrideInBytes = sizeof(vertexc);
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(g.rtvs, &h);
        h.ptr += (SIZE_T)index * g.rtv_step;
        barrier(g.back[index], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(g.list, g.root);
        ID3D12GraphicsCommandList_RSSetViewports(g.list, 1, &vp);
        ID3D12GraphicsCommandList_RSSetScissorRects(g.list, 1, &scissor);
        ID3D12GraphicsCommandList_OMSetRenderTargets(g.list, 1, &h, FALSE, NULL);
        ID3D12GraphicsCommandList_ClearRenderTargetView(g.list, h, clear, 0, NULL);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(g.list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_IASetVertexBuffers(g.list, 0, 1, &view);
        ID3D12GraphicsCommandList_DrawInstanced(g.list, x->vertex_count, 1, 0, 0);
        barrier(g.back[index], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        return submit();
    }
}

static HRESULT present_dxgi(dxv_context *x) {
    HRESULT hr;
    if (g.offscreen) return S_OK;
    if (g.chain2) { /* the unseen window gets red */
        static const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        ID3D11Texture2D *t = NULL;
        ID3D11RenderTargetView *rtv = NULL;
        hr = IDXGISwapChain1_GetBuffer(g.chain2, 0, &my_ID3D11Texture2D, (void **)&t);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g.d11, (ID3D11Resource *)t, NULL, &rtv);
        if (SUCCEEDED(hr)) ID3D11DeviceContext_ClearRenderTargetView(g.ctx, rtv, red);
        RELEASE(rtv);
        RELEASE(t);
        if (SUCCEEDED(hr)) hr = IDXGISwapChain1_Present(g.chain2, 0, 0);
        if (FAILED(hr)) return hr;
    }
    if (x->c->special == DXV_RECTS && x->s->presents >= BUFFERS) {
        /* only the counter changes from frame to frame: rows 3 and 4, with a margin */
        RECT dirty;
        DXGI_PRESENT_PARAMETERS part = {0};
        SetRect(&dirty, 0, (int)x->height * 5 / 18, (int)x->width, (int)x->height * 11 / 18);
        part.DirtyRectsCount = 1;
        part.pDirtyRects = &dirty;
        return IDXGISwapChain1_Present1(g.chain, 1, 0, &part);
    }
    hr = x->c->special != DXV_NO_VSYNC ? IDXGISwapChain1_Present(g.chain, 1, 0)
                                       : IDXGISwapChain1_Present(g.chain, 0, g.flags ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (SUCCEEDED(hr) && (x->s->presents == 2 || x->s->presents == 5)) {
        const BOOL first = x->s->presents == 2;
        if (x->c->special == DXV_RESIZE)
            return resize_buffers(x, (UINT)x->s->width * (first ? 3 : 4) / 4, (UINT)x->s->height * (first ? 3 : 4) / 4);
    }
    if (SUCCEEDED(hr) && (x->c->special & (DXV_TOGGLE | DXV_ALT_TAB | DXV_ALT_ENTER)) && (x->s->presents == 2 || x->s->presents == 8)) {
        const BOOL first = x->s->presents == 2;
        return x->c->special == DXV_ALT_ENTER ? alt_enter(x, first) : first ? enter_full(x) : leave_full(x);
    }
    if (SUCCEEDED(hr) && x->c->special == DXV_ALT_TAB && x->s->presents == 5) return alt_tab(x);
    if (x->c->screen == DXV_EXCLUSIVE && (hr == DXGI_ERROR_INVALID_CALL || hr == DXGI_STATUS_OCCLUDED) && x->s->resets < 3) {
        /* the focus moved and Windows left full screen: enter again, as games do */
        BOOL now = FALSE;
        IDXGISwapChain1_GetFullscreenState(g.chain, &now, NULL);
        if (!now) {
            ++x->s->resets;
            hr = enter_full(x);
            if (SUCCEEDED(hr)) hr = S_FALSE;
        }
    }
    return hr;
}

static void stats_dxgi(dxv_context *x, LONG phase) {
    LONG mode = DXV_MODE_UNKNOWN;
    DXGI_FRAME_STATISTICS fs;
    BOOL full = FALSE;
    HRESULT hr;
    if (g.offscreen) return;
    if (dxv_is_blt(x->c)) {
        mode = DXV_MODE_COMPOSED;
    } else if (g.media) {
        DXGI_FRAME_STATISTICS_MEDIA m;
        hr = IDXGISwapChainMedia_GetFrameStatisticsMedia(g.media, &m);
        if (SUCCEEDED(hr) && m.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED) mode = DXV_MODE_COMPOSED;
        else if (SUCCEEDED(hr) && m.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_OVERLAY) mode = DXV_MODE_OVERLAY;
    }
    InterlockedOr(&x->s->mode[phase], mode);
    hr = IDXGISwapChain1_GetFrameStatistics(g.chain, &fs);
    if (SUCCEEDED(hr)) dxv_count_stats(x, hr, fs.PresentCount, fs.SyncRefreshCount);
    else x->s->stats_hr = (LONG)hr;
    if (x->c->screen == DXV_EXCLUSIVE && SUCCEEDED(IDXGISwapChain1_GetFullscreenState(g.chain, &full, NULL)))
        x->s->fullscreen = full;
}

/* ---- the child's own last frame ---- */
static uint32_t half_to_byte(uint16_t h) {
    const int e = (h >> 10) & 31;
    float f = e ? 1.0f + (float)(h & 1023) / 1024.0f : (float)(h & 1023) / 512.0f;
    for (int i = e; i < 15; ++i) f *= 0.5f;
    if (h & 0x8000) f = 0.0f;
    return e >= 15 ? 255u : (uint32_t)(dxv_to_srgb(f) * 255.0f + 0.5f);
}

static void convert(dxv_context *x, const void *data, size_t pitch) {
    for (UINT y = 0; y < x->height; ++y)
        for (UINT i = 0; i < x->width; ++i) {
            const BYTE *row = (const BYTE *)data + (size_t)y * pitch;
            uint32_t *to = &x->pixels[(size_t)y * x->width + i];
            if (x->c->format == DXV_RGBA16F) {
                const uint16_t *h = (const uint16_t *)row + 4 * i;
                *to = half_to_byte(h[0]) << 16 | half_to_byte(h[1]) << 8 | half_to_byte(h[2]);
            } else {
                const uint32_t p = ((const uint32_t *)row)[i];
                *to = x->c->format == DXV_BGRA8 ? p & 0xFFFFFFu
                    : x->c->format == DXV_RGB10A2 ? ((p >> 2) & 255u) << 16 | ((p >> 12) & 255u) << 8 | ((p >> 22) & 255u)
                    : ((p & 255u) << 16) | (p & 0xFF00u) | ((p >> 16) & 255u);
            }
        }
}

static HRESULT readback10(dxv_context *x) {
    ID3D10Texture2D *back = NULL, *plain = NULL, *staging = NULL;
    D3D10_TEXTURE2D_DESC d;
    D3D10_MAPPED_TEXTURE2D m = {0};
    HRESULT hr = back_buffer(0, &my_ID3D10Texture2D, (void **)&back);
    if (FAILED(hr)) return hr;
    ID3D10Texture2D_GetDesc(back, &d);
    d.SampleDesc.Count = 1;
    d.SampleDesc.Quality = 0;
    d.MiscFlags = 0;
    if (x->c->samples > 1) {
        d.Usage = D3D10_USAGE_DEFAULT;
        d.BindFlags = D3D10_BIND_RENDER_TARGET;
        d.CPUAccessFlags = 0;
        hr = ID3D10Device_CreateTexture2D(g.d10, &d, NULL, &plain);
        if (SUCCEEDED(hr)) ID3D10Device_ResolveSubresource(g.d10, (ID3D10Resource *)plain, 0, (ID3D10Resource *)back, 0, g.format);
    }
    d.Usage = D3D10_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (SUCCEEDED(hr)) hr = ID3D10Device_CreateTexture2D(g.d10, &d, NULL, &staging);
    if (SUCCEEDED(hr)) {
        ID3D10Device_CopyResource(g.d10, (ID3D10Resource *)staging, (ID3D10Resource *)(plain ? plain : back));
        hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &m);
    }
    if (SUCCEEDED(hr)) {
        convert(x, m.pData, m.RowPitch);
        ID3D10Texture2D_Unmap(staging, 0);
    }
    RELEASE(staging); RELEASE(plain); RELEASE(back);
    return hr;
}

static HRESULT readback11(dxv_context *x) {
    ID3D11Texture2D *back = NULL, *plain = NULL, *staging = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m = {0};
    HRESULT hr = back_buffer(0, &my_ID3D11Texture2D, (void **)&back);
    if (FAILED(hr)) return hr;
    ID3D11Texture2D_GetDesc(back, &d);
    d.SampleDesc.Count = 1;
    d.SampleDesc.Quality = 0;
    d.MiscFlags = 0;
    if (x->c->samples > 1) {
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        d.CPUAccessFlags = 0;
        hr = ID3D11Device_CreateTexture2D(g.d11, &d, NULL, &plain);
        if (SUCCEEDED(hr)) ID3D11DeviceContext_ResolveSubresource(g.ctx, (ID3D11Resource *)plain, 0, (ID3D11Resource *)back, 0, g.format);
    }
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(g.d11, &d, NULL, &staging);
    if (SUCCEEDED(hr)) {
        ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)staging, (ID3D11Resource *)(plain ? plain : back));
        hr = ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m);
    }
    if (SUCCEEDED(hr)) {
        convert(x, m.pData, m.RowPitch);
        ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)staging, 0);
    }
    RELEASE(staging); RELEASE(plain); RELEASE(back);
    return hr;
}

static HRESULT readback12(dxv_context *x) {
    const UINT index = back_index();
    const UINT pitch = (x->width * (x->c->format == DXV_RGBA16F ? 8u : 4u) + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_RESOURCE_DESC bd = {0};
    D3D12_TEXTURE_COPY_LOCATION from = {0}, to = {0};
    ID3D12Resource *buffer = NULL;
    void *p = NULL;
    HRESULT hr;
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)pitch * x->height;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    hr = ID3D12Device_CreateCommittedResource(g.d12, &heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                              &my_ID3D12Resource, (void **)&buffer);
    if (SUCCEEDED(hr)) hr = wait_idle();
    if (SUCCEEDED(hr)) hr = ID3D12CommandAllocator_Reset(g.allocator);
    if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Reset(g.list, g.allocator, NULL);
    if (SUCCEEDED(hr)) {
        from.pResource = g.back[index];
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.pResource = buffer;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Footprint.Format = g.format;
        to.PlacedFootprint.Footprint.Width = x->width;
        to.PlacedFootprint.Footprint.Height = x->height;
        to.PlacedFootprint.Footprint.Depth = 1;
        to.PlacedFootprint.Footprint.RowPitch = pitch;
        barrier(g.back[index], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyTextureRegion(g.list, &to, 0, 0, 0, &from, NULL);
        barrier(g.back[index], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        hr = submit();
    }
    if (SUCCEEDED(hr)) hr = wait_idle();
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(buffer, 0, NULL, &p);
    if (SUCCEEDED(hr)) {
        convert(x, p, pitch);
        ID3D12Resource_Unmap(buffer, 0, NULL);
    }
    RELEASE(buffer);
    return hr;
}

static HRESULT readback_dxgi(dxv_context *x) {
    return x->c->api == DXV_D3D10 ? readback10(x) : x->c->api == DXV_D3D11 ? readback11(x) : readback12(x);
}

static void close_dxgi(dxv_context *x) {
    (void)x;
    /* a swap chain must leave exclusive full screen before it is released */
    if (g.chain && g.exclusive_now) IDXGISwapChain1_SetFullscreenState(g.chain, FALSE, NULL);
    drop_targets();
    RELEASE(g.visual); RELEASE(g.target); RELEASE(g.comp);
    if (g.waitable) CloseHandle(g.waitable);
    free(g.paint);
    RELEASE(g.chain2);
    RELEASE(g.media);
    RELEASE(g.chain3);
    RELEASE(g.chain);
    RELEASE(g.vb12); RELEASE(g.pso); RELEASE(g.root); RELEASE(g.list); RELEASE(g.allocator); RELEASE(g.rtvs);
    RELEASE(g.off11); RELEASE(g.off10);
    RELEASE(g.cs11); RELEASE(g.pr11); RELEASE(g.vr11); RELEASE(g.ps11); RELEASE(g.vs11);
    RELEASE(g.il11); RELEASE(g.vb11); RELEASE(g.deferred); RELEASE(g.on12); RELEASE(g.ctx); RELEASE(g.d11);
    RELEASE(g.fence); RELEASE(g.queue); RELEASE(g.d12);
    if (g.d10) ID3D10Device_ClearState(g.d10);
    RELEASE(g.vb10); RELEASE(g.il10); RELEASE(g.ps10); RELEASE(g.vs10); RELEASE(g.d10);
    RELEASE(g.vs); RELEASE(g.ps);
    RELEASE(g.adapter); RELEASE(g.factory);
}

const dxv_module dxv_module_dxgi = {open_dxgi, draw_dxgi, present_dxgi, readback_dxgi, stats_dxgi, close_dxgi};
