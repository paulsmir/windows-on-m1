#ifndef AGX_D3D12_PROBE_SAMPOS_H
#define AGX_D3D12_PROBE_SAMPOS_H
/* Programmable sample positions, tier 1 (DirectX-Specs, ProgrammableSamplePositions). HLSL in agx_d3d12_probe_sampos.hlsl.
 * Every expected value is computed here from the positions, never read from a device:
 *   SPCOVER   2x and 4x targets drawn with pixel-sized quads whose edges step through the 16x16 grid: the covered pixels
 *             give the position of every sample. One list draws with the standard positions, two patterns, one target in
 *             halves with two patterns, and the standard positions again after SetSamplePositions(0, 0, NULL).
 *   SPDEPTH   a depth slope in 2x and 4x: the depth of each sample is the slope at its position; after another render
 *             target, the same slope with EQUAL must pass at every sample.
 *   SPCLEAR   a depth-stencil buffer alone: a depth slope with one pattern, then in the same submission a clear of both planes
 *             and half a slope with another pattern: every stencil and the depths of the other half are the clear's.
 *   RRMODE    MIN and MAX of R32 uint, sint, float: a rectangle to another place, the rest of the target unchanged.
 *   RRMODEZS  MIN and MAX of both planes of D24S8 and D32S8X24 and of D32, AVERAGE of the depths.
 * No other device passes all of it (2026-12-25), but all that is not an integer MIN or MAX is right on one of two:
 *   an AMD GPU ("vendor 1002 SAMPOS") passes SPCOVER, SPDEPTH and SPCLEAR, but not MIN and MAX of the integers and AVERAGE of depth;
 *   WARP (10.0.26100) averages the depths, but it takes an access violation or mixes up the samples in the first three steps,
 *   resolves integers through floats (above 2^31 it returns a tenth) and overwrites the stencil with an AVERAGE of the depth. */
#include "agx_d3d12_probe_sampos_shaders.h"
#define SP_CODE(name) {{g_sampos_##name, sizeof(g_sampos_##name)}, {g_sampos_##name##_bc, sizeof(g_sampos_##name##_bc)}}
#define SP_NEEDS_TIER(step) \
    do { if (!n24_region_offered(device)) return n24_not_offered(step, "ProgrammableSamplePositionsTier 0"); } while (0)
#define SP_NOT_ON_WARP(step) \
    do { if (g_warp) return n24_not_offered(step, "WARP is wrong with moved positions, use another GPU: vendor <hex id> SAMPOS"); } while (0)
typedef struct { const char *name; D3D12_SAMPLE_POSITION at[4]; } SpPattern;
enum { SP_STANDARD, SP_CORNERS, SP_INNER, SP_PATTERNS };
/* a 2x pattern is the first two samples, but for the standard one */
static const SpPattern sp_patterns[SP_PATTERNS] = {
    {"standard", {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}}},
    {"corners", {{7, -8}, {-8, 7}, {-8, -8}, {7, 7}}},
    {"inner", {{-1, 3}, {5, 0}, {-7, -4}, {0, -5}}}};
static D3D12_SAMPLE_POSITION sp_at(UINT pattern, UINT samples, UINT s) {
    static const D3D12_SAMPLE_POSITION two[2] = {{4, 4}, {-4, -4}};
    return samples == 2 && pattern == SP_STANDARD ? two[s] : sp_patterns[pattern].at[s];
}
static ID3D12GraphicsCommandList1 *sp_list1(N24 *t) {
    ID3D12GraphicsCommandList1 *list1 = NULL;
    if (SUCCEEDED(t->hr))
        (void)n24_ok(t, ID3D12GraphicsCommandList_QueryInterface(t->list, &IID_ID3D12GraphicsCommandList1, (void **)&list1),
                     "ID3D12GraphicsCommandList1");
    n24_keep(t, list1);
    return list1;
}
/* the standard positions are set as the default ones */
static void sp_set(ID3D12GraphicsCommandList1 *list1, UINT pattern, UINT samples) {
    D3D12_SAMPLE_POSITION at[4];
    if (pattern == SP_STANDARD) {
        ID3D12GraphicsCommandList1_SetSamplePositions(list1, 0, 0, NULL);
        return;
    }
    for (UINT s = 0; s < samples; ++s) at[s] = sp_at(pattern, samples, s);
    ID3D12GraphicsCommandList1_SetSamplePositions(list1, samples, 1, at);
}
/* records the read of every sample of count multisampled 16x16 textures; out[i]: slice = sample, 64 bytes a row.
 * patterns: the transition of a depth buffer needs the positions it was drawn with */
