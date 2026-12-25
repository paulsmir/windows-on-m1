/* dx-visible, the cases "next-": what engines made for Shader Model 6.6 use,
 * one feature per case, computed on the hardware and on WARP; the results must
 * be equal bit for bit. A driver which does not report the feature refuses the
 * case. APPLE_AGX_* are the opt-ins of the driver under test, set in this
 * process only; other drivers do not know them. */
#define COBJMACROS
#define INITGUID
#include "dxv_shared.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <string.h>
#include "dxv_next_shaders.h"

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)

enum { CBVS = 3, CBV_COUNT = 20, STALE = CBVS + CBV_COUNT, TEXTURE, MIPS, ITEMS, RAW, TYPED, IMAGE, DESCRIPTORS = 1024 };
enum { CONSTANTS_AT = 0, DATA_AT = 65536, TEXELS_AT = 131072, UPLOAD = 1 << 20, RESULT = 65536, MIP_LEVELS = 8, TARGET = 64 };

static uint32_t mixed(uint32_t i) { return (i + 1) * 2654435761u ^ i << 7; }

typedef struct {
    ID3D12Device *d;
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    ID3D12RootSignature *root;
    ID3D12PipelineState *pso;
    ID3D12DescriptorHeap *views, *samplers, *targets;
    ID3D12Resource *up, *result, *back, *texture, *mips, *image, *target, *stale;
} next_objects;

static D3D12_RESOURCE_DESC texture_desc(UINT size, UINT16 levels, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
    const D3D12_RESOURCE_DESC d = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, size, size, 1, levels, format, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
    return d;
}

static HRESULT committed(next_objects *o, D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES state, ID3D12Resource **out) {
    const D3D12_HEAP_PROPERTIES heap = {type, 0, 0, 1, 1};
    return ID3D12Device_CreateCommittedResource(o->d, &heap, D3D12_HEAP_FLAG_NONE, desc, state, NULL, &IID_ID3D12Resource, (void **)out);
}

static HRESULT buffer(next_objects *o, D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, ID3D12Resource **out) {
    const D3D12_RESOURCE_DESC d = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    return committed(o, type, &d, state, out);
}

static void transition(next_objects *o, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b = {0};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r; b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from; b.Transition.StateAfter = to;
    ID3D12GraphicsCommandList_ResourceBarrier(o->list, 1, &b);
}

static void copy_target(next_objects *o, ID3D12Resource *from, DXGI_FORMAT format, UINT size, UINT pitch, UINT64 offset) {
    D3D12_TEXTURE_COPY_LOCATION s = {0}, t = {0};
    s.pResource = from; s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    t.pResource = o->back; t.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    t.PlacedFootprint.Offset = offset; t.PlacedFootprint.Footprint.Format = format;
    t.PlacedFootprint.Footprint.Width = t.PlacedFootprint.Footprint.Height = size;
    t.PlacedFootprint.Footprint.Depth = 1; t.PlacedFootprint.Footprint.RowPitch = pitch;
    ID3D12GraphicsCommandList_CopyTextureRegion(o->list, &t, 0, 0, 0, &s, NULL);
}

/* what the driver reports; the case needs it */
static HRESULT supported(next_objects *o, int model66, int enhanced) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {0};
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12 = {0};
    D3D12_FEATURE_DATA_SHADER_MODEL model = {model66 ? D3D_SHADER_MODEL_6_6 : D3D_SHADER_MODEL_6_0};
    const D3D_SHADER_MODEL wanted = model.HighestShaderModel;
    HRESULT hr = ID3D12Device_CheckFeatureSupport(o->d, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
    if (SUCCEEDED(hr)) hr = ID3D12Device_CheckFeatureSupport(o->d, D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model));
    if (SUCCEEDED(hr) && (model.HighestShaderModel < wanted || options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_3)) hr = DXGI_ERROR_UNSUPPORTED;
    if (SUCCEEDED(hr) && enhanced) {
        hr = ID3D12Device_CheckFeatureSupport(o->d, D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof(options12));
        if (SUCCEEDED(hr) && !options12.EnhancedBarriersSupported) hr = DXGI_ERROR_UNSUPPORTED;
    }
    return hr;
}

