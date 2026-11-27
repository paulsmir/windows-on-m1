#ifndef AGX_D3D12_PROBE_JFLOOR_H
#define AGX_D3D12_PROBE_JFLOOR_H
/* JFLOOR (architect 2026-11-26, GPU line ROW1-WORK-DEFICIT.md): the job floor, i.e. the fixed GPU cost of one
 * job by job kind. Included by agx_d3d12_probe.c after clk_twin (it uses q3_completions, q3_fill_vertices,
 * q3_set_prelude_arguments, q3_bind_render, clktwin_pso / clktwin_record / clktwin_exec / clktwin_wait and the
 * committed / uav / c21 buffer helpers). Named step only, fresh device, no driver change: the firmware Start / End /
 * TaStart / TaEnd / prelude stamps come from the existing read-only, caller-PID-filtered completion escape
 * (Q3_GPU_COMPLETION_QUERY), recorded for every job (backend_platform_windows.c AdmissionJobTimingFirmwareWindows,
 * called unconditionally at job completion).
 *
 * Shapes, each as JFLOOR_N jobs (one ExecuteCommandLists of one list = one GPU job), submitted back to back with no
 * CPU wait between them:
 *   D1   one Dispatch(1,1,1) of a 1-thread kernel that stores one word
 *   D2N  two such dispatches, no barrier between
 *   D2B  two such dispatches, UAV barrier between (CDM barrier cost = D2B - D2N)
 *   R1   one 4-vertex strip draw into a 64x64 RGBA8 target
 *   R1B  the same with a UAV barrier recorded before the draw
 *   EI   one counted ExecuteIndirect draw (max 2, count 1, CPU-written arguments: no compute writer, so no PF1 fold;
 *        the expansion stays the render's CDM prelude)
 *   EIB  the same with a UAV barrier before it
 * P6 hold: 1 s of W56 CLKTWIN fillers (two in flight) before each shape and one filler behind it, so the firmware
 * does not drop the GPU clock while tiny jobs run (as clk_twin and tools/macos/clktwin_metal.m).
 * Per shape (median over the N jobs, the first two excluded), microseconds of firmware time:
 *   period   End(i) - End(i-1)                 throughput cost of one job, the number compared with Metal
 *   span     compute End - Start; render End - max(Start, End(i-1)) (render Start can be stale, EXP2087)
 *   gap      Start(i) - End(i-1) (firmware idle between jobs; valid for compute starts)
 *   ta / pre TaEnd - TaStart, PreludeEnd - PreludeStart (renders, when stamped)
 *   submit   CPU time of the submit loop per job; period <= submit marks the shape SUBMIT_BOUND (the KMD/CPU path,
 *            not the GPU, limited it)
 * v2 (architect 2026-11-27, after EXP2978/2979: every v1 shape was SUBMIT_BOUND at 0.5-1.65 ms of CPU per
 * ExecuteCommandLists and the render Start stamp is stale, so v1 could not measure renders):
 *   GPU-gated burst  JFLOOR_GATE_FILLERS W56 fillers are queued ahead (~18 ms each), then queue->Wait(gate), the N
 *                    timed ExecuteCommandLists (no per-job Signal, one Signal after the N), then the CPU signals the
 *                    gate: all N jobs are ready together and the KMD refills from its own queue, so the CPU submit
 *                    path no longer limits the period. GATE_LATE marks a shape whose fillers drained before the gate
 *                    opened (GPU idled while the CPU submitted; the period is still a burst period).
 *   tiny shapes      their period is now the between-job path at a GPU-ready queue (KMD refill + firmware), row 3.
 *   render ladder    L1K / L2K / L4K / L8K: one job = one DrawInstanced(4, m) of full-target quads, m = 1024..8192,
 *                    additive blend (every layer shaded, no hidden-surface skip). Job time >> refill, so
 *                    period(m) = floor + m * c; JFLOOR_LADDER prints the least-squares intercept over the rungs whose
 *                    period exceeds 2x the R1 period (the refill bound). intercept = the fixed per-render-job GPU cost
 *                    (TA + 3D setup, tile store, firmware), the number compared with Metal's ladder intercept.
 * Metal twin: tools/macos/jfloor_metal.m prints the same JFLOOR_SHAPE line format; tools/agx_jfloor_compare.py
 * subtracts them and applies the reading rule of ROW1-WORK-DEFICIT.md. PASS = every shape collected >= N - 2
 * records of this process, no lost or reset escape window, every list retired. */
