/* POOLEVICT: does GPU memory that Windows pages out come back with its content?
 * 32 GPU-only buffers of 64 MiB get a pattern in which every word differs, are evicted, and after a wait ("wait=N"
 * milliseconds, default 8000) made resident again and compared. During the wait the pool receipt (evict_track in
 * Wom1M2PoolDemand) is read from outside: the lines EVICTED and RESIDENT mark that time. Which flags the runtime gives to
 * the kernel's Evict is not known, so PASS says only that the content is right. Whether anything was paged out is read
 * from the receipt. "plant" expects one wrong word (must FAIL). Windows needs about 2 GiB of free memory for the copy. */
enum { PE_BUFFERS = 32, PE_BYTES = 64 << 20 };
static UINT pe_word(UINT buffer, UINT word) { return (buffer * (PE_BYTES / 4u) + word) * 0x9e3779b1u; }

static int pool_evict(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    const UINT wait = g_wait == ~0u ? 8000 : g_wait;
    const D3D12_RANGE all = {0, PE_BYTES}, none = {0, 0};
    const int before = g_exit;
    ID3D12Resource *buffer[PE_BUFFERS] = {0};
    ID3D12Pageable *pages[PE_BUFFERS];
    UINT64 wrong = 0, compared = 0;
    UINT *data = NULL;
    N24 t;
    g_exit = 1;
    n24_open(&t, "POOLEVICT", device, queue, fence, base);
    ID3D12Resource *upload = n24_buffer(&t, D3D12_HEAP_TYPE_UPLOAD, PE_BYTES, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12Resource *back = n24_buffer(&t, D3D12_HEAP_TYPE_READBACK, PE_BYTES, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    for (UINT b = 0; b < PE_BUFFERS && SUCCEEDED(t.hr); ++b) {
        buffer[b] = n24_buffer(&t, D3D12_HEAP_TYPE_DEFAULT, PE_BYTES, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
        pages[b] = (ID3D12Pageable *)buffer[b];
        if (FAILED(t.hr) || !n24_ok(&t, ID3D12Resource_Map(upload, 0, &none, (void **)&data), "map upload")) break;
        for (UINT i = 0; i < PE_BYTES / 4; ++i) data[i] = pe_word(b, i);
        ID3D12Resource_Unmap(upload, 0, NULL);
        if (n24_begin(&t)) {
            ID3D12GraphicsCommandList_CopyBufferRegion(t.list, buffer[b], 0, upload, 0, PE_BYTES);
            (void)n24_run(&t);
        }
    }
    if (SUCCEEDED(t.hr) && n24_ok(&t, ID3D12Device_Evict(device, PE_BUFFERS, pages), "evict")) {
        printf("POOLEVICT EVICTED %u MiB, waiting %u ms\n", (unsigned)PE_BUFFERS * (PE_BYTES >> 20), wait);
        Sleep(wait);
        const ULONGLONG start = GetTickCount64();
        if (n24_ok(&t, ID3D12Device_MakeResident(device, PE_BUFFERS, pages), "make resident"))
            printf("POOLEVICT RESIDENT after %llu ms\n", (unsigned long long)(GetTickCount64() - start));
    }
    for (UINT b = 0; b < PE_BUFFERS && SUCCEEDED(t.hr); ++b) {
        if (n24_begin(&t)) {
            ID3D12GraphicsCommandList_CopyBufferRegion(t.list, back, 0, buffer[b], 0, PE_BYTES);
            (void)n24_run(&t);
        }
        if (FAILED(t.hr) || !n24_ok(&t, ID3D12Resource_Map(back, 0, &all, (void **)&data), "map readback")) break;
        for (UINT i = 0; i < PE_BYTES / 4; ++i, ++compared) {
            const UINT want = pe_word(b, i) ^ (g_plant && b == 7 && i == 54321 ? 1u : 0u);
            if (data[i] != want && !wrong++)
                printf("POOLEVICT first wrong word: buffer %u byte 0x%x want 0x%08x got 0x%08x\n", b, i * 4, want, data[i]);
        }
        ID3D12Resource_Unmap(back, 0, &none);
    }
    printf("POOLEVICT compared=%llu wrong=%llu of %llu words\n", (unsigned long long)compared, (unsigned long long)wrong,
           (unsigned long long)PE_BUFFERS * (PE_BYTES / 4));
    const int result = n24_close(&t, wrong != 0 || compared != (UINT64)PE_BUFFERS * (PE_BYTES / 4));
    g_exit = before || result != N24_PASS;
    return result;
}
