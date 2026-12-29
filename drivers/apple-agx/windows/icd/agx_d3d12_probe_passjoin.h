#ifndef AGX_D3D12_PROBE_PASSJOIN_H
#define AGX_D3D12_PROBE_PASSJOIN_H
/* PASSJOIN: draws through the linear and the sRGB view of the same targets by turns. "whole" records them in one list,
 * where the driver may keep them in one render pass; "split" gives every step its own ExecuteCommandLists and waits, so that
 * each has a pass of its own. Both must leave the same bytes in every target and sample. The printed hashes must also be the
 * same with APPLE_AGX_PASS_JOIN=0 and APPLE_AGX_STENCIL_CLEAR_JOIN=0; how often a pass really held both views, and that a clear and a read of the bound depth
 * ended one, is in the driver's receipt (measure-d3d12-pass-end). Depth is compared too. An occlusion query spans six steps
 * in "whole"; in "split" each step has its own and the six are added up. Shaders are compiled by the system's d3dcompiler_47.dll. */
static const char pj_hlsl[] =
    "cbuffer C : register(b0) { float4 rect; float4 color; float depth; uint grid; uint2 pad; };\n"
    "Texture2D<float4> one : register(t0); Texture2DMS<float4, 4> four : register(t0);\n"
    "struct V { float4 p : SV_Position; float4 c : COLOR; };\n"
    "V vs(uint v : SV_VertexID, uint i : SV_InstanceID) {\n"
    "  static const uint q[6] = {0, 1, 2, 2, 1, 3}; float2 uv = float2(q[v] & 1, q[v] >> 1); float4 r = rect;\n"
    "  if (grid) { float2 cell = (rect.zw - rect.xy) / grid; r.xy = rect.xy + float2(i % grid, i / grid % grid) * cell; r.zw = r.xy + cell; }\n"
    "  V o; o.p = float4(lerp(r.xy, r.zw, uv), depth, 1); o.c = color * float4(0.5 + 0.5 * uv.x, 1, 0.25 + 0.75 * uv.y, 1); return o; }\n"
    "struct T { float4 a : SV_Target0; float4 b : SV_Target1; };\n"
    "T put(float4 c) { T o; o.a = c; o.b = float4(c.bgr, c.a); return o; }\n"
    "T ps_color(V i) { return put(i.c); }\n"
    "T ps_test(V i) { if ((uint(i.p.x) + uint(i.p.y)) & 1) discard; return put(i.c); }\n"
    "T ps_sample(V i, uint s : SV_SampleIndex) { return put(i.c * float4((s + 1) * 0.25, 1, 1, 1)); }\n"
    "float4 ps_read(V i) : SV_Target0 { return one.Load(int3(i.p.xy, 0)); }\n"
    "T ps_depth(V i) { float d = one.Load(int3(i.p.xy, 0)).x; return put(i.c * float4(d, 1, 1 - d, 1)); }\n"
    "float4 ps_samples(V i) : SV_Target0 { return four.Load(int2(uint(i.p.x) / 4, i.p.y), uint(i.p.x) % 4); }\n";
/* the same read through an unbounded table: the driver only knows the whole heap */
static const char pj_heap_hlsl[] =
    "cbuffer C : register(b0) { float4 rect; float4 color; float depth; uint grid; uint2 pad; };\n"
    "Texture2D<float4> many[] : register(t0, space1);\n"
    "struct T { float4 a : SV_Target0; float4 b : SV_Target1; };\n"
    "T ps_heap(float4 p : SV_Position, float4 c : COLOR) { float d = many[pad.x].Load(int3(p.xy, 0)).x; T o;\n"
    "  o.a = c * float4(d, 1, 1 - d, 1); o.b = float4(o.a.bgr, o.a.a); return o; }\n";
