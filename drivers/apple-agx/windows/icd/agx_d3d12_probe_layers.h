#ifndef AGX_D3D12_PROBE_LAYERS_H
#define AGX_D3D12_PROBE_LAYERS_H
/* Named steps, each on a fresh device, built on the N3124 helpers. One render of several layers, the layer chosen by a geometry
 * shader, so none needs VPAndRTArrayIndexFromAnyShaderFeedingRasterizer. On AGX they need APPLE_AGX_LAYERED_RENDER=1; without
 * it the driver drops the layered pass: the step FAILs with device=0x00000000 (the pass is empty, the device lives).
 *   GSLAYER2  2 layers, 40 x 24, colour. The smallest layered render there is.
 *   GSLAYER   6 layers: one triangle to one layer, one triangle to all six, and a view of slices 2..4 of eight.
 *   GSLAYERM  6 layers, 4 samples, each slice resolved.
 *   GSLAYERX  2048 layers of 32 x 32, the most Direct3D allows.
 *   GSLAYERP  6 layers of 512 x 512 with 240,000 triangles: heap growth and partial renders.
 *   GSLAYERD  a depth and stencil cube, 6 faces of 64 x 64, no colour: depth test and stencil count per face, both planes read
 *             back, then every texel sampled through a TextureCube, plain and with a comparison.
 *   D16READ   one layer: D16_UNORM, 40 x 24, 2 slices, written by a pixel shader and read back.
 * Every pixel of every slice is compared exactly with the value computed on the CPU (depth of GSLAYERD: 2^-22). */
#include "agx_d3d12_probe_layers_code.h"
#define LAY_CODE(name) {{g_layers_##name, sizeof(g_layers_##name)}, {g_layers_##name##_bc, sizeof(g_layers_##name##_bc)}}
enum { LAY_CLEAR = 9 };
static const N24Code lay_vs[2] = LAY_CODE(vs_corner), lay_whole[2] = LAY_CODE(vs_whole), lay_select[2] = LAY_CODE(gs_select),
                     lay_all[2] = LAY_CODE(gs_all), lay_depth[2] = LAY_CODE(gs_depth), lay_uint[2] = LAY_CODE(ps_uint),
                     lay_unorm[2] = LAY_CODE(ps_unorm), lay_d16[2] = LAY_CODE(ps_d16), lay_cube[2] = LAY_CODE(cs_cube);

