#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#include <algorithm>
#include "agx_d3d12_tile_mapping.h"
using UINT = unsigned; using UINT64 = uint64_t; using BOOL = int; using HRESULT = int; using D3DKMT_HANDLE = UINT;
using BYTE = unsigned char;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
#define SUCCEEDED(x) ((x) >= 0)
#define FAILED(x) ((x) < 0)
#define MAXUINT32 0xffffffffu
#define ARRAYSIZE(x) (sizeof(x) / sizeof((x)[0]))
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "HEAP_REGISTRY_FAIL line %d: %s\n", __LINE__, #x); std::exit(3); } } while (0)
struct SRWLOCK { int held; };
#define SRWLOCK_INIT {}
static void AcquireSRWLockExclusive(SRWLOCK *p) { CHECK(!p->held); p->held = 1; }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { CHECK(p->held == 1); p->held = 0; }
static void AcquireSRWLockShared(SRWLOCK *p) { CHECK(!p->held); p->held = 2; }
static void ReleaseSRWLockShared(SRWLOCK *p) { CHECK(p->held == 2); p->held = 0; }
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}

struct AGX_D3D12_OWNER { UINT64 next_va = 0x100000; int live = 0; };
struct AGX_D3D12_BUFFER { void *Resource; UINT64 GpuVa; void *Cpu; UINT64 Bytes; };
struct AGX_D3D12_RESERVED_TILING { UINT StandardMips, PackedTiles, TilesX[AGX_TILE_MAX_LEVELS], TilesY[AGX_TILE_MAX_LEVELS]; };
static HRESULT make_buffer(AGX_D3D12_OWNER *o, UINT64 bytes, AGX_D3D12_BUFFER *b) {
    *b = {std::malloc(1), o->next_va, nullptr, bytes};
    o->next_va += bytes;
    ++o->live;
    return S_OK;
}
static HRESULT AgxD3d12OwnerCreateBuffer(AGX_D3D12_OWNER *o, UINT64 bytes, BOOL, AGX_D3D12_BUFFER *b) { return make_buffer(o, bytes, b); }
static HRESULT AgxD3d12OwnerCreateReservedBuffer(AGX_D3D12_OWNER *o, UINT64 bytes, AGX_D3D12_BUFFER *b) { return make_buffer(o, bytes, b); }
static HRESULT AgxD3d12OwnerCreateReservedTexture2D(AGX_D3D12_OWNER *o, int, UINT, UINT, UINT, UINT, UINT, AGX_D3D12_BUFFER *b,
                                                    AGX_D3D12_RESERVED_TILING *t) {
    *t = {}; t->StandardMips = 1; t->TilesX[0] = t->TilesY[0] = 2;
    return make_buffer(o, 4 * 65536, b);
}
static void AgxD3d12OwnerDestroyBuffer(AGX_D3D12_OWNER *o, AGX_D3D12_BUFFER *b) { CHECK(b->Resource); std::free(b->Resource); --o->live; }
static void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER *, void *, void *) {}
static void AgxD3d12OwnerDestroyPresentationTexture(AGX_D3D12_OWNER *, void *) { std::abort(); }
static D3DKMT_HANDLE AgxD3d12OwnerBufferAllocation(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *) { return 7; }
static void AgxD3d12OwnerLock(AGX_D3D12_OWNER *) {}
static void AgxD3d12OwnerUnlock(AGX_D3D12_OWNER *) {}
static void AgxD3d12OwnerSetReadbackIntent(AGX_D3D12_OWNER *, BOOL) {}

enum { D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE = 1, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK = 3 };
struct D3D12DDIARG_CREATEHEAP_0001 { UINT64 ByteSize; int CPUPageProperty; };
enum { D3D12DDI_RT_BUFFER = 1, D3D12DDI_RT_TEXTURE2D = 3 };
enum { D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET = 1, D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL = 2, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE = 4 };
enum { AGX_D3D12_BIND_RENDER_TARGET = 1, AGX_D3D12_BIND_SAMPLER = 2 };
struct D3D12DDIARG_CREATERESOURCE_0003 { UINT64 Width; UINT Height, DepthOrArraySize, MipLevels; int Format; UINT Flags; struct { UINT Count; } SampleDesc; };
static constexpr UINT64 kHeapPage = 0x10000ULL, kVaLimit = 1ULL << 39;