#define JFLOOR_N 64u
#define JFLOOR_SHAPES 15u
#define JFLOOR_LADDER0 7u
#define JFLOOR_LADDER_N 4u
/* v2.2 group sweep (architect 2026-11-27): same total threads (1M) and trivial per-thread work, local size 1024/256/64/32;
 * local sizes stay whole SIMD groups (>= 32: smaller groups waste lanes and confound the per-group cost), so the group
 * count spans 1024..32768 (1.5 decades x 4 points); compute span (firmware End - Start, valid for compute)
 * vs groups gives the per-group launch cost. JFLOOR_SWEEP prints the least-squares slope (ns per group). */
#define JFLOOR_SWEEP0 11u
#define JFLOOR_SWEEP_N 4u
#define JFLOOR_SWEEP_THREADS 1048576u
#define JFLOOR_GATE_FILLERS 6u      /* v2 fixed prefix; v2.1 sizes it per shape, never below this */
#define JFLOOR_GATE_FILLERS_MAX 96u
static const char *const jfloor_names[JFLOOR_SHAPES] = {"D1", "D2N", "D2B", "R1", "R1B", "EI", "EIB",
                                                         "L1K", "L2K", "L4K", "L8K",
                                                         "GS1024", "GS256", "GS64", "GS32"};
static const UINT jfloor_ladder[JFLOOR_LADDER_N] = {1024u, 2048u, 4096u, 8192u};
static const UINT jfloor_sweep_local[JFLOOR_SWEEP_N] = {1024u, 256u, 64u, 32u};
static const char jfloor_hlsl[] =
    "RWByteAddressBuffer o:register(u0);\n"
    "[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) { o.Store(0, id.x + 1u); }\n";

/* local == 0: the 1-thread D1 kernel; else the sweep kernel [numthreads(local,1,1)], one store per thread */
static HRESULT jfloor_cs(ID3D12Device *device, ID3D12RootSignature *root, ID3D12PipelineState **pso, UINT local) {
    HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    pD3DCompile compile = compiler ? (pD3DCompile)(void *)GetProcAddress(compiler, "D3DCompile") : NULL;
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {0};
    ID3DBlob *shader = NULL, *errors = NULL;
    char src[256];
    int len = local ? sprintf_s(src, sizeof(src), "RWByteAddressBuffer o:register(u0);\n[numthreads(%u,1,1)] void main("
                                "uint3 id:SV_DispatchThreadID) { o.Store((id.x & 16383u) * 4u, id.x + 1u); }\n", local)
                    : sprintf_s(src, sizeof(src), "%s", jfloor_hlsl);
    HRESULT hr = compile && len > 0 ? compile(src, (SIZE_T)len, "jfloor", NULL, NULL, "main", "cs_5_0",
                                              D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors) : E_FAIL;
    if (SUCCEEDED(hr)) {
        desc.pRootSignature = root;
        desc.CS.pShaderBytecode = ID3D10Blob_GetBufferPointer(shader);
        desc.CS.BytecodeLength = ID3D10Blob_GetBufferSize(shader);
        hr = ID3D12Device_CreateComputePipelineState(device, &desc, &IID_ID3D12PipelineState, (void **)pso);
    }
    if (errors) { printf("JFLOOR compiler: %s\n", (const char *)ID3D10Blob_GetBufferPointer(errors)); ID3D10Blob_Release(errors); }
    if (shader) ID3D10Blob_Release(shader);
    if (compiler) FreeLibrary(compiler);
    return hr;
}