static HRESULT root_signature(next_objects *o, int direct) {
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize =
        (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(void *)GetProcAddress(dxv_load(L"d3d12.dll"), "D3D12SerializeRootSignature");
    const D3D12_DESCRIPTOR_RANGE cbvs = {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, UINT_MAX, 0, 1, 0}, srv = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 2, 0};
    D3D12_ROOT_PARAMETER p[4] = {0};
    const D3D12_ROOT_SIGNATURE_DESC desc = {4, p, 0, NULL, direct ? D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED : 0};
    ID3DBlob *blob = NULL;
    HRESULT hr;
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[1].Constants.Num32BitValues = 8;
    p[2].ParameterType = p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[2].DescriptorTable.NumDescriptorRanges = p[3].DescriptorTable.NumDescriptorRanges = 1;
    p[2].DescriptorTable.pDescriptorRanges = &cbvs; p[3].DescriptorTable.pDescriptorRanges = &srv;
    if (!serialize) return E_NOINTERFACE;
    hr = serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL);
    if (SUCCEEDED(hr))
        hr = ID3D12Device_CreateRootSignature(o->d, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&o->root);
    RELEASE(blob);
    return hr;
}

static HRESULT kernel(next_objects *o, const void *code, SIZE_T bytes) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {0};
    d.pRootSignature = o->root; d.CS.pShaderBytecode = code; d.CS.BytecodeLength = bytes;
    return ID3D12Device_CreateComputePipelineState(o->d, &d, &IID_ID3D12PipelineState, (void **)&o->pso);
}

static HRESULT drawing(next_objects *o) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {0};
    d.pRootSignature = o->root;
    d.VS.pShaderBytecode = next_vs; d.VS.BytecodeLength = sizeof(next_vs);
    d.PS.pShaderBytecode = next_ps; d.PS.BytecodeLength = sizeof(next_ps);
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1; d.RTVFormats[0] = DXGI_FORMAT_R32G32B32A32_UINT; d.SampleDesc.Count = 1;
    return ID3D12Device_CreateGraphicsPipelineState(o->d, &d, &IID_ID3D12PipelineState, (void **)&o->pso);
}

/* The heap: entries nobody wrote, constant buffers, one descriptor whose
 * resource is gone (tier 3 forbids only its use), then one of each class. */
