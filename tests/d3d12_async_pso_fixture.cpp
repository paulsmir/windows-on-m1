// The worker of APPLE_AGX_D3D12_ASYNC_PSO against a host thread pool.
// Every shim below keeps the documented Win32 contract the header relies on.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
using UINT = unsigned;
using UINT64 = uint64_t;
using SIZE_T = size_t;
using BOOL = int;
using VOID = void;
using PVOID = void *;
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define INFINITE 0xffffffffu
struct SRWLOCK { std::mutex value; };
struct CONDITION_VARIABLE { std::condition_variable_any value; };
static void AcquireSRWLockExclusive(SRWLOCK *p) { p->value.lock(); }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { p->value.unlock(); }
static void SleepConditionVariableSRW(CONDITION_VARIABLE *c, SRWLOCK *l, UINT, UINT) { c->value.wait(l->value); }
static void WakeAllConditionVariable(CONDITION_VARIABLE *c) { c->value.notify_all(); }
using PTP_CALLBACK_INSTANCE = void *;
struct Work;
using PTP_WORK = Work *;
using PTP_WORK_CALLBACK = void (*)(PTP_CALLBACK_INSTANCE, PVOID, PTP_WORK);
struct Pool { UINT most = 500, least = 0; SIZE_T reserve = 0; };
using PTP_POOL = Pool *;
struct TP_CALLBACK_ENVIRON { PTP_POOL pool = nullptr; };
struct TP_POOL_STACK_INFORMATION { SIZE_T StackReserve, StackCommit; };
struct Work {
    PTP_WORK_CALLBACK function;
    PVOID context;
    std::mutex lock;
    std::condition_variable changed;
    UINT submitted = 0, done = 0, concurrent = 0;
    bool stop = false;
    std::vector<std::thread> threads;
};
static std::atomic<int> pools{0}, works{0}, no_work{0}, most_concurrent{0};
static PTP_POOL CreateThreadpool(PVOID) { ++pools; return new Pool; }
static void CloseThreadpool(PTP_POOL p) { --pools; delete p; }
static void SetThreadpoolThreadMaximum(PTP_POOL p, UINT n) { p->most = n; }
static BOOL SetThreadpoolThreadMinimum(PTP_POOL p, UINT n) { p->least = n; return TRUE; }
static BOOL SetThreadpoolStackInformation(PTP_POOL p, TP_POOL_STACK_INFORMATION *s) { p->reserve = s->StackReserve; return TRUE; }
static void InitializeThreadpoolEnvironment(TP_CALLBACK_ENVIRON *e) { *e = {}; }
static void SetThreadpoolCallbackPool(TP_CALLBACK_ENVIRON *e, PTP_POOL p) { e->pool = p; }
static void DestroyThreadpoolEnvironment(TP_CALLBACK_ENVIRON *) {}
static PTP_WORK CreateThreadpoolWork(PTP_WORK_CALLBACK f, PVOID c, TP_CALLBACK_ENVIRON *e) {
    if (no_work) return nullptr;
    if (!e->pool || e->pool->most != 1 || e->pool->least != 1 || e->pool->reserve < (4u << 20)) std::abort();
    ++works;
    auto *w = new Work;
    w->function = f;
    w->context = c;
    // two threads on purpose: one job at a time must follow from the header
    for (int i = 0; i < 2; ++i) w->threads.emplace_back([w] {
        std::unique_lock<std::mutex> guard(w->lock);
        UINT &taken = w->concurrent;
        for (;;) {
            w->changed.wait(guard, [w, &taken] { return w->stop || taken < w->submitted; });
            if (taken >= w->submitted) return;
            ++taken;
            guard.unlock();
            w->function(nullptr, w->context, w);
            guard.lock();
            ++w->done;
            w->changed.notify_all();
        }
    });
    return w;
}
static void SubmitThreadpoolWork(PTP_WORK w) {
    std::lock_guard<std::mutex> guard(w->lock);
    ++w->submitted;
    w->changed.notify_all();
}
static void WaitForThreadpoolWorkCallbacks(PTP_WORK w, BOOL cancel) {
    if (cancel) std::abort(); // a cancelled callback would leave `active` set
    std::unique_lock<std::mutex> guard(w->lock);
    w->changed.wait(guard, [w] { return w->done == w->submitted; });
}
static void CloseThreadpoolWork(PTP_WORK w) {
    {
        std::lock_guard<std::mutex> guard(w->lock);
        if (w->done != w->submitted) std::abort(); // Win32 does not wait here
        w->stop = true;
        w->changed.notify_all();
    }
    for (auto &t : w->threads) t.join();
    --works;
    delete w;
}
#include "agx_d3d12_async_pso.h"

