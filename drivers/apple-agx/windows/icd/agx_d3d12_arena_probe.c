/* Native staging arena-full checkpoint (Portal 2 EXP3189/EXP3190 CPU-pool map
 * failure). One device. Each step creates committed 512 KiB UPLOAD buffers,
 * maps, writes and unmaps each one, and keeps it alive.
 *   full: never releases. Live 64-KiB-rounded bytes pass the 60 MiB arena
 *         capacity, so a native reserve is refused with reason 1 and later
 *         BOs take the ordinary CPU-pool path. Expected RED on 3074/3079.
 *   half: releases every second live buffer whenever 100 are live. It
 *         creates the same total count with live bytes below the arena
 *         capacity, so the trigger is the full arena and not the total count.
 * Report-only. The UMD log (full, not refusals-only) carries the
 * measure-native-ring-fallback / reject-cpu-pool-map receipts; this program
 * prints only what the API reports. Compile like agx_d3d12_kmd_pool_probe.c. */
#define main agx_ordinary_probe_unused_main
#include "agx_d3d12_probe.c"
#undef main

#define ARENA_BUFFER_BYTES (512u * 1024u)
#define ARENA_TOTAL 200u
#define ARENA_HALF_AT 100u

static HRESULT arena_buffer(ID3D12Device *device, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC desc = {0};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = ARENA_BUFFER_BYTES;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void **)out);
}

/* Map, write a per-index pattern, read it back through the same pointer, unmap. */
static HRESULT arena_touch(ID3D12Resource *buffer, unsigned index, unsigned *bad) {
    D3D12_RANGE none = {0, 0};
    unsigned char *bytes = NULL;
    HRESULT hr = ID3D12Resource_Map(buffer, 0, &none, (void **)&bytes);
    if (FAILED(hr)) return hr;
    if (!bytes) return E_POINTER;
    memset(bytes, (int)(index & 0xffu), ARENA_BUFFER_BYTES);
    for (unsigned at = 0; at < ARENA_BUFFER_BYTES; at += 4096u)
        if (bytes[at] != (unsigned char)(index & 0xffu)) ++*bad;
    ID3D12Resource_Unmap(buffer, 0, NULL);
    return S_OK;
}

int main(int argc, char **argv) {
    ID3D12Resource *live[ARENA_TOTAL] = {0};
    IDXGIFactory1 *factory = NULL; IDXGIAdapter1 *adapter = NULL;
    ID3D12Device *device = NULL;
    const int half = argc == 2 && !strcmp(argv[1], "half");
    const char *tag = half ? "ARENA_HALF" : "ARENA_FULL";
    unsigned created = 0, count = 0, peak = 0, released = 0, bad = 0;
    int first_fail = -1;
    HRESULT hr, fail_hr = S_OK, removed = S_OK;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2 || (strcmp(argv[1], "full") && strcmp(argv[1], "half"))) {
        printf("usage: agx_d3d12_arena_probe full|half\n");
        return 2;
    }
    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    for (UINT n = 0; SUCCEEDED(hr); ++n) {
        DXGI_ADAPTER_DESC1 desc;
        if (IDXGIFactory1_EnumAdapters1(factory, n, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc)) && desc.VendorId == 0x4c505041) break;
        IDXGIAdapter1_Release(adapter); adapter = NULL;
    }
    if (SUCCEEDED(hr) && !adapter) hr = DXGI_ERROR_NOT_FOUND;
    if (SUCCEEDED(hr))
        hr = D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device);
    if (FAILED(hr)) {
        printf("AGX_D3D12_%s: FAIL device hr=0x%08lx\n", tag, (unsigned long)hr);
        return 1;
    }
    printf("ARENA mode=%s pid=%lu ptr_bits=%u buffer_bytes=%u total=%u\n", half ? "half" : "full",
           GetCurrentProcessId(), (unsigned)(sizeof(void *) * 8u), ARENA_BUFFER_BYTES, ARENA_TOTAL);
    while (created < ARENA_TOTAL) {
        ID3D12Resource *buffer = NULL;
        if (half && count == ARENA_HALF_AT) {
            unsigned kept = 0;
            for (unsigned i = 0; i < count; ++i) {
                if (i & 1u) { ID3D12Resource_Release(live[i]); live[i] = NULL; ++released; }
                else live[kept++] = live[i];
            }
            for (unsigned i = kept; i < count; ++i) live[i] = NULL;
            count = kept;
            printf("ARENA released=%u live=%u created=%u\n", released, count, created);
        }
        hr = arena_buffer(device, &buffer);
        if (FAILED(hr)) { first_fail = (int)created; fail_hr = hr; printf("ARENA create_fail index=%u live=%u hr=0x%08lx\n", created, count, (unsigned long)hr); break; }
        ++created;
        live[count++] = buffer;
        if (count > peak) peak = count;
        hr = arena_touch(buffer, created - 1u, &bad);
        if (FAILED(hr)) {
            first_fail = (int)(created - 1u); fail_hr = hr;
            printf("ARENA map_fail index=%u live=%u live_kib=%u hr=0x%08lx\n", created - 1u, count,
                   count * (ARENA_BUFFER_BYTES >> 10), (unsigned long)hr);
            break;
        }
        if (created % 20u == 0u) printf("ARENA ok created=%u live=%u live_kib=%u\n", created, count, count * (ARENA_BUFFER_BYTES >> 10));
    }
    removed = ID3D12Device_GetDeviceRemovedReason(device);
    printf("ARENA summary mode=%s created=%u live=%u peak_live=%u peak_live_kib=%u released=%u first_fail=%d fail_hr=0x%08lx pattern_bad=%u removed=0x%08lx\n",
           half ? "half" : "full", created, count, peak, peak * (ARENA_BUFFER_BYTES >> 10), released, first_fail,
           (unsigned long)fail_hr, bad, (unsigned long)removed);
    printf("AGX_D3D12_%s: %s\n", tag, first_fail < 0 && !bad && removed == S_OK ? "PASS" : "FAIL");
    for (unsigned i = 0; i < count; ++i) if (live[i]) ID3D12Resource_Release(live[i]);
    ID3D12Device_Release(device);
    IDXGIAdapter1_Release(adapter);
    IDXGIFactory1_Release(factory);
    return first_fail < 0 && !bad && removed == S_OK ? 0 : 1;
}
