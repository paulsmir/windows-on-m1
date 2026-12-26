/* POOLZERO: does memory that another process used come back with its content?
 * Windows clears new GPU memory unless the heap says CREATE_NOT_ZEROED; with that flag a process may see its own old data,
 * never another's. Each round:
 *   1. this process creates not-zeroed buffers, fills them with its own mark and releases them;
 *   2. a second process (POOLZEROW, started here) fills twice as much with a secret, releases it and ends;
 *   3. this process creates not-zeroed buffers again, writes nothing, and reads them.
 * Every word is counted as zero, own mark, secret or other. One secret word is a FAIL. "other" is printed with its first
 * value and is not judged: other programs run too. The step proves something only if the driver's receipt shows that used
 * slots were cleared meanwhile (cleared_slots in Wom1M2PoolDemand). Words: "wait=N" milliseconds between the parts
 * (default 1500: the pool gives idle memory up after a delay; 0 = the commit itself has to clear), "plant" (must FAIL). */
enum { PZ_BUFFERS = 4, PZ_ROUNDS = 6, PZ_CHUNK = 1 << 20, PZ_BYTES = 32 << 20 };
#define PZ_OWN 0x0dd0a11cu
#define PZ_SECRET 0x5ec2e7a5u
static UINT g_wait = ~0u; /* not given: each step has its own */

static ID3D12Resource *pz_buffer(N24 *t) {
    const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *buffer = NULL;
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = PZ_BYTES; desc.Height = 1; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
    desc.SampleDesc.Count = 1; desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (SUCCEEDED(t->hr))
        (void)n24_ok(t, ID3D12Device_CreateCommittedResource(t->device, &heap, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &desc,
                                                             D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource, (void **)&buffer),
                     "create not-zeroed buffer");
    n24_keep(t, buffer);
    return buffer;
}
/* fills count new buffers with one word and releases them, everything the GPU did being complete */
static HRESULT pz_fill(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 *signal, UINT count, UINT word) {
    N24 t;
    UINT *data = NULL;
    n24_open(&t, "POOLZERO-FILL", device, queue, fence, *signal);
    ID3D12Resource *upload = n24_buffer(&t, D3D12_HEAP_TYPE_UPLOAD, PZ_CHUNK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (SUCCEEDED(t.hr) && n24_ok(&t, ID3D12Resource_Map(upload, 0, NULL, (void **)&data), "map upload")) {
        for (UINT i = 0; i < PZ_CHUNK / 4; ++i) data[i] = word;
        ID3D12Resource_Unmap(upload, 0, NULL);
    }
    if (n24_begin(&t)) {
        for (UINT b = 0; b < count; ++b) {
            ID3D12Resource *buffer = pz_buffer(&t);
            for (UINT64 at = 0; buffer && at < PZ_BYTES; at += PZ_CHUNK)
                ID3D12GraphicsCommandList_CopyBufferRegion(t.list, buffer, at, upload, 0, PZ_CHUNK);
        }
        (void)n24_run(&t);
    }
    const HRESULT hr = t.hr;
    *signal = t.signal;
    (void)n24_close(&t, 0);
    return hr;
}
static int pz_writer(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    UINT64 signal = base;
    const int failed = FAILED(pz_fill(device, queue, fence, &signal, 2 * PZ_BUFFERS, PZ_SECRET));
    g_exit = g_exit || failed;
    return failed;
}
static int pz_child(void) {
    WCHAR exe[MAX_PATH], command[MAX_PATH + 64];
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION process = {0};
    DWORD code = 1;
    const DWORD length = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!length || length >= MAX_PATH) return 0;
    if (swprintf_s(command, ARRAYSIZE(command), L"\"%ls\" %ls POOLZEROW", exe, g_warp ? L"warp" : L"only") < 0) return 0;
    if (!CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) return 0;
    if (WaitForSingleObject(process.hProcess, 60000) != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        (void)WaitForSingleObject(process.hProcess, 5000);
    }
    else (void)GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    return code == 0;
}
static int pool_zero(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    const int before = g_exit;
    UINT64 signal = base, zero = 0, own = 0, secret = 0, other = 0;
    const UINT wait = g_wait == ~0u ? 1500 : g_wait;
    unsigned bad = 0;
    HRESULT hr = S_OK;
    g_exit = 1;
    for (UINT round = 0; round < PZ_ROUNDS && !bad; ++round) {
        N24 t;
        if (FAILED(hr = pz_fill(device, queue, fence, &signal, PZ_BUFFERS, PZ_OWN))) { bad = 1; break; }
        Sleep(wait);
        if (!pz_child()) { puts("POOLZERO: the second process did not run or failed"); bad = 1; break; }
        Sleep(wait);
        n24_open(&t, "POOLZERO-READ", device, queue, fence, signal);
        ID3D12Resource *back[PZ_BUFFERS] = {0};
        for (UINT b = 0; b < PZ_BUFFERS; ++b)
            back[b] = n24_buffer(&t, D3D12_HEAP_TYPE_READBACK, PZ_BYTES, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        if (n24_begin(&t)) {
            for (UINT b = 0; b < PZ_BUFFERS; ++b) {
                ID3D12Resource *buffer = pz_buffer(&t);
                if (buffer) ID3D12GraphicsCommandList_CopyBufferRegion(t.list, back[b], 0, buffer, 0, PZ_BYTES);
            }
            (void)n24_run(&t);
        }
        for (UINT b = 0; b < PZ_BUFFERS && SUCCEEDED(t.hr); ++b) {
            const D3D12_RANGE all = {0, PZ_BYTES}, none = {0, 0};
            const UINT *data = NULL;
            if (!n24_ok(&t, ID3D12Resource_Map(back[b], 0, &all, (void **)&data), "map readback")) break;
            for (UINT i = 0; i < PZ_BYTES / 4; ++i) {
                const UINT word = g_plant && !round && !b && i == 12345 ? PZ_SECRET : data[i];
                if (!word) ++zero;
                else if (word == PZ_OWN) ++own;
                else if (word == PZ_SECRET) {
                    if (!secret++) printf("POOLZERO FIRST SECRET round %u buffer %u byte 0x%x\n", round, b, i * 4);
                } else if (!other++) printf("POOLZERO first other word round %u buffer %u byte 0x%x value 0x%08x\n", round, b, i * 4, word);
            }
            ID3D12Resource_Unmap(back[b], 0, &none);
        }
        signal = t.signal; hr = t.hr;
        bad = FAILED(hr) || secret != 0;
        (void)n24_close(&t, bad);
    }
    printf("POOLZERO words zero=%llu own=%llu secret=%llu other=%llu wait=%u\n", (unsigned long long)zero, (unsigned long long)own,
           (unsigned long long)secret, (unsigned long long)other, wait);
    printf("AGX_D3D12_POOLZERO: %s%s\n", bad ? "FAIL" : "PASS", g_plant ? " (one word planted as the secret)" : "");
    g_exit = before || bad;
    return bad ? N24_FAIL : N24_PASS;
}
