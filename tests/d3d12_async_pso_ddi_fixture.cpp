// Creation, recording and execution of queued pipelines: the driver's own functions (/* DDI */) over a small owner.
#include "win32_threadpool_shim.h"
#include "agx_d3d12_async_pso.h"
#include <type_traits>
using HRESULT = int32_t;
using LONG = int; using LONGLONG = int64_t;
using DWORD = unsigned;
union LARGE_INTEGER { int64_t QuadPart; };
static constexpr HRESULT S_OK = 0, S_FALSE = 1, E_FAIL = (HRESULT)0x80004005u, E_NOTIMPL = (HRESULT)0x80004001u,
                         E_OUTOFMEMORY = (HRESULT)0x8007000eu;
#define SUCCEEDED(x) ((x) >= 0)
#define FAILED(x) ((x) < 0)
#define HEAP_ZERO_MEMORY 8
static std::atomic<int> allocated{0};
static int GetProcessHeap() { return 0; }
static void *HeapAlloc(int, unsigned, size_t n) { ++allocated; return calloc(1, n); }
static void HeapFree(int, unsigned, void *p) { --allocated; free(p); }
static void InitializeSRWLock(SRWLOCK *p) { new (p) SRWLOCK(); }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedDecrement(volatile LONG *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { __atomic_compare_exchange_n(p, &c, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
static void QueryPerformanceCounter(LARGE_INTEGER *v) { v->QuadPart = std::chrono::steady_clock::now().time_since_epoch().count(); }
static void QueryPerformanceFrequency(LARGE_INTEGER *v) { v->QuadPart = 1000000000; }
static LONG now(volatile LONG &v) { return InterlockedCompareExchange(&v, 0, 0); }
static std::atomic<DWORD> thread_ids{1};
static DWORD GetCurrentThreadId() { static thread_local DWORD id = thread_ids++; return id; }

struct AGX_D3D12_ROOT_VIEWS { UINT Count, View[8]; };
struct AgxD3d12RootSignature { UINT id; };
static void RootViews(const AgxD3d12RootSignature *root, AGX_D3D12_ROOT_VIEWS *out) { out->Count = root ? root->id : 0; }
struct AGX_D3D12_COMPUTE { UINT Bindings, Unchecked; void *State; };
struct AGX_D3D12_GRAPHICS { UINT VsBindings, Unchecked[5], VsMemoryAccess; void *Vs; };
struct AGX_D3D12_GRAPHICS_DESC { const AGX_D3D12_ROOT_VIEWS *Root; UINT Vs; };
struct AGX_D3D12_OWNER { std::recursive_mutex lock; };
struct AgxD3d12PipelineState;
struct AgxD3d12Device {
    void *owner;
    volatile LONG present_thread, async_pso_full, async_pending, async_failed;
    AgxD3d12AsyncPso<AgxD3d12PipelineState> async_pso;
};
/* MAPS */
static constexpr UINT kPipelineElements = 16;
struct AgxD3d12PipelineState {
    SRWLOCK compile_lock;
    AGX_D3D12_COMPUTE compute;
    AGX_D3D12_GRAPHICS graphics;
    AGX_D3D12_GRAPHICS_DESC owner_desc;
    AGX_D3D12_ROOT_VIEWS root_views;
    UINT prepared;
    HRESULT prepare_result, async_result;
    void *runtime;
    AgxD3d12PipelineMaps *maps;
    HRESULT compiled;
    volatile LONG async_state;
    UINT elements, cs_dwords, vs_dwords, cs_tag, ps_tag, cs[1];
    // the test's own
    int bad; // 1 does not translate, 2 does not compile, 3 compiles to other slots
    std::atomic<int> compiles, map_calls;
};
static thread_local void *t_runtime_pso;
struct AgxD3d12DiskScope { AgxD3d12DiskScope(AgxD3d12Device *, AgxD3d12PipelineState *) {} ~AgxD3d12DiskScope() {} }; // tests/test_disk_cache.py
template <typename T> static bool SameSlots(const T &a, const T &b) { return !memcmp(&a, &b, sizeof(a)); }
static bool SameGraphicsSlots(const AGX_D3D12_GRAPHICS &a, const AGX_D3D12_GRAPHICS &b) { return a.VsBindings == b.VsBindings; }
static thread_local bool t_ingress_worker; // set: an owner error waits in the device for the next Execute
static bool enabled = true;
static bool AsyncPsoEnabled() { return enabled; }
static bool EagerPsoEnabled() { return true; }
static std::atomic<int> replay_waits{0}, refused{0};
static void AdmissionUmdDiagnostic(const char *stage, HRESULT, const UINT *, UINT) {
    if (!strcmp(stage, "measure-d3d12-pso-replay-wait")) ++replay_waits;
    if (!strcmp(stage, "reject-d3d12-pso-async")) ++refused;
}
static std::mutex gate_lock;
static std::condition_variable gate_changed;
static bool gate_open = true;
static void (*on_compile)();
static void gate(bool open) { std::lock_guard<std::mutex> g(gate_lock); gate_open = open; gate_changed.notify_all(); }
static std::atomic<bool> gate_mine{false}; // the executing thread passes a closed gate
static void at_gate() { std::unique_lock<std::mutex> g(gate_lock); gate_changed.wait(g, [] { return gate_open; }); }
static AgxD3d12PipelineState *of(const UINT *tokens) {
    return reinterpret_cast<AgxD3d12PipelineState *>(reinterpret_cast<uintptr_t>(tokens) - offsetof(AgxD3d12PipelineState, cs));
}
static HRESULT AgxD3d12OwnerMapCompute(AGX_D3D12_OWNER *, const UINT *tokens, const AGX_D3D12_ROOT_VIEWS *root, AGX_D3D12_COMPUTE *out) {
    ++of(tokens)->map_calls;
    if (of(tokens)->bad == 1) return E_NOTIMPL;
    out->Bindings = root->Count * 2;
    return S_OK;
}
static HRESULT AgxD3d12OwnerMapGraphics(AGX_D3D12_OWNER *, const AGX_D3D12_GRAPHICS_DESC *desc, AGX_D3D12_GRAPHICS *out) {
    out->VsBindings = desc->Root->Count * 2;
    return S_OK;
}
static void PrepareCompute(AgxD3d12PipelineState *pso, const AgxD3d12RootSignature *root) { RootViews(root, &pso->root_views); }
static HRESULT PrepareGraphics(AgxD3d12PipelineState *pso, const AgxD3d12RootSignature *root) {
    RootViews(root, &pso->root_views);
    pso->owner_desc.Root = &pso->root_views;
    return S_OK;
}
static HRESULT compile(AgxD3d12Device *device, AgxD3d12PipelineState *pso, const AgxD3d12RootSignature *root) {
    AcquireSRWLockExclusive(&pso->compile_lock);
    if (pso->compiled == S_FALSE) {
        if (!pso->prepared) { (void)(pso->cs_dwords ? (PrepareCompute(pso, root), S_OK) : PrepareGraphics(pso, root)); pso->prepared = 1; }
        if (pool_thread || !gate_mine) at_gate();
        // its buffers: a replay that waited for this thread under the owner's lock would never end
        std::lock_guard<std::recursive_mutex> buffers(static_cast<AGX_D3D12_OWNER *>(device->owner)->lock);
        // an error here must not call the runtime from a worker a destruction waits for, nor be delayed elsewhere
        if (t_ingress_worker != pool_thread) std::abort();
        if (on_compile) on_compile();
        ++pso->compiles;
        pso->compute.Bindings = pso->graphics.VsBindings = pso->root_views.Count * (pso->bad == 3 ? 3 : 2);
        pso->compiled = pso->bad == 2 ? E_OUTOFMEMORY : S_OK;
    }
    const HRESULT hr = pso->compiled;
    ReleaseSRWLockExclusive(&pso->compile_lock);
    return hr;
}
static HRESULT CompileCompute(AgxD3d12Device *d, AgxD3d12PipelineState *p, const AgxD3d12RootSignature *r) { return compile(d, p, r); }
static HRESULT CompileGraphics(AgxD3d12Device *d, AgxD3d12PipelineState *p, const AgxD3d12RootSignature *r) { return compile(d, p, r); }
enum { kCommandDraw = 1, kCommandDispatch, kCommandIndirectExpand, kCommandOther };
struct AgxD3d12Command {
    UINT kind;
    union { struct { AgxD3d12PipelineState *pso; } draw, dispatch; struct { UINT state; } indirect_expand; };
};
struct AgxD3d12IndirectState { struct { AgxD3d12PipelineState *pso; } list; };
struct AgxD3d12CommandList { UINT commands; AgxD3d12Command command[64]; AgxD3d12IndirectState indirect_states[2]; };
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
/* DDI */
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Test {
    AGX_D3D12_OWNER owner;
    std::unique_ptr<AgxD3d12Device> device{new AgxD3d12Device()};
    Test() { device->owner = &owner; device->present_thread = GetCurrentThreadId(); }
    ~Test() { device->async_pso.Shutdown(); CHECK(!pools && !works); }
    std::unique_ptr<AgxD3d12PipelineState> create(UINT id, bool compute, int bad = 0) {
        std::unique_ptr<AgxD3d12PipelineState> pso(new AgxD3d12PipelineState());
        pso->compiled = S_FALSE;
        pso->bad = bad;
        (compute ? pso->cs_dwords : pso->vs_dwords) = 1;
        AgxD3d12RootSignature root = {id};
        EagerCompilePipeline(device.get(), pso.get(), &root);
        memset(&root, 0xcc, sizeof(root)); // the application may destroy it now
        return pso;
    }
    void idle() { while (now(device->async_pending)) std::this_thread::yield(); } // a worker may still write its receipt
    HRESULT record(AgxD3d12CommandList *list, AgxD3d12PipelineState *pso, bool indirect = false) {
        const bool compute = pso->cs_dwords != 0;
        const HRESULT hr = CompileForRecord(device.get(), pso, nullptr, compute);
        if (FAILED(hr)) return hr;
        CHECK((compute ? RecordCompute(pso).Bindings : RecordGraphics(pso).VsBindings) == pso->root_views.Count * 2);
        AgxD3d12Command &c = list->command[list->commands++];
        c.kind = indirect ? kCommandIndirectExpand : compute ? kCommandDispatch : kCommandDraw;
        if (indirect) list->indirect_states[c.indirect_expand.state = 1].list.pso = pso;
        else c.draw.pso = pso;
        return S_OK;
    }
    HRESULT execute(AgxD3d12CommandList *list) {
        const D3D12DDI_HCOMMANDLIST lists[] = {{list}};
        const HRESULT hr = PipelinesReady(device.get(), 1, lists);
        if (FAILED(hr)) return hr;
        std::lock_guard<std::recursive_mutex> replay(owner.lock);
        for (UINT i = 0; i < list->commands; ++i) {
            const AgxD3d12Command &c = list->command[i];
            if (c.kind == kCommandOther) continue;
            const AgxD3d12PipelineState *pso = c.kind == kCommandIndirectExpand ? list->indirect_states[c.indirect_expand.state].list.pso : c.draw.pso;
            CHECK(pso->compiled == S_OK && pso->compiles == 1); // never a draw with an unfinished program
        }
        return S_OK;
    }
    void destroy(std::unique_ptr<AgxD3d12PipelineState> pso) {
        AgxD3d12Device *device = this->device.get();
        AgxD3d12PipelineState *p = pso.get();
        {
            AgxD3d12PipelineState *pso = p;
            /* DESTROY */
        }
        memset(static_cast<void *>(&p->compute), 0xcc, sizeof(*p) - offsetof(AgxD3d12PipelineState, compute)); // a late worker would trip on it
    }
};
int main() {
    { // a frame creates, records and executes 45 pipelines; no record waits for a compile
        Test t;
        AgxD3d12CommandList list = {};
        std::vector<std::unique_ptr<AgxD3d12PipelineState>> p;
        gate(false);
        for (UINT i = 0; i < 45; ++i) p.push_back(t.create(i + 1, i % 3 == 0));
        list.command[list.commands++].kind = kCommandOther;
        for (UINT i = 0; i < 45; ++i) CHECK(t.record(&list, p[i].get(), i == 7) == S_OK && !p[i]->compiles);
        CHECK(t.record(&list, p[3].get()) == S_OK); // used twice
        std::thread opener([] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); gate(true); });
        CHECK(t.execute(&list) == S_OK && replay_waits == 1);
        opener.join();
        t.idle();
        CHECK(t.execute(&list) == S_OK && replay_waits == 1); // nothing left to wait for
        for (auto &x : p) CHECK(x->map_calls <= 1);
        for (auto &x : p) t.destroy(std::move(x));
        CHECK(!allocated);
    }
    { // the workers are raised before the execution compiles what nobody started: it may meet their locks there
        Test t;
        AgxD3d12CommandList list = {};
        std::vector<std::unique_ptr<AgxD3d12PipelineState>> p;
        gate(false);
        for (UINT i = 0; i < 6; ++i) p.push_back(t.create(i + 1, true));
        for (auto &x : p) CHECK(t.record(&list, x.get()) == S_OK);
        static AgxD3d12Device *device;
        static std::atomic<int> low, own;
        device = t.device.get();
        for (;;) { // both workers are in a compile of the list
            bool mapped = true;
            for (auto &x : p) mapped = mapped && now(x->maps->done);
            AcquireSRWLockExclusive(&device->async_pso.lock);
            const bool busy = mapped && device->async_pso.running[0] && device->async_pso.running[1];
            ReleaseSRWLockExclusive(&device->async_pso.lock);
            if (busy) break;
            std::this_thread::yield();
        }
        on_compile = [] {
            if (pool_thread) return;
            if (own++) return;
            AcquireSRWLockExclusive(&device->async_pso.lock);
            for (UINT i = 0; i < 2; ++i) low += device->async_pso.running[i] && !device->async_pso.raised[i];
            ReleaseSRWLockExclusive(&device->async_pso.lock);
        };
        gate_mine = true;
        std::thread opener([] { while (!own) std::this_thread::yield(); gate(true); });
        CHECK(t.execute(&list) == S_OK && own && !low);
        opener.join();
        gate_mine = false;
        on_compile = nullptr;
        for (auto &x : p) t.destroy(std::move(x));
    }
    { // failures are told: at the record when the program does not translate, else at the execution, and stay
        for (int bad = 1; bad <= 3; ++bad) {
            Test t;
            AgxD3d12CommandList list = {}, later = {};
            gate(false);
            auto good = t.create(1, false), broken = t.create(2, true, bad);
            CHECK(t.record(&list, good.get()) == S_OK);
            CHECK(t.record(&list, broken.get()) == (bad == 1 ? E_NOTIMPL : S_OK));
            gate(true);
            CHECK(t.execute(&list) == (bad == 1 ? S_OK : bad == 2 ? E_OUTOFMEMORY : E_FAIL));
            while (now(broken->async_state) != 2) std::this_thread::yield();
            CHECK(t.record(&later, broken.get()) == (bad == 1 ? E_NOTIMPL : bad == 2 ? E_OUTOFMEMORY : E_FAIL));
            if (bad != 1) CHECK(FAILED(t.execute(&list))); // recorded before, executed again
            t.destroy(std::move(good));
            t.destroy(std::move(broken));
        }
        CHECK(refused >= 1 && !allocated);
    }
    { // another thread's pipelines, or the switch off: compiled at the creation, nothing else
        Test t;
        t.device->present_thread = 0;
        for (int off = 0; off < 2; ++off) {
            enabled = !off;
            if (off) t.device->present_thread = GetCurrentThreadId();
            auto p = t.create(5, true);
            AgxD3d12CommandList list = {};
            CHECK(p->compiles == 1 && !p->maps && !p->map_calls && !allocated && !now(t.device->async_pending) && !works);
            CHECK(t.record(&list, p.get()) == S_OK && t.execute(&list) == S_OK && p->compiles == 1);
            t.destroy(std::move(p));
        }
        enabled = true;
    }
    { // two threads execute lists that share pipelines while a third creates and destroys
        Test t;
        std::vector<std::thread> threads;
        for (int round = 0; round < 60; ++round) {
            std::vector<std::unique_ptr<AgxD3d12PipelineState>> p;
            for (UINT i = 0; i < 24; ++i) p.push_back(t.create(i + 1, i & 1));
            for (int k = 0; k < 3; ++k) threads.emplace_back([&, k] {
                AgxD3d12CommandList list = {};
                for (UINT i = 0; i < 24; ++i) CHECK(t.record(&list, p[(i * (k + 1) * 5) % 24].get()) == S_OK);
                CHECK(t.execute(&list) == S_OK);
            });
            for (UINT i = 0; i < 6; ++i) { auto gone = t.create(i + 50, true); t.destroy(std::move(gone)); }
            for (auto &x : threads) x.join();
            threads.clear();
            for (auto &x : p) { CHECK(x->compiles == 1); t.destroy(std::move(x)); }
            CHECK(!now(t.device->async_pending) && !allocated);
        }
    }
    std::puts("ASYNC_PSO_DDI_PASS");
}
