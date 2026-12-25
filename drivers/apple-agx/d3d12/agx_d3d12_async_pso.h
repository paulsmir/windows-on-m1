#pragma once
/* START-REST (EXP3271, frames 2 and 3 of a scored run): a pipeline created
 * by the thread that presents is compiled inside its CreatePipelineState,
 * and the whole frame waits for it (three compute pipelines, 47 ms), while
 * the same thread then works for 51 ms without a driver call.
 * APPLE_AGX_D3D12_ASYNC_PSO=1 gives such a compile to one worker thread.
 *
 * This driver already compiles lazily at the first record (EAGER_PSO=0), so
 * a creation that returns before its compile is a supported state.
 * Invariants:
 * - the pipeline's own compile_lock and S_FALSE state decide who compiles: a
 *   record that comes first compiles itself, one that comes in between waits,
 *   and the worker then finds the result (it never compiles twice);
 * - a job holds a copy of what the compile needs from the root signature,
 *   which the application may destroy after the creation;
 * - Forget() returns only when the worker no longer uses the pipeline, so
 *   its storage can go; Shutdown() likewise for the whole device;
 * - at most kDepth pipelines wait. When the queue is full Submit() refuses
 *   and the caller compiles at once, as without the switch: a long load
 *   cannot pile compiles up in front of the frame that follows it.
 * Win32 thread pool API only (a private pool of one thread, so its stack
 * size is ours and nobody waits for the loader lock at shutdown). */
template <typename Pso, typename Views>
struct AgxD3d12AsyncPso {
    static constexpr UINT kDepth = 4;
    static constexpr SIZE_T kStackReserve = 8u << 20;
    typedef void (*Run)(void *context, Pso *pso, const Views &views, UINT64 queued_at);
    struct Job {
        Pso *pso;
        UINT64 queued_at;
        Views views;
    };
    /* All zero is the valid empty state (the device memsets itself). */
    SRWLOCK lock;
    CONDITION_VARIABLE idle;
    PTP_POOL pool;
    PTP_WORK work;
    Run run;
    void *context;
    Pso *running;
    BOOL active;  /* a callback is submitted or runs */
    BOOL refused; /* no worker could be made, or the device is going away */
    UINT head, count;
    Job job[kDepth];

    static VOID CALLBACK Callback(PTP_CALLBACK_INSTANCE, PVOID self_pointer, PTP_WORK) {
        auto *self = static_cast<AgxD3d12AsyncPso *>(self_pointer);
        AcquireSRWLockExclusive(&self->lock);
        while (self->count) {
            const Job job = self->job[self->head];
            self->head = (self->head + 1u) % kDepth;
            --self->count;
            self->running = job.pso;
            const Run run = self->run;
            void *const context = self->context;
            ReleaseSRWLockExclusive(&self->lock);
            run(context, job.pso, job.views, job.queued_at);
            AcquireSRWLockExclusive(&self->lock);
            self->running = nullptr;
            WakeAllConditionVariable(&self->idle);
        }
        self->active = FALSE;
        ReleaseSRWLockExclusive(&self->lock);
    }
    /* lock held */
    bool Start() {
        if (work) return true;
        if (refused) return false;
        pool = CreateThreadpool(nullptr);
        if (pool) {
            TP_CALLBACK_ENVIRON environment;
            TP_POOL_STACK_INFORMATION stack = {};
            stack.StackReserve = kStackReserve;
            stack.StackCommit = 64u << 10;
            SetThreadpoolThreadMaximum(pool, 1);
            InitializeThreadpoolEnvironment(&environment);
            SetThreadpoolCallbackPool(&environment, pool);
            if (SetThreadpoolStackInformation(pool, &stack) && SetThreadpoolThreadMinimum(pool, 1))
                work = CreateThreadpoolWork(Callback, this, &environment);
            DestroyThreadpoolEnvironment(&environment);
        }
        if (work) return true;
        if (pool) CloseThreadpool(pool);
        pool = nullptr;
        refused = TRUE;
        return false;
    }
    /* 1 queued, 0 queue full (compile now), -1 no worker (compile now) */
    int Submit(Run function, void *function_context, Pso *pso, const Views &views, UINT64 now) {
        int result = 0;
        AcquireSRWLockExclusive(&lock);
        if (!Start()) {
            result = -1;
        } else if (count < kDepth) {
            run = function;
            context = function_context;
            Job &slot = job[(head + count) % kDepth];
            slot.pso = pso;
            slot.queued_at = now;
            slot.views = views;
            ++count;
            result = 1;
            if (!active) {
                active = TRUE;
                SubmitThreadpoolWork(work);
            }
        }
        ReleaseSRWLockExclusive(&lock);
        return result;
    }
    /* The pipeline is destroyed: drop its job, or wait until it is done. */
    void Forget(const Pso *pso) {
        AcquireSRWLockExclusive(&lock);
        UINT kept = 0;
        for (UINT i = 0; i < count; ++i) {
            const UINT from = (head + i) % kDepth, to = (head + kept) % kDepth;
            if (job[from].pso == pso) continue;
            if (from != to) job[to] = job[from];
            ++kept;
        }
        count = kept;
        while (running == pso) SleepConditionVariableSRW(&idle, &lock, INFINITE, 0);
        ReleaseSRWLockExclusive(&lock);
    }
    /* The device goes away; its owner still lives. No Submit afterwards. */
    void Shutdown() {
        AcquireSRWLockExclusive(&lock);
        count = 0;
        refused = TRUE;
        PTP_WORK last_work = work;
        PTP_POOL last_pool = pool;
        work = nullptr;
        pool = nullptr;
        ReleaseSRWLockExclusive(&lock);
        if (last_work) {
            WaitForThreadpoolWorkCallbacks(last_work, FALSE);
            CloseThreadpoolWork(last_work);
        }
        if (last_pool) CloseThreadpool(last_pool);
    }
};
