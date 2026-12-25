/* BUFRANGE, CBVHEAP, CBVWIDE, DIRECTHEAP, MANYBUFFERS, MANYARRAYS: descriptor arrays a compute shader indexes at run time (agx_d3d12_probe_bindless.hlsl).
 * Every descriptor k of the heap views its own 256 bytes of one buffer, whose word j is k << 16 | j, so a value read through a
 * wrong descriptor names it; buffer views reach k * 16 (raw) or k - 4 elements (structured) further, so a size names it too. Entries 0-3 are raw buffers, 4-8 structured buffers of 32 bytes, 9-47 constant buffers; 48-63
 * stay unwritten, as binding tier 3 allows for a table over the whole heap.
 *   BUFRANGE   raw, structured and constant buffer ranges that fit every binding tier
 *   CBVHEAP    an unbounded constant buffer range and one of 20 (tier 3), and a read past the view, which is 0
 *   CBVWIDE    64-bit, 32-bit and row-major values of a heap constant buffer (tier 3, Int64ShaderOps)
 *   DIRECTHEAP ResourceDescriptorHeap[] (SM 6.6, tier 3)
 *   MANYBUFFERS 304 raw buffers a shader declares one by one (tier 2: the full heap); its heap has them from entry 128 on,
 *              and word w of row y is word 1 of buffer 16 y + w
 *   MANYARRAYS 80 local arrays (DXBC x0-x79), written and read at run-time indices: five rows per thread, a word per array
 *              (100 + array) << 16 | 100 * element + thread, + 0x1000 where the thread wrote */
#include "agx_d3d12_probe_bindless_cs.h"
enum { BL_RANGES, BL_HEAPCBV, BL_WIDE, BL_DIRECT, BL_MANY, BL_ARRAYS, BL_KINDS, BL_THREADS = 8, BL_ENTRIES = 64, BL_VIEWS = 48, BL_FIRST = 1,
       BL_MANY_AT = 128, BL_MANY_VIEWS = 304 };
