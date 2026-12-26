#pragma once
/* The compile workers of APPLE_AGX_D3D12_ASYNC_PSO=1.
 *
 * START-REST (EXP3271): a pipeline created by the thread that presents was
 * compiled inside its CreatePipelineState and the whole frame waited for it.
 * EXP3286: a game that creates pipelines while it is played had 186 such
 * compiles, 45 of them (1.1 s) in one frame, on the thread that records and
 * executes as well; a queue of 4 was full at once.
 *
 * A pipeline takes two steps. The map step translates its shaders and gives
 * recording the slots its root arguments go to; the compile step makes the
 * programs. Workers do all waiting map steps first, so recording seldom
 * waits; an execution brings the pipelines it needs to the front and compiles
 * those nobody has started itself.
 * Invariants:
 * - the pipeline's own locks and states decide who maps and who compiles: a
 *   second thread waits for the first and finds the result, nothing is done
 *   twice, and a job may be taken away at any time before its compile;
 * - a job is only the pipeline: what the compile needs from the root
 *   signature, which the application may destroy after the creation, is copied
 *   into the pipeline before Submit();
 * - Forget() returns only when no worker uses the pipeline, so its storage can
 *   go; Shutdown() likewise for the whole device;
 * - a worker runs below the game's threads, except a job an execution waits
 *   for: it gets the normal priority until that job is done (Front, Hurry);
 * - when kDepth pipelines wait, Submit() refuses and the caller compiles at
 *   once, as without the switch.
 * Two workers: tests/test_compile_threads.py compiles on several threads.
 * Win32 thread pool API only (a private pool, so its stack size and priority
 * are ours and nobody waits for the loader lock at shutdown). */
enum AgxPsoStep { kAgxPsoMap, kAgxPsoCompile };
template <typename Pso>
struct AgxD3d12AsyncPso {
    static constexpr UINT kDepth = 256, kWorkers = 2;
    static constexpr SIZE_T kStackReserve = 8u << 20;
    typedef void (*Run)(void *context, Pso *pso, AgxPsoStep step, UINT64 queued_at);
    struct Job {
        Pso *pso;
        UINT64 queued_at;
        BOOL mapped; /* a worker has the map step, or had it */
    };
    /* All zero is the valid empty state (the device memsets itself). */
    SRWLOCK lock;
    CONDITION_VARIABLE idle;
    PTP_POOL pool;
    PTP_WORK work;
    Run run;
    void *context;
    Pso *running[kWorkers];
    BOOL present[kWorkers]; /* the callback that owns running[i] is inside */
    HANDLE thread[kWorkers]; /* its thread, to raise its priority; may be null */
    BOOL raised[kWorkers];
    UINT active;            /* callbacks submitted or inside */
    BOOL refused;           /* no worker could be made, or the device is going away */
    UINT count, urgent;     /* job[0..urgent) are needed by an execution */
    Job job[kDepth];