struct Views { UINT count, view[8]; };
struct Pso { std::atomic<int> compiled{0}; UINT expect = 0; };
struct Gate { std::mutex lock; std::condition_variable changed; bool open = true; std::atomic<int> inside{0}; };
static Gate gate;
static std::atomic<int> running{0};
static void compile(void *context, Pso *pso, const Views &views, UINT64 queued_at) {
    if (context != &gate || !queued_at) std::abort();
    const int now = ++running;
    if (now > most_concurrent) most_concurrent = now;
    ++gate.inside;
    { std::unique_lock<std::mutex> guard(gate.lock); gate.changed.wait(guard, [] { return gate.open; }); }
    if (views.count != pso->expect || views.view[7] != pso->expect * 3u) std::abort(); // the snapshot, not the caller's
    ++pso->compiled;
    --running;
}
static void set_gate(bool open) { std::lock_guard<std::mutex> guard(gate.lock); gate.open = open; gate.changed.notify_all(); }
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using Queue = AgxD3d12AsyncPso<Pso, Views>;
static int submit(Queue &q, Pso &p, UINT id) {
    Views views = {};
    p.expect = views.count = id;
    views.view[7] = id * 3u;
    const int result = q.Submit(compile, &gate, &p, views, 1);
    std::memset(&views, 0xcc, sizeof(views)); // the root signature is gone at once
    return result;
}
static void until(std::atomic<int> &value, int want) { while (value.load() < want) std::this_thread::yield(); }
int main() {
    { // unused: nothing is created, nothing waits
        Queue q{};
        Pso p;
        q.Forget(&p);
        q.Shutdown();
        CHECK(!pools && !works);
    }
    { // bounded: one runs, kDepth wait, the next is refused; order of destroy
        Queue q{};
        Pso p[7];
        set_gate(false);
        gate.inside = 0;
        CHECK(submit(q, p[0], 1) == 1);
        until(gate.inside, 1);
        for (UINT i = 1; i <= Queue::kDepth; ++i) CHECK(submit(q, p[i], i + 1) == 1);
        CHECK(submit(q, p[5], 6) == 0);
        q.Forget(&p[2]); // waiting: dropped without a compile, at once
        CHECK(submit(q, p[6], 7) == 1); // its place is free again
        std::atomic<int> forgotten{0};
        std::thread destroyer([&] { q.Forget(&p[0]); forgotten = 1; });
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK(!forgotten); // running: the destroyer waits
        set_gate(true);
        destroyer.join();
        CHECK(p[0].compiled == 1);
        until(p[6].compiled, 1);
        q.Shutdown();
        CHECK(p[1].compiled == 1 && p[2].compiled == 0 && p[3].compiled == 1 && p[4].compiled == 1 && !p[5].compiled);
        CHECK(!pools && !works);
        CHECK(submit(q, p[5], 6) == -1); // no worker after the device is gone
    }
    { // shutdown with one running and one waiting: the first ends, the second never starts
        Queue q{};
        Pso p[2];
        set_gate(false);
        gate.inside = 0;
        CHECK(submit(q, p[0], 1) == 1);
        until(gate.inside, 1);
        CHECK(submit(q, p[1], 2) == 1);
        std::thread opener([] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); set_gate(true); });
        q.Shutdown();
        CHECK(p[0].compiled == 1 && p[1].compiled == 0 && !running);
        opener.join();
        CHECK(!pools && !works);
    }
    { // no worker: refused for good, no pool left behind
        Queue q{};
        Pso p;
        no_work = 1;
        CHECK(submit(q, p, 1) == -1);
        no_work = 0;
        CHECK(submit(q, p, 1) == -1);
        CHECK(!pools && !works);
        q.Shutdown();
    }
    { // creations and destructions from several threads
        Queue q{};
        std::atomic<int> ran{0}, refused{0};
        std::vector<std::thread> threads;
        for (UINT t = 0; t < 4; ++t) threads.emplace_back([&, t] {
            for (UINT i = 0; i < 2000; ++i) {
                auto p = std::make_unique<Pso>();
                const int result = submit(q, *p, t * 2000 + i + 1);
                if (result < 0) std::abort();
                if (!result) ++refused;
                if (i & 1) while (result && !p->compiled) std::this_thread::yield();
                q.Forget(p.get());
                ran += p->compiled;
                std::memset(static_cast<void *>(p.get()), 0xcc, sizeof(Pso)); // a late worker would trip on it
            }
        });
        for (auto &t : threads) t.join();
        q.Shutdown();
        CHECK(ran > 0 && ran + refused <= 8000);
        CHECK(!pools && !works);
    }
    CHECK(most_concurrent == 1);
    std::puts("ASYNC_PSO_PASS");
}
