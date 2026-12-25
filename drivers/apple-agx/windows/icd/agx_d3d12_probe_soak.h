/* SOAK4X and MSRES (package 3131). Both compile their shaders with the system's d3dcompiler_47 (DXBC, SM 5.0), compare
 * exactly, and give the process exit code 1 on the first wrong pixel (g_exit; other named steps leave it at 0).
 *
 * SOAK4X: 4x scenes of 2560x1600 and 1999x1333 with 1, 2 or 4 RGBA8 targets and D32 depth, SOAK_SLOTS command lists always
 * queued, which is more than the 16 submissions the kernel driver keeps outstanding, in the order size A, size B, so
 * that scene storage of different sizes is in use together. Every scene draws three layers of small triangles over the
 * whole picture, in an order in which depth decides each cell, resolves, and compares each target on the GPU with a
 * reference drawn at 1x. The CPU checks the reference against the same formula first. All edges but the diagonal of a
 * cell lie on pixel borders and both triangles of a cell have the same colours, so that all four samples of a pixel are
 * equal and the resolve has one right value: no tolerance.
 * Two pictures alternate, thus a scene that was not drawn leaves the other picture and is seen.
 * Words after the step: "minutes=N" (default 5; 0 = every list once), "cell=N" (edge of a cell of picture 0 in pixels,
 * default 4 = 1.5 million triangles a scene at 2560x1600; picture 1 has twice the edge), "plant" (must FAIL). */
enum { SOAK_SLOTS = 24, SOAK_LAYERS = 3, SOAK_TARGETS = 4, SOAK_WORDS = 6 };
static int g_exit;
static UINT g_minutes = 5, g_cell = 4;
static const UINT soak_sizes[2][2] = {{2560, 1600}, {1999, 1333}};
static const char soak_hlsl[] =
"cbuffer Root : register(b0) { uint4 g; };\n"
"uint mix(uint x, uint y, uint s) {\n"
"    uint n = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u) ^ (s * 0xC2B2AE3Du);\n"
"    n ^= n >> 15; n *= 0x2C1B3C6Du; n ^= n >> 12; return n; }\n"
/* g = width | height << 16, edge of a cell, cells in a row, picture */
"struct V { float4 pos : SV_Position; nointerpolation uint layer : LAYER; };\n"
"V soak_vs(uint id : SV_VertexID, uint layer : SV_InstanceID) {\n"
"    const uint2 size = uint2(g.x & 0xffff, g.x >> 16);\n"
"    const uint quad = id / 6, k = id % 6;\n"
"    const uint2 cell = uint2(quad % g.z, quad / g.z), corner = uint2(k == 1 || k == 3 || k == 4, k == 2 || k == 4 || k == 5);\n"
"    const float2 at = float2(min((cell + corner) * g.y, size));\n"
"    const uint rank = (layer + mix(cell.x, cell.y, g.w + 7) % LAYERS) % LAYERS;\n"
"    V o; o.pos = float4(at.x * 2 / size.x - 1, 1 - at.y * 2 / size.y, (rank + 1) / 8.0, 1); o.layer = layer; return o; }\n"
"float4 colour(uint2 at, uint layer, uint target) {\n"
"    const uint n = mix(at.x, at.y, layer * 16 + target * 64 + g.w) | 0x80000000u;\n"
"    return float4(n & 255, n >> 8 & 255, n >> 16 & 255, n >> 24) / 255.0; }\n"
"struct P { float4 a : SV_Target0, b : SV_Target1, c : SV_Target2, d : SV_Target3; };\n"
"P soak_ps(V i) { const uint2 at = uint2(i.pos.xy); P o;\n"
"    o.a = colour(at, i.layer, 0); o.b = colour(at, i.layer, 1); o.c = colour(at, i.layer, 2); o.d = colour(at, i.layer, 3); return o; }\n"
/* g = width | height << 16, targets, picture, plant.
 * u0: wrong pixels, first of them, pixels compared, value read, value expected, runs (never cleared) */
