/* Native staging arena-full checkpoint (Portal 2 EXP3189/EXP3190 CPU-pool map
 * failure). One device. Each step creates committed 512 KiB UPLOAD buffers,
 * maps, writes and unmaps each one, and keeps it alive.
 *   full: never releases. Live 64-KiB-rounded bytes pass the 60 MiB arena
 *         capacity, so a native reserve is refused with reason 1 and later
 *         BOs take the ordinary CPU-pool path. Expected RED on 3074/3079.
 *   half: releases every second live buffer whenever 100 are live. It
 *         creates the same total count with live bytes below the arena
 *         capacity, so the trigger is the full arena and not the total count.
 *   fs:   as full, while an exclusive-fullscreen flip-model swap chain
 *         (2560x1600 BGRA, two buffers, displayed primaries) is alive and
 *         presenting: 30 presents before the fill, one after every 10
 *         buffers. D1 discriminator (EXP3189/3193/3198 exclusive Portal 2
 *         fails its first reason-1 map, borderless EXP3194 never does; only
 *         exclusive holds displayed HEAP_FLAG_PRIMARY allocations).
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

static LRESULT CALLBACK arena_wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    return DefWindowProcA(w, m, wp, lp);
}

static void arena_pump(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
}

typedef struct {
    HWND window;
    ID3D12CommandQueue *queue;
    IDXGISwapChain1 *chain;
    unsigned presents, present_fail;
    HRESULT fullscreen_hr, last_present_hr;
} ARENA_FS;

/* Exclusive fullscreen: a popup window covering the 2560x1600 desktop, a
 * flip-model chain on the device's direct queue, then SetFullscreenState. */
static HRESULT arena_fs_start(ID3D12Device *device, IDXGIFactory1 *factory1, ARENA_FS *fs) {
    D3D12_COMMAND_QUEUE_DESC qd = {0};
    DXGI_SWAP_CHAIN_DESC1 sd = {0};
    IDXGIFactory2 *factory = NULL;
    WNDCLASSA wc = {0};
    HRESULT hr;
    wc.lpfnWndProc = arena_wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "AgxArenaFs";
    RegisterClassA(&wc);
    fs->window = CreateWindowExA(WS_EX_TOPMOST, "AgxArenaFs", "agx arena fs", WS_POPUP | WS_VISIBLE,
                                 0, 0, 2560, 1600, NULL, NULL, wc.hInstance, NULL);
    if (!fs->window) return HRESULT_FROM_WIN32(GetLastError());
    ShowWindow(fs->window, SW_SHOW); SetForegroundWindow(fs->window); arena_pump();
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = ID3D12Device_CreateCommandQueue(device, &qd, &IID_ID3D12CommandQueue, (void **)&fs->queue);
    if (SUCCEEDED(hr)) hr = IDXGIFactory1_QueryInterface(factory1, &IID_IDXGIFactory2, (void **)&factory);
    sd.Width = 2560; sd.Height = 1600; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    if (SUCCEEDED(hr))
        hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)fs->queue, fs->window, &sd, NULL, NULL, &fs->chain);
    if (factory) IDXGIFactory2_Release(factory);
    if (SUCCEEDED(hr)) {
        fs->fullscreen_hr = IDXGISwapChain1_SetFullscreenState(fs->chain, TRUE, NULL);
        if (SUCCEEDED(fs->fullscreen_hr))
            hr = IDXGISwapChain1_ResizeBuffers(fs->chain, 2, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM,
                                               DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH);
    }
    return hr;
}

static void arena_fs_present(ARENA_FS *fs, unsigned n) {
    for (unsigned i = 0; i < n && fs->chain; ++i) {
        HRESULT hr = IDXGISwapChain1_Present(fs->chain, 1, 0);
        fs->last_present_hr = hr;
        if (FAILED(hr)) ++fs->present_fail; else ++fs->presents;
        arena_pump();
    }
}

static void arena_fs_stop(ARENA_FS *fs) {
    BOOL full = FALSE;
    if (fs->chain) {
        if (SUCCEEDED(IDXGISwapChain1_GetFullscreenState(fs->chain, &full, NULL)) && full)
            (void)IDXGISwapChain1_SetFullscreenState(fs->chain, FALSE, NULL);
        IDXGISwapChain1_Release(fs->chain);
    }
    if (fs->queue) ID3D12CommandQueue_Release(fs->queue);
    if (fs->window) DestroyWindow(fs->window);
}

