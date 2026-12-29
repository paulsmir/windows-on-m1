#pragma once
// The Win32 thread pool calls agx_d3d12_async_pso.h makes, over std::thread, with their documented contract.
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
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define DUPLICATE_SAME_ACCESS 2
using HANDLE = void *;
static thread_local std::atomic<int> priority{0};
static thread_local bool pool_thread;
static std::atomic<int> handles{0};
static void *GetCurrentThread() { return &priority; }
static void *GetCurrentProcess() { return nullptr; }
static BOOL DuplicateHandle(HANDLE, HANDLE from, HANDLE, HANDLE *to, UINT, BOOL, UINT) { ++handles; *to = from; return TRUE; }
static void CloseHandle(HANDLE) { --handles; }
static BOOL SetThreadPriority(HANDLE h, int value) { *static_cast<std::atomic<int> *>(h) = value; return TRUE; }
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
    if (!e->pool || e->pool->most != 2 || e->pool->least != 1 || e->pool->reserve < (4u << 20)) std::abort();
    ++works;
    auto *w = new Work;
    w->function = f;
    w->context = c;
    // more threads than the pool may have: the bound must follow from the header
    for (int i = 0; i < 4; ++i) w->threads.emplace_back([w] {
        pool_thread = true;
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
    // Not cancelling waits for callbacks whose thread has not begun: under the
    // loader lock (a device released in DllMain) such a thread never begins.
    if (!cancel) std::abort();
    std::unique_lock<std::mutex> guard(w->lock);
    w->submitted = w->concurrent; // what has not begun is dropped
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