static int jfloor_cmp_u64(const void *a, const void *b) {
    const UINT64 x = *(const UINT64 *)a, y = *(const UINT64 *)b;
    return x < y ? -1 : x > y;
}
/* median / p10 / p90 of n tick values in microseconds; n == 0 -> -1 */
static void jfloor_stats(UINT64 *v, UINT n, UINT64 freq, double out[3]) {
    out[0] = out[1] = out[2] = -1.0;
    if (!n || !freq) return;
    qsort(v, n, sizeof(*v), jfloor_cmp_u64);
    out[0] = 1e6 * (double)v[n / 2] / (double)freq;
    out[1] = 1e6 * (double)v[n / 10] / (double)freq;
    out[2] = 1e6 * (double)v[(n * 9) / 10] / (double)freq;
}

static void jfloor_record_shape(ID3D12GraphicsCommandList *list, UINT shape, ID3D12RootSignature *croot,
    ID3D12RootSignature *groot, ID3D12Resource *uav, D3D12_CPU_DESCRIPTOR_HANDLE rtv, ID3D12Resource *vertices,
    ID3D12CommandSignature *signature) {
    D3D12_RESOURCE_BARRIER uavb = {D3D12_RESOURCE_BARRIER_TYPE_UAV};
    uavb.UAV.pResource = uav;
    if (shape >= JFLOOR_SWEEP0) {
        ID3D12GraphicsCommandList_SetComputeRootSignature(list, croot);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, 0, ID3D12Resource_GetGPUVirtualAddress(uav));
        ID3D12GraphicsCommandList_Dispatch(list, JFLOOR_SWEEP_THREADS / jfloor_sweep_local[shape - JFLOOR_SWEEP0], 1, 1);
        return;
    }
    if (shape <= 2u) {
        ID3D12GraphicsCommandList_SetComputeRootSignature(list, croot);
        ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, 0, ID3D12Resource_GetGPUVirtualAddress(uav));
        ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
        if (shape >= 1u) {
            if (shape == 2u) ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &uavb);
            ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
        }
        return;
    }
    if (shape == 4u || shape == 6u) ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &uavb);
    q3_bind_render(list, groot, rtv, vertices);
    if (shape >= JFLOOR_LADDER0) ID3D12GraphicsCommandList_DrawInstanced(list, 4, jfloor_ladder[shape - JFLOOR_LADDER0], 0, 0);
    else if (shape <= 4u) ID3D12GraphicsCommandList_DrawInstanced(list, 4, 1, 0, 0);
    else ID3D12GraphicsCommandList_ExecuteIndirect(list, signature, 2, vertices, 2048, vertices, 2080);
}

/* collect this process's records of `kind` submitted at or after `begin`, oldest first, up to `want` */
static UINT jfloor_collect(ID3D12Device *device, Q3_GPU_COMPLETION_QUERY *rec, UINT64 *cursor, UINT pid, UINT kind,
    UINT64 begin, Q3_GPU_COMPLETION *out, UINT want, UINT64 *freq, UINT *lost) {
    UINT got = 0;
    for (UINT tries = 0; tries < 200 && got < want; ++tries) {
        UINT fresh = 0;
        if (FAILED(q3_completions(device, *cursor, rec))) { Sleep(2); continue; }
        if (rec->Lost || rec->Reset) *lost = 1;
        if (rec->Frequency) *freq = rec->Frequency;
        for (UINT i = 0; i < rec->Count; ++i) {
            const Q3_GPU_COMPLETION *c = &rec->Record[i];
            if (c->Sequence <= *cursor) continue;
            ++fresh;
            if (c->ProcessId == pid && c->Kind == kind && !c->Status && c->SubmitQpc >= begin && got < want)
                out[got++] = *c;
        }
        if (rec->Cursor > *cursor) *cursor = rec->Cursor;
        if (!fresh) Sleep(2);
    }
    return got;
}