struct AgxD3d12Device {
    SRWLOCK heap_lock; UINT heap_count, heap_capacity, heap_tiled; UINT64 heap_order;
    struct AgxD3d12HeapEntry *heaps; AGX_D3D12_OWNER *owner;
};
static AGX_D3D12_OWNER *EnsureOwner(AgxD3d12Device *d) { return d->owner; }
static bool fail_growth;
static void *test_realloc(void *p, size_t n) { return fail_growth ? nullptr : std::realloc(p, n); }
#define realloc test_realloc
/* CURRENT_TYPES */
struct AgxD3d12Resource { AgxD3d12Heap *heap; UINT64 gpuva, bytes; UINT type; int format; UINT width, height, layers, levels; };
static void HeapFreeSpans(AgxD3d12Heap *) {}
static void HeapDies(AgxD3d12Device *, const AgxD3d12Heap *) {} // tier 3 live list: tests/test_d3d12_live_heaps
/* CURRENT_FUNCTIONS */
#undef realloc

/* the oldest registered heap that contains va */
static AgxD3d12Heap *model_at(const std::vector<AgxD3d12Heap *> &m, UINT64 va, UINT64 *offset) {
    for (AgxD3d12Heap *h : m)
        if (va && va >= h->gpuva && va - h->gpuva < DescriptorHeapBytes(h)) { *offset = va - h->gpuva; return h; }
    return nullptr;
}
static void compare(AgxD3d12Device *d, const std::vector<AgxD3d12Heap *> &m, UINT64 va) {
    UINT64 a = 77, b = 77;
    CHECK(HeapAt(d, va, &a) == model_at(m, va, &b));
    CHECK(a == b); /* a miss leaves the offset alone */
}
static void drain(AgxD3d12Device *d) {
    CHECK(!d->heap_count && !d->heap_tiled);
    std::free(d->heaps);
}
static void many_heaps() {
    constexpr UINT n = 20000;
    AgxD3d12Device d = {};
    std::vector<AgxD3d12Heap> heaps(n);
    std::vector<AgxD3d12Heap *> order;
    for (UINT i = 0; i < n; ++i) {
        heaps[i].gpuva = UINT64(i + 1) << 20; heaps[i].bytes = 1u << 19;
        order.push_back(&heaps[i]);
    }
    std::mt19937 rng(5);
    std::shuffle(order.begin(), order.end(), rng);
    for (auto *h : order) CHECK(RegisterHeap(&d, h) == S_OK);
    CHECK(d.heap_count == n);
    const auto expect = [&](AgxD3d12Heap *h, bool present) {
        UINT64 at = 9;
        CHECK(HeapAt(&d, h->gpuva, &at) == (present ? h : nullptr) && at == (present ? 0u : 9u));
        CHECK(HeapAt(&d, h->gpuva + h->bytes - 1, &at) == (present ? h : nullptr));
        CHECK(!HeapAt(&d, h->gpuva + h->bytes, &at) && !HeapAt(&d, h->gpuva - 1, &at));
    };
    for (auto &h : heaps) expect(&h, true);
    for (UINT i = 1; i < n; i += 3) UnregisterHeap(&d, &heaps[i]);
    UnregisterHeap(&d, &heaps[1]); /* not registered: no change */
    for (UINT i = 0; i < n; ++i) expect(&heaps[i], i % 3 != 1);
    for (UINT i = 0; i < n; ++i) if (i % 3 != 1) UnregisterHeap(&d, &heaps[i]);
    drain(&d);
}
/* overlapping, nested, equal, zero-size and zero-address heaps */
static void overlaps() {
    std::mt19937 rng(11);
    for (int round = 0; round < 60; ++round) {
        AgxD3d12Device d = {};
        std::vector<AgxD3d12Heap> heaps(48);
        std::vector<AgxD3d12Heap *> model, out;
        for (auto &h : heaps) {
            h.gpuva = rng() % 40; h.bytes = rng() % 5 ? rng() % 12 : rng() % 60;
            out.push_back(&h);
        }
        for (int step = 0; step < 200; ++step) {
            if (!out.empty() && (model.empty() || rng() % 2)) {
                const size_t i = rng() % out.size();
                AgxD3d12Heap *h = out[i];
                out.erase(out.begin() + i);
                h->descriptor_bytes = 0;
                CHECK(RegisterHeap(&d, h) == S_OK);
                /* CreateDescriptorHeap sets the logical extent after CreateHeap */
                if (h->bytes > 1 && rng() % 3 == 0) h->descriptor_bytes = h->bytes / 2;
                model.push_back(h);
            } else {
                const size_t i = rng() % model.size();
                UnregisterHeap(&d, model[i]);
                out.push_back(model[i]);
                model.erase(model.begin() + i);
            }
            for (UINT64 va = 0; va < 105; ++va) compare(&d, model, va);
        }
        while (!model.empty()) { UnregisterHeap(&d, model.back()); model.pop_back(); }
        drain(&d);
    }
}
/* a create whose registration cannot grow fails and leaks nothing */
static void out_of_memory() {
    AGX_D3D12_OWNER owner;
    AgxD3d12Device d = {}; d.owner = &owner;
    const D3D12DDIARG_CREATEHEAP_0001 arg = {65536, 2};
    D3D12DDIARG_CREATERESOURCE_0003 res = {}; res.Width = 3 * 65536; res.Height = res.DepthOrArraySize = res.MipLevels = 1; res.SampleDesc.Count = 1;
    AgxD3d12Heap heap; AgxD3d12Resource resource;
    fail_growth = true;
    CHECK(CreateHeap(&d, arg, &heap) == E_OUTOFMEMORY && !heap.native && !heap.gpuva && !heap.allocation && !owner.live);
    CHECK(CreateReservedBuffer(&d, &heap, &res, &resource) == E_OUTOFMEMORY && !heap.native && !heap.tiles && !resource.heap && !owner.live);
    CHECK(CreateReservedTexture(&d, &heap, &res, &resource) == E_OUTOFMEMORY && !heap.native && !heap.tiles && !resource.heap && !owner.live);
    AgxD3d12Heap deferred = {}; deferred.bytes = 1u << 20; deferred.stub = &d;
    CHECK(EnsureHeapBacking(&d, &deferred) == E_OUTOFMEMORY && !deferred.native && !deferred.gpuva && deferred.stub && !owner.live);
    CHECK(!d.heap_count);
    fail_growth = false;
    /* the same calls succeed afterwards, and a freed heap leaves the tile snapshots */
    AgxD3d12Heap reserved, texture;
    CHECK(CreateHeap(&d, arg, &heap) == S_OK && CreateReservedBuffer(&d, &reserved, &res, &resource) == S_OK);
    CHECK(resource.heap == &reserved && CreateReservedTexture(&d, &texture, &res, &resource) == S_OK && resource.heap == &texture);
    CHECK(EnsureHeapBacking(&d, &deferred) == S_OK && d.heap_count == 4 && d.heap_tiled == 2);
    UINT64 at = 0;
    CHECK(HeapAt(&d, deferred.gpuva + 5, &at) == &deferred && at == 5);
    reserved.tiles[1] = {&heap, 0}; reserved.tiles[2] = {&deferred, 4}; texture.tiles[0] = {&heap, 0};
    ReleaseHeap(&d, &heap);
    CHECK(!reserved.tiles[1].heap && reserved.tiles[2].heap == &deferred && reserved.tiles[2].tile == 4 && !texture.tiles[0].heap);
    /* fill to capacity, then growth fails: old entries stay */
    std::vector<AgxD3d12Heap> fill(d.heap_capacity - d.heap_count + 1);
    fail_growth = true;
    for (size_t i = 0; i < fill.size(); ++i) {
        const HRESULT hr = CreateHeap(&d, arg, &fill[i]);
        CHECK(hr == (i + 1 == fill.size() ? E_OUTOFMEMORY : S_OK));
        CHECK(FAILED(hr) || HeapAt(&d, fill[i].gpuva, &at) == &fill[i]);
    }
    CHECK(d.heap_count == d.heap_capacity && HeapAt(&d, reserved.gpuva, &at) == &reserved);
    fill.pop_back();
    for (auto &h : fill) ReleaseHeap(&d, &h);
    ReleaseHeap(&d, &reserved); ReleaseHeap(&d, &texture);
    AGX_D3D12_BUFFER stub = {};
    make_buffer(&owner, 65536, &stub); deferred.stub = stub.Resource;
    ReleaseHeap(&d, &deferred);
    CHECK(!owner.live);
    drain(&d);
}
int main() {
    many_heaps();
    overlaps();
    out_of_memory();
    std::puts("HEAP_REGISTRY_PASS");
}