    /* lock held */
    void Remove(UINT i) {
        for (--count; i < count; ++i) job[i] = job[i + 1u];
    }
    void Raise(UINT slot, BOOL up) {
        if (raised[slot] == up || !thread[slot]) return;
        raised[slot] = up;
        SetThreadPriority(thread[slot], up ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
    }
    UINT Find(const Pso *pso) const {
        UINT i = 0;
        while (i < count && job[i].pso != pso) ++i;
        return i;
    }
    static VOID CALLBACK Callback(PTP_CALLBACK_INSTANCE, PVOID self_pointer, PTP_WORK) {
        auto *self = static_cast<AgxD3d12AsyncPso *>(self_pointer);
        /* the game's threads first; the pool and its threads are ours */
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        HANDLE thread = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &thread, 0, FALSE,
                             DUPLICATE_SAME_ACCESS)) thread = nullptr;
        AcquireSRWLockExclusive(&self->lock);
        UINT slot = 0;
        while (self->present[slot]) ++slot; /* active <= kWorkers */
        self->present[slot] = TRUE;
        self->thread[slot] = thread;
        self->raised[slot] = FALSE;
        while (self->count) {
            UINT i = 0;
            if (!self->urgent)
                while (i < self->count && self->job[i].mapped) ++i;
            const AgxPsoStep step = self->urgent || i == self->count ? kAgxPsoCompile : kAgxPsoMap;
            if (step == kAgxPsoCompile) i = 0;
            self->Raise(slot, self->urgent != 0);
            const Job job = self->job[i];
            if (step == kAgxPsoMap) {
                self->job[i].mapped = TRUE;
            } else {
                self->Remove(0);
                if (self->urgent) --self->urgent;
            }
            self->running[slot] = job.pso;
            const Run run = self->run;
            void *const context = self->context;
            ReleaseSRWLockExclusive(&self->lock);
            run(context, job.pso, step, job.queued_at);
            AcquireSRWLockExclusive(&self->lock);
            self->running[slot] = nullptr;
            WakeAllConditionVariable(&self->idle);
        }
        self->present[slot] = FALSE;
        self->thread[slot] = nullptr;
        --self->active;
        ReleaseSRWLockExclusive(&self->lock);
        if (thread) CloseHandle(thread);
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
            SetThreadpoolThreadMaximum(pool, kWorkers);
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
    int Submit(Run function, void *function_context, Pso *pso, UINT64 now) {
        int result = 0;
        AcquireSRWLockExclusive(&lock);
        if (!Start()) {
            result = -1;
        } else if (count < kDepth) {
            run = function;
            context = function_context;
            job[count++] = {pso, now, FALSE};
            result = 1;
            if (active < kWorkers) {
                ++active;
                SubmitThreadpoolWork(work);
            }
        }
        ReleaseSRWLockExclusive(&lock);
        return result;
    }
    /* An execution needs the pipeline: behind the ones it named before. */
    void Front(const Pso *pso) {
        AcquireSRWLockExclusive(&lock);
        UINT i = Find(pso);
        if (i < count && i >= urgent) {
            const Job needed = job[i];
            for (; i > urgent; --i) job[i] = job[i - 1u];
            job[urgent++] = needed;
        }
        ReleaseSRWLockExclusive(&lock);
    }
    /* The caller is about to wait for whoever works on it. */
    void Hurry(const Pso *pso) {
        AcquireSRWLockExclusive(&lock);
        for (UINT i = 0; i < kWorkers; ++i)
            if (running[i] == pso) Raise(i, TRUE);
        ReleaseSRWLockExclusive(&lock);
    }
    /* True when no worker had started its compile: the caller does it. Forget
     * for a pipeline that is going away. */
    bool Take(const Pso *pso) {
        AcquireSRWLockExclusive(&lock);
        const UINT i = Find(pso);
        const bool found = i < count;
        if (found) {
            Remove(i);
            if (i < urgent) --urgent;
        }
        ReleaseSRWLockExclusive(&lock);
        return found;
    }
    /* The pipeline is destroyed: drop its job, or wait until it is done. */
    void Forget(const Pso *pso) {
        (void)Take(pso);
        Hurry(pso);
        AcquireSRWLockExclusive(&lock);
        for (UINT i = 0; i < kWorkers;) {
            if (running[i] != pso) {
                ++i;
                continue;
            }
            SleepConditionVariableSRW(&idle, &lock, INFINITE, 0);
            i = 0;
        }
        ReleaseSRWLockExclusive(&lock);
    }
    /* The device goes away; its owner still lives. No Submit afterwards. */
    void Shutdown() {
        AcquireSRWLockExclusive(&lock);
        count = urgent = 0;
        refused = TRUE;
        PTP_WORK last_work = work;
        PTP_POOL last_pool = pool;
        work = nullptr;
        pool = nullptr;
        ReleaseSRWLockExclusive(&lock);
        if (last_work) {
            /* Cancelled: a callback whose thread has not begun. In an
             * application's DllMain that thread cannot begin (it needs the
             * loader lock), and there is no job left for it. `active` stays
             * set, but nobody submits any more. */
            WaitForThreadpoolWorkCallbacks(last_work, TRUE);
            CloseThreadpoolWork(last_work);
        }
        if (last_pool) CloseThreadpool(last_pool);
    }
};