"Texture2D<float4> got[4] : register(t0);\n"
"Texture2DArray<float4> want : register(t4);\n"
"RWByteAddressBuffer result : register(u0);\n"
"uint pack(float4 v) { const uint4 b = uint4(round(v * 255)); return b.x | b.y << 8 | b.z << 16 | b.w << 24; }\n"
"uint expected(uint t, uint2 at) {\n"
"    return pack(want.Load(int4(at, g.z * 4 + t, 0))) ^ (g.w && t == g.y - 1 && at.x == 7 && at.y == 11 ? 0x100 : 0); }\n"
"[numthreads(8, 8, 1)] void soak_compare(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {\n"
"    const uint2 size = uint2(g.x & 0xffff, g.x >> 16);\n"
"    if (!index) result.InterlockedAdd(8, min(8, size.x - id.x) * min(8, size.y - id.y) * g.y);\n"
"    if (id.x >= size.x || id.y >= size.y) return;\n"
"    [unroll] for (uint t = 0; t < 4; ++t)\n"
"        if (t < g.y && pack(got[t].Load(int3(id.xy, 0))) != expected(t, id.xy)) {\n"
"            result.InterlockedAdd(0, 1); result.InterlockedMin(4, t << 28 | id.y << 14 | id.x); } }\n"
"[numthreads(1, 1, 1)] void soak_report() {\n"
"    const uint first = result.Load(4), at_x = first & 0x3fff, at_y = first >> 14 & 0x3fff;\n"
"    result.InterlockedAdd(20, 1);\n"
"    if (first != 0xffffffffu) [unroll] for (uint t = 0; t < 4; ++t)\n"
"        if (t == first >> 28) result.Store2(12, uint2(pack(got[t].Load(int3(at_x, at_y, 0))), expected(t, uint2(at_x, at_y)))); }\n"
/* MSRES: g = sample, layer. Values are n / 8192, so that the sum of four of them is exact */
"float msres_value(float4 pos) {\n"
"    const uint2 at = uint2(pos.xy);\n"
"    return ((at.x * 37 + at.y * 101 + g.x * 613 + g.y * 1009) % 4093 + 1) / 8192.0; }\n"
"float4 msres_vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\n"
"float4 msres_colour(float4 pos : SV_Position) : SV_Target { return float4(msres_value(pos), 0, 0, 1); }\n"
"float msres_depth(float4 pos : SV_Position) : SV_Depth { return msres_value(pos); }\n";

