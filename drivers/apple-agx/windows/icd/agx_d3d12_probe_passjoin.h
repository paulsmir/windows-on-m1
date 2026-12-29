#ifndef AGX_D3D12_PROBE_PASSJOIN_H
#define AGX_D3D12_PROBE_PASSJOIN_H
/* PASSJOIN: draws through the linear and the sRGB view of the same targets by turns. "whole" records them in one list,
 * where the driver may keep them in one render pass; "split" gives every step its own ExecuteCommandLists and waits, so that
 * each has a pass of its own. Both must leave the same bytes in every target and sample. The printed hashes must also be the
 * same with APPLE_AGX_PASS_JOIN=0; how often a pass really held both views is in the driver's receipt
 * (measure-d3d12-pass-end, last value). Shaders are compiled by the system's d3dcompiler_47.dll. */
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
    "float4 ps_samples(V i) : SV_Target0 { return four.Load(int2(uint(i.p.x) / 4, i.p.y), uint(i.p.x) % 4); }\n";
enum { PJ_COLOR, PJ_BLEND, PJ_MASK, PJ_TEST, PJ_SAMPLE, PJ_KINDS, PJ_CLEAR = PJ_KINDS, PJ_READ, PJ_MANY };
typedef struct {
    const char *name;
    DXGI_FORMAT resource[2], view[2][2]; /* view[target][linear, sRGB] */
    UINT targets, samples, size, steps;
    int depth, clears, reads, many;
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
    {"triangles", {DXGI_FORMAT_R8G8B8A8_TYPELESS}, {PJ_RGBA}, 1, 1, 1024, 8, 1, 0, 0, 1}};
