#ifndef AGX_D3D12_PROBE_MSABI_H
#define AGX_D3D12_PROBE_MSABI_H
/* Named steps, each on a fresh device; HLSL in agx_d3d12_probe_msabi.hlsl. They read the three AGX instruction
 * fields that a signed enum bit-field spoils (clang-cl, MSVC ABI; EXP1848/1849 found the gather one):
 *   GATHER    all four components of a 4x4 float4 texture: plain, constant offset, run-time offset, four offsets;
 *             the compare variant plain and with both offsets.
 *   MSARRAY   Load of every sample of every pixel of both slices of a 4x 2D MS array, and its GetDimensions.
 *   CENTROID  4x target, a vertical edge at x = 4.3: in pixel 4 only the sample at 4.125 is covered, so a centroid
 *             input must lie in [4, 4.3] while the plain one is extrapolated to the centre 4.5. Pixels 0 to 3 only bound
 *             it: WARP gives some covered pixels two centroids, as if the clipped triangle had an inner edge (not proven). */
#include "agx_d3d12_probe_msabi_cs_gather.h"
#include "agx_d3d12_probe_msabi_cs_msarray.h"
#include "agx_d3d12_probe_msabi_vs_full.h"
#include "agx_d3d12_probe_msabi_vs_edge.h"
#include "agx_d3d12_probe_msabi_ps_sample.h"
#include "agx_d3d12_probe_msabi_ps_edge.h"
enum { MSABI_GATHER, MSABI_MSARRAY, MSABI_CENTROID };
#define MSABI_FORMAT DXGI_FORMAT_R16G16B16A16_FLOAT