static void sp_read(N24 *t, const N24Texture *textures, UINT count, UINT samples, DXGI_FORMAT view_format, D3D12_RESOURCE_STATES state,
                    N24Code cs, ID3D12GraphicsCommandList1 *list1, const UINT *patterns, N24Read *out) {
    ID3D12RootSignature *root = n24_root(t, N24_ROOT_TEXTURE);
    ID3D12DescriptorHeap *heap = n24_heap(t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, count);
    ID3D12PipelineState *pso = n24_compute(t, root, cs, "sample reader pipeline");
    const UINT constants[4] = {samples}, bytes = samples * 1024;
    if (FAILED(t->hr)) return;
    ID3D12GraphicsCommandList_SetComputeRootSignature(t->list, root);
    ID3D12GraphicsCommandList_SetPipelineState(t->list, pso);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(t->list, 1, &heap);
    ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(t->list, 0, 4, constants, 0);
    for (UINT i = 0; i < count; ++i) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view = {view_format, D3D12_SRV_DIMENSION_TEXTURE2DMS, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
        D3D12_GPU_DESCRIPTOR_HANDLE table;
        ID3D12Resource *output = n24_buffer(t, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        out[i].bytes = bytes; out[i].pitch = 64;
        out[i].buffer = n24_buffer(t, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        if (FAILED(t->hr)) return;
        if (view_format == DXGI_FORMAT_X24_TYPELESS_G8_UINT || view_format == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) /* the stencil is green */
            view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(1, 1, 1, 1);
        ID3D12Device_CreateShaderResourceView(t->device, textures[i].resource, &view, n24_handle(t, heap, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, i));
        ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap, &table);
        table.ptr += (UINT64)i * ID3D12Device_GetDescriptorHandleIncrementSize(t->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (patterns) sp_set(list1, patterns[i], samples);
        if (state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            transition(t->list, textures[i].resource, state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(t->list, 1, ID3D12Resource_GetGPUVirtualAddress(output));
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(t->list, 2, table);
        ID3D12GraphicsCommandList_Dispatch(t->list, 1, 1, 1);
        transition(t->list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyBufferRegion(t->list, out[i].buffer, 0, output, 0, bytes);
    }
}

static int sp_cover(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    static const N24Code vs[2] = SP_CODE(vs_cells), ps[2] = SP_CODE(ps_word), cs[2] = SP_CODE(cs_words);
    /* the draws in list order; set 0: no call, 1: sp_set, 2: the standard positions given one by one */
    static const struct { UINT target, set, pattern, top, bottom; const char *name; } draws[] = {
        {0, 0, SP_STANDARD, 0, 16, "before any call"}, {1, 1, SP_CORNERS, 0, 16, "corners"}, {2, 1, SP_INNER, 0, 16, "inner"},
        {3, 1, SP_CORNERS, 0, 8, "one target, upper half corners"}, {3, 1, SP_INNER, 8, 16, "one target, lower half inner"},
        {4, 1, SP_STANDARD, 0, 16, "after (0, 0, NULL)"}, {5, 2, SP_STANDARD, 0, 16, "the standard positions one by one"}};
    enum { TARGETS = 6, DRAWS = sizeof(draws) / sizeof(draws[0]) };
    unsigned bad = 0;
    N24 t;
    SP_NEEDS_TIER("SPCOVER");
    SP_NOT_ON_WARP("SPCOVER");
    n24_open(&t, "SPCOVER", device, queue, fence, base);
    for (UINT c = 0; c < 4; ++c) {
        const UINT f = c & 1, samples = c & 2 ? 4 : 2;
        const FLOAT zero[4] = {0};
        N24Texture target[TARGETS];
        N24Read read[TARGETS] = {0};
        D3D12_CPU_DESCRIPTOR_HANDLE rtv[TARGETS];
        ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs[f], ps[f]);
        desc.RTVFormats[0] = DXGI_FORMAT_R32_UINT; desc.SampleDesc.Count = samples;
        ID3D12PipelineState *pso = n24_graphics(&t, &desc, "cells pipeline");
        for (UINT i = 0; i < TARGETS; ++i) {
            target[i] = n24_texture(&t, DXGI_FORMAT_R32_UINT, 16, 16, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
            rtv[i] = n24_rtv(&t, &target[i], 0, 1);
        }
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList1 *list1 = sp_list1(&t);
        if (!list1) break;
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, pso);
        n24_viewport(t.list, 16, 16);
        for (UINT d = 0; d < DRAWS; ++d) {
            const UINT constants[4] = {d + 1};
            const D3D12_RECT half = {0, (LONG)draws[d].top, 16, (LONG)draws[d].bottom};
            if (!draws[d].top) ID3D12GraphicsCommandList_ClearRenderTargetView(t.list, rtv[draws[d].target], zero, 0, NULL);
            if (draws[d].set == 1) sp_set(list1, draws[d].pattern, samples);
            if (draws[d].set == 2) {
                D3D12_SAMPLE_POSITION at[4];
                for (UINT s = 0; s < samples; ++s) at[s] = sp_at(SP_STANDARD, samples, s);
                sp_set(list1, SP_INNER, samples);
                ID3D12GraphicsCommandList1_SetSamplePositions(list1, samples, 1, at);
            }
            ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 1, &rtv[draws[d].target], FALSE, NULL);
            ID3D12GraphicsCommandList_RSSetScissorRects(t.list, 1, &half);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
            ID3D12GraphicsCommandList_DrawInstanced(t.list, 6, 256, 0, 0);
        }
        sp_read(&t, target, TARGETS, samples, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_STATE_RENDER_TARGET, cs[f], NULL, NULL, read);
        if (!n24_run(&t)) break;
        for (UINT d = 0; d < DRAWS && n24_map(&t, &read[draws[d].target]); ++d)
            for (UINT s = 0; s < samples; ++s) {
                const D3D12_SAMPLE_POSITION at = sp_at(draws[d].pattern, samples, s);
                for (UINT y = draws[d].top; y < draws[d].bottom; ++y)
                    for (UINT x = 0; x < 16; ++x) {
                        UINT want = at.X + 8 <= (int)x && at.Y + 8 <= (int)y ? d + 1 : 0;
                        if (g_plant && d == 2 && s == 1 && x == 3 && y == 5) want ^= 1;
                        const UINT got = n24_word(&read[draws[d].target], x, s * 16 + y);
                        if (got != want) n24_wrong(&t, &bad, draws[d].name, samples == 2 ? "2x, slice = sample," : "4x, slice = sample,", s, x, y, got, want);
                    }
            }
        printf("N3124 SPCOVER %ux %s checked, wrong so far %u\n", samples, n24_flavour[f], bad);
    }
    return n24_close(&t, bad);
}

static int sp_depth(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    static const N24Code vs[2] = SP_CODE(vs_slope), ps[2] = SP_CODE(ps_word), words[2] = SP_CODE(cs_words), depths[2] = SP_CODE(cs_depths);
    static const UINT order[3] = {SP_CORNERS, SP_INNER, SP_STANDARD};
    unsigned bad = 0;
    N24 t;
    SP_NEEDS_TIER("SPDEPTH");
    SP_NOT_ON_WARP("SPDEPTH");
    n24_open(&t, "SPDEPTH", device, queue, fence, base);
    for (UINT c = 0; c < 4; ++c) {
        const UINT f = c & 1, samples = c & 2 ? 4 : 2, constants[4] = {0x51};
        const FLOAT zero[4] = {0};
        N24Texture depth[3], color[4]; /* the last target is drawn between the slope and the test */
        N24Read read_depth[3] = {0}, read_color[3] = {0};
        D3D12_CPU_DESCRIPTOR_HANDLE dsv[3], rtv[4];
        ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs[f], ps[f]);
        desc.RTVFormats[0] = DXGI_FORMAT_R32_UINT; desc.SampleDesc.Count = samples;
        ID3D12PipelineState *plain = n24_graphics(&t, &desc, "colour pipeline");
        desc.DSVFormat = DXGI_FORMAT_D32_FLOAT; desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL; desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        ID3D12PipelineState *equal = n24_graphics(&t, &desc, "EQUAL pipeline");
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS; desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        desc.NumRenderTargets = 0; desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        desc.PS.pShaderBytecode = NULL; desc.PS.BytecodeLength = 0;
        ID3D12PipelineState *write = n24_graphics(&t, &desc, "slope pipeline");
        for (UINT i = 0; i < 4; ++i) {
            color[i] = n24_texture(&t, DXGI_FORMAT_R32_UINT, 16, 16, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
            rtv[i] = n24_rtv(&t, &color[i], 0, 1);
            if (i == 3) break;
            depth[i] = n24_texture(&t, DXGI_FORMAT_R32_TYPELESS, 16, 16, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
            dsv[i] = n24_dsv(&t, &depth[i], DXGI_FORMAT_D32_FLOAT);
        }
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList1 *list1 = sp_list1(&t);
        if (!list1) break;
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
        n24_viewport(t.list, 16, 16);
        for (UINT pass = 0; pass < 2; ++pass)
            for (UINT i = 0; i < 3; ++i) {
                sp_set(list1, order[i], samples); /* the clear and every draw of a depth buffer have the same positions */
                if (!pass) {
                    ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, dsv[i], D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
                    ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 0, NULL, FALSE, &dsv[i]);
                    ID3D12GraphicsCommandList_SetPipelineState(t.list, write);
                    ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
                    ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 1, &rtv[3], FALSE, NULL);
                    ID3D12GraphicsCommandList_SetPipelineState(t.list, plain);
                } else {
                    ID3D12GraphicsCommandList_ClearRenderTargetView(t.list, rtv[i], zero, 0, NULL);
                    ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 1, &rtv[i], FALSE, &dsv[i]);
                    ID3D12GraphicsCommandList_SetPipelineState(t.list, equal);
                }
                ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
            }
        sp_read(&t, depth, 3, samples, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_DEPTH_WRITE, depths[f], list1, order, read_depth);
        sp_read(&t, color, 3, samples, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_STATE_RENDER_TARGET, words[f], NULL, NULL, read_color);
        if (!n24_run(&t)) break;
        for (UINT i = 0; i < 3 && n24_map(&t, &read_depth[i]) && n24_map(&t, &read_color[i]); ++i)
            for (UINT s = 0; s < samples; ++s)
                for (UINT y = 0; y < 16; ++y)
                    for (UINT x = 0; x < 16; ++x) {
                        const D3D12_SAMPLE_POSITION at = sp_at(order[i], samples, s);
                        const UINT got_word = n24_word(&read_depth[i], x, s * 16 + y), passed = n24_word(&read_color[i], x, s * 16 + y);
                        float want = 0.25f + ((float)x + (at.X + 8) / 16.0f) / 64.0f + ((float)y + (at.Y + 8) / 16.0f) / 128.0f, got;
                        UINT want_word;
                        if (g_plant && i == 1 && s == 1 && x == 3 && y == 5) want += 1 / 2048.0f;
                        memcpy(&got, &got_word, 4); memcpy(&want_word, &want, 4);
                        /* one step of a position is 2^-11 at least; the plane equation is in floats */
                        if (!(fabsf(got - want) <= 1 / 1048576.0f))
                            n24_wrong(&t, &bad, "depth at the position, slice = sample,", sp_patterns[order[i]].name, s, x, y, got_word, want_word);
                        if (passed != constants[0])
                            n24_wrong(&t, &bad, "EQUAL at the same positions, slice = sample,", sp_patterns[order[i]].name, s, x, y, passed, constants[0]);
                    }
        printf("N3124 SPDEPTH %ux %s checked, wrong so far %u\n", samples, n24_flavour[f], bad);
    }
    return n24_close(&t, bad);
}

static int sp_clear(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    static const N24Code vs[2] = SP_CODE(vs_slope), words[2] = SP_CODE(cs_words), depths[2] = SP_CODE(cs_depths);
    static const struct { DXGI_FORMAT typeless, typed, depth, stencil; const char *name; } kinds[2] = {
        {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT, "D24S8"},
        {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, "D32S8X24"}};
    enum { FIRST = 0x11, SECOND = 0x5A };
    static const D3D12_CLEAR_FLAGS both = D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL;
    static const D3D12_RECT all = {0, 0, 16, 16}, half = {0, 0, 16, 8};
    static const UINT pattern[1] = {SP_INNER};
    unsigned bad = 0;
    N24 t;
    SP_NEEDS_TIER("SPCLEAR");
    SP_NOT_ON_WARP("SPCLEAR");
    n24_open(&t, "SPCLEAR", device, queue, fence, base);
    for (UINT c = 0; c < 8; ++c) {
        const UINT f = c & 1, samples = c & 2 ? 4 : 2, kind = c >> 2;
        N24Read read[2] = {0};
        ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs[f], vs[f]);
        desc.PS.pShaderBytecode = NULL; desc.PS.BytecodeLength = 0;
        desc.NumRenderTargets = 0; desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN; desc.DSVFormat = kinds[kind].typed; desc.SampleDesc.Count = samples;
        desc.DepthStencilState.DepthEnable = TRUE; desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        ID3D12PipelineState *slope = n24_graphics(&t, &desc, "slope pipeline"); /* does not touch the stencil */
        const N24Texture target = n24_texture(&t, kinds[kind].typeless, 16, 16, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                              D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = n24_dsv(&t, &target, kinds[kind].typed);
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList1 *list1 = sp_list1(&t);
        if (!list1) break;
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_SetPipelineState(t.list, slope);
        n24_viewport(t.list, 16, 16);
        for (UINT pass = 0; pass < 2; ++pass) {
            sp_set(list1, pass ? SP_INNER : SP_CORNERS, samples);
            ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, dsv, both, pass ? 0.75f : 1.0f, pass ? SECOND : FIRST, 0, NULL);
            ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 0, NULL, FALSE, &dsv);
            ID3D12GraphicsCommandList_RSSetScissorRects(t.list, 1, pass ? &half : &all);
            ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
        }
        sp_read(&t, &target, 1, samples, kinds[kind].depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, depths[f], list1, pattern, &read[0]);
        sp_read(&t, &target, 1, samples, kinds[kind].stencil, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, words[f], NULL, NULL, &read[1]);
        if (!n24_run(&t)) break;
        if (n24_map(&t, &read[0]) && n24_map(&t, &read[1]))
            for (UINT s = 0; s < samples; ++s)
                for (UINT y = 0; y < 16; ++y)
                    for (UINT x = 0; x < 16; ++x) {
                        const D3D12_SAMPLE_POSITION at = sp_at(SP_INNER, samples, s);
                        const UINT got_word = n24_word(&read[0], x, s * 16 + y), stencil = n24_word(&read[1], x, s * 16 + y);
                        float want = y < 8 ? 0.25f + ((float)x + (at.X + 8) / 16.0f) / 64.0f + ((float)y + (at.Y + 8) / 16.0f) / 128.0f : 0.75f, got;
                        UINT want_stencil = SECOND, want_word;
                        if (g_plant && c == 6 && s == 1 && x == 3 && y == 5) want_stencil ^= 1;
                        memcpy(&got, &got_word, 4); memcpy(&want_word, &want, 4);
                        if (!(fabsf(got - want) <= 1 / 1048576.0f))
                            n24_wrong(&t, &bad, y < 8 ? "depth drawn after the clear, slice = sample," : "depth of the clear, slice = sample,", kinds[kind].name, s, x, y, got_word, want_word);
                        if (stencil != want_stencil)
                            n24_wrong(&t, &bad, "stencil of the clear, slice = sample,", kinds[kind].name, s, x, y, stencil, want_stencil);
                    }
        printf("N3124 SPCLEAR %s %ux %s checked, wrong so far %u\n", kinds[kind].name, samples, n24_flavour[f], bad);
    }
    return n24_close(&t, bad);
}