typedef HRESULT(WINAPI *PjCompile)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
static ID3DBlob *pj_shader(N24 *t, const char *entry, const char *target) {
    static PjCompile compile;
    ID3DBlob *code = NULL, *errors = NULL;
    if (!compile) {
        const HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
        compile = dll ? (PjCompile)(void *)GetProcAddress(dll, "D3DCompile") : NULL;
    }
    if (FAILED(t->hr) || !n24_ok(t, compile ? S_OK : E_NOINTERFACE, "load d3dcompiler_47.dll")) return NULL;
    const HRESULT hr = compile(pj_hlsl, sizeof(pj_hlsl) - 1, "passjoin", NULL, NULL, entry, target, 0, 0, &code, &errors);
    if (FAILED(hr) && errors) printf("%s\n", (const char *)ID3D10Blob_GetBufferPointer(errors));
    n24_keep(t, code); n24_keep(t, errors);
    return n24_ok(t, hr, entry) ? code : NULL;
}
static ID3D12RootSignature *pj_root(N24 *t) {
    const D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER p[2] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE}};
    const D3D12_ROOT_SIGNATURE_DESC desc = {2, p};
    ID3DBlob *blob = NULL, *errors = NULL;
    ID3D12RootSignature *root = NULL;
    p[0].Constants.Num32BitValues = 12;
    p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &range;
    if (SUCCEEDED(t->hr) && n24_ok(t, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "serialize root signature"))
        (void)n24_ok(t, ID3D12Device_CreateRootSignature(t->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                         &IID_ID3D12RootSignature, (void **)&root), "create root signature");
    n24_keep(t, blob); n24_keep(t, errors); n24_keep(t, root);
    return root;
}
/* the same steps in every run: a fixed pseudo-random sequence of the case */
static PjStep pj_step_of(const PjCase *c, UINT64 *state, UINT index) {
    PjStep s = {0};
    const UINT64 bits = n24_random(state), more = n24_random(state);
    s.kind = c->many ? PJ_MANY : (UINT)(bits % PJ_KINDS);
    if (c->clears && index && (bits >> 8) % 8 == 0) s.kind = PJ_CLEAR;
    if (c->reads && index && (bits >> 8) % 8 == 1) s.kind = PJ_READ;
    s.views = c->many ? (index & 1 ? 3 : 0) : (UINT)(bits >> 16) & 3;
    const float x = (float)((bits >> 20) % 13) / 8.0f - 1.0f, y = (float)((bits >> 24) % 13) / 8.0f - 1.0f;
    s.rect[0] = x; s.rect[1] = y; s.rect[2] = x + 0.3f + (float)((bits >> 28) % 8) / 8.0f; s.rect[3] = y + 0.3f + (float)((bits >> 32) % 8) / 8.0f;
    if (c->many) { s.rect[0] = s.rect[1] = -1; s.rect[2] = s.rect[3] = 1; s.grid = 256; }
    for (UINT i = 0; i < 4; ++i) s.color[i] = (float)((more >> (i * 8)) & 255) / 255.0f;
    s.depth = (float)((more >> 32) & 15) / 16.0f;
    return s;
}
static void pj_state(N24 *t, ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (SUCCEEDED(t->hr)) transition(t->list, resource, before, after);
}
/* one run of a case; the bytes of target i are in out[i], those of the texture the reads draw to in out[2] */
static void pj_render(N24 *t, const PjCase *c, int split, N24Read out[3], UINT width[3], UINT height[3]) {
    static const char *const entries[PJ_KINDS] = {"ps_color", "ps_color", "ps_color", "ps_test", "ps_sample"};
    const D3D12_RESOURCE_STATES drawn = D3D12_RESOURCE_STATE_RENDER_TARGET, read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                copied = D3D12_RESOURCE_STATE_COPY_SOURCE;
    const float black[4] = {0, 0, 0, 0};
    N24Texture target[2] = {{0}}, depth = {0}, other = {0}, samples[2] = {{0}};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[2][2] = {{{0}}}, dsv = {0}, other_rtv = {0}, samples_rtv[2] = {{0}};
    D3D12_GPU_DESCRIPTOR_HANDLE srv[2] = {{0}};
    ID3D12PipelineState *pso[PJ_KINDS][4] = {{NULL}}, *read_pso = NULL, *samples_pso[2] = {NULL};
    ID3DBlob *ps[PJ_KINDS] = {NULL};
    ID3D12RootSignature *const root = pj_root(t);
    ID3DBlob *const vs = pj_shader(t, "vs", "vs_5_0");
    ID3D12DescriptorHeap *const heap = n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2);
    UINT64 state = 0x9A55 + c->size + c->samples * 3u + c->targets * 5u + (UINT)c->depth * 7u;
    for (UINT i = 0; i < PJ_KINDS; ++i) ps[i] = pj_shader(t, entries[i], "ps_5_0");
    for (UINT i = 0; i < c->targets; ++i) {
        target[i] = n24_texture(t, c->resource[i], c->size, c->size, 1, 1, c->samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, drawn, NULL);
        for (UINT v = 0; v < 2; ++v) {
            N24Texture view = target[i];
            view.desc.Format = c->view[i][v];
            rtv[i][v] = n24_rtv(t, &view, 0, 1);
        }
        if (SUCCEEDED(t->hr)) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc = {c->view[i][0], c->samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D,
                                                    D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
            if (c->samples == 1) desc.Texture2D.MipLevels = 1;
            ID3D12Device_CreateShaderResourceView(t->device, target[i].resource, &desc, n24_handle(t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, i));
            ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap, &srv[i]);
            srv[i].ptr += (UINT64)i * ID3D12Device_GetDescriptorHandleIncrementSize(t->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    if (c->depth) {
        depth = n24_texture(t, DXGI_FORMAT_D32_FLOAT, c->size, c->size, 1, 1, c->samples, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                            D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
        dsv = n24_dsv(t, &depth, DXGI_FORMAT_D32_FLOAT);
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
                desc.DSVFormat = DXGI_FORMAT_D32_FLOAT; desc.DepthStencilState.DepthEnable = TRUE;
                desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            }
            pso[k][v] = n24_graphics(t, &desc, "create pipeline");
        }
    if (c->reads || c->samples > 1) {
        ID3DBlob *const code = pj_shader(t, c->samples > 1 ? "ps_samples" : "ps_read", "ps_5_0");
        if (!code) return;
        const N24Code pixel = {ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code)};
        for (UINT i = 0; i < c->targets; ++i) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vertex, pixel);
            desc.RTVFormats[0] = c->view[i][0];
            ID3D12PipelineState *const made = n24_graphics(t, &desc, "create read pipeline");
            if (c->samples > 1) samples_pso[i] = made; else if (!i) read_pso = made;
        }
    }
    if (!n24_begin(t)) return;
    for (UINT i = 0; i < c->targets; ++i) ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, rtv[i][0], black, 0, NULL);
    if (c->reads) ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, other_rtv, black, 0, NULL);
    if (c->depth) ID3D12GraphicsCommandList_ClearDepthStencilView(t->list, dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
    for (UINT n = 0; n < c->steps; ++n) {
        const PjStep s = pj_step_of(c, &state, n);
        const UINT kind = s.kind == PJ_MANY ? PJ_BLEND : s.kind;
        D3D12_CPU_DESCRIPTOR_HANDLE bound[2];
        if (split && (!n24_run(t) || !n24_begin(t))) return;
        for (UINT i = 0; i < c->targets; ++i) bound[i] = rtv[i][s.views >> i & 1];
        if (kind == PJ_CLEAR) {
            const D3D12_RECT part = {(LONG)(c->size / 4), (LONG)(c->size / 8), (LONG)(c->size / 2), (LONG)(c->size / 2)};
            ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, bound[0], s.color, n & 1, n & 1 ? &part : NULL);
            continue;
        }
        ID3D12GraphicsCommandList_SetDescriptorHeaps(t->list, 1, &heap);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 12, s.rect, 0);
        n24_viewport(t->list, c->size, c->size);
        if (kind == PJ_READ) {
            pj_state(t, target[0].resource, drawn, read);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(t->list, 1, srv[0]);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, 1, &other_rtv, FALSE, NULL);
            ID3D12GraphicsCommandList_SetPipelineState(t->list, read_pso);
            ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, 1, 0, 0);
            pj_state(t, target[0].resource, read, drawn);
            continue;
        }
        ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, c->targets, bound, FALSE, c->depth ? &dsv : NULL);
        ID3D12GraphicsCommandList_SetPipelineState(t->list, pso[kind][s.views & ((1u << c->targets) - 1u)]);
        ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, s.kind == PJ_MANY ? 256 * 256 * 4 : 1, 0, 0);
    }
    if (split && (!n24_run(t) || !n24_begin(t))) return;
    for (UINT i = 0; i < c->targets; ++i) {
        const N24Texture *from = &target[i];
        width[i] = c->size; height[i] = c->size;
        if (c->samples > 1) { /* the four samples of a pixel side by side */
            const PjStep all = {0, 0, {-1, -1, 1, 1}};
            samples[i] = n24_texture(t, c->view[i][0], c->size * 4, c->size, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, drawn, NULL);
            samples_rtv[i] = n24_rtv(t, &samples[i], 0, 1);
            if (FAILED(t->hr)) return;
            pj_state(t, target[i].resource, drawn, read);
            ID3D12GraphicsCommandList_SetDescriptorHeaps(t->list, 1, &heap);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 12, all.rect, 0);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(t->list, 1, srv[i]);
            n24_viewport(t->list, c->size * 4, c->size);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, 1, &samples_rtv[i], FALSE, NULL);
            ID3D12GraphicsCommandList_SetPipelineState(t->list, samples_pso[i]);
            ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, 1, 0, 0);
            from = &samples[i]; width[i] = c->size * 4;
        }
        pj_state(t, from->resource, drawn, copied);
        out[i] = n24_copy_out(t, from, 0);
        if (c->resource[i] == DXGI_FORMAT_R16G16B16A16_FLOAT) width[i] *= 2; /* in words */
    }
    if (c->reads) {
        width[2] = height[2] = c->size;
        pj_state(t, other.resource, drawn, copied);
        out[2] = n24_copy_out(t, &other, 0);
    }
    if (!n24_run(t)) return;
    for (UINT i = 0; i < 3; ++i)
        if (width[i]) (void)n24_map(t, &out[i]);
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
        N24Read out[2][3] = {{{0}}};
        UINT width[2][3] = {{0}}, height[2][3] = {{0}};
        unsigned wrong = 0, filled = 0;
        UINT64 hash = 0xcbf29ce484222325ull;
        for (int split = 0; split < 2; ++split) {
            n24_open(&run[split], "PASSJOIN", device, queue, fence, all.signal);
            pj_render(&run[split], c, split, out[split], width[split], height[split]);
            all.signal = run[split].signal;
            if (FAILED(run[split].hr) && SUCCEEDED(all.hr)) all.hr = run[split].hr;
        }
        for (UINT r = 0; SUCCEEDED(all.hr) && r < 3; ++r)
            for (UINT y = 0; y < height[0][r]; ++y)
                for (UINT x = 0; x < width[0][r]; ++x) {
                    const UINT got = n24_word(&out[0][r], x, y);
                    const UINT want = n24_word(&out[1][r], x, y) ^ (g_plant && !i && !r && !x && !y ? 1u : 0u);
                    hash = (hash ^ got) * 0x100000001b3ull;
                    filled += got != 0;
                    if (got != want) n24_wrong(&all, &wrong, r == 2 ? "read target" : r ? "target 1" : "target 0", c->name, 0, x, y, got, want);
                }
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