/* records the copy of subresources [first, first + count), all of one size, into one readback buffer */
typedef struct { N24Read read; UINT64 stride; } LayRead;
static LayRead lay_copy_out(N24 *t, const N24Texture *texture, UINT first, UINT count) {
    LayRead out = {0};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT at = {0};
    UINT64 bytes = 0;
    if (FAILED(t->hr)) return out;
    ID3D12Device_GetCopyableFootprints(t->device, &texture->desc, first, 1, 0, &at, NULL, NULL, &bytes);
    out.stride = (bytes + 511) & ~511ull;
    out.read.pitch = at.Footprint.RowPitch;
    out.read.bytes = out.stride * count;
    out.read.buffer = n24_buffer(t, D3D12_HEAP_TYPE_READBACK, out.read.bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    for (UINT s = 0; out.read.buffer && s < count; ++s) {
        D3D12_TEXTURE_COPY_LOCATION from = {0}, to = {0};
        from.pResource = texture->resource; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; from.SubresourceIndex = first + s;
        to.pResource = out.read.buffer; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = at;
        to.PlacedFootprint.Offset = out.stride * s;
        ID3D12GraphicsCommandList_CopyTextureRegion(t->list, &to, 0, 0, 0, &from, NULL);
    }
    return out;
}
static const unsigned char *lay_at(const LayRead *read, UINT slice, UINT x, UINT y, UINT texel) {
    return read->read.data + read->stride * slice + (SIZE_T)y * read->read.pitch + x * texel;
}
static int lay_inside(UINT layer, UINT x, UINT y, UINT width, UINT height) {
    return x < 4 + 4 * (layer % (width / 4 - 1)) && y < 4 + 4 * (layer % (height / 4 - 1));
}

/* one colour case: `slices` slices, the view shows [first, first + layers) */
typedef struct { const char *name; UINT width, height, slices, first, layers, samples, instances; int all; } LayCase;
static void lay_color(N24 *t, unsigned *bad, ID3D12RootSignature *root, const LayCase *c, UINT f) {
    const DXGI_FORMAT format = c->samples > 1 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UINT;
    const float unit = c->samples > 1 ? 255.0f : 1.0f;
    const FLOAT clear[4] = {LAY_CLEAR / unit, LAY_CLEAR / unit, LAY_CLEAR / unit, LAY_CLEAR / unit};
    const UINT constants[4] = {c->layers, c->width, c->height, 0};
    const D3D12_CLEAR_VALUE optimized = {format, {{clear[0], clear[1], clear[2], clear[3]}}};
    const N24Texture target = n24_texture(t, format, c->width, c->height, c->slices, 1, c->samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, &optimized);
    N24Texture source = target;
    ID3D12DescriptorHeap *heap = n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[2];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, lay_vs[f], c->samples > 1 ? lay_unorm[f] : lay_uint[f]);
    LayRead read;
    if (c->samples > 1)
        source = n24_texture(t, format, c->width, c->height, c->slices, 1, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_RESOLVE_DEST, NULL);
    for (UINT v = 0; v < 2; ++v) { /* 0: all slices, for the clear; 1: the slices of the draw */
        D3D12_RENDER_TARGET_VIEW_DESC view = {0};
        const UINT first = v ? c->first : 0, count = v ? c->layers : c->slices;
        rtv[v] = n24_handle(t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, v);
        view.Format = format;
        if (c->samples > 1) {
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
            view.Texture2DMSArray.FirstArraySlice = first; view.Texture2DMSArray.ArraySize = count;
        } else {
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            view.Texture2DArray.FirstArraySlice = first; view.Texture2DArray.ArraySize = count;
        }
        if (SUCCEEDED(t->hr)) ID3D12Device_CreateRenderTargetView(t->device, target.resource, &view, rtv[v]);
    }
    desc.GS.pShaderBytecode = c->all ? lay_all[f].code : lay_select[f].code;
    desc.GS.BytecodeLength = c->all ? lay_all[f].bytes : lay_select[f].bytes;
    desc.RTVFormats[0] = format;
    desc.SampleDesc.Count = c->samples;
    desc.RasterizerState.MultisampleEnable = c->samples > 1;
    ID3D12PipelineState *pso = n24_graphics(t, &desc, f ? "dxbc pipeline" : "dxil pipeline");
    if (!n24_begin(t)) return;
    ID3D12GraphicsCommandList_ClearRenderTargetView(t->list, rtv[0], clear, 0, NULL);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(t->list, root);
    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t->list, 0, 4, constants, 0);
    ID3D12GraphicsCommandList_SetPipelineState(t->list, pso);
    ID3D12GraphicsCommandList_OMSetRenderTargets(t->list, 1, &rtv[1], FALSE, NULL);
    n24_viewport(t->list, c->width, c->height);
    ID3D12GraphicsCommandList_DrawInstanced(t->list, 6, c->instances, 0, 0);
    if (c->samples > 1) {
        transition(t->list, target.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        for (UINT s = 0; s < c->slices; ++s)
            ID3D12GraphicsCommandList_ResolveSubresource(t->list, source.resource, s, target.resource, s, format);
        transition(t->list, source.resource, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    } else transition(t->list, target.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    read = lay_copy_out(t, &source, 0, c->slices);
    if (!n24_run(t) || !n24_map(t, &read.read)) return;
    for (UINT s = 0; s < c->slices; ++s) {
        const UINT layer = s - c->first; /* of the view; wraps for a slice in front of it */
        UINT inst = c->instances - 1;    /* the last one drawn wins */
        if (!c->all) for (inst = 0; inst < c->instances && (inst * 5 + 1) % c->layers != layer; ++inst) {}
        for (UINT y = 0; y < c->height; ++y)
            for (UINT x = 0; x < c->width; ++x) {
                UINT got, want = LAY_CLEAR * 0x01010101u;
                if (layer < c->layers && inst < c->instances && lay_inside(layer, x, y, c->width, c->height))
                    want = (layer & 255) | (layer >> 8 | 0x40) << 8 | ((x + 3 * y + 7 * inst) & 255) << 16 | 0xAA000000u;
                if (g_plant && s == c->slices - 1 && x == 2 && y == 3) want ^= 0x100u;
                memcpy(&got, lay_at(&read, s, x, y, 4), 4);
                if (got != want) n24_wrong(t, bad, c->name, n24_flavour[f], s, x, y, got, want);
            }
    }
    ID3D12Resource_Unmap(read.read.buffer, 0, NULL);
    printf("N3124 %s %s %s: %u slices checked, wrong so far %u\n", t->step, n24_flavour[f], c->name, c->slices, *bad);
}
static int lay_color_step(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base, const char *step,
                          const LayCase *cases, UINT count) {
    unsigned bad = 0;
    N24 t;
    n24_open(&t, step, device, queue, fence, base);
    ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
    for (UINT f = 0; f < 2; ++f)
        for (UINT i = 0; i < count && SUCCEEDED(t.hr); ++i) lay_color(&t, &bad, root, &cases[i], f);
    return n24_close(&t, bad);
}
static int lay_two(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) {
    static const LayCase c[] = {{"2 layers", 40, 24, 2, 0, 2, 1, 2, 0}};
    return lay_color_step(d, q, f, b, "GSLAYER2", c, 1);
}
static int lay_six(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) {
    static const LayCase c[] = {{"6 layers, one each", 40, 24, 6, 0, 6, 1, 6, 0}, {"6 layers, all at once", 200, 120, 6, 0, 6, 1, 3, 1},
                                {"slices 2 to 4 of 8", 40, 24, 8, 2, 3, 1, 3, 0}};
    return lay_color_step(d, q, f, b, "GSLAYER", c, 3);
}
static int lay_samples(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) {
    static const LayCase c[] = {{"6 layers, 4 samples", 40, 24, 6, 0, 6, 4, 6, 0}};
    return lay_color_step(d, q, f, b, "GSLAYERM", c, 1);
}
static int lay_most(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) {
    static const LayCase c[] = {{"2048 layers", 32, 32, 2048, 0, 2048, 1, 2048, 0}};
    return lay_color_step(d, q, f, b, "GSLAYERX", c, 1);
}
static int lay_partial(ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 b) {
    static const LayCase c[] = {{"240000 triangles", 512, 512, 6, 0, 6, 1, 20000, 1}};
    return lay_color_step(d, q, f, b, "GSLAYERP", c, 1);
}

/* constants b0, UAV u0, a table with t0, samplers s0 (nearest) and s1 (nearest, less-equal) */
static ID3D12RootSignature *lay_cube_root(N24 *t) {
    const D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER p[3] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_UAV},
                                 {D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE}};
    D3D12_STATIC_SAMPLER_DESC samplers[2] = {{D3D12_FILTER_MIN_MAG_MIP_POINT}, {D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT}};
    const D3D12_ROOT_SIGNATURE_DESC desc = {3, p, 2, samplers};
    ID3DBlob *blob = NULL, *errors = NULL;
    ID3D12RootSignature *root = NULL;
    p[0].Constants.Num32BitValues = 4;
    p[2].DescriptorTable.NumDescriptorRanges = 1;
    p[2].DescriptorTable.pDescriptorRanges = &range;
    for (UINT s = 0; s < 2; ++s) {
        samplers[s].AddressU = samplers[s].AddressV = samplers[s].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[s].ComparisonFunc = s ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_NEVER;
        samplers[s].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[s].ShaderRegister = s;
    }
    if (FAILED(t->hr)) return NULL;
    if (n24_ok(t, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors), "serialize cube root signature"))
        (void)n24_ok(t, ID3D12Device_CreateRootSignature(t->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                                         &IID_ID3D12RootSignature, (void **)&root), "create cube root signature");
    n24_keep(t, blob); n24_keep(t, errors); n24_keep(t, root);
    return root;
}
static void lay_slice_dsv(N24 *t, const N24Texture *texture, DXGI_FORMAT format, UINT first, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dsv) {
    D3D12_DEPTH_STENCIL_VIEW_DESC view = {0};
    view.Format = format; view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.FirstArraySlice = first; view.Texture2DArray.ArraySize = count;
    if (SUCCEEDED(t->hr)) ID3D12Device_CreateDepthStencilView(t->device, texture->resource, &view, dsv);
}
static int lay_near(float got, float want) { return got - want <= 0x1p-22f && want - got <= 0x1p-22f; }
static UINT lay_bits(float value) { UINT word; memcpy(&word, &value, 4); return word; }
static int lay_cube_step(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    enum { N = 64, STENCIL = 3 };
    const UINT constants[4] = {6, N, N, 0};
    unsigned bad = 0;
    N24 t;
    n24_open(&t, "GSLAYERD", device, queue, fence, base);
    ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS), *cube_root = lay_cube_root(&t);
    for (UINT f = 0; f < 2; ++f) {
        const D3D12_CLEAR_VALUE clear = {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, {.DepthStencil = {1.0f, STENCIL}}};
        const N24Texture target = n24_texture(&t, DXGI_FORMAT_R32G8X24_TYPELESS, N, N, 6, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                              D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear);
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = n24_handle(&t, n24_heap(&t, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 0);
        const N24Code none = {NULL, 0};
        const UINT64 bytes = 6 * N * N * 8;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, lay_vs[f], none);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, D3D12_SRV_DIMENSION_TEXTURECUBE, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
        N24Read sampled = {0};
        LayRead plane[2];
        lay_slice_dsv(&t, &target, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 0, 6, dsv);
        desc.GS.pShaderBytecode = lay_depth[f].code; desc.GS.BytecodeLength = lay_depth[f].bytes;
        desc.NumRenderTargets = 0; desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN; desc.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        desc.DepthStencilState.DepthEnable = desc.DepthStencilState.StencilEnable = TRUE;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        desc.DepthStencilState.FrontFace.StencilPassOp = desc.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_INCR_SAT;
        desc.DepthStencilState.BackFace = desc.DepthStencilState.FrontFace;
        ID3D12PipelineState *pso = n24_graphics(&t, &desc, f ? "dxbc pipeline" : "dxil pipeline");
        ID3D12PipelineState *sample = n24_compute(&t, cube_root, lay_cube[f], f ? "dxbc cube shader" : "dxil cube shader");
        ID3D12DescriptorHeap *views = n24_heap(&t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1);
        ID3D12Resource *output = n24_buffer(&t, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        sampled.buffer = n24_buffer(&t, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        sampled.bytes = bytes;
        srv.TextureCube.MipLevels = 1;
        if (!n24_begin(&t)) break;
        ID3D12Device_CreateShaderResourceView(t.device, target.resource, &srv, n24_handle(&t, views, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 0));
        ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, STENCIL, 0, NULL);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, pso);
        ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 0, NULL, FALSE, &dsv);
        n24_viewport(t.list, N, N);
        ID3D12GraphicsCommandList_DrawInstanced(t.list, 6, 6, 0, 0);
        transition(t.list, target.resource, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        plane[0] = lay_copy_out(&t, &target, 0, 6);
        plane[1] = lay_copy_out(&t, &target, 6, 6);
        transition(t.list, target.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (SUCCEEDED(t.hr)) {
            D3D12_GPU_DESCRIPTOR_HANDLE table;
            ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(views, &table);
            ID3D12GraphicsCommandList_SetDescriptorHeaps(t.list, 1, &views);
            ID3D12GraphicsCommandList_SetComputeRootSignature(t.list, cube_root);
            ID3D12GraphicsCommandList_SetPipelineState(t.list, sample);
            ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(t.list, 0, 4, constants, 0);
            ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(t.list, 1, ID3D12Resource_GetGPUVirtualAddress(output));
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(t.list, 2, table);
            ID3D12GraphicsCommandList_Dispatch(t.list, N / 8, N / 8, 1);
            transition(t.list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            ID3D12GraphicsCommandList_CopyBufferRegion(t.list, sampled.buffer, 0, output, 0, bytes);
        }
        if (!n24_run(&t) || !n24_map(&t, &plane[0].read) || !n24_map(&t, &plane[1].read) || !n24_map(&t, &sampled)) break;
        for (UINT s = 0; s < 6; ++s) {
            float nearest = 1.0f;
            for (UINT i = 0; i <= s; ++i) {
                const float z = ((i * 3 + s) % 7 + 1) / 16.0f;
                if (z < nearest) nearest = z;
            }
            for (UINT y = 0; y < N; ++y)
                for (UINT x = 0; x < N; ++x) {
                    const int inside = lay_inside(s, x, y, N, N);
                    float want = inside ? nearest : 1.0f, got[3];
                    UINT count = STENCIL + (inside ? s + 1 : 0);
                    const UINT stencil = *lay_at(&plane[1], s, x, y, 1);
                    if (g_plant && s == 5 && x == 2 && y == 3) count ^= 0x40;
                    memcpy(&got[0], lay_at(&plane[0], s, x, y, 4), 4);
                    memcpy(&got[1], sampled.data + ((s * N + y) * N + x) * 8, 8);
                    if (!lay_near(got[0], want)) n24_wrong(&t, &bad, "depth plane", n24_flavour[f], s, x, y, lay_bits(got[0]), lay_bits(want));
                    if (stencil != count) n24_wrong(&t, &bad, "stencil plane", n24_flavour[f], s, x, y, stencil, count);
                    if (!lay_near(got[1], want)) n24_wrong(&t, &bad, "cube sample", n24_flavour[f], s, x, y, lay_bits(got[1]), lay_bits(want));
                    if (got[2] != (0.3f <= want ? 1.0f : 0.0f))
                        n24_wrong(&t, &bad, "cube comparison", n24_flavour[f], s, x, y, lay_bits(got[2]), lay_bits(0.3f <= want ? 1.0f : 0.0f));
                }
        }
        printf("N3124 GSLAYERD %s: 6 faces checked, wrong so far %u\n", n24_flavour[f], bad);
    }
    return n24_close(&t, bad);
}
static int lay_d16_step(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    enum { W = 40, H = 24 };
    unsigned bad = 0;
    N24 t;
    n24_open(&t, "D16READ", device, queue, fence, base);
    ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
    for (UINT f = 0; f < 2; ++f) {
        const D3D12_CLEAR_VALUE clear = {DXGI_FORMAT_D16_UNORM, {.DepthStencil = {1.0f, 0}}};
        const N24Texture target = n24_texture(&t, DXGI_FORMAT_D16_UNORM, W, H, 2, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                              D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear);
        ID3D12DescriptorHeap *heap = n24_heap(&t, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, lay_whole[f], lay_d16[f]);
        LayRead read;
        desc.NumRenderTargets = 0; desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN; desc.DSVFormat = DXGI_FORMAT_D16_UNORM;
        desc.DepthStencilState.DepthEnable = TRUE;
        ID3D12PipelineState *pso = n24_graphics(&t, &desc, f ? "dxbc pipeline" : "dxil pipeline");
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, pso);
        for (UINT s = 0; s < 2; ++s) { /* one layer at a time */
            const D3D12_CPU_DESCRIPTOR_HANDLE dsv = n24_handle(&t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, s);
            const UINT constants[4] = {s};
            lay_slice_dsv(&t, &target, DXGI_FORMAT_D16_UNORM, s, 1, dsv);
            ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 0, NULL, FALSE, &dsv);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
            n24_viewport(t.list, W, H);
            ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
        }
        transition(t.list, target.resource, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        read = lay_copy_out(&t, &target, 0, 2);
        if (!n24_run(&t) || !n24_map(&t, &read.read)) break;
        for (UINT s = 0; s < 2; ++s)
            for (UINT y = 0; y < H; ++y)
                for (UINT x = 0; x < W; ++x) {
                    UINT want = ((y * W + x) * 61 + 7 + 3001 * s) % 65536;
                    unsigned short got;
                    if (g_plant && s == 1 && x == 2 && y == 3) want ^= 0x100u;
                    memcpy(&got, lay_at(&read, s, x, y, 2), 2);
                    if (got != want) n24_wrong(&t, &bad, "depth", n24_flavour[f], s, x, y, got, want);
                }
    }
    return n24_close(&t, bad);
}
#endif