/* the value of agx_d3d12_probe_sampos.hlsl */
static UINT sp_value(UINT x, UINT y, UINT s) {
    UINT h = (x * 64 + y) * 4 + s + 1;
    h *= 0x9E3779B1u; h ^= h >> 15; h *= 0x85EBCA77u;
    return h ^ (h >> 13);
}
enum { SP_SIZE = 32 };
static const D3D12_RECT sp_rect = {3, 2, 29, 31}; /* to (5, 1) */
static int sp_inside(UINT x, UINT y, UINT *from_x, UINT *from_y) {
    *from_x = x - 5 + (UINT)sp_rect.left; *from_y = y - 1 + (UINT)sp_rect.top;
    return x >= 5 && y >= 1 && *from_x < (UINT)sp_rect.right && *from_y < (UINT)sp_rect.bottom;
}

static int sp_resolve(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    static const N24Code vs[2] = SP_CODE(vs_all), ps[3][2] = {SP_CODE(ps_uint), SP_CODE(ps_sint), SP_CODE(ps_float)};
    static const struct { DXGI_FORMAT format; const char *name; FLOAT clear; } kinds[3] = {
        {DXGI_FORMAT_R32_UINT, "R32_UINT", 1234}, {DXGI_FORMAT_R32_SINT, "R32_SINT", -77}, {DXGI_FORMAT_R32_FLOAT, "R32_FLOAT", -0.5f}};
    unsigned bad = 0, warp_defects = 0;
    N24 t;
    SP_NEEDS_TIER("RRMODE");
    n24_open(&t, "RRMODE", device, queue, fence, base);
    for (UINT c = 0; c < 6; ++c) {
        const UINT f = c & 1, samples = f ? 2 : 4, kind = c / 2;
        const FLOAT zero[4] = {0}, clear[4] = {kinds[kind].clear};
        ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
        ID3D12PipelineState *pso[4];
        N24Read read[2] = {0};
        N24Texture target[2];
        D3D12_CPU_DESCRIPTOR_HANDLE target_view[2];
        const N24Texture source = n24_texture(&t, kinds[kind].format, SP_SIZE, SP_SIZE, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = n24_rtv(&t, &source, 0, 1);
        for (UINT s = 0; s < samples; ++s) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs[f], ps[kind][f]);
            desc.RTVFormats[0] = kinds[kind].format; desc.SampleDesc.Count = samples; desc.SampleMask = 1u << s;
            pso[s] = n24_graphics(&t, &desc, "source pipeline");
        }
        for (UINT m = 0; m < 2; ++m) {
            target[m] = n24_texture(&t, kinds[kind].format, SP_SIZE, SP_SIZE, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL);
            target_view[m] = n24_rtv(&t, &target[m], 0, 1);
        }
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList1 *list1 = sp_list1(&t);
        if (!list1) break;
        ID3D12GraphicsCommandList_ClearRenderTargetView(t.list, rtv, zero, 0, NULL);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 1, &rtv, FALSE, NULL);
        n24_viewport(t.list, SP_SIZE, SP_SIZE);
        for (UINT s = 0; s < samples; ++s) {
            const UINT constants[4] = {s};
            ID3D12GraphicsCommandList_SetPipelineState(t.list, pso[s]);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
            ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
        }
        transition(t.list, source.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        for (UINT m = 0; m < 2; ++m) {
            D3D12_RECT rect = sp_rect;
            ID3D12GraphicsCommandList_ClearRenderTargetView(t.list, target_view[m], clear, 0, NULL);
            transition(t.list, target[m].resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            ID3D12GraphicsCommandList1_ResolveSubresourceRegion(list1, target[m].resource, 0, 5, 1, source.resource, 0, &rect, kinds[kind].format,
                                                                m ? D3D12_RESOLVE_MODE_MAX : D3D12_RESOLVE_MODE_MIN);
            transition(t.list, target[m].resource, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            read[m] = n24_copy_out(&t, &target[m], 0);
        }
        if (!n24_run(&t)) break;
        for (UINT m = 0; m < 2 && n24_map(&t, &read[m]); ++m)
            for (UINT y = 0; y < SP_SIZE; ++y)
                for (UINT x = 0; x < SP_SIZE; ++x) {
                    UINT from_x, from_y, want;
                    const int inside = sp_inside(x, y, &from_x, &from_y);
                    /* in order: as they are, sign bit flipped, the 24 bits of the float */
                    const UINT flip = kind == 1 ? 0x80000000u : 0, shift = kind == 2 ? 8 : 0, got = n24_word(&read[m], x, y);
                    UINT best = (sp_value(from_x, from_y, 0) ^ flip) >> shift;
                    for (UINT s = 1; s < samples; ++s) {
                        const UINT v = (sp_value(from_x, from_y, s) ^ flip) >> shift;
                        if (m ? v > best : v < best) best = v;
                    }
                    if (kind == 0) want = inside ? best : 1234;
                    else if (kind == 1) want = inside ? best ^ flip : (UINT)-77;
                    else {
                        const float value = inside ? (float)((int)best - 0x800000) : -0.5f;
                        memcpy(&want, &value, 4);
                    }
                    if (g_plant && c == 4 && m && x == 9 && y == 7) want ^= 1;
                    if (g_warp && inside && got != want &&
                        (kind == 0 ? want >> 31 || (double)got == (double)(float)want : kind == 1 && (double)(INT)got == (double)(float)(INT)want)) {
                        ++warp_defects;
                        continue;
                    }
                    if (got != want) n24_wrong(&t, &bad, inside ? "inside" : "OUTSIDE, must be unchanged", kinds[kind].name, m, x, y, got, want);
                }
        printf("N3124 RRMODE %s %ux %s MIN (slice 0) and MAX (slice 1) checked, wrong so far %u\n", kinds[kind].name, samples, n24_flavour[f], bad);
    }
    if (warp_defects) printf("N3124 RRMODE: %u integers that WARP resolved through floats, counted apart\n", warp_defects);
    return n24_close(&t, bad);
}

static int sp_resolve_zs(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    static const N24Code vs[2] = SP_CODE(vs_all), ps[2][2] = {SP_CODE(ps_depth), SP_CODE(ps_zs)};
    static const struct { DXGI_FORMAT typeless, typed, plane[2]; UINT planes; const char *name; } kinds[3] = {
        {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, {DXGI_FORMAT_R32_FLOAT}, 1, "D32"},
        {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT}, 2, "D32S8X24"},
        {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT}, 2, "D24S8"}};
    static const D3D12_RESOLVE_MODE modes[3] = {D3D12_RESOLVE_MODE_MIN, D3D12_RESOLVE_MODE_MAX, D3D12_RESOLVE_MODE_AVERAGE};
    static const char *const mode_names[3] = {"MIN", "MAX", "AVERAGE"};
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {0};
    unsigned bad = 0, warp_defects = 0;
    N24 t;
    SP_NEEDS_TIER("RRMODEZS");
    if (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) || !options.PSSpecifiedStencilRefSupported)
        return n24_not_offered("RRMODEZS", "PSSpecifiedStencilRefSupported 0");
    n24_open(&t, "RRMODEZS", device, queue, fence, base);
    for (UINT c = 0; c < 6; ++c) {
        const UINT f = c & 1, samples = f ? 2 : 4, kind = c / 2, planes = kinds[kind].planes;
        const D3D12_CLEAR_FLAGS both = planes > 1 ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH;
        ID3D12RootSignature *root = n24_root(&t, N24_ROOT_GRAPHICS);
        ID3D12PipelineState *pso[4];
        N24Read read[3][2] = {0};
        N24Texture target[3];
        D3D12_CPU_DESCRIPTOR_HANDLE target_view[3];
        const N24Texture source = n24_texture(&t, kinds[kind].typeless, SP_SIZE, SP_SIZE, 1, 1, samples, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                              D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = n24_dsv(&t, &source, kinds[kind].typed);
        for (UINT s = 0; s < samples; ++s) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = n24_pipeline(root, vs[f], ps[planes - 1][f]);
            desc.NumRenderTargets = 0; desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN; desc.DSVFormat = kinds[kind].typed;
            desc.DepthStencilState.DepthEnable = TRUE; desc.DepthStencilState.StencilEnable = planes > 1;
            desc.DepthStencilState.FrontFace.StencilPassOp = desc.DepthStencilState.BackFace.StencilPassOp = D3D12_STENCIL_OP_REPLACE;
            desc.SampleDesc.Count = samples; desc.SampleMask = 1u << s;
            pso[s] = n24_graphics(&t, &desc, "depth-stencil source pipeline");
        }
        for (UINT m = 0; m < 3; ++m) {
            target[m] = n24_texture(&t, kinds[kind].typeless, SP_SIZE, SP_SIZE, 1, 1, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, NULL);
            target_view[m] = n24_dsv(&t, &target[m], kinds[kind].typed);
        }
        if (!n24_begin(&t)) break;
        ID3D12GraphicsCommandList1 *list1 = sp_list1(&t);
        if (!list1) break;
        ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, dsv, both, 1.0f, 0, 0, NULL);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(t.list, root);
        ID3D12GraphicsCommandList_OMSetRenderTargets(t.list, 0, NULL, FALSE, &dsv);
        n24_viewport(t.list, SP_SIZE, SP_SIZE);
        for (UINT s = 0; s < samples; ++s) {
            const UINT constants[4] = {s};
            ID3D12GraphicsCommandList_SetPipelineState(t.list, pso[s]);
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(t.list, 0, 4, constants, 0);
            ID3D12GraphicsCommandList_DrawInstanced(t.list, 3, 1, 0, 0);
        }
        transition(t.list, source.resource, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        for (UINT m = 0; m < 3; ++m) {
            ID3D12GraphicsCommandList_ClearDepthStencilView(t.list, target_view[m], both, 0.5f, 0xA5, 0, NULL);
            transition(t.list, target[m].resource, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            for (UINT p = 0; p < planes; ++p) {
                D3D12_RECT rect = sp_rect;
                if (p && modes[m] == D3D12_RESOLVE_MODE_AVERAGE) continue; /* stencil has none: its plane stays cleared */
                ID3D12GraphicsCommandList1_ResolveSubresourceRegion(list1, target[m].resource, p, 5, 1, source.resource, p, &rect, kinds[kind].plane[p], modes[m]);
            }
            transition(t.list, target[m].resource, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (UINT p = 0; p < planes; ++p) read[m][p] = n24_copy_out(&t, &target[m], p);
        }
        if (!n24_run(&t)) break;
        for (UINT m = 0; m < 3; ++m)
            for (UINT p = 0; p < planes && n24_map(&t, &read[m][p]); ++p)
                for (UINT y = 0; y < SP_SIZE; ++y)
                    for (UINT x = 0; x < SP_SIZE; ++x) {
                        UINT from_x, from_y, best = 0, sum = 0, want, got;
                        const int inside = sp_inside(x, y, &from_x, &from_y);
                        int wrong;
                        for (UINT s = 0; s < samples; ++s) {
                            const UINT h = sp_value(from_x, from_y, s), v = p ? h & 255 : h >> 16;
                            if (!s || (m ? v > best : v < best)) best = v;
                            sum += v;
                        }
                        if (p) {
                            want = inside && m < 2 ? best : 0xA5;
                            got = read[m][p].data[(SIZE_T)y * read[m][p].pitch + x];
                            if (g_plant && c == 2 && m == 1 && x == 9 && y == 7) want ^= 1;
                            wrong = got != want;
                            if (wrong && g_warp && inside && m == 2) { ++warp_defects; wrong = 0; }
                        } else { /* 65536ths: exact in a float; in D24 one unit for its rounding */
                            const float value = !inside ? 0.5f : m < 2 ? (float)best / 65536.0f : (float)sum / (float)samples / 65536.0f;
                            got = n24_word(&read[m][p], x, y);
                            memcpy(&want, &value, 4);
                            if (kind == 2) want = (UINT)((double)value * 16777215.0 + 0.5);
                            wrong = kind == 2 ? got + 1 - want > 2 : got != want;
                        }
                        if (wrong) {
                            char where[64];
                            _snprintf_s(where, sizeof(where), _TRUNCATE, "%s %s %s, plane =", mode_names[m], p ? "stencil" : "depth", inside ? "inside" : "OUTSIDE");
                            n24_wrong(&t, &bad, where, kinds[kind].name, p, x, y, got, want);
                        }
                    }
        printf("N3124 RRMODEZS %s %ux %s checked, wrong so far %u\n", kinds[kind].name, samples, n24_flavour[f], bad);
    }
    if (warp_defects) printf("N3124 RRMODEZS: %u stencils overwritten by WARP with an AVERAGE of the depth, counted apart\n", warp_defects);
    return n24_close(&t, bad);
}
#endif