enum { PJ_COLOR, PJ_BLEND, PJ_MASK, PJ_TEST, PJ_SAMPLE, PJ_KINDS, PJ_CLEAR = PJ_KINDS, PJ_READ, PJ_MANY, PJ_DEPTH_SLOT, PJ_DEPTH_HEAP };
enum { PJ_BLOCK = 6, PJ_OTHER = 2, PJ_DEPTH = 3, PJ_STENCIL = 4, PJ_OUTS = 5 }; /* outputs: two targets, what the reads draw to, depth, stencil */
typedef struct {
    const char *name;
    DXGI_FORMAT resource[2], view[2][2]; /* view[target][linear, sRGB] */
    UINT targets, samples, size, steps;
    int depth, clears, reads, many;
    int first;       /* the view that opens the first pass: 0 linear, 1 sRGB */
    int depth_reads; /* the last three steps of a block have read-only depth: both views by turns, then a draw that samples it */
    int queries;     /* an occlusion query per block */
    int stencil;     /* a block: two draws without stencil, a stencil clear, four draws that test and count it up */
} PjCase;
typedef struct { UINT kind, views; float rect[4], color[4], depth; UINT grid, pad[2]; } PjStep;
#define PJ_RGBA {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}
#define PJ_BGRA {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB}
#define PJ_F16 {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT}
static const PjCase pj_cases[] = {
    {"rgba", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 256, 48, 0, 0, 0, 0},
    {"bgra-depth", {DXGI_FORMAT_B8G8R8A8_TYPELESS}, {PJ_BGRA}, 1, 1, 256, 48, 1, 0, 0, 0},
    {"msaa4", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 4, 256, 48, 0, 0, 0, 0},
    {"msaa4-depth", {DXGI_FORMAT_B8G8R8A8_TYPELESS}, {PJ_BGRA}, 1, 4, 256, 48, 1, 0, 0, 0},
    {"two-targets", {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA, PJ_RGBA}, 2, 1, 256, 48, 1, 0, 0, 0},
    {"float-and-rgba", {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_F16, PJ_RGBA}, 2, 1, 256, 48, 0, 0, 0, 0},
    {"clears", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 256, 48, 1, 1, 0, 0},
    {"reads", {DXGI_FORMAT_B8G8R8A8_TYPELESS}, {PJ_BGRA}, 1, 1, 256, 48, 0, 1, 1, 0},
    {"triangles", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 1024, 8, 1, 0, 0, 1},
    {"triangles-srgb", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 1024, 8, 1, 0, 0, 1, 1},
    {"msaa4-srgb", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 4, 256, 48, 0, 0, 0, 0, 1},
    {"msaa4-depth-srgb", {DXGI_FORMAT_B8G8R8A8_TYPELESS}, {PJ_BGRA}, 1, 4, 256, 48, 1, 0, 0, 0, 1},
    {"depth-reads", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 256, 48, 1, 0, 0, 0, 0, 1},
    {"queries", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 256, 48, 1, 0, 0, 0, 0, 0, 1},
    {"stencil-clears", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 256, 48, 1, 0, 1, 0, 0, 0, 0, 1}};