int main(int argc, char **argv) {
    ID3D12Resource *live[ARENA_TOTAL] = {0};
    IDXGIFactory1 *factory = NULL; IDXGIAdapter1 *adapter = NULL;
    ID3D12Device *device = NULL;
    const int half = argc == 2 && !strcmp(argv[1], "half");
    const int fsmode = argc == 2 && !strcmp(argv[1], "fs");
    const char *tag = half ? "ARENA_HALF" : fsmode ? "ARENA_FS" : "ARENA_FULL";
    const char *mode = half ? "half" : fsmode ? "fs" : "full";
    ARENA_FS fs = {0};
    BOOL still_full = FALSE;
    unsigned created = 0, count = 0, peak = 0, released = 0, bad = 0;
    int first_fail = -1;
    HRESULT hr, fail_hr = S_OK, removed = S_OK;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2 || (strcmp(argv[1], "full") && strcmp(argv[1], "half") && strcmp(argv[1], "fs"))) {
        printf("usage: agx_d3d12_arena_probe full|half|fs\n");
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
    printf("ARENA mode=%s pid=%lu ptr_bits=%u buffer_bytes=%u total=%u\n", mode,
           GetCurrentProcessId(), (unsigned)(sizeof(void *) * 8u), ARENA_BUFFER_BYTES, ARENA_TOTAL);
    if (fsmode) {
        hr = arena_fs_start(device, (IDXGIFactory1 *)factory, &fs);
        arena_fs_present(&fs, 30u);
        if (fs.chain) (void)IDXGISwapChain1_GetFullscreenState(fs.chain, &still_full, NULL);
        printf("ARENA fs start hr=0x%08lx fullscreen_hr=0x%08lx exclusive=%d presents=%u present_fail=%u last_present=0x%08lx\n",
               (unsigned long)hr, (unsigned long)fs.fullscreen_hr, still_full ? 1 : 0, fs.presents, fs.present_fail,
               (unsigned long)fs.last_present_hr);
        if (FAILED(hr) || !still_full) {
            printf("AGX_D3D12_%s: FAIL no exclusive fullscreen (not a D1 reading)\n", tag);
            arena_fs_stop(&fs);
            ID3D12Device_Release(device); IDXGIAdapter1_Release(adapter); IDXGIFactory1_Release(factory);
            return 3;
        }
    }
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
        if (fsmode && created % 10u == 0u) arena_fs_present(&fs, 1u);
        if (created % 20u == 0u) printf("ARENA ok created=%u live=%u live_kib=%u\n", created, count, count * (ARENA_BUFFER_BYTES >> 10));
    }
    removed = ID3D12Device_GetDeviceRemovedReason(device);
    if (fsmode) {
        still_full = FALSE;
        if (fs.chain) (void)IDXGISwapChain1_GetFullscreenState(fs.chain, &still_full, NULL);
        printf("ARENA fs end exclusive=%d presents=%u present_fail=%u last_present=0x%08lx\n",
               still_full ? 1 : 0, fs.presents, fs.present_fail, (unsigned long)fs.last_present_hr);
    }
    printf("ARENA summary mode=%s created=%u live=%u peak_live=%u peak_live_kib=%u released=%u first_fail=%d fail_hr=0x%08lx pattern_bad=%u removed=0x%08lx\n",
           mode, created, count, peak, peak * (ARENA_BUFFER_BYTES >> 10), released, first_fail,
           (unsigned long)fail_hr, bad, (unsigned long)removed);
    printf("AGX_D3D12_%s: %s\n", tag, first_fail < 0 && !bad && removed == S_OK ? "PASS" : "FAIL");
    for (unsigned i = 0; i < count; ++i) if (live[i]) ID3D12Resource_Release(live[i]);
    if (fsmode) arena_fs_stop(&fs);
    ID3D12Device_Release(device);
    IDXGIAdapter1_Release(adapter);
    IDXGIFactory1_Release(factory);
    return first_fail < 0 && !bad && removed == S_OK ? 0 : 1;
}