static HRESULT scene(next_objects *o, D3D12_CPU_DESCRIPTOR_HANDLE cpu, UINT step, D3D12_CPU_DESCRIPTOR_HANDLE sampler, UINT sampler_step) {
    static const D3D12_SAMPLER_DESC point = {D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 0, 1, D3D12_COMPARISON_FUNC_NEVER, {0}, 0, D3D12_FLOAT32_MAX};
    const SIZE_T first = cpu.ptr;
    D3D12_RESOURCE_DESC td = texture_desc(16, 1, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_NONE);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {0};
    D3D12_GPU_VIRTUAL_ADDRESS base;
    UINT at = TEXELS_AT;
    uint8_t *mapped;
    HRESULT hr;
    CHECK(buffer(o, D3D12_HEAP_TYPE_UPLOAD, UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &o->up));
    CHECK(ID3D12Resource_Map(o->up, 0, NULL, (void **)&mapped));
    for (uint32_t i = 0; i < TEXELS_AT / 4; ++i) ((uint32_t *)mapped)[i] = mixed(i);
    base = ID3D12Resource_GetGPUVirtualAddress(o->up);
    for (UINT i = 0; i < CBV_COUNT; ++i) {
        const D3D12_CONSTANT_BUFFER_VIEW_DESC c = {base + CONSTANTS_AT + (UINT64)(CBV_COUNT - i) * 768, 256};
        cpu.ptr = first + (SIZE_T)(CBVS + i) * step;
        ID3D12Device_CreateConstantBufferView(o->d, &c, cpu);
    }
    CHECK(committed(o, D3D12_HEAP_TYPE_DEFAULT, &td, D3D12_RESOURCE_STATE_COMMON, &o->stale));
    cpu.ptr = first + (SIZE_T)STALE * step;
    ID3D12Device_CreateShaderResourceView(o->d, o->stale, NULL, cpu);
    RELEASE(o->stale);
    CHECK(committed(o, D3D12_HEAP_TYPE_DEFAULT, &td, D3D12_RESOURCE_STATE_COPY_DEST, &o->texture));
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    CHECK(committed(o, D3D12_HEAP_TYPE_DEFAULT, &td, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &o->image));
    td = texture_desc(128, MIP_LEVELS, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE);
    CHECK(committed(o, D3D12_HEAP_TYPE_DEFAULT, &td, D3D12_RESOURCE_STATE_COPY_DEST, &o->mips));
    for (UINT i = 0; i <= MIP_LEVELS; ++i) {
        ID3D12Resource *const to = i ? o->mips : o->texture;
        const D3D12_RESOURCE_DESC desc = i ? td : texture_desc(16, 1, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_NONE);
        D3D12_TEXTURE_COPY_LOCATION s = {0}, t = {0};
        UINT64 bytes = 0;
        t.pResource = to; t.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; t.SubresourceIndex = i ? i - 1 : 0;
        s.pResource = o->up; s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        ID3D12Device_GetCopyableFootprints(o->d, &desc, t.SubresourceIndex, 1, at, &s.PlacedFootprint, NULL, NULL, &bytes);
        for (UINT64 k = 0; k < bytes / 4; ++k) /* a level has one colour */
            ((uint32_t *)(mapped + s.PlacedFootprint.Offset))[k] = i ? mixed(500 + i) : mixed(9000 + (uint32_t)k);
        at = (UINT)((s.PlacedFootprint.Offset + bytes + 511) & ~(UINT64)511);
        ID3D12GraphicsCommandList_CopyTextureRegion(o->list, &t, 0, 0, 0, &s, NULL);
    }
    transition(o, o->texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    transition(o, o->mips, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    cpu.ptr = first + (SIZE_T)TEXTURE * step; ID3D12Device_CreateShaderResourceView(o->d, o->texture, NULL, cpu);
    cpu.ptr = first + (SIZE_T)MIPS * step; ID3D12Device_CreateShaderResourceView(o->d, o->mips, NULL, cpu);
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.FirstElement = 5; srv.Buffer.NumElements = 64; srv.Buffer.StructureByteStride = 20;
    cpu.ptr = first + (SIZE_T)ITEMS * step; ID3D12Device_CreateShaderResourceView(o->d, o->up, &srv, cpu);
    srv.Format = DXGI_FORMAT_R32_TYPELESS; srv.Buffer.StructureByteStride = 0; srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    srv.Buffer.FirstElement = DATA_AT / 4 + 64;
    cpu.ptr = first + (SIZE_T)RAW * step; ID3D12Device_CreateShaderResourceView(o->d, o->up, &srv, cpu);
    srv.Format = DXGI_FORMAT_R32_UINT; srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE; srv.Buffer.FirstElement = DATA_AT / 4 + 333;
    cpu.ptr = first + (SIZE_T)TYPED * step; ID3D12Device_CreateShaderResourceView(o->d, o->up, &srv, cpu);
    cpu.ptr = first + (SIZE_T)IMAGE * step; ID3D12Device_CreateUnorderedAccessView(o->d, o->image, NULL, NULL, cpu);
    sampler.ptr += sampler_step; /* entry 0 stays unwritten */
    ID3D12Device_CreateSampler(o->d, &point, sampler);
done:
    return hr;
}

/* a cleared target read by a kernel, kernels in a row over one buffer, and the
 * copies, all ordered by enhanced barriers only; the target starts in a layout */
static HRESULT enhanced(next_objects *o, D3D12_CPU_DESCRIPTOR_HANDLE view, D3D12_CPU_DESCRIPTOR_HANDLE target) {
    const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, 0, 0, 1, 1};
    const D3D12_RESOURCE_DESC1 desc = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 16, 16, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, {0}};
    const float colour[4] = {77, 0, 0, 0};
    D3D12_TEXTURE_BARRIER t = {D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
                               D3D12_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, NULL, {0}, D3D12_TEXTURE_BARRIER_FLAG_NONE};
    D3D12_BUFFER_BARRIER b = {D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
                              NULL, 0, UINT64_MAX};
    D3D12_BARRIER_GROUP g[2] = {{D3D12_BARRIER_TYPE_TEXTURE, 1, {0}}, {D3D12_BARRIER_TYPE_BUFFER, 1, {0}}};
    ID3D12Device10 *d10 = NULL;
    ID3D12GraphicsCommandList7 *list = NULL;
    HRESULT hr;
    CHECK(ID3D12Device_QueryInterface(o->d, &IID_ID3D12Device10, (void **)&d10));
    CHECK(ID3D12GraphicsCommandList_QueryInterface(o->list, &IID_ID3D12GraphicsCommandList7, (void **)&list));
    CHECK(ID3D12Device10_CreateCommittedResource3(d10, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_RENDER_TARGET, NULL, NULL, 0, NULL, &IID_ID3D12Resource, (void **)&o->target));
    ID3D12Device_CreateRenderTargetView(o->d, o->target, NULL, target);
    ID3D12Device_CreateShaderResourceView(o->d, o->target, NULL, view);
    t.pResource = o->target; b.pResource = o->result;
    g[0].pTextureBarriers = &t; g[1].pBufferBarriers = &b;
    ID3D12GraphicsCommandList7_ClearRenderTargetView(list, target, colour, 0, NULL);
    ID3D12GraphicsCommandList7_Barrier(list, 1, &g[0]);
    for (int i = 0; i < 4; ++i) {
        if (i) ID3D12GraphicsCommandList7_Barrier(list, 1, &g[1]);
        ID3D12GraphicsCommandList7_Dispatch(list, 1, 1, 1);
    }
    t.SyncBefore = D3D12_BARRIER_SYNC_COMPUTE_SHADING; t.AccessBefore = D3D12_BARRIER_ACCESS_SHADER_RESOURCE; t.LayoutBefore = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    t.SyncAfter = b.SyncAfter = D3D12_BARRIER_SYNC_COPY; t.AccessAfter = b.AccessAfter = D3D12_BARRIER_ACCESS_COPY_SOURCE; t.LayoutAfter = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    ID3D12GraphicsCommandList7_Barrier(list, 2, g);
    copy_target(o, o->target, DXGI_FORMAT_R32_UINT, 16, 256, RESULT);
done:
    RELEASE(list); RELEASE(d10);
    return hr;
}

