#pragma once
/* A thread of the driver that can be ended from anywhere, also from inside an
 * application's DllMain. There the caller holds the loader lock, and a thread
 * needs that lock to start and to exit: a wait for its handle never returns.
 * So Stop waits for the work, not for the thread:
 * - a thread that has not begun is cancelled and never touches the context;
 * - one that has begun signals Done as its last act on the context. The handle
 *   is waited for too: at process exit the thread was killed without Done;
 * - it holds a reference to this module until it has left the code.
 * What remains is the work itself: a kernel call must return, because the
 * context is freed after Stop. */
struct AgxD3d12Worker {
    enum { kCreated, kRunning, kCancelled };
    volatile LONG State, References;
    HANDLE Thread, Done;
    HMODULE Module;
    void (*Run)(void *context);
    void *Context;
};
static void AgxD3d12WorkerRelease(AgxD3d12Worker *worker) {
    if (InterlockedDecrement(&worker->References)) return;
    if (worker->Done) CloseHandle(worker->Done);
    HeapFree(GetProcessHeap(), 0, worker);
}
static DWORD WINAPI AgxD3d12WorkerMain(void *parameter) {
    auto *worker = static_cast<AgxD3d12Worker *>(parameter);
    const HMODULE module = worker->Module;
    if (InterlockedCompareExchange(&worker->State, AgxD3d12Worker::kRunning, AgxD3d12Worker::kCreated) ==
        AgxD3d12Worker::kCreated) {
        worker->Run(worker->Context);
        SetEvent(worker->Done);
    }
    AgxD3d12WorkerRelease(worker);
    FreeLibraryAndExitThread(module, 0);
}
static AgxD3d12Worker *AgxD3d12WorkerStart(void (*run)(void *), void *context) {
    auto *worker = static_cast<AgxD3d12Worker *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AgxD3d12Worker)));
    if (!worker) return nullptr;
    worker->References = 1;
    worker->Run = run;
    worker->Context = context;
    worker->Done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (worker->Done && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                           reinterpret_cast<LPCWSTR>(&AgxD3d12WorkerMain), &worker->Module)) {
        InterlockedIncrement(&worker->References); /* the thread's */
        worker->Thread = CreateThread(nullptr, 0, AgxD3d12WorkerMain, worker, 0, nullptr);
        if (worker->Thread) return worker;
        InterlockedDecrement(&worker->References);
        FreeLibrary(worker->Module);
    }
    AgxD3d12WorkerRelease(worker);
    return nullptr;
}
/* The caller has told the work to end. True: it never began, and its end is the
 * caller's. Otherwise it has done that itself or, at process exit, was killed,
 * perhaps inside one of its own locks: the caller must not take them. */
static bool AgxD3d12WorkerStop(AgxD3d12Worker *worker) {
    if (!worker) return true;
    const bool began = InterlockedCompareExchange(&worker->State, AgxD3d12Worker::kCancelled, AgxD3d12Worker::kCreated) !=
                       AgxD3d12Worker::kCreated;
    if (began) {
        const HANDLE ended[] = {worker->Done, worker->Thread};
        (void)WaitForMultipleObjects(2, ended, FALSE, INFINITE);
    }
    CloseHandle(worker->Thread);
    AgxD3d12WorkerRelease(worker);
    return !began;
}