static float msabi_color(int x, int y, unsigned c) { return (float)(x + 4 * y + 1 + 16 * (int)c); }
static float msabi_depth(int x, int y) { return (float)(x + 4 * y) / 16.0f; }
static int msabi_clamp(int v) { return v < 0 ? 0 : v > 3 ? 3 : v; }
/* 19 results of four floats, as Direct3D orders a gather: (0,1) (1,1) (1,0) (0,0) of the footprint */
static void msabi_gather_expected(float *e, const int moved[2], float reference) {
    static const int corner[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}}, four[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (unsigned r = 0; r < 19; ++r)
        for (unsigned k = 0; k < 4; ++k) {
            const unsigned kind = r < 16 ? r / 4 : r - 16;
            const int *offset = kind == 1 ? four[1] : kind == 2 ? moved : kind == 3 ? four[k] : NULL; /* four: one per texel */
            int x = 1 + corner[k][0] + (offset ? offset[0] : 0), y = 1 + corner[k][1] + (offset ? offset[1] : 0);
            x = msabi_clamp(x); y = msabi_clamp(y);
            e[r * 4 + k] = r < 16 ? msabi_color(x, y, r % 4) : reference <= msabi_depth(x, y) ? 1.0f : 0.0f;
        }
}
static HRESULT msabi_texture(ID3D12Device *device, DXGI_FORMAT format, UINT size, UINT slices, UINT samples, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {0};
    D3D12_CLEAR_VALUE clear = {MSABI_FORMAT};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size; desc.Height = size; desc.DepthOrArraySize = (UINT16)slices; desc.MipLevels = 1;
    desc.Format = format; desc.SampleDesc.Count = samples;
    if (samples > 1) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
        samples > 1 ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST, samples > 1 ? &clear : NULL,
        &IID_ID3D12Resource, (void **)out);
}
static int msabi_step(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base, int mode) {
    static const char *const names[3] = {"GATHER", "MSARRAY", "CENTROID"};
    const char *const name = names[mode];
    const struct { int moved[2]; float reference; UINT slice; } constants = {{-1, 1}, 6.5f / 16.0f, 0};
    ID3D12Resource *texture[2] = {NULL, NULL}, *upload = NULL, *output = NULL, *readback = NULL;
    ID3D12DescriptorHeap *views = NULL, *targets = NULL;
    ID3D12RootSignature *root = NULL;
    ID3D12PipelineState *compute = NULL, *draw = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3DBlob *blob = NULL, *errors = NULL;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = {0}, rtv = {0};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = {0};
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality = {MSABI_FORMAT, 4};
    UINT rtv_step = 0;
    unsigned bad = ~0u;
    float *got = NULL;
    HRESULT hr;
    readback = committed_buffer(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    output = uav_buffer(device);
    hr = readback && output ? S_OK : E_FAIL;
    if (mode == MSABI_GATHER) {
        unsigned char *bytes = NULL;
        upload = committed_buffer(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!upload) hr = E_FAIL;
        if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(upload, 0, NULL, (void **)&bytes);
        if (SUCCEEDED(hr)) {
            for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
                for (unsigned c = 0; c < 4; ++c) ((float *)(bytes + y * 256))[x * 4 + c] = msabi_color(x, y, c);
                ((float *)(bytes + 1024 + y * 256))[x] = msabi_depth(x, y);
            }
            ID3D12Resource_Unmap(upload, 0, NULL);
        }
        if (SUCCEEDED(hr)) hr = msabi_texture(device, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 1, 1, &texture[0]);
        if (SUCCEEDED(hr)) hr = msabi_texture(device, DXGI_FORMAT_R32_FLOAT, 4, 1, 1, &texture[1]);
    } else {
        if (SUCCEEDED(hr)) hr = ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &quality, sizeof(quality));
        if (SUCCEEDED(hr) && !quality.NumQualityLevels) hr = E_NOTIMPL;
        if (SUCCEEDED(hr)) hr = msabi_texture(device, MSABI_FORMAT, 8, 2, 4, &texture[0]);
    }
    if (SUCCEEDED(hr)) {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        hr = ID3D12Device_CreateDescriptorHeap(device, &desc, &IID_ID3D12DescriptorHeap, (void **)&views);
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateDescriptorHeap(device, &desc, &IID_ID3D12DescriptorHeap, (void **)&targets);
    }
    if (SUCCEEDED(hr)) {
        const UINT step = ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        rtv_step = ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(views, &cpu);
        ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(views, &gpu);
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(targets, &rtv);
        for (unsigned i = 0; i < 2; ++i) {
            const D3D12_CPU_DESCRIPTOR_HANDLE at = {cpu.ptr + i * step};
            if (mode == MSABI_GATHER) ID3D12Device_CreateShaderResourceView(device, texture[i], NULL, at);
            else {
                D3D12_SHADER_RESOURCE_VIEW_DESC view = {MSABI_FORMAT, D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY,
                                                        D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
                D3D12_RENDER_TARGET_VIEW_DESC target = {MSABI_FORMAT, D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY};
                const D3D12_CPU_DESCRIPTOR_HANDLE slice = {rtv.ptr + i * rtv_step};
                view.Texture2DMSArray.ArraySize = 2;
                ID3D12Device_CreateShaderResourceView(device, texture[0], &view, at);
                target.Texture2DMSArray.FirstArraySlice = i;
                target.Texture2DMSArray.ArraySize = 1;
                ID3D12Device_CreateRenderTargetView(device, texture[0], &target, slice);
            }
        }
    }
    if (SUCCEEDED(hr)) {
        D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_ROOT_PARAMETER parameters[3] = {{D3D12_ROOT_PARAMETER_TYPE_UAV}, {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE},
                                              {D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}};
        D3D12_STATIC_SAMPLER_DESC samplers[2] = {{D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 0, 1, D3D12_COMPARISON_FUNC_NEVER,
            D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK, 0, D3D12_FLOAT32_MAX, 0, 0, D3D12_SHADER_VISIBILITY_ALL}};
        D3D12_ROOT_SIGNATURE_DESC desc = {3, parameters, 2, samplers};
        parameters[1].DescriptorTable.NumDescriptorRanges = 1;
        parameters[1].DescriptorTable.pDescriptorRanges = &range;
        parameters[2].Constants.Num32BitValues = 4;
        samplers[1] = samplers[0];
        samplers[1].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        samplers[1].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        samplers[1].ShaderRegister = 1;
        hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
            ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&root);
    }
    if (SUCCEEDED(hr)) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {0};
        desc.pRootSignature = root;
        desc.CS.pShaderBytecode = mode == MSABI_GATHER ? (const void *)g_agx_d3d12_probe_msabi_cs_gather : (const void *)g_agx_d3d12_probe_msabi_cs_msarray;
        desc.CS.BytecodeLength = mode == MSABI_GATHER ? sizeof(g_agx_d3d12_probe_msabi_cs_gather) : sizeof(g_agx_d3d12_probe_msabi_cs_msarray);
        hr = ID3D12Device_CreateComputePipelineState(device, &desc, &IID_ID3D12PipelineState, (void **)&compute);
    }
    if (SUCCEEDED(hr) && mode != MSABI_GATHER) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {0};
        const int edge = mode == MSABI_CENTROID;
        desc.pRootSignature = root;
        desc.VS.pShaderBytecode = edge ? (const void *)g_agx_d3d12_probe_msabi_vs_edge : (const void *)g_agx_d3d12_probe_msabi_vs_full;
        desc.VS.BytecodeLength = edge ? sizeof(g_agx_d3d12_probe_msabi_vs_edge) : sizeof(g_agx_d3d12_probe_msabi_vs_full);
        desc.PS.pShaderBytecode = edge ? (const void *)g_agx_d3d12_probe_msabi_ps_edge : (const void *)g_agx_d3d12_probe_msabi_ps_sample;
        desc.PS.BytecodeLength = edge ? sizeof(g_agx_d3d12_probe_msabi_ps_edge) : sizeof(g_agx_d3d12_probe_msabi_ps_sample);
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = ~0u;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = MSABI_FORMAT;
        desc.SampleDesc.Count = 4;
        hr = ID3D12Device_CreateGraphicsPipelineState(device, &desc, &IID_ID3D12PipelineState, (void **)&draw);
    }
    printf("%s resources/root/PSO hr=0x%08lx\n", name, (unsigned long)hr);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&allocator);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                                           &IID_ID3D12GraphicsCommandList, (void **)&list);
    if (SUCCEEDED(hr)) {
        for (unsigned i = 0; i < 2; ++i) {
            if (mode == MSABI_GATHER) {
                D3D12_TEXTURE_COPY_LOCATION to = {texture[i], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                D3D12_TEXTURE_COPY_LOCATION from = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
                from.PlacedFootprint.Offset = i * 1024;
                from.PlacedFootprint.Footprint.Format = i ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
                from.PlacedFootprint.Footprint.Width = 4;
                from.PlacedFootprint.Footprint.Height = 4;
                from.PlacedFootprint.Footprint.Depth = 1;
                from.PlacedFootprint.Footprint.RowPitch = 256;
                ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
                transition(list, texture[i], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            } else {
                const FLOAT black[4] = {0, 0, 0, 0};
                const D3D12_VIEWPORT viewport = {0, 0, 8, 8, 0, 1};
                const D3D12_RECT scissor = {0, 0, 8, 8};
                const D3D12_CPU_DESCRIPTOR_HANDLE target = {rtv.ptr + i * rtv_step};
                ID3D12GraphicsCommandList_ClearRenderTargetView(list, target, black, 0, NULL);
                if (mode == MSABI_CENTROID && !i) continue; /* slice 0 stays clear */
                ID3D12GraphicsCommandList_SetPipelineState(list, draw);
                ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
                ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(list, 2, 1, &i, 3);
                ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &target, FALSE, NULL);
                ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
                ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
                ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
            }
        }
        if (mode != MSABI_GATHER) transition(list, texture[0], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12GraphicsCommandList_SetPipelineState(list, compute);
        ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &views);
        ID3D12GraphicsCommandList_SetComputeRootSignature(list, root);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, 0, ID3D12Resource_GetGPUVirtualAddress(output));
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(list, 1, gpu);
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(list, 2, 4, &constants, 0);
        ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
        transition(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, 0, output, 0, 65536);
        hr = run_list(queue, fence, list, base + 1, name);
    }
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(readback, 0, NULL, (void **)&got);
    if (SUCCEEDED(hr) && mode == MSABI_GATHER) {
        float expected[19 * 4];
        msabi_gather_expected(expected, constants.moved, constants.reference);
        bad = 0;
        for (unsigned r = 0; r < 19; ++r) {
            const float *g = got + r * 4, *e = expected + r * 4;
            const int wrong = memcmp(g, e, 16) != 0;
            bad += wrong;
            if (wrong) printf("GATHER o[%u] = %g %g %g %g expected %g %g %g %g\n", r, g[0], g[1], g[2], g[3], e[0], e[1], e[2], e[3]);
        }
    } else if (SUCCEEDED(hr)) {
        bad = got[0] != 8 || got[1] != 8 || got[2] != 2 || got[3] != 4;
        printf("%s dimensions %g x %g x %g samples %g\n", name, got[0], got[1], got[2], got[3]);
        for (unsigned i = 0, told = 0; i < 2 * 8 * 8 * 4; ++i) {
            const unsigned s = i % 4, x = i / 4 % 8, y = i / 32 % 8, slice = i / 256;
            const float *g = got + 4 + i * 4;
            int ok;
            if (mode == MSABI_MSARRAY) ok = g[0] == x && g[1] == y && g[2] == slice && g[3] == s + 1;
            else if (!slice || x > 4 || (x == 4 && s != 2)) ok = !g[0] && !g[1] && !g[2] && !g[3];
            else if (x == 4) ok = g[0] >= 4.0f && g[0] <= 4.3f + 1 / 64.0f && fabsf(g[1] - 4.5f) <= 1 / 64.0f && g[3] == 1;
            else ok = g[0] >= x && g[0] <= x + 1 && fabsf(g[1] - (x + 0.5f)) <= 1 / 64.0f && g[3] == 1;
            bad += !ok;
            if ((!ok && told++ < 8) || (mode == MSABI_CENTROID && slice && x == 4 && !y && s == 2))
                printf("%s slice %u (%u,%u) sample %u = %g %g %g %g %s\n", name, slice, x, y, s, g[0], g[1], g[2], g[3], ok ? "ok" : "WRONG");
        }
    }
    if (got) ID3D12Resource_Unmap(readback, 0, NULL);
    printf("AGX_D3D12_%s: %s hr=0x%08lx bad=%u\n", name, SUCCEEDED(hr) && !bad ? "PASS" : "FAIL", (unsigned long)hr, bad);
    if (list) ID3D12GraphicsCommandList_Release(list);
    if (allocator) ID3D12CommandAllocator_Release(allocator);
    if (draw) ID3D12PipelineState_Release(draw);
    if (compute) ID3D12PipelineState_Release(compute);
    if (root) ID3D12RootSignature_Release(root);
    if (blob) ID3D10Blob_Release(blob);
    if (errors) ID3D10Blob_Release(errors);
    if (views) ID3D12DescriptorHeap_Release(views);
    if (targets) ID3D12DescriptorHeap_Release(targets);
    for (unsigned i = 0; i < 2; ++i) if (texture[i]) ID3D12Resource_Release(texture[i]);
    if (upload) ID3D12Resource_Release(upload);
    if (output) ID3D12Resource_Release(output);
    if (readback) ID3D12Resource_Release(readback);
    return !(SUCCEEDED(hr) && !bad);
}
static int step_gather(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return msabi_step(d, q, f, b, MSABI_GATHER); }
static int step_msarray(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return msabi_step(d, q, f, b, MSABI_MSARRAY); }
static int step_centroid(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) { return msabi_step(d, q, f, b, MSABI_CENTROID); }
#endif