static int jfloor(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    const float a = 0.999f, b = 0.001f;
    UINT constants[3] = {CLKTWIN_R, 0, 0};
    D3D12_ROOT_PARAMETER cparam = {D3D12_ROOT_PARAMETER_TYPE_UAV};
    D3D12_ROOT_SIGNATURE_DESC cdesc = {1, &cparam, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    D3D12_ROOT_SIGNATURE_DESC gdesc = {0, NULL, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    D3D12_ROOT_PARAMETER fparams[2] = {{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS}, {D3D12_ROOT_PARAMETER_TYPE_UAV}};
    D3D12_ROOT_SIGNATURE_DESC fdesc = {2, fparams, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    D3D12_INPUT_ELEMENT_DESC elements[2] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_INDIRECT_ARGUMENT_DESC arg = {D3D12_INDIRECT_ARGUMENT_TYPE_DRAW};
    D3D12_COMMAND_SIGNATURE_DESC sd = {16, 1, &arg, 0};
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC tdesc = {0};
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gp = {0};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {0};
    ID3D12RootSignature *croot = NULL, *groot = NULL, *froot = NULL;
    ID3D12PipelineState *cpso = NULL, *gpso = NULL, *apso = NULL, *fpso = NULL, *spso[JFLOOR_SWEEP_N] = {NULL};
    ID3D12Fence *gate = NULL;
    ID3D12CommandSignature *signature = NULL;
    ID3D12Resource *vertices = NULL, *uav = NULL, *texture = NULL, *fout = NULL;
    ID3D12DescriptorHeap *rtv_heap = NULL;
    ID3D12CommandAllocator *alloc[JFLOOR_N + 2];
    ID3D12GraphicsCommandList *list[JFLOOR_N + 2]; /* 0..N-1 timed, N / N+1 alternating fillers */
    double rung_period[JFLOOR_LADDER_N], r1_period = -1.0, sweep_span[JFLOOR_SWEEP_N] = {-1.0, -1.0, -1.0, -1.0};
    UINT64 gate_value = 0;
    Q3_GPU_COMPLETION *got = (Q3_GPU_COMPLETION *)calloc(JFLOOR_N, sizeof(Q3_GPU_COMPLETION));
    Q3_GPU_COMPLETION_QUERY *rec = (Q3_GPU_COMPLETION_QUERY *)calloc(1, sizeof(*rec));
    UINT64 *ticks = (UINT64 *)calloc(JFLOOR_N, sizeof(UINT64));
    HANDLE event = CreateEventA(NULL, FALSE, FALSE, NULL);
    UINT64 signal = base, filler_signal[2] = {0, 0}, cursor = 0, freq = 0;
    UINT fill = 0, complete = 0;
    const UINT pid = (UINT)GetCurrentProcessId();
    unsigned char *bytes = NULL;
    HRESULT hr = got && rec && ticks && event ? S_OK : E_FAIL;
    memset(alloc, 0, sizeof(alloc));
    memset(list, 0, sizeof(list));
    memcpy(&constants[1], &a, 4);
    memcpy(&constants[2], &b, 4);
    fparams[0].Constants.Num32BitValues = 3;
    printf("JFLOOR pid=%u N=%u shapes=%u v2.1 gated fillers>=%u sized per shape\n", pid, JFLOOR_N, JFLOOR_SHAPES, JFLOOR_GATE_FILLERS);
    for (UINT r = 0; r < JFLOOR_LADDER_N; ++r) rung_period[r] = -1.0;
    for (UINT r = 0; r < 3u && SUCCEEDED(hr); ++r) {
        const D3D12_ROOT_SIGNATURE_DESC *d = r == 0 ? &cdesc : r == 1 ? &gdesc : &fdesc;
        ID3D12RootSignature **out = r == 0 ? &croot : r == 1 ? &groot : &froot;
        ID3DBlob *blob = NULL, *errors = NULL;
        hr = D3D12SerializeRootSignature(d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
            ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)out);
        if (blob) ID3D10Blob_Release(blob);
        if (errors) ID3D10Blob_Release(errors);
    }
    if (SUCCEEDED(hr)) hr = jfloor_cs(device, croot, &cpso, 0u);
    for (UINT g = 0; g < JFLOOR_SWEEP_N && SUCCEEDED(hr); ++g) hr = jfloor_cs(device, croot, &spso[g], jfloor_sweep_local[g]);
    if (SUCCEEDED(hr)) hr = clktwin_pso(device, froot, "1024", &fpso);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandSignature(device, &sd, NULL, &IID_ID3D12CommandSignature,
                                                                (void **)&signature);
    if (SUCCEEDED(hr)) {
        vertices = committed_buffer(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uav = uav_buffer(device);
        fout = c21_buffer(device, D3D12_HEAP_TYPE_DEFAULT, 1u << 20, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!vertices || !uav || !fout) hr = E_FAIL;
    }
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(vertices, 0, NULL, (void **)&bytes);
    if (SUCCEEDED(hr) && bytes) {
        q3_fill_vertices(bytes, 0);
        ID3D12Resource_Unmap(vertices, 0, NULL);
        hr = q3_set_prelude_arguments(vertices, 1); /* {4,1,0,0}{4,1,0,0} count 1 at 2048 / 2080 */
    } else if (SUCCEEDED(hr)) hr = E_FAIL;
    tdesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tdesc.Width = tdesc.Height = 64;
    tdesc.DepthOrArraySize = tdesc.MipLevels = 1;
    tdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tdesc.SampleDesc.Count = 1;
    tdesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &tdesc,
        D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource, (void **)&texture);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateDescriptorHeap(device, &hd, &IID_ID3D12DescriptorHeap, (void **)&rtv_heap);
    if (SUCCEEDED(hr)) {
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv_heap, &rtv);
        ID3D12Device_CreateRenderTargetView(device, texture, NULL, rtv);
    }
    gp.pRootSignature = groot;
    gp.VS.pShaderBytecode = g_agx_d3d12_probe_vs; gp.VS.BytecodeLength = sizeof(g_agx_d3d12_probe_vs);
    gp.PS.pShaderBytecode = g_agx_d3d12_probe_ps; gp.PS.BytecodeLength = sizeof(g_agx_d3d12_probe_ps);
    gp.BlendState.RenderTarget[0].SrcBlend = gp.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    gp.BlendState.RenderTarget[0].DestBlend = gp.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    gp.BlendState.RenderTarget[0].BlendOp = gp.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    gp.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
    gp.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    gp.SampleMask = ~0u; gp.SampleDesc.Count = 1;
    gp.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    gp.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; gp.RasterizerState.DepthClipEnable = TRUE;
    gp.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    gp.DepthStencilState.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
    gp.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
    gp.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
    gp.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    gp.DepthStencilState.BackFace = gp.DepthStencilState.FrontFace;
    gp.InputLayout.pInputElementDescs = elements; gp.InputLayout.NumElements = 2;
    gp.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    gp.NumRenderTargets = 1; gp.RTVFormats[0] = tdesc.Format;
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateGraphicsPipelineState(device, &gp, &IID_ID3D12PipelineState, (void **)&gpso);
    /* ladder PSO: additive blend, so every instance layer is shaded */
    gp.BlendState.RenderTarget[0].BlendEnable = TRUE;
    gp.BlendState.RenderTarget[0].DestBlend = gp.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateGraphicsPipelineState(device, &gp, &IID_ID3D12PipelineState, (void **)&apso);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&gate);
    for (UINT i = 0; i < JFLOOR_N + 2u && SUCCEEDED(hr); ++i) {
        hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                                 (void **)&alloc[i]);
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[i], fpso,
                                                               &IID_ID3D12GraphicsCommandList, (void **)&list[i]);
        if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Close(list[i]);
    }
    for (UINT i = JFLOOR_N; i < JFLOOR_N + 2u && SUCCEEDED(hr); ++i)
        hr = clktwin_record(list[i], alloc[i], fpso, froot, fout, 56, 1, constants);
    printf("JFLOOR setup hr=0x%08lx\n", (unsigned long)hr);
    for (UINT s = 0; s < JFLOOR_SHAPES && SUCCEEDED(hr); ++s) {
        const UINT kind = s <= 2u || s >= JFLOOR_SWEEP0 ? Q3_GPU_TIMESTAMP_COMPUTE : Q3_GPU_TIMESTAMP_RENDER;
        LARGE_INTEGER f, t0, t1, now;
        UINT64 last = 0;
        UINT n = 0, lost = 0, k, late = 0;
        UINT64 ahead = 0;
        UINT holds = 0, fillers = JFLOOR_GATE_FILLERS;
        double period[3], span[3], gap[3], ta[3], pre[3], submit_us, filler_us = 0.0, pass_us = 0.0;
        for (UINT i = 0; i < JFLOOR_N && SUCCEEDED(hr); ++i) {
            hr = ID3D12CommandAllocator_Reset(alloc[i]);
            if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Reset(list[i], alloc[i],
                                                                    s <= 2u ? cpso : s >= JFLOOR_SWEEP0 ? spso[s - JFLOOR_SWEEP0]
                                                                    : s >= JFLOOR_LADDER0 ? apso : gpso);
            if (SUCCEEDED(hr)) {
                jfloor_record_shape(list[i], s, croot, groot, uav, rtv, vertices, signature);
                hr = ID3D12GraphicsCommandList_Close(list[i]);
            }
        }
        /* P6 hold: 1 s of fillers, two in flight */
        QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        do {
            if (SUCCEEDED(hr) && filler_signal[fill]) hr = clktwin_wait(fence, event, filler_signal[fill]);
            if (SUCCEEDED(hr)) hr = clktwin_exec(queue, fence, list[JFLOOR_N + fill], filler_signal[fill] = ++signal);
            fill ^= 1u;
            ++holds;
            QueryPerformanceCounter(&now);
        } while (SUCCEEDED(hr) && now.QuadPart - t0.QuadPart < f.QuadPart);
        if (SUCCEEDED(hr) && filler_signal[fill]) hr = clktwin_wait(fence, event, filler_signal[fill]);
        /* v2.1 (EXP2982: every v2 shape GATE_LATE, render submits 2.3-3.7 ms each at P 600 MHz): the filler GPU time from
         * the hold (two in flight, so one filler per completion) and the CPU submit time of an unrecorded pass of the same
         * N lists size the prefix: fillers >= 1.5 x N x submit / filler + 2, clamped to [6, 96]. The pass runs before the
         * timed burst; its records are older than t0 and never collected. */
        QueryPerformanceCounter(&now);
        filler_us = holds ? 1e6 * (double)(now.QuadPart - t0.QuadPart) / (double)f.QuadPart / (double)holds : 0.0;
        /* v2.3 (EXP2989: submits behind queue->Wait run 1.5-4.4x slower than ungated ones, so an ungated pass undersized
         * the prefix): the sizing pass is queued behind its own gate value, like the timed burst */
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, gate, ++gate_value);
        QueryPerformanceCounter(&t0);
        for (UINT i = 0; i < JFLOOR_N && SUCCEEDED(hr); ++i) {
            ID3D12CommandList *one[] = {(ID3D12CommandList *)list[i]};
            ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one);
        }
        QueryPerformanceCounter(&t1);
        pass_us = 1e6 * (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(queue, fence, last = ++signal);
        if (SUCCEEDED(hr)) hr = ID3D12Fence_Signal(gate, gate_value);
        if (SUCCEEDED(hr)) hr = clktwin_wait(fence, event, last);
        if (filler_us > 0.0) {
            const double want = 1.5 * pass_us / filler_us + 2.0;
            fillers = want < (double)JFLOOR_GATE_FILLERS ? JFLOOR_GATE_FILLERS
                    : want > (double)JFLOOR_GATE_FILLERS_MAX ? JFLOOR_GATE_FILLERS_MAX : (UINT)want + 1u;
        }
        if (SUCCEEDED(hr)) hr = q3_completions(device, 0, rec);
        if (SUCCEEDED(hr)) cursor = rec->Newest;
        /* v2 gate: fillers ahead keep the GPU at P6 while the CPU queues the burst behind queue->Wait(gate) */
        for (UINT j = 0; j < fillers && SUCCEEDED(hr); ++j)
            hr = clktwin_exec(queue, fence, list[JFLOOR_N + (j & 1u)], ahead = ++signal);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, gate, ++gate_value);
        QueryPerformanceCounter(&t0);
        for (UINT i = 0; i < JFLOOR_N && SUCCEEDED(hr); ++i) {
            ID3D12CommandList *one[] = {(ID3D12CommandList *)list[i]};
            ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one);
        }
        QueryPerformanceCounter(&t1);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(queue, fence, last = ++signal);
        if (SUCCEEDED(hr)) {
            late = ID3D12Fence_GetCompletedValue(fence) >= ahead;
            hr = ID3D12Fence_Signal(gate, gate_value);
        }
        if (SUCCEEDED(hr)) hr = clktwin_exec(queue, fence, list[JFLOOR_N + fill], filler_signal[fill] = ++signal);
        fill ^= 1u;
        if (SUCCEEDED(hr)) hr = clktwin_wait(fence, event, last);
        submit_us = 1e6 * (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart / (double)JFLOOR_N;
        if (SUCCEEDED(hr)) n = jfloor_collect(device, rec, &cursor, pid, kind, (UINT64)t0.QuadPart, got, JFLOOR_N, &freq, &lost);
        /* period, then span / gap / ta / prelude over jobs 2..n-1 */
        k = 0; for (UINT i = 2; i < n; ++i) if (got[i].End > got[i - 1].End) ticks[k++] = got[i].End - got[i - 1].End;
        jfloor_stats(ticks, k, freq, period);
        k = 0;
        for (UINT i = 2; i < n; ++i) {
            const UINT64 start = kind == Q3_GPU_TIMESTAMP_RENDER && (!got[i].Start || got[i].Start < got[i - 1].End)
                                     ? got[i - 1].End : got[i].Start;
            if (start && got[i].End > start) ticks[k++] = got[i].End - start;
        }
        jfloor_stats(ticks, k, freq, span);
        k = 0; for (UINT i = 2; i < n; ++i) if (got[i].Start && got[i].Start >= got[i - 1].End) ticks[k++] = got[i].Start - got[i - 1].End;
        jfloor_stats(ticks, k, freq, gap);
        k = 0; for (UINT i = 2; i < n; ++i) if (got[i].TaStart && got[i].TaEnd > got[i].TaStart) ticks[k++] = got[i].TaEnd - got[i].TaStart;
        jfloor_stats(ticks, k, freq, ta);
        k = 0; for (UINT i = 2; i < n; ++i) if (got[i].PreludeStart && got[i].PreludeEnd > got[i].PreludeStart) ticks[k++] = got[i].PreludeEnd - got[i].PreludeStart;
        jfloor_stats(ticks, k, freq, pre);
        if (s == 3u) r1_period = period[0];
        if (s >= JFLOOR_LADDER0 && s < JFLOOR_SWEEP0) rung_period[s - JFLOOR_LADDER0] = period[0];
        if (s >= JFLOOR_SWEEP0) sweep_span[s - JFLOOR_SWEEP0] = span[0];
        /* the burst is queued before the gate opens, so the CPU submit time no longer bounds the period */
        printf("JFLOOR_SHAPE %s n %u period_us %.2f p10 %.2f p90 %.2f span_us %.2f gap_us %.2f ta_us %.2f pre_us %.2f "
               "submit_us %.2f lost %u%s hr=0x%08lx\n", jfloor_names[s], n, period[0], period[1], period[2], span[0], gap[0],
               ta[0], pre[0], submit_us, lost, late ? " GATE_LATE" : "", (unsigned long)hr);
        printf("JFLOOR_GATE %s fillers %u filler_us %.1f pass_submit_us %.1f late %u\n", jfloor_names[s], fillers,
               filler_us, pass_us, late);
        if (n + 2u >= JFLOOR_N && !lost) ++complete;
    }
    if (filler_signal[0]) (void)clktwin_wait(fence, event, filler_signal[0]);
    if (filler_signal[1]) (void)clktwin_wait(fence, event, filler_signal[1]);
    {   /* render ladder: least squares period = a + b * m over rungs above 2x the R1 (refill) period */
        double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0, a = -1.0, b = -1.0, r2 = -1.0;
        UINT v = 0;
        for (UINT r = 0; r < JFLOOR_LADDER_N; ++r) {
            const double x = (double)jfloor_ladder[r] / 1000.0, y = rung_period[r];
            if (y <= 0.0 || r1_period <= 0.0 || y <= 2.0 * r1_period) continue;
            sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y; ++v;
        }
        if (v >= 2u && v * sxx - sx * sx > 0.0) {
            const double vy = v * syy - sy * sy;
            b = (v * sxy - sx * sy) / (v * sxx - sx * sx);
            a = (sy - b * sx) / v;
            r2 = vy > 0.0 ? (v * sxy - sx * sy) * (v * sxy - sx * sy) / ((v * sxx - sx * sx) * vy) : 1.0;
        }
        printf("JFLOOR_LADDER rungs %u intercept_us %.2f slope_us_per_kinst %.3f r2 %.4f r1_period_us %.2f\n",
               v, a, b, r2, r1_period);
    }
    {   /* group sweep: span = a + b * groups (same threads), b = per-group cost */
        double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0, a = -1.0, b = -1.0, r2 = -1.0;
        UINT v = 0;
        for (UINT g = 0; g < JFLOOR_SWEEP_N; ++g) {
            const double x = (double)(JFLOOR_SWEEP_THREADS / jfloor_sweep_local[g]), y = sweep_span[g];
            if (y <= 0.0) continue;
            sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y; ++v;
        }
        if (v >= 2u && v * sxx - sx * sx > 0.0) {
            const double vy = v * syy - sy * sy;
            b = (v * sxy - sx * sy) / (v * sxx - sx * sx);
            a = (sy - b * sx) / v;
            r2 = vy > 0.0 ? (v * sxy - sx * sy) * (v * sxy - sx * sy) / ((v * sxx - sx * sx) * vy) : 1.0;
        }
        printf("JFLOOR_SWEEP points %u per_group_ns %.3f intercept_us %.2f r2 %.4f threads %u\n", v, b * 1000.0, a, r2,
               JFLOOR_SWEEP_THREADS);
    }
    printf("AGX_D3D12_JFLOOR: %s shapes_complete=%u/%u freq=%llu hr=0x%08lx\n",
           SUCCEEDED(hr) && complete == JFLOOR_SHAPES ? "PASS" : "FAIL", complete, JFLOOR_SHAPES,
           (unsigned long long)freq, (unsigned long)hr);
    for (UINT i = 0; i < JFLOOR_N + 2u; ++i) {
        if (list[i]) ID3D12GraphicsCommandList_Release(list[i]);
        if (alloc[i]) ID3D12CommandAllocator_Release(alloc[i]);
    }
    if (rtv_heap) ID3D12DescriptorHeap_Release(rtv_heap);
    if (texture) ID3D12Resource_Release(texture);
    if (fout) ID3D12Resource_Release(fout);
    if (uav) ID3D12Resource_Release(uav);
    if (vertices) ID3D12Resource_Release(vertices);
    if (signature) ID3D12CommandSignature_Release(signature);
    if (gpso) ID3D12PipelineState_Release(gpso);
    if (apso) ID3D12PipelineState_Release(apso);
    if (gate) ID3D12Fence_Release(gate);
    if (fpso) ID3D12PipelineState_Release(fpso);
    if (cpso) ID3D12PipelineState_Release(cpso);
    for (UINT g = 0; g < JFLOOR_SWEEP_N; ++g) if (spso[g]) ID3D12PipelineState_Release(spso[g]);
    if (froot) ID3D12RootSignature_Release(froot);
    if (groot) ID3D12RootSignature_Release(groot);
    if (croot) ID3D12RootSignature_Release(croot);
    if (event) CloseHandle(event);
    free(ticks); free(rec); free(got);
    return !(SUCCEEDED(hr) && complete == JFLOOR_SHAPES);
}
#endif