static UINT soak_mix(UINT x, UINT y, UINT s) {
    UINT n = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u) ^ (s * 0xC2B2AE3Du);
    n ^= n >> 15; n *= 0x2C1B3C6Du; n ^= n >> 12;
    return n;
}
static UINT soak_expected(UINT x, UINT y, UINT target, UINT picture, UINT cell) {
    /* the nearest layer is the one of rank 0 */
    const UINT layer = (SOAK_LAYERS - soak_mix(x / cell, y / cell, picture + 7) % SOAK_LAYERS) % SOAK_LAYERS;
    return soak_mix(x, y, layer * 16 + target * 64 + picture) | 0x80000000u;
}
/* The compiler DLL stays loaded: it owns the code until the step ends. */
static N24Code soak_code(N24 *t, const char *entry, const char *profile) {
    static const D3D_SHADER_MACRO defines[2] = {{"LAYERS", "3"}, {NULL, NULL}};
    N24Code code = {0};
    ID3DBlob *blob = NULL, *errors = NULL;
    HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    pD3DCompile compile = compiler ? (pD3DCompile)(void *)GetProcAddress(compiler, "D3DCompile") : NULL;
    if (FAILED(t->hr)) return code;
    if (n24_ok(t, compile ? compile(soak_hlsl, sizeof(soak_hlsl) - 1, "soak", defines, NULL, entry, profile,
                                    D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors) : E_NOINTERFACE, entry)) {
        code.code = ID3D10Blob_GetBufferPointer(blob); code.bytes = ID3D10Blob_GetBufferSize(blob);
    } else if (errors) printf("%s: %s\n", entry, (const char *)ID3D10Blob_GetBufferPointer(errors));
    n24_keep(t, blob); n24_keep(t, errors);
    return code;
}
static UINT64 soak_submit(N24 *t) { /* a closed list */
    ID3D12CommandList *lists[1] = {(ID3D12CommandList *)t->list};
    ID3D12CommandQueue_ExecuteCommandLists(t->queue, 1, lists);
    (void)n24_ok(t, ID3D12CommandQueue_Signal(t->queue, t->fence, ++t->signal), "signal");
    return t->signal;
}
/* A device that does not answer is left as it is: release after a hang may block for ever. */
static int soak_wait(N24 *t, UINT64 value) {
    const ULONGLONG limit = GetTickCount64() + (g_warp ? 900000u : 30000u);
    while (SUCCEEDED(t->hr) && ID3D12Fence_GetCompletedValue(t->fence) < value) {
        if (GetTickCount64() >= limit) {
            printf("AGX_D3D12_%s: FAIL no answer, fence %llu of %llu, device=0x%08lx\n", t->step,
                   (unsigned long long)ID3D12Fence_GetCompletedValue(t->fence), (unsigned long long)value,
                   (unsigned long)ID3D12Device_GetDeviceRemovedReason(t->device));
            fflush(stdout);
            TerminateProcess(GetCurrentProcess(), 1);
        }
        Sleep(1);
    }
    /* a removed device completes every fence with ~0 */
    return n24_ok(t, ID3D12Device_GetDeviceRemovedReason(t->device), "device");
}
static void soak_barrier(N24 *t, ID3D12Resource *const *resources, UINT count, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    for (UINT i = 0; i < count; ++i) transition(t->list, resources[i], before, after);
}
typedef struct {
    N24Texture ms[SOAK_TARGETS], flat[SOAK_TARGETS], depth, depth1, reference;
    ID3D12Resource *ms_all[SOAK_TARGETS], *flat_all[SOAK_TARGETS];
    D3D12_CPU_DESCRIPTOR_HANDLE ms_rtv[SOAK_TARGETS], reference_rtv[2 * SOAK_TARGETS], dsv, dsv1;
} SoakSize;
static void soak_draw(N24 *t, ID3D12RootSignature *root, ID3D12PipelineState *pso, const UINT size[2], UINT picture, UINT targets,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *rtv, const D3D12_CPU_DESCRIPTOR_HANDLE *dsv) {
    const FLOAT zero[4] = {0};
    const UINT cell = g_cell << picture, columns = (size[0] + cell - 1) / cell, rows = (size[1] + cell - 1) / cell;
    const UINT constants[4] = {size[0] | size[1] << 16, cell, columns, picture};
    ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, targets, rtv, FALSE, dsv);
    for (UINT i = 0; i < targets; ++i) ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, rtv[i], zero, 0, NULL);
    ID3D12GraphicsCommandList_ClearDepthStencilView(t->list, *dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
    ID3D12GraphicsCommandList_SetPipelineState(t->list, pso);
    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 4, constants, 0);
    n24_viewport(t->list, size[0], size[1]);
    ID3D12GraphicsCommandList_DrawInstanced(t->list, columns * rows * 6, SOAK_LAYERS, 0, 0);
}
static ID3D12RootSignature *soak_compare_root(N24 *t) {
    D3D12_ROOT_PARAMETER p[3] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_UAV}, {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE}};
    const D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, SOAK_TARGETS + 1, 0, 0, 0};
    const D3D12_ROOT_SIGNATURE_DESC desc = {3, p};
    ID3DBlob *blob = NULL, *errors = NULL;
    ID3D12RootSignature *root = NULL;
    p[0].Constants.Num32BitValues = 4;
    p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &range;
    if (SUCCEEDED(t->hr) && n24_ok(t, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "serialize root signature"))
        (void)n24_ok(t, ID3D12Device_CreateRootSignature(t->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                         &IID_ID3D12RootSignature, (void **)&root), "create root signature");
    n24_keep(t, blob); n24_keep(t, errors); n24_keep(t, root);
    return root;
}
/* one mip-0 slice of a texture array, colour or depth */
static D3D12_CPU_DESCRIPTOR_HANDLE soak_slice(N24 *t, const N24Texture *texture, UINT slice, int depth) {
    const D3D12_DESCRIPTOR_HEAP_TYPE type = depth ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV : D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = n24_handle(t, n24_heap(t, type, 1), type, 0);
    const int ms = texture->desc.SampleDesc.Count > 1;
    if (FAILED(t->hr)) return handle;
    if (depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC view = {DXGI_FORMAT_D32_FLOAT, ms ? D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY : D3D12_DSV_DIMENSION_TEXTURE2DARRAY};
        if (ms) { view.Texture2DMSArray.FirstArraySlice = slice; view.Texture2DMSArray.ArraySize = 1; }
        else { view.Texture2DArray.FirstArraySlice = slice; view.Texture2DArray.ArraySize = 1; }
        ID3D12Device_CreateDepthStencilView(t->device, texture->resource, &view, handle);
    } else {
        D3D12_RENDER_TARGET_VIEW_DESC view = {texture->desc.Format, ms ? D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY : D3D12_RTV_DIMENSION_TEXTURE2DARRAY};
        if (ms) { view.Texture2DMSArray.FirstArraySlice = slice; view.Texture2DMSArray.ArraySize = 1; }
        else { view.Texture2DArray.FirstArraySlice = slice; view.Texture2DArray.ArraySize = 1; }
        ID3D12Device_CreateRenderTargetView(t->device, texture->resource, &view, handle);
    }
    return handle;
}
/* the order: size A, size B; targets 1, 2, 4 in turn; the two pictures in turn on each size */
static void soak_case(UINT slot, UINT *size, UINT *targets, UINT *picture) {
    *size = slot & 1; *targets = 1u << (slot >> 1) % 3; *picture = slot >> 1 & 1;
}
/* judges the finished list n; FALSE after a wrong pixel */
static int soak_judge(const N24 *t, const UINT *words, UINT64 n) {
    const UINT slot = (UINT)(n % SOAK_SLOTS);
    const UINT *w = words + slot * 64;
    UINT size, targets, picture;
    soak_case(slot, &size, &targets, &picture);
    const UINT pixels = soak_sizes[size][0] * soak_sizes[size][1] * targets, runs = (UINT)(n / SOAK_SLOTS) + 1;
    if (!w[0] && w[1] == ~0u && w[2] == pixels && w[5] == runs) return 1;
    printf("SOAK4X FIRST WRONG scene %llu: %ux%u 4x, %u targets, picture %u: ", (unsigned long long)n, soak_sizes[size][0], soak_sizes[size][1],
           targets, picture);
    if (w[1] != ~0u) printf("%u wrong pixels, first in target %u (%u,%u) got 0x%08x want 0x%08x\n", w[0], w[1] >> 28, w[1] & 0x3fff, w[1] >> 14 & 0x3fff, w[3], w[4]);
    else printf("the comparison did not run whole: %u of %u pixels, run %u of %u\n", w[2], pixels, w[5], runs);
    (void)t;
    return 0;
}
static int soak_4x(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    const DXGI_FORMAT rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
    const D3D12_DESCRIPTOR_HEAP_TYPE table_type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    static SoakSize sizes[2];
    ID3D12PipelineState *pso[4] = {0}; /* 1x with four targets; 4x with 1, 2 and 4 */
    ID3D12GraphicsCommandList *lists[SOAK_SLOTS] = {0};
    ID3D12Resource *results[SOAK_SLOTS] = {0};
    const UINT *words = NULL;
    unsigned bad = 0;
    N24 t;
    const int before = g_exit;
    g_exit = 1; /* until the end is reached */
    if (!g_cell || g_cell > 256) g_cell = 4;
    memset(sizes, 0, sizeof(sizes));
    n24_open(&t, "SOAK4X", device, queue, fence, base);
    ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS), *compare_root = soak_compare_root(&t);
    const N24Code vs = soak_code(&t, "soak_vs", "vs_5_0"), ps = soak_code(&t, "soak_ps", "ps_5_0");
    ID3D12PipelineState *compare = n24_compute(&t, compare_root, soak_code(&t, "soak_compare", "cs_5_0"), "compare pipeline");
    ID3D12PipelineState *report = n24_compute(&t, compare_root, soak_code(&t, "soak_report", "cs_5_0"), "report pipeline");
    for (UINT i = 0; i < 4; ++i) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs, ps);
        desc.NumRenderTargets = i ? 1u << (i - 1) : SOAK_TARGETS;
        for (UINT r = 0; r < SOAK_TARGETS; ++r) desc.RTVFormats[r] = r < desc.NumRenderTargets ? rgba : DXGI_FORMAT_UNKNOWN;
        desc.DSVFormat = DXGI_FORMAT_D32_FLOAT; desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        desc.SampleDesc.Count = i ? 4 : 1;
        pso[i] = n24_graphics(&t, &desc, "scene pipeline");
    }
    ID3D12DescriptorHeap *heap = n24_heap(&t, table_type, 2 * (SOAK_TARGETS + 1));
    for (UINT z = 0; z < 2; ++z) {
        SoakSize *s = &sizes[z];
        const UINT w = soak_sizes[z][0], h = soak_sizes[z][1];
        D3D12_SHADER_RESOURCE_VIEW_DESC view = {rgba, D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
        for (UINT i = 0; i < SOAK_TARGETS; ++i) {
            s->ms[i] = n24_texture(&t, rgba, w, h, 1, 1, 4, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
            s->flat[i] = n24_texture(&t, rgba, w, h, 1, 1, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_RESOLVE_DEST, NULL);
            s->ms_all[i] = s->ms[i].resource; s->flat_all[i] = s->flat[i].resource;
            s->ms_rtv[i] = n24_rtv(&t, &s->ms[i], 0, 1);
            if (SUCCEEDED(t.hr)) ID3D12Device_CreateShaderResourceView(device, s->flat[i].resource, NULL, n24_handle(&t, heap, table_type, z * (SOAK_TARGETS + 1) + i));
        }
        s->depth = n24_texture(&t, DXGI_FORMAT_D32_FLOAT, w, h, 1, 1, 4, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
        s->depth1 = n24_texture(&t, DXGI_FORMAT_D32_FLOAT, w, h, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
        s->dsv = n24_dsv(&t, &s->depth, DXGI_FORMAT_D32_FLOAT); s->dsv1 = n24_dsv(&t, &s->depth1, DXGI_FORMAT_D32_FLOAT);
        s->reference = n24_texture(&t, rgba, w, h, 2 * SOAK_TARGETS, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
        for (UINT i = 0; i < 2 * SOAK_TARGETS; ++i) s->reference_rtv[i] = soak_slice(&t, &s->reference, i, 0);
        view.Texture2DArray.MipLevels = 1; view.Texture2DArray.ArraySize = 2 * SOAK_TARGETS;
        if (SUCCEEDED(t.hr)) ID3D12Device_CreateShaderResourceView(device, s->reference.resource, &view, n24_handle(&t, heap, table_type, z * (SOAK_TARGETS + 1) + SOAK_TARGETS));
        /* the reference: drawn at 1x, checked on the CPU */
        for (UINT picture = 0; picture < 2 && !bad && n24_begin(&t); ++picture) {
            N24Read read[SOAK_TARGETS];
            if (picture) transition(t.list, s->reference.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            soak_draw(&t, root, pso[0], soak_sizes[z], picture, SOAK_TARGETS, s->reference_rtv + picture * SOAK_TARGETS, &s->dsv1);
            transition(t.list, s->reference.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (UINT i = 0; i < SOAK_TARGETS; ++i) read[i] = n24_copy_out(&t, &s->reference, picture * SOAK_TARGETS + i);
            if (picture) transition(t.list, s->reference.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (!n24_ok(&t, ID3D12GraphicsCommandList_Close(t.list), "close reference") || !soak_wait(&t, soak_submit(&t))) break;
            for (UINT i = 0; i < SOAK_TARGETS && n24_map(&t, &read[i]); ++i) {
                for (UINT y = 0; y < h; ++y)
                    for (UINT x = 0; x < w; ++x) {
                        const UINT got = n24_word(&read[i], x, y), want = soak_expected(x, y, i, picture, g_cell << picture);
                        if (got != want) n24_wrong(&t, &bad, "1x reference, slice = target", picture ? "picture 1" : "picture 0", i, x, y, got, want);
                    }
                ID3D12Resource_Unmap(read[i].buffer, 0, NULL);
            }
        }
        printf("SOAK4X %ux%u: 1x reference %s\n", w, h, FAILED(t.hr) || bad ? "WRONG" : "right on the CPU");
    }
    /* the lists, recorded once */
    ID3D12Resource *initial = n24_buffer(&t, D3D12_HEAP_TYPE_UPLOAD, 256, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource *readback = n24_buffer(&t, D3D12_HEAP_TYPE_READBACK, SOAK_SLOTS * 256, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    UINT *mapped = NULL;
    if (!bad && SUCCEEDED(t.hr) && n24_ok(&t, ID3D12Resource_Map(initial, 0, NULL, (void **)&mapped), "map upload")) {
        memset(mapped, 0, 256); mapped[1] = ~0u;
        ID3D12Resource_Unmap(initial, 0, NULL);
        (void)n24_ok(&t, ID3D12Resource_Map(readback, 0, NULL, (void **)&words), "map readback");
    }
    for (UINT slot = 0; slot < SOAK_SLOTS && !bad; ++slot) {
        UINT z, targets, picture;
        D3D12_RESOURCE_BARRIER uav = {D3D12_RESOURCE_BARRIER_TYPE_UAV};
        D3D12_GPU_DESCRIPTOR_HANDLE table;
        soak_case(slot, &z, &targets, &picture);
        const SoakSize *s = &sizes[z];
        const UINT constants[4] = {soak_sizes[z][0] | soak_sizes[z][1] << 16, targets, picture, g_plant && slot == 5};
        results[slot] = n24_buffer(&t, D3D12_HEAP_TYPE_DEFAULT, 256, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        if (!n24_begin(&t)) break;
        soak_draw(&t, root, pso[1 + (slot >> 1) % 3], soak_sizes[z], picture, targets, s->ms_rtv, &s->dsv);
        soak_barrier(&t, s->ms_all, targets, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        for (UINT i = 0; i < targets; ++i) ID3D12GraphicsCommandList_ResolveSubresource(t.list, s->flat_all[i], 0, s->ms_all[i], 0, rgba);
        soak_barrier(&t, s->ms_all, targets, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        soak_barrier(&t, s->flat_all, SOAK_TARGETS, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12GraphicsCommandList_CopyBufferRegion(t.list, results[slot], 0, initial, 0, 20); /* not the count of runs */
        transition(t.list, results[slot], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ID3D12GraphicsCommandList_SetDescriptorHeaps(t.list, 1, &heap);
        ID3D12GraphicsCommandList_SetComputeRootSignature(t.list, compare_root);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, compare);
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(t.list, 0, 4, constants, 0);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(t.list, 1, ID3D12Resource_GetGPUVirtualAddress(results[slot]));
        ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap, &table);
        table.ptr += (UINT64)z * (SOAK_TARGETS + 1) * ID3D12Device_GetDescriptorHandleIncrementSize(device, table_type);
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(t.list, 2, table);
        ID3D12GraphicsCommandList_Dispatch(t.list, (soak_sizes[z][0] + 7) / 8, (soak_sizes[z][1] + 7) / 8, 1);
        uav.UAV.pResource = results[slot];
        ID3D12GraphicsCommandList_ResourceBarrier(t.list, 1, &uav);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, report);
        ID3D12GraphicsCommandList_Dispatch(t.list, 1, 1, 1);
        transition(t.list, results[slot], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyBufferRegion(t.list, readback, slot * 256, results[slot], 0, SOAK_WORDS * 4);
        soak_barrier(&t, s->flat_all, SOAK_TARGETS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        (void)n24_ok(&t, ID3D12GraphicsCommandList_Close(t.list), "close scene");
        lists[slot] = t.list;
    }
    /* the run */
    if (!bad && SUCCEEDED(t.hr)) {
        const UINT64 first = t.signal + 1;
        const ULONGLONG begin = GetTickCount64(), end = begin + (ULONGLONG)g_minutes * 60000u;
        UINT64 sent = 0, judged = 0, line_sent = 0;
        UINT minute = 1, least = SOAK_SLOTS;
        printf("SOAK4X start: %u minutes, %u lists queued, cell %u, 1/2/4 targets + D32, 4x\n", g_minutes, (unsigned)SOAK_SLOTS, g_cell);
        while (!bad && SUCCEEDED(t.hr) && (sent < SOAK_SLOTS || GetTickCount64() < end)) {
            if (sent >= SOAK_SLOTS) {
                if (!soak_wait(&t, first + judged)) break;
                bad += !soak_judge(&t, words, judged++);
                if (bad) break;
            }
            t.list = lists[sent % SOAK_SLOTS];
            (void)soak_submit(&t); ++sent;
            if (sent >= SOAK_SLOTS) {
                const UINT64 done = ID3D12Fence_GetCompletedValue(fence);
                const UINT queued = done < first ? (UINT)sent : (UINT)(sent - (done - first + 1));
                if (done != ~0ull && queued < least) least = queued;
            }
            if (GetTickCount64() >= begin + (ULONGLONG)minute * 60000u) {
                printf("SOAK4X minute %u: scenes %llu (+%llu), judged %llu, wrong 0, least queued %u\n", minute, (unsigned long long)sent,
                       (unsigned long long)(sent - line_sent), (unsigned long long)judged, least);
                while (GetTickCount64() >= begin + (ULONGLONG)minute * 60000u) ++minute;
                line_sent = sent; least = SOAK_SLOTS;
            }
        }
        if (soak_wait(&t, t.signal))
            while (!bad && judged < sent) bad += !soak_judge(&t, words, judged++);
        printf("SOAK4X end: scenes %llu, judged %llu, %llu s, %s\n", (unsigned long long)sent, (unsigned long long)judged,
               (unsigned long long)((GetTickCount64() - begin) / 1000u), bad || FAILED(t.hr) ? "WRONG" : "all pixels right");
    }
    const int result = n24_close(&t, bad);
    g_exit = before || result != N24_PASS;
    return result;
}

/* MSRES: resolves of one layer of a three-layer 2x and 4x array into another layer of a cleared three-layer 1x array. Every
 * sample of every pixel and layer has its own value; all three target layers are compared, thus also what must not change.
 *   AVERAGE  ResolveSubresource, whole layer: colour, and depth (R32_TYPELESS, resolved as R32_FLOAT). The runtime takes a
 *            resource with ALLOW_DEPTH_STENCIL here only with ProgrammableSamplePositionsTier 1, else Close gives E_INVALIDARG
 *   MIN, MAX ResolveSubresourceRegion, a rectangle to another place: colour and depth. The runtime takes the call only with
 *            ProgrammableSamplePositionsTier 1 (format R32_FLOAT for depth too: WARP removes the device with D32_FLOAT); without it these cases are NOT_OFFERED and the step says INCOMPLETE. */
enum { MSRES_W = 48, MSRES_H = 40, MSRES_LAYERS = 3 };
static int ms_resolve(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    enum { FROM = 2, TO = 1, TO_X = 9, TO_Y = 12 };
    static const D3D12_RECT part = {5, 3, 26, 23}, whole = {0, 0, MSRES_W, MSRES_H};
    static const char *const modes[3] = {"AVERAGE", "MIN", "MAX"};
    const int offered = n24_region_offered(device);
    const int before_step = g_exit;
    unsigned bad = 0, left_out = 0, judged = 0;
    N24 t;
    g_exit = 1;
    n24_open(&t, "MSRES", device, queue, fence, base);
    ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
    const N24Code vs = soak_code(&t, "msres_vs", "vs_5_0"), ps[2] = {soak_code(&t, "msres_colour", "ps_5_0"), soak_code(&t, "msres_depth", "ps_5_0")};
    for (UINT samples = 2; samples <= 4; samples *= 2) for (UINT depth = 0; depth < 2; ++depth) {
        const D3D12_RESOURCE_STATES draw = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
        const D3D12_RESOURCE_FLAGS flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const DXGI_FORMAT format = depth ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_FLOAT;
        ID3D12PipelineState *pso[4] = {0};
        const N24Texture source = n24_texture(&t, format, MSRES_W, MSRES_H, MSRES_LAYERS, 1, samples, flags, draw, NULL);
        for (UINT s = 0; s < samples; ++s) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs, ps[depth]);
            desc.NumRenderTargets = !depth; desc.RTVFormats[0] = depth ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_FLOAT;
            desc.DSVFormat = depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN; desc.DepthStencilState.DepthEnable = depth;
            desc.SampleDesc.Count = samples; desc.SampleMask = 1u << s;
            pso[s] = n24_graphics(&t, &desc, "source pipeline");
        }
        for (UINT mode = 0; mode < 3 && SUCCEEDED(t.hr); ++mode) {
            char name[64];
            N24Read read[MSRES_LAYERS];
            const D3D12_RECT rect = mode ? part : whole;
            const UINT to_x = mode ? TO_X : 0, to_y = mode ? TO_Y : 0;
            const unsigned before = bad;
            /* an average has a colour target; MIN and MAX of depth stay depth */
            const int depth_target = depth && mode;
            const D3D12_RESOURCE_STATES clear = depth_target ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
            snprintf(name, sizeof(name), "%ux %s %s", samples, depth ? "depth" : "colour", modes[mode]);
            if ((mode || depth) && !offered) { printf("MSRES %s: NOT_OFFERED (ProgrammableSamplePositionsTier 0)\n", name); ++left_out; continue; }
            const N24Texture target = n24_texture(&t, depth_target ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_FLOAT, MSRES_W, MSRES_H, MSRES_LAYERS, 1, 1,
                depth_target ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, clear, NULL);
            D3D12_CPU_DESCRIPTOR_HANDLE from[MSRES_LAYERS], to[MSRES_LAYERS];
            for (UINT l = 0; l < MSRES_LAYERS; ++l) { from[l] = soak_slice(&t, &source, l, (int)depth); to[l] = soak_slice(&t, &target, l, depth_target); }
            if (!n24_begin(&t)) break;
            for (UINT l = 0; l < MSRES_LAYERS; ++l) {
                const FLOAT fill[4] = {0.625f + l / 8.0f, 0, 0, 0};
                if (depth_target) ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, to[l], D3D12_CLEAR_FLAG_DEPTH, fill[0], 0, 0, NULL);
                else ID3D12GraphicsCommandList_ClearRenderTargetView(t.list, to[l], fill, 0, NULL);
                ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, !depth, depth ? NULL : &from[l], FALSE, depth ? &from[l] : NULL);
                ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
                n24_viewport(t.list, MSRES_W, MSRES_H);
                for (UINT s = 0; s < samples; ++s) {
                    const UINT constants[4] = {s, l};
                    ID3D12GraphicsCommandList_SetPipelineState(t.list, pso[s]);
                    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
                    ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
                }
            }
            transition(t.list, source.resource, draw, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            transition(t.list, target.resource, clear, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            if (!mode) ID3D12GraphicsCommandList_ResolveSubresource(t.list, target.resource, TO, source.resource, FROM, DXGI_FORMAT_R32_FLOAT);
            else {
                ID3D12GraphicsCommandList1 *list1 = NULL;
                D3D12_RECT source_rect = rect;
                if (!n24_ok(&t, ID3D12GraphicsCommandList_QueryInterface(t.list, &IID_ID3D12GraphicsCommandList1, (void **)&list1), "ID3D12GraphicsCommandList1")) break;
                ID3D12GraphicsCommandList1_ResolveSubresourceRegion(list1, target.resource, TO, to_x, to_y, source.resource, FROM, &source_rect,
                    DXGI_FORMAT_R32_FLOAT, mode == 1 ? D3D12_RESOLVE_MODE_MIN : D3D12_RESOLVE_MODE_MAX);
                ID3D12GraphicsCommandList1_Release(list1);
            }
            transition(t.list, source.resource, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, draw);
            transition(t.list, target.resource, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (UINT l = 0; l < MSRES_LAYERS; ++l) read[l] = n24_copy_out(&t, &target, l);
            if (!n24_run(&t)) { printf("MSRES %s: did not run\n", name); break; }
            for (UINT l = 0; l < MSRES_LAYERS && n24_map(&t, &read[l]); ++l)
                for (UINT y = 0; y < MSRES_H; ++y)
                    for (UINT x = 0; x < MSRES_W; ++x) {
                        const int inside = l == TO && x >= to_x && y >= to_y && x < to_x + (UINT)(rect.right - rect.left) && y < to_y + (UINT)(rect.bottom - rect.top);
                        float value = 0.625f + l / 8.0f;
                        UINT want;
                        if (inside) {
                            const UINT sx = x - to_x + (UINT)rect.left, sy = y - to_y + (UINT)rect.top;
                            UINT sum = 0, low = ~0u, high = 0;
                            for (UINT s = 0; s < samples; ++s) {
                                const UINT n = (sx * 37 + sy * 101 + s * 613 + FROM * 1009) % 4093 + 1;
                                sum += n; low = min(low, n); high = max(high, n);
                            }
                            value = mode == 0 ? sum / (float)(samples * 8192u) : (mode == 1 ? low : high) / 8192.0f;
                        }
                        memcpy(&want, &value, 4);
                        if (g_plant && l == TO && x == 11 && y == 13) want ^= 1u << 12;
                        const UINT got = n24_word(&read[l], x, y);
                        if (got != want) n24_wrong(&t, &bad, inside ? "inside" : "OUTSIDE, must be unchanged", name, l, x, y, got, want);
                    }
            printf("MSRES %s: %s\n", name, bad == before && SUCCEEDED(t.hr) ? "right" : "wrong");
            ++judged;
        }
    }
    const int result = n24_close(&t, bad);
    printf("MSRES judged %u of 12, not offered %u%s\n", judged, left_out, left_out ? ": INCOMPLETE" : "");
    g_exit = before_step || result != N24_PASS;
    return result;
}