static UINT bl_word(UINT region, UINT word) { return region << 16 | word; }
/* word w (0-15) of thread id */
static UINT bl_want(int kind, UINT id, UINT w) {
    const UINT part = w >> 2, c = w & 3, row = ((id * 3) & 15) * 4 + c;
    if (kind == BL_MANY) return bl_word(BL_MANY_AT + id * 16 + w, BL_FIRST);
    if (kind == BL_ARRAYS) {
        const UINT thread = id / 5, n = 100 + id % 5 * 16 + w, element = (thread + BL_FIRST) & 3;
        return (n << 16 | (100 * element + thread)) + (((thread + n) & 3) == element ? 0x1000 : 0);
    }
    if (kind == BL_WIDE) {
        const UINT region = 32 + BL_FIRST + id;
        static const UINT scalar[4] = {32, 34, 35, 51};
        if (part == 0) return bl_word(region, id * 4 + c);
        if (part == 1) return bl_word(region, scalar[c]);
        if (part == 2) return bl_word(region, c < 3 ? 36 + (id % 3) * 4 + c : 49);
        return bl_word(region, ((id * 5) & 7) * 4 + c);
    }
    if (kind == BL_HEAPCBV) {
        if (part == 0) return bl_word(32 + BL_FIRST + id, row);
        if (part == 1) return bl_word(12 + id * 2 + 5, id * 4 + c);
        if (part == 2) return bl_word(12 + 19, 8 + c) + bl_word(32 + 5, 4 + c);
        return 0;
    }
    if (part == 0) return bl_word(BL_FIRST + (kind == BL_DIRECT ? id & 1 : 0), id * 4 + c);
    if (part == 1) return bl_word(4 + id % 5, (id & 7) * 8 + 4 + c);
    if (part == 2) return bl_word(kind == BL_DIRECT ? 32 + BL_FIRST + id : 9 + id % 3, row);
    if (c == 0) return 256 + 16 * BL_FIRST;
    if (c == 1) return 4 + (kind == BL_DIRECT ? BL_FIRST + 5 : 4 + BL_FIRST + 2);
    return c == 2 ? 32 : bl_word(kind == BL_DIRECT ? BL_FIRST + (id & 1) : id & 3, id);
}
static ID3D12RootSignature *bl_root(N24 *t, int kind) {
    const D3D12_DESCRIPTOR_RANGE ranges[5] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 2, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 1, 4},
                                              {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 3, 1, 0, 9}, {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 20, 2, 2, 12},
                                              {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, UINT_MAX, 0, 1, 32}};
    const D3D12_DESCRIPTOR_RANGE many = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, BL_MANY_VIEWS, 100, 3, BL_MANY_AT};
    D3D12_ROOT_PARAMETER p[3] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_UAV},
                                 {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE}};
    D3D12_ROOT_SIGNATURE_DESC desc = {kind == BL_DIRECT ? 2u : 3u, p};
    ID3DBlob *blob = NULL, *errors = NULL;
    ID3D12RootSignature *root = NULL;
    p[0].Constants.Num32BitValues = 1;
    p[2].DescriptorTable.NumDescriptorRanges = kind == BL_MANY ? 1 : kind == BL_RANGES ? 3 : 5;
    p[2].DescriptorTable.pDescriptorRanges = kind == BL_MANY ? &many : ranges;
    if (kind == BL_DIRECT) desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
    if (FAILED(t->hr)) return NULL;
    if (n24_ok(t, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "serialize root signature"))
        (void)n24_ok(t, ID3D12Device_CreateRootSignature(t->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                         &IID_ID3D12RootSignature, (void **)&root), "create root signature");
    n24_keep(t, blob); n24_keep(t, errors); n24_keep(t, root);
    return root;
}
static ID3D12DescriptorHeap *bl_heap(N24 *t, ID3D12Resource *input, UINT views) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, views > BL_ENTRIES ? views : BL_ENTRIES, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ID3D12DescriptorHeap *heap = NULL;
    if (FAILED(t->hr)) return NULL;
    (void)n24_ok(t, ID3D12Device_CreateDescriptorHeap(t->device, &desc, &IID_ID3D12DescriptorHeap, (void **)&heap), "create descriptor heap");
    n24_keep(t, heap);
    for (UINT k = 0; SUCCEEDED(t->hr) && k < views; ++k) {
        const D3D12_CPU_DESCRIPTOR_HANDLE at = n24_handle(t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, k);
        if (k >= BL_VIEWS && k < BL_MANY_AT) continue;
        if (k >= BL_MANY_AT) {
            D3D12_SHADER_RESOURCE_VIEW_DESC view = {DXGI_FORMAT_R32_TYPELESS, D3D12_SRV_DIMENSION_BUFFER, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
            view.Buffer.FirstElement = k * 64u;
            view.Buffer.NumElements = 64;
            view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            ID3D12Device_CreateShaderResourceView(t->device, input, &view, at);
        } else if (k < 9) {
            D3D12_SHADER_RESOURCE_VIEW_DESC view = {0};
            view.Format = k < 4 ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.FirstElement = k < 4 ? k * 64u : k * 8u;
            view.Buffer.NumElements = k < 4 ? 64 + 4 * k : 4 + k;
            view.Buffer.StructureByteStride = k < 4 ? 0 : 32;
            view.Buffer.Flags = k < 4 ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE;
            ID3D12Device_CreateShaderResourceView(t->device, input, &view, at);
        } else {
            const D3D12_CONSTANT_BUFFER_VIEW_DESC view = {ID3D12Resource_GetGPUVirtualAddress(input) + k * 256u, 256};
            ID3D12Device_CreateConstantBufferView(t->device, &view, at);
        }
    }
    return heap;
}
static int bl_step(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base, int kind) {
    static const char *const steps[BL_KINDS] = {"BUFRANGE", "CBVHEAP", "CBVWIDE", "DIRECTHEAP", "MANYBUFFERS", "MANYARRAYS"};
    static const N24Code codes[BL_KINDS][2] = {{{g_bindless_ranges, sizeof(g_bindless_ranges)}, {g_bindless_ranges_bc, sizeof(g_bindless_ranges_bc)}},
                                        {{g_bindless_heapcbv, sizeof(g_bindless_heapcbv)}, {g_bindless_heapcbv_bc, sizeof(g_bindless_heapcbv_bc)}},
                                        {{g_bindless_wide, sizeof(g_bindless_wide)}},
                                        {{g_bindless_direct, sizeof(g_bindless_direct)}},
                                        {{g_bindless_many, sizeof(g_bindless_many)}, {g_bindless_many_bc, sizeof(g_bindless_many_bc)}},
                                        {{g_bindless_arrays, sizeof(g_bindless_arrays)}, {g_bindless_arrays_bc, sizeof(g_bindless_arrays_bc)}}};
    const UINT rows = kind == BL_MANY ? BL_MANY_VIEWS / 16 : kind == BL_ARRAYS ? BL_THREADS * 5 : BL_THREADS, views = kind == BL_MANY ? BL_MANY_AT + BL_MANY_VIEWS : BL_VIEWS;
    const UINT64 bytes = rows * 64u;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {0};
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {0};
    D3D12_FEATURE_DATA_SHADER_MODEL model = {D3D_SHADER_MODEL_6_6};
    unsigned bad = 0;
    N24 t;
    if (kind != BL_RANGES && kind != BL_ARRAYS && (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
                              options.ResourceBindingTier < (kind == BL_MANY ? D3D12_RESOURCE_BINDING_TIER_2 : D3D12_RESOURCE_BINDING_TIER_3)))
        return n24_not_offered(steps[kind], kind == BL_MANY ? "ResourceBindingTier below 2" : "ResourceBindingTier below 3");
    if (kind == BL_WIDE && (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1))) ||
                            !options1.Int64ShaderOps))
        return n24_not_offered(steps[kind], "Int64ShaderOps 0");
    if (kind == BL_DIRECT && (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) ||
                              model.HighestShaderModel < D3D_SHADER_MODEL_6_6))
        return n24_not_offered(steps[kind], "HighestShaderModel below 6.6");
    n24_open(&t, steps[kind], device, queue, fence, base);
    ID3D12RootSignature *root = bl_root(&t, kind);
    ID3D12Resource *input = n24_buffer(&t, D3D12_HEAP_TYPE_UPLOAD, views * 256u, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (SUCCEEDED(t.hr)) {
        UINT *words = NULL;
        const D3D12_RANGE none = {0, 0};
        if (n24_ok(&t, ID3D12Resource_Map(input, 0, &none, (void **)&words), "map input")) {
            for (UINT i = 0; i < views * 64u; ++i) words[i] = bl_word(i >> 6, i & 63);
            ID3D12Resource_Unmap(input, 0, NULL);
        }
    }
    ID3D12DescriptorHeap *heap = bl_heap(&t, input, views);
    for (UINT f = 0; f < 2 && codes[kind][f].code && SUCCEEDED(t.hr); ++f) {
        ID3D12PipelineState *pso = n24_compute(&t, root, codes[kind][f], f ? "dxbc pipeline" : "dxil pipeline");
        ID3D12Resource *output = n24_buffer(&t, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        N24Read read = {n24_buffer(&t, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST), 64, bytes};
        if (!n24_begin(&t)) break;
        D3D12_GPU_DESCRIPTOR_HANDLE table;
        ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap, &table);
        ID3D12GraphicsCommandList_SetDescriptorHeaps(t.list, 1, &heap);
        ID3D12GraphicsCommandList_SetComputeRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, pso);
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstant(t.list, 0, BL_FIRST, 0);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(t.list, 1, ID3D12Resource_GetGPUVirtualAddress(output));
        if (kind != BL_DIRECT) ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(t.list, 2, table);
        ID3D12GraphicsCommandList_Dispatch(t.list, 1, 1, 1);
        transition(t.list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyBufferRegion(t.list, read.buffer, 0, output, 0, bytes);
        if (!n24_run(&t) || !n24_map(&t, &read)) break;
        for (UINT id = 0; id < rows; ++id)
            for (UINT w = 0; w < 16; ++w) {
                const UINT got = n24_word(&read, w, id), want = bl_want(kind, id, w) ^ (g_plant && id == 5 && w == 6 ? 1u : 0u);
                if (got != want) n24_wrong(&t, &bad, "thread y, word x (descriptor << 16 | word)", n24_flavour[f], 0, w, id, got, want);
            }
        printf("N3124 %s %s checked, wrong so far %u\n", t.step, n24_flavour[f], bad);
    }
    return n24_close(&t, bad);
}
static int bl_ranges(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_RANGES); }
static int bl_heapcbv(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_HEAPCBV); }
static int bl_wide(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_WIDE); }
static int bl_direct(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_DIRECT); }
static int bl_many(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_MANY); }
static int bl_arrays(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return bl_step(d, q, f, b, BL_ARRAYS); }