typedef HRESULT(WINAPI *PjCompile)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
static ID3DBlob *pj_shader(N24 *t, const char *entry, const char *target) {
    static PjCompile compile;
    ID3DBlob *code = NULL, *errors = NULL;
    if (!compile) {
        const HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
        compile = dll ? (PjCompile)(void *)GetProcAddress(dll, "D3DCompile") : NULL;
    }
    if (FAILED(t->hr) || !n24_ok(t, compile ? S_OK : E_NOINTERFACE, "load d3dcompiler_47.dll")) return NULL;
    const int heap = !strcmp(entry, "ps_heap");
    const HRESULT hr = compile(heap ? pj_heap_hlsl : pj_hlsl, (heap ? sizeof(pj_heap_hlsl) : sizeof(pj_hlsl)) - 1, "passjoin", NULL, NULL, entry, target,
                               heap ? 1u << 20 : 0u /* D3DCOMPILE_ENABLE_UNBOUNDED_DESCRIPTOR_TABLES */, 0, &code, &errors);
    if (FAILED(hr) && errors) printf("%s\n", (const char *)ID3D10Blob_GetBufferPointer(errors));
    n24_keep(t, code); n24_keep(t, errors);
    return n24_ok(t, hr, entry) ? code : NULL;
}
static ID3D12RootSignature *pj_root(N24 *t) {
    const D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, any = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 1, 0};
    D3D12_ROOT_PARAMETER p[3] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE},
                                 {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE}};
    const D3D12_ROOT_SIGNATURE_DESC desc = {3, p};
    ID3DBlob *blob = NULL, *errors = NULL;
    ID3D12RootSignature *root = NULL;
    p[0].Constants.Num32BitValues = 12;
    p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &range;
    p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &any;
    if (SUCCEEDED(t->hr) && n24_ok(t, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "serialize root signature"))
        (void)n24_ok(t, ID3D12Device_CreateRootSignature(t->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                         &IID_ID3D12RootSignature, (void **)&root), "create root signature");
    n24_keep(t, blob); n24_keep(t, errors); n24_keep(t, root);
    return root;
}
/* the same steps in every run: a fixed pseudo-random sequence of the case */
static UINT64 pj_seed(const PjCase *c) {
    return 0x9A55 + c->size + c->samples * 3u + c->targets * 5u + (UINT)c->depth * 7u;
}
static PjStep pj_step_of(const PjCase *c, UINT64 *state, UINT index) {
    PjStep s = {0};
    const UINT64 bits = n24_random(state), more = n24_random(state);
    s.kind = c->many ? PJ_MANY : (UINT)(bits % PJ_KINDS);
    if (c->clears && index && (bits >> 8) % 8 == 0) s.kind = PJ_CLEAR;
    if (c->reads && index && (bits >> 8) % 8 == 1) s.kind = PJ_READ;
    s.views = c->many ? (index & 1 ? 3 : 0) : (UINT)(bits >> 16) & 3;
    if (c->many && c->first) s.views ^= 3;
    if (!c->many && !index) s.views = c->first ? 3 : 0;
    if (c->depth_reads && index % PJ_BLOCK >= PJ_BLOCK / 2) {
        const UINT at = index % PJ_BLOCK - PJ_BLOCK / 2, block = index / PJ_BLOCK;
        if (at < 2) s.views = (at ^ block) & 1 ? 3 : 0;
        else s.kind = block & 1 ? PJ_DEPTH_HEAP : PJ_DEPTH_SLOT;
    }
    const float x = (float)((bits >> 20) % 13) / 8.0f - 1.0f, y = (float)((bits >> 24) % 13) / 8.0f - 1.0f;
    s.rect[0] = x; s.rect[1] = y; s.rect[2] = x + 0.3f + (float)((bits >> 28) % 8) / 8.0f; s.rect[3] = y + 0.3f + (float)((bits >> 32) % 8) / 8.0f;
    if (c->many) { s.rect[0] = s.rect[1] = -1; s.rect[2] = s.rect[3] = 1; s.grid = 256; }
    for (UINT i = 0; i < 4; ++i) s.color[i] = (float)((more >> (i * 8)) & 255) / 255.0f;
    s.depth = (float)((more >> 32) & 15) / 16.0f;
    if (c->many) { /* every draw is seen through the later ones */
        s.depth = (float)(c->steps - 1 - index) / 16.0f;
        s.color[3] = 0.25f + 0.25f * s.color[3];
    }
    return s;
}
static void pj_state(N24 *t, ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (SUCCEEDED(t->hr)) transition(t->list, resource, before, after);
}
static D3D12_GPU_DESCRIPTOR_HANDLE pj_srv(N24 *t, const PjCase *c, const N24Texture *texture, DXGI_FORMAT format, ID3D12DescriptorHeap *heap, UINT index) {
    D3D12_GPU_DESCRIPTOR_HANDLE handle = {0};
    D3D12_SHADER_RESOURCE_VIEW_DESC desc = {format, c->samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D,
                                            D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    if (FAILED(t->hr)) return handle;
    if (c->samples == 1) desc.Texture2D.MipLevels = 1;
    ID3D12Device_CreateShaderResourceView(t->device, texture->resource, &desc, n24_handle(t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index));
    ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap, &handle);
    handle.ptr += (UINT64)index * ID3D12Device_GetDescriptorHandleIncrementSize(t->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return handle;
}
/* one run of a case; counts: the samples passed per block of steps */
static void pj_render(N24 *t, const PjCase *c, int split, N24Read out[PJ_OUTS], UINT width[PJ_OUTS], UINT height[PJ_OUTS], UINT64 *counts) {
    static const char *const entries[PJ_KINDS] = {"ps_color", "ps_color", "ps_color", "ps_test", "ps_sample"};
    const D3D12_RESOURCE_STATES drawn = D3D12_RESOURCE_STATE_RENDER_TARGET, read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                copied = D3D12_RESOURCE_STATE_COPY_SOURCE,
                                written = D3D12_RESOURCE_STATE_DEPTH_WRITE, shown = D3D12_RESOURCE_STATE_DEPTH_READ | read;
    const DXGI_FORMAT dsv_format = c->stencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT,
                      depth_srv = c->stencil ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R32_FLOAT;
    const float black[4] = {0, 0, 0, 0};
    N24Texture target[2] = {{0}}, depth = {0}, other = {0}, samples[PJ_OUTS] = {{0}};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[2][2] = {{{0}}}, dsv = {0}, dsv_read = {0}, other_rtv = {0};
    D3D12_GPU_DESCRIPTOR_HANDLE srv[PJ_OUTS] = {{0}}, only_depth = {0};
    ID3D12PipelineState *pso[PJ_KINDS][4] = {{NULL}}, *depth_pso[PJ_KINDS + 2][2] = {{NULL}}, *stencil_pso[PJ_KINDS][2] = {{NULL}}, *read_pso = NULL, *samples_pso[PJ_OUTS] = {NULL};
    ID3DBlob *ps[PJ_KINDS] = {NULL};
    ID3D12RootSignature *const root = pj_root(t);
    ID3DBlob *const vs = pj_shader(t, "vs", "vs_5_0");
    ID3D12DescriptorHeap *const heap = n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, PJ_OUTS);
    ID3D12DescriptorHeap *const depth_heap = c->depth_reads ? n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1) : NULL;
    ID3D12QueryHeap *queries = NULL;
    ID3D12Resource *results = NULL;
    UINT64 state = pj_seed(c);
    for (UINT i = 0; i < PJ_KINDS; ++i) ps[i] = pj_shader(t, entries[i], "ps_5_0");
    for (UINT i = 0; i < c->targets; ++i) {
        target[i] = n24_texture(t, c->resource[i], c->size, c->size, 1, 1, c->samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, drawn, NULL);
        for (UINT v = 0; v < 2; ++v) {
            N24Texture view = target[i];
            view.desc.Format = c->view[i][v];
            rtv[i][v] = n24_rtv(t, &view, 0, 1);
        }
        srv[i] = pj_srv(t, c, &target[i], c->view[i][0], heap, i);
    }
    if (c->depth) {
        depth = n24_texture(t, c->stencil ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R32_TYPELESS, c->size, c->size, 1, 1, c->samples, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                            written, NULL);
        dsv = n24_dsv(t, &depth, dsv_format);
        srv[PJ_DEPTH] = pj_srv(t, c, &depth, depth_srv, heap, PJ_DEPTH);
    }
    if (c->depth_reads && SUCCEEDED(t->hr)) {
        const D3D12_DEPTH_STENCIL_VIEW_DESC view = {DXGI_FORMAT_D32_FLOAT, D3D12_DSV_DIMENSION_TEXTURE2D, D3D12_DSV_FLAG_READ_ONLY_DEPTH};
        dsv_read = n24_handle(t, n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 0);
        if (SUCCEEDED(t->hr)) ID3D12Device_CreateDepthStencilView(t->device, depth.resource, &view, dsv_read);
        only_depth = pj_srv(t, c, &depth, DXGI_FORMAT_R32_FLOAT, depth_heap, 0);
    }
    if (c->queries && SUCCEEDED(t->hr)) {
        const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_OCCLUSION, c->steps};
        (void)n24_ok(t, ID3D12Device_CreateQueryHeap(t->device, &desc, &IID_ID3D12QueryHeap, (void **)&queries), "create query heap");
        n24_keep(t, queries);
        results = n24_buffer(t, D3D12_HEAP_TYPE_READBACK, c->steps * sizeof(UINT64), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (c->reads) {
        other = n24_texture(t, c->view[0][0], c->size, c->size, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, drawn, NULL);
        other_rtv = n24_rtv(t, &other, 0, 1);
    }
    if (FAILED(t->hr)) return;
    const N24Code vertex = {ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs)};
    for (UINT k = 0; k < PJ_KINDS; ++k)
        for (UINT v = 0; v < 1u << c->targets; ++v) {
            const N24Code pixel = {ID3D10Blob_GetBufferPointer(ps[k]), ID3D10Blob_GetBufferSize(ps[k])};
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vertex, pixel);
            D3D12_RENDER_TARGET_BLEND_DESC *const blend = &desc.BlendState.RenderTarget[0];
            if (k == PJ_BLEND) { blend->BlendEnable = TRUE; blend->SrcBlend = D3D12_BLEND_SRC_ALPHA; blend->DestBlend = D3D12_BLEND_INV_SRC_ALPHA; }
            if (k == PJ_MASK) blend->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_BLUE;
            desc.NumRenderTargets = c->targets; desc.SampleDesc.Count = c->samples;
            for (UINT i = 0; i < c->targets; ++i) desc.RTVFormats[i] = c->view[i][v >> i & 1];
            if (c->depth) {
                desc.DSVFormat = dsv_format; desc.DepthStencilState.DepthEnable = TRUE;
                desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            }
            pso[k][v] = n24_graphics(t, &desc, "create pipeline");
            if (c->stencil) {
                desc.DepthStencilState.StencilEnable = TRUE;
                desc.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_EQUAL;
                desc.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_INCR;
                desc.DepthStencilState.BackFace = desc.DepthStencilState.FrontFace;
                stencil_pso[k][v] = n24_graphics(t, &desc, "create stencil pipeline");
                desc.DepthStencilState.StencilEnable = FALSE;
            }
            if (c->depth_reads) {
                desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
                depth_pso[k][v] = n24_graphics(t, &desc, "create read-only depth pipeline");
            }
        }
    for (UINT k = 0; c->depth_reads && k < 2; ++k)
        for (UINT v = 0; v < 2; ++v) {
            ID3DBlob *const code = pj_shader(t, k ? "ps_heap" : "ps_depth", k ? "ps_5_1" : "ps_5_0");
            if (!code) return;
            const N24Code pixel = {ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code)};
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vertex, pixel);
            desc.RTVFormats[0] = c->view[0][v];
            desc.DSVFormat = DXGI_FORMAT_D32_FLOAT; desc.DepthStencilState.DepthEnable = TRUE;
            desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            depth_pso[PJ_KINDS + k][v] = n24_graphics(t, &desc, "create depth read pipeline");
        }
    if (c->reads || c->samples > 1) {
        ID3DBlob *const code = pj_shader(t, c->samples > 1 ? "ps_samples" : "ps_read", "ps_5_0");
        if (!code) return;
        const N24Code pixel = {ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code)};
        for (UINT i = 0; i < PJ_OUTS; ++i) {
            if (i >= c->targets && !(i == PJ_DEPTH && c->depth && c->samples > 1)) continue;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vertex, pixel);
            desc.RTVFormats[0] = i == PJ_DEPTH ? DXGI_FORMAT_R32_FLOAT : c->view[i][0];
            ID3D12PipelineState *const made = n24_graphics(t, &desc, "create read pipeline");
            if (c->samples > 1) samples_pso[i] = made; else if (!i) read_pso = made;
        }
    }
    if (!n24_begin(t)) return;
    for (UINT i = 0; i < c->targets; ++i) ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, rtv[i][c->first], black, 0, NULL);
    if (c->reads) ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, other_rtv, black, 0, NULL);
    if (c->depth) ID3D12GraphicsCommandList_ClearDepthStencilView(t->list, dsv, c->stencil ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
    for (UINT n = 0; n < c->steps; ++n) {
        const PjStep s = pj_step_of(c, &state, n);
        const UINT kind = s.kind == PJ_MANY ? PJ_BLEND : s.kind;
        const UINT at = n % PJ_BLOCK, query = split ? n : n / PJ_BLOCK;
        const int readable = c->depth_reads && at >= PJ_BLOCK / 2;
        D3D12_CPU_DESCRIPTOR_HANDLE bound[2];
        if (split && (!n24_run(t) || !n24_begin(t))) return;
        if (c->depth_reads && n && !at) pj_state(t, depth.resource, shown, written);
        if (c->depth_reads && at == PJ_BLOCK / 2) pj_state(t, depth.resource, written, shown);
        for (UINT i = 0; i < c->targets; ++i) bound[i] = rtv[i][s.views >> i & 1];
        if (kind == PJ_CLEAR) {
            const D3D12_RECT part = {(LONG)(c->size / 4), (LONG)(c->size / 8), (LONG)(c->size / 2), (LONG)(c->size / 2)};
            ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, bound[0], s.color, n & 1, n & 1 ? &part : NULL);
            continue;
        }
        ID3D12GraphicsCommandList_SetDescriptorHeaps(t->list, 1, kind == PJ_DEPTH_HEAP ? &depth_heap : &heap);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 12, s.rect, 0);
        /* both tables, always: one of the other heap must not stay behind */
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(t->list, 1, kind == PJ_DEPTH_HEAP ? only_depth : srv[kind == PJ_DEPTH_SLOT ? PJ_DEPTH : 0]);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(t->list, 2, kind == PJ_DEPTH_HEAP ? only_depth : srv[0]);
        n24_viewport(t->list, c->size, c->size);
        if (kind == PJ_READ) {
            pj_state(t, target[0].resource, drawn, read);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, 1, &other_rtv, FALSE, NULL);
            ID3D12GraphicsCommandList_SetPipelineState(t->list, read_pso);
            ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, 1, 0, 0);
            pj_state(t, target[0].resource, read, drawn);
            continue;
        }
        ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, c->targets, bound, FALSE, readable ? &dsv_read : c->depth ? &dsv : NULL);
        if (c->stencil && at >= 2) {
            const UINT value = 3 + n / PJ_BLOCK; /* the four draws ask for value, value + 1, value + 1, value + 2 */
            if (at == 2) ID3D12GraphicsCommandList_ClearDepthStencilView(t->list, dsv, D3D12_CLEAR_FLAG_STENCIL, 0, (UINT8)value, 0, NULL);
            ID3D12GraphicsCommandList_OMSetStencilRef(t->list, value + (at - 1) / 2);
        }
        const UINT views = s.views & ((1u << c->targets) - 1u);
        ID3D12GraphicsCommandList_SetPipelineState(t->list, kind == PJ_DEPTH_SLOT ? depth_pso[PJ_KINDS][views] : kind == PJ_DEPTH_HEAP
                                                                ? depth_pso[PJ_KINDS + 1][views] : readable ? depth_pso[kind][views] : c->stencil && at >= 2 ? stencil_pso[kind][views] : pso[kind][views]);
        if (queries && (split || !at)) ID3D12GraphicsCommandList_BeginQuery(t->list, queries, D3D12_QUERY_TYPE_OCCLUSION, query);
        ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, s.kind == PJ_MANY ? 256 * 256 * 4 : 1, 0, 0);
        if (queries && (split || at == PJ_BLOCK - 1)) ID3D12GraphicsCommandList_EndQuery(t->list, queries, D3D12_QUERY_TYPE_OCCLUSION, query);
    }
    if (split && (!n24_run(t) || !n24_begin(t))) return;
    if (queries)
        ID3D12GraphicsCommandList_ResolveQueryData(t->list, queries, D3D12_QUERY_TYPE_OCCLUSION, 0, split ? c->steps : c->steps / PJ_BLOCK, results, 0);
    for (UINT i = 0; i < PJ_OUTS; ++i) {
        const int is_depth = i == PJ_DEPTH && c->depth;
        if (i >= c->targets && !is_depth) continue;
        const N24Texture *from = is_depth ? &depth : &target[i];
        D3D12_RESOURCE_STATES now = is_depth ? c->depth_reads ? shown : written : drawn;
        width[i] = c->size; height[i] = c->size;
        if (c->samples > 1) { /* the four samples of a pixel side by side */
            const PjStep all = {0, 0, {-1, -1, 1, 1}};
            samples[i] = n24_texture(t, is_depth ? DXGI_FORMAT_R32_FLOAT : c->view[i][0], c->size * 4, c->size, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, drawn, NULL);
            const D3D12_CPU_DESCRIPTOR_HANDLE samples_rtv = n24_rtv(t, &samples[i], 0, 1);
            if (FAILED(t->hr)) return;
            pj_state(t, from->resource, now, read);
            ID3D12GraphicsCommandList_SetDescriptorHeaps(t->list, 1, &heap);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 12, all.rect, 0);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(t->list, 1, srv[i]);
            n24_viewport(t->list, c->size * 4, c->size);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, 1, &samples_rtv, FALSE, NULL);
            ID3D12GraphicsCommandList_SetPipelineState(t->list, samples_pso[i]);
            ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, 1, 0, 0);
            from = &samples[i]; width[i] = c->size * 4; now = drawn;
        }
        pj_state(t, from->resource, now, copied);
        out[i] = n24_copy_out(t, from, 0);
        if (!is_depth && c->resource[i] == DXGI_FORMAT_R16G16B16A16_FLOAT) width[i] *= 2; /* in words */
    }
    if (c->stencil) { /* plane 1, four pixels a word */
        width[PJ_STENCIL] = c->size / 4; height[PJ_STENCIL] = c->size;
        out[PJ_STENCIL] = n24_copy_out(t, &depth, 1);
    }
    if (c->reads) {
        width[PJ_OTHER] = height[PJ_OTHER] = c->size;
        pj_state(t, other.resource, drawn, copied);
        out[PJ_OTHER] = n24_copy_out(t, &other, 0);
    }
    if (!n24_run(t)) return;
    for (UINT i = 0; i < PJ_OUTS; ++i)
        if (width[i]) (void)n24_map(t, &out[i]);
    if (queries) {
        N24Read read_back = {results, 0, c->steps * sizeof(UINT64)};
        if (!n24_map(t, &read_back)) return;
        for (UINT n = 0; n < (split ? c->steps : c->steps / PJ_BLOCK); ++n) {
            UINT64 passed;
            memcpy(&passed, read_back.data + n * sizeof(passed), sizeof(passed));
            counts[split ? n / PJ_BLOCK : n] += passed;
        }
    }
}
static void pj_release(N24 *t) {
    while (t->kept) {
        IUnknown *object = t->keep[--t->kept];
        IUnknown_Release(object);
    }
}
static int pass_join(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    N24 all;
    unsigned bad = 0;
    n24_open(&all, "PASSJOIN", device, queue, fence, base);
    for (UINT i = 0; i < sizeof(pj_cases) / sizeof(pj_cases[0]); ++i) {
        const PjCase *const c = &pj_cases[i];
        N24 run[2];
        N24Read out[2][PJ_OUTS] = {{{0}}};
        UINT width[2][PJ_OUTS] = {{0}}, height[2][PJ_OUTS] = {{0}};
        UINT64 counts[2][64 / PJ_BLOCK] = {{0}}, passed = 0;
        unsigned wrong = 0, filled = 0;
        UINT64 hash = 0xcbf29ce484222325ull;
        for (int split = 0; split < 2; ++split) {
            n24_open(&run[split], "PASSJOIN", device, queue, fence, all.signal);
            pj_render(&run[split], c, split, out[split], width[split], height[split], counts[split]);
            all.signal = run[split].signal;
            if (FAILED(run[split].hr) && SUCCEEDED(all.hr)) all.hr = run[split].hr;
        }
        for (UINT r = 0; SUCCEEDED(all.hr) && r < PJ_OUTS; ++r)
            for (UINT y = 0; y < height[0][r]; ++y)
                for (UINT x = 0; x < width[0][r]; ++x) {
                    const UINT got = n24_word(&out[0][r], x, y);
                    const UINT want = n24_word(&out[1][r], x, y) ^ (g_plant && !i && !r && !x && !y ? 1u : 0u);
                    hash = (hash ^ got) * 0x100000001b3ull;
                    filled += r < PJ_DEPTH && got != 0;
                    if (got != want) n24_wrong(&all, &wrong, r == PJ_STENCIL ? "stencil" : r == PJ_DEPTH ? "depth" : r == PJ_OTHER ? "read target" : r ? "target 1" : "target 0", c->name, 0, x, y, got, want);
                }
        for (UINT q = 0; SUCCEEDED(all.hr) && c->queries && q < c->steps / PJ_BLOCK; ++q) {
            hash = (hash ^ counts[0][q]) * 0x100000001b3ull;
            passed += counts[1][q];
            if (counts[0][q] != counts[1][q]) n24_wrong(&all, &wrong, "query", c->name, q, 0, 0, (UINT)counts[0][q], (UINT)counts[1][q]);
        }
        if (SUCCEEDED(all.hr) && c->queries && !passed) { printf("PASSJOIN %s: no sample was counted\n", c->name); ++wrong; }
        if (SUCCEEDED(all.hr) && !filled) { printf("PASSJOIN %s: nothing drawn\n", c->name); ++wrong; }
        printf("PASSJOIN_CASE %s hr=0x%08lx wrong=%u filled=%u hash=%016llx\n", c->name, (unsigned long)all.hr, wrong, filled, (unsigned long long)hash);
        fflush(stdout);
        bad += wrong;
        pj_release(&run[1]); pj_release(&run[0]);
        if (FAILED(all.hr)) break;
    }
    return n24_close(&all, bad);
}
#endif