static HRESULT compute(const char *what, IDXGIAdapter1 *adapter, uint8_t *out) {
    static const D3D12_COMMAND_QUEUE_DESC qd = {0};
    static const UINT constants[8] = {CBVS, TEXTURE, MIPS, ITEMS, RAW, TYPED, IMAGE, 1};
    const int is_tier3 = !strcmp(what, "tier3"), is_barriers = !strcmp(what, "barriers"), is_draw = !strcmp(what, "draw"), is_quads = !strcmp(what, "quads");
    PFN_D3D12_CREATE_DEVICE create = (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(dxv_load(L"d3d12.dll"), "D3D12CreateDevice");
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    next_objects o = {0};
    D3D12_CPU_DESCRIPTOR_HANDLE cpu, sampler, target, h;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    ID3D12DescriptorHeap *heaps[2];
    ID3D12CommandList *lists[1];
    UINT step;
    void *p;
    HRESULT hr = E_NOINTERFACE;
    if (!create) goto done;
    CHECK(create((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&o.d));
    CHECK(supported(&o, !is_tier3 && !is_barriers, is_barriers));
    CHECK(ID3D12Device_CreateCommandQueue(o.d, &qd, &IID_ID3D12CommandQueue, (void **)&o.queue));
    CHECK(ID3D12Device_CreateCommandAllocator(o.d, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&o.allocator));
    CHECK(ID3D12Device_CreateCommandList(o.d, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, o.allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&o.list));
    CHECK(ID3D12Device_CreateFence(o.d, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&o.fence));
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, DESCRIPTORS, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        CHECK(ID3D12Device_CreateDescriptorHeap(o.d, &hd, &IID_ID3D12DescriptorHeap, (void **)&o.views));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER; hd.NumDescriptors = 8;
        CHECK(ID3D12Device_CreateDescriptorHeap(o.d, &hd, &IID_ID3D12DescriptorHeap, (void **)&o.samplers));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        CHECK(ID3D12Device_CreateDescriptorHeap(o.d, &hd, &IID_ID3D12DescriptorHeap, (void **)&o.targets));
    }
    step = ID3D12Device_GetDescriptorHandleIncrementSize(o.d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(o.views, &cpu);
    ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(o.views, &gpu);
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(o.samplers, &sampler);
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(o.targets, &target);
    CHECK(scene(&o, cpu, step, sampler, ID3D12Device_GetDescriptorHandleIncrementSize(o.d, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)));
    CHECK(buffer(&o, D3D12_HEAP_TYPE_DEFAULT, RESULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &o.result));
    CHECK(buffer(&o, D3D12_HEAP_TYPE_READBACK, 2 * RESULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, &o.back));
    CHECK(root_signature(&o, !is_tier3 && !is_barriers));
    CHECK(is_draw ? drawing(&o) : is_tier3 ? kernel(&o, next_tier3, sizeof(next_tier3)) : is_barriers ? kernel(&o, next_barriers, sizeof(next_barriers))
        : is_quads ? kernel(&o, next_quads, sizeof(next_quads)) : !strcmp(what, "row") ? kernel(&o, next_row, sizeof(next_row)) : kernel(&o, next_heap, sizeof(next_heap)));
    heaps[0] = o.views; heaps[1] = o.samplers;
    ID3D12GraphicsCommandList_SetDescriptorHeaps(o.list, 2, heaps);
    ID3D12GraphicsCommandList_SetPipelineState(o.list, o.pso);
    h = cpu; h.ptr += (SIZE_T)(DESCRIPTORS - 1) * step;
    if (is_draw) {
        const D3D12_VIEWPORT vp = {0, 0, TARGET, TARGET, 0, 1};
        const D3D12_RECT all = {0, 0, TARGET, TARGET};
        const D3D12_RESOURCE_DESC td = texture_desc(TARGET, 1, DXGI_FORMAT_R32G32B32A32_UINT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        CHECK(committed(&o, D3D12_HEAP_TYPE_DEFAULT, &td, D3D12_RESOURCE_STATE_RENDER_TARGET, &o.target));
        ID3D12Device_CreateRenderTargetView(o.d, o.target, NULL, target);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(o.list, o.root);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(o.list, 1, 8, constants, 0);
        ID3D12GraphicsCommandList_OMSetRenderTargets(o.list, 1, &target, FALSE, NULL);
        ID3D12GraphicsCommandList_RSSetViewports(o.list, 1, &vp);
        ID3D12GraphicsCommandList_RSSetScissorRects(o.list, 1, &all);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(o.list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_DrawInstanced(o.list, 3, 1, 0, 0);
        transition(&o, o.target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        copy_target(&o, o.target, DXGI_FORMAT_R32G32B32A32_UINT, TARGET, TARGET * 16, RESULT);
    } else {
        D3D12_GPU_DESCRIPTOR_HANDLE cbvs = gpu, last = gpu;
        cbvs.ptr += (UINT64)CBVS * step; last.ptr += (UINT64)(DESCRIPTORS - 1) * step;
        ID3D12GraphicsCommandList_SetComputeRootSignature(o.list, o.root);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(o.list, 0, ID3D12Resource_GetGPUVirtualAddress(o.result));
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(o.list, 1, 8, constants, 0);
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(o.list, 2, cbvs);
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(o.list, 3, last);
        if (is_barriers) CHECK(enhanced(&o, h, target));
        else {
            ID3D12GraphicsCommandList_Dispatch(o.list, is_quads || !strcmp(what, "row") ? 7 : 1, 1, 1);
            transition(&o, o.result, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(&o, o.image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            copy_target(&o, o.image, DXGI_FORMAT_R32_UINT, 16, 256, RESULT);
        }
        ID3D12GraphicsCommandList_CopyBufferRegion(o.list, o.back, 0, o.result, 0, RESULT);
    }
    CHECK(ID3D12GraphicsCommandList_Close(o.list));
    lists[0] = (ID3D12CommandList *)o.list;
    ID3D12CommandQueue_ExecuteCommandLists(o.queue, 1, lists);
    CHECK(ID3D12CommandQueue_Signal(o.queue, o.fence, 1));
    CHECK(ID3D12Fence_SetEventOnCompletion(o.fence, 1, event));
    if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0) { hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT); goto done; }
    CHECK(ID3D12Device_GetDeviceRemovedReason(o.d));
    CHECK(ID3D12Resource_Map(o.back, 0, NULL, &p));
    memcpy(out, p, 2 * RESULT);
done:
    RELEASE(o.stale); RELEASE(o.target); RELEASE(o.image); RELEASE(o.mips); RELEASE(o.texture); RELEASE(o.back); RELEASE(o.result); RELEASE(o.up);
    RELEASE(o.targets); RELEASE(o.samplers); RELEASE(o.views); RELEASE(o.pso); RELEASE(o.root); RELEASE(o.fence); RELEASE(o.list); RELEASE(o.allocator);
    RELEASE(o.queue); RELEASE(o.d);
    CloseHandle(event);
    return hr;
}

HRESULT dxv_next(dxv_context *x) {
    typedef HRESULT (WINAPI *create_factory)(REFIID, void **);
    static uint32_t results[2][2 * RESULT / 4];
    const char *what = strrchr(x->c->name, '-') + 1;
    create_factory create = (create_factory)(void *)GetProcAddress(dxv_load(L"dxgi.dll"), "CreateDXGIFactory1");
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter1 *adapter[2] = {NULL, NULL};
    DXGI_ADAPTER_DESC1 desc;
    char name[128];
    unsigned wrong = 0, first = 0, used = 0;
    HRESULT hr = E_NOINTERFACE;
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    SetEnvironmentVariableA("APPLE_AGX_D3D12_DDI", "0094");
    SetEnvironmentVariableA("APPLE_AGX_D3D12_SM66", "1");
    if (!create) goto done;
    CHECK(create(&IID_IDXGIFactory4, (void **)&factory));
    CHECK(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter[0]));
    CHECK(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void **)&adapter[1]));
    CHECK(IDXGIAdapter1_GetDesc1(adapter[0], &desc));
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
    dxv_adapter(x, name, desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
    for (int warp = 0; warp < 2; ++warp) {
        dxv_stage_set(x, warp ? DXV_STAGE_CHECK : DXV_STAGE_DRAW);
        hr = compute(what, adapter[warp], (uint8_t *)results[warp]);
        if (FAILED(hr)) {
            snprintf(x->s->tiles, sizeof(x->s->tiles), "%s%s-hr=0x%08lx", warp ? "reference" : "hardware", hr == DXGI_ERROR_UNSUPPORTED ? "-does-not-report-it" : "", (unsigned long)hr);
            if (warp) hr = S_OK; /* no statement about the hardware */
            goto done;
        }
    }
    for (unsigned i = 0; i < 2 * RESULT / 4; ++i) {
        used += results[1][i] != 0;
        if (results[0][i] != results[1][i] && !wrong++) first = i;
    }
    snprintf(x->s->tiles, sizeof(x->s->tiles), "%s: %u of %u words differ", what, wrong, used);
    if (wrong) {
        const size_t at = strlen(x->s->tiles);
        snprintf(x->s->tiles + at, sizeof(x->s->tiles) - at, ", first %u: 0x%08x instead of 0x%08x", first, results[0][first], results[1][first]);
    }
    x->s->compared = wrong ? 2 : used >= 64 ? 1 : 0;
done:
    RELEASE(adapter[0]); RELEASE(adapter[1]); RELEASE(factory);
    return hr;
}
