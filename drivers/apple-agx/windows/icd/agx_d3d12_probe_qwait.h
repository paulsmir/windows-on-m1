#ifndef AGX_D3D12_PROBE_QWAIT_H
#define AGX_D3D12_PROBE_QWAIT_H
/* QWAIT: ID3D12CommandQueue::Wait must order later
 * ExecuteCommandLists on that queue. Each list copies one 8 KiB chunk UPLOAD -> READBACK; the
 * READBACK bytes are the observable: before the fence the waited lists' chunks must still hold
 * the 0xAA fill, after it the pattern. Variants, each with its own AGX_D3D12_QWAIT_<V> line:
 *   CPULATE  Wait(F,1), Execute, 50 ms, CPU Signal(F,1)
 *   OTHERQ   Wait(F,1) on Q; Q2: Wait(H,1), Signal(F,1); 50 ms; CPU Signal(H,1)
 *   ALREADY  F already 1: Wait(F,1), Execute; Execute returns < 50 ms, no Signal needed
 *   CROSS    A: Signal(FA,1) Wait(FB,1) Execute; B: Signal(FB,1) Wait(FA,1) Execute; both < 2 s
 *   TEARDOWN Q3: Wait(N,1) never signalled, Execute, Release(Q3) in a thread; reported, not
 *            gated: the runtime may itself wait for the queue's work (then N is signalled).
 * QWAIT_SIGNAL_QPC lines give the CPU Signal time for joining with umd.log KMD stamps. */
#define QWAIT_CHUNK 8192u
#define QWAIT_LISTS 8u
#define QWAIT_FILL 0xAAu

static unsigned char qwait_pattern(unsigned i) { return (unsigned char)(i * 29u + 11u); }

typedef struct {
    ID3D12Device *device;
    ID3D12Resource *upload, *readback;
    unsigned char *rb; /* persistently mapped READBACK */
    ID3D12CommandAllocator *alloc;
    ID3D12GraphicsCommandList *list[QWAIT_LISTS];
} QWAIT_CTX;

/* chunks [first, first + count) of the READBACK buffer: 0 = all fill, 1 = all pattern, 2 = mixed */
static int qwait_state(const QWAIT_CTX *c, unsigned first, unsigned count) {
    unsigned fill = 0, pat = 0, n = count * QWAIT_CHUNK;
    for (unsigned i = first * QWAIT_CHUNK; i < first * QWAIT_CHUNK + n; ++i) {
        fill += c->rb[i] == QWAIT_FILL;
        pat += c->rb[i] == qwait_pattern(i);
    }
    return fill == n ? 0 : pat == n ? 1 : 2;
}
static void qwait_reset(QWAIT_CTX *c) { memset(c->rb, QWAIT_FILL, QWAIT_CHUNK * QWAIT_LISTS); }

static HRESULT qwait_setup(ID3D12Device *device, QWAIT_CTX *c) {
    unsigned char *bytes = NULL;
    HRESULT hr;
    memset(c, 0, sizeof(*c));
    c->device = device;
    c->upload = committed_buffer(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    c->readback = committed_buffer(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    hr = c->upload && c->readback ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(c->upload, 0, NULL, (void **)&bytes);
    if (SUCCEEDED(hr)) {
        for (unsigned i = 0; i < QWAIT_CHUNK * QWAIT_LISTS; ++i) bytes[i] = qwait_pattern(i);
        ID3D12Resource_Unmap(c->upload, 0, NULL);
        hr = ID3D12Resource_Map(c->readback, 0, NULL, (void **)&c->rb);
    }
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                &IID_ID3D12CommandAllocator, (void **)&c->alloc);
    for (unsigned k = 0; k < QWAIT_LISTS && SUCCEEDED(hr); ++k) {
        hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, c->alloc, NULL,
                                            &IID_ID3D12GraphicsCommandList, (void **)&c->list[k]);
        if (SUCCEEDED(hr)) {
            ID3D12GraphicsCommandList_CopyBufferRegion(c->list[k], c->readback, k * QWAIT_CHUNK, c->upload,
                                                       k * QWAIT_CHUNK, QWAIT_CHUNK);
            hr = ID3D12GraphicsCommandList_Close(c->list[k]);
        }
    }
    if (SUCCEEDED(hr)) qwait_reset(c);
    printf("QWAIT setup hr=0x%08lx\n", (unsigned long)hr);
    return hr;
}
static void qwait_free(QWAIT_CTX *c) {
    for (unsigned k = 0; k < QWAIT_LISTS; ++k) if (c->list[k]) ID3D12GraphicsCommandList_Release(c->list[k]);
    if (c->alloc) ID3D12CommandAllocator_Release(c->alloc);
    if (c->readback) { if (c->rb) ID3D12Resource_Unmap(c->readback, 0, NULL); ID3D12Resource_Release(c->readback); }
    if (c->upload) ID3D12Resource_Release(c->upload);
}
static void qwait_exec(ID3D12CommandQueue *q, QWAIT_CTX *c, unsigned first, unsigned count) {
    for (unsigned k = first; k < first + count; ++k) {
        ID3D12CommandList *one[] = {(ID3D12CommandList *)c->list[k]};
        ID3D12CommandQueue_ExecuteCommandLists(q, 1, one);
    }
}
static HRESULT qwait_fence(ID3D12Device *device, UINT64 initial, ID3D12Fence **out) {
    return ID3D12Device_CreateFence(device, initial, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)out);
}
static int qwait_await(ID3D12Fence *f, UINT64 v, DWORD ms) {
    for (DWORD t = 0; t < ms; t += 5) { if (ID3D12Fence_GetCompletedValue(f) >= v) return 1; Sleep(5); }
    return ID3D12Fence_GetCompletedValue(f) >= v;
}
static void qwait_signal_cpu(ID3D12Fence *f, UINT64 v, const char *variant) {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    printf("QWAIT_SIGNAL_QPC %s %lld\n", variant, (long long)q.QuadPart);
    (void)ID3D12Fence_Signal(f, v);
}
static HRESULT qwait_queue(ID3D12Device *device, ID3D12CommandQueue **out) {
    D3D12_COMMAND_QUEUE_DESC desc = {D3D12_COMMAND_LIST_TYPE_DIRECT};
    return ID3D12Device_CreateCommandQueue(device, &desc, &IID_ID3D12CommandQueue, (void **)out);
}

typedef struct { ID3D12CommandQueue *queue; volatile LONG done; } QWAIT_RELEASE;
static DWORD WINAPI qwait_release_thread(LPVOID p) {
    QWAIT_RELEASE *r = (QWAIT_RELEASE *)p;
    ID3D12CommandQueue_Release(r->queue);
    InterlockedExchange(&r->done, 1);
    return 0;
}

static int qwait(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *unused, UINT64 base) {
    QWAIT_CTX c;
    ID3D12Fence *f = NULL, *g = NULL, *h = NULL, *fa = NULL, *fb = NULL, *ga = NULL, *gb = NULL, *n = NULL;
    ID3D12CommandQueue *q2 = NULL, *q3 = NULL;
    int failed = 0;
    (void)unused; (void)base;
    HRESULT hr = qwait_setup(device, &c);
    if (SUCCEEDED(hr)) hr = qwait_queue(device, &q2);
    if (FAILED(hr)) { printf("AGX_D3D12_QWAIT: FAIL setup hr=0x%08lx\n", (unsigned long)hr); qwait_free(&c); return 1; }

    {   /* CPULATE */
        int before, after, gdone;
        hr = qwait_fence(device, 0, &f);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &g);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, f, 1);
        if (SUCCEEDED(hr)) { qwait_exec(queue, &c, 0, QWAIT_LISTS); hr = ID3D12CommandQueue_Signal(queue, g, 1); }
        Sleep(50);
        before = qwait_state(&c, 0, QWAIT_LISTS);
        gdone = (int)ID3D12Fence_GetCompletedValue(g);
        if (f) qwait_signal_cpu(f, 1, "CPULATE");
        after = g && qwait_await(g, 1, 2000) ? qwait_state(&c, 0, QWAIT_LISTS) : -1;
        printf("QWAIT CPULATE hr=0x%08lx before %d g_before %d after %d\n", (unsigned long)hr, before, gdone, after);
        printf("AGX_D3D12_QWAIT_CPULATE: %s\n", SUCCEEDED(hr) && before == 0 && !gdone && after == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && before == 0 && !gdone && after == 1);
    }
    qwait_reset(&c);
    {   /* OTHERQ: F is signalled by Q2 behind its own CPU-gated wait on H */
        int before, after;
        ID3D12Fence *f2 = NULL;
        hr = qwait_fence(device, 0, &f2);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &h);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, f2, 1);
        if (SUCCEEDED(hr)) { qwait_exec(queue, &c, 0, QWAIT_LISTS); hr = ID3D12CommandQueue_Signal(queue, g, 2); }
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(q2, h, 1);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(q2, f2, 1);
        Sleep(50);
        before = qwait_state(&c, 0, QWAIT_LISTS);
        if (h) qwait_signal_cpu(h, 1, "OTHERQ");
        after = qwait_await(g, 2, 2000) ? qwait_state(&c, 0, QWAIT_LISTS) : -1;
        printf("QWAIT OTHERQ hr=0x%08lx before %d after %d\n", (unsigned long)hr, before, after);
        printf("AGX_D3D12_QWAIT_OTHERQ: %s\n", SUCCEEDED(hr) && before == 0 && after == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && before == 0 && after == 1);
        if (f2) ID3D12Fence_Release(f2);
    }
    qwait_reset(&c);
    {   /* ALREADY: a reached value must not delay the Execute or need a Signal */
        LARGE_INTEGER fq, t0, t1;
        double ms;
        int after;
        QueryPerformanceFrequency(&fq);
        hr = ID3D12CommandQueue_Wait(queue, f, 1); /* f reached 1 in CPULATE */
        QueryPerformanceCounter(&t0);
        if (SUCCEEDED(hr)) { qwait_exec(queue, &c, 0, QWAIT_LISTS); hr = ID3D12CommandQueue_Signal(queue, g, 3); }
        QueryPerformanceCounter(&t1);
        ms = 1e3 * (double)(t1.QuadPart - t0.QuadPart) / (double)fq.QuadPart;
        after = qwait_await(g, 3, 2000) ? qwait_state(&c, 0, QWAIT_LISTS) : -1;
        printf("QWAIT ALREADY hr=0x%08lx execute_ms %.2f after %d\n", (unsigned long)hr, ms, after);
        printf("AGX_D3D12_QWAIT_ALREADY: %s\n", SUCCEEDED(hr) && ms < 50.0 && after == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && ms < 50.0 && after == 1);
    }
    qwait_reset(&c);
    {   /* CROSS: each queue waits on the value the other signalled first */
        int a = 0, b = 0, sa = -1, sb = -1;
        hr = qwait_fence(device, 0, &fa);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &fb);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &ga);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &gb);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(queue, fa, 1);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, fb, 1);
        if (SUCCEEDED(hr)) { qwait_exec(queue, &c, 0, QWAIT_LISTS / 2); hr = ID3D12CommandQueue_Signal(queue, ga, 1); }
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(q2, fb, 1);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(q2, fa, 1);
        if (SUCCEEDED(hr)) { qwait_exec(q2, &c, QWAIT_LISTS / 2, QWAIT_LISTS / 2); hr = ID3D12CommandQueue_Signal(q2, gb, 1); }
        if (SUCCEEDED(hr)) { a = qwait_await(ga, 1, 2000); b = qwait_await(gb, 1, 2000); }
        if (a) sa = qwait_state(&c, 0, QWAIT_LISTS / 2);
        if (b) sb = qwait_state(&c, QWAIT_LISTS / 2, QWAIT_LISTS / 2);
        printf("QWAIT CROSS hr=0x%08lx a %d b %d chunks %d %d\n", (unsigned long)hr, a, b, sa, sb);
        printf("AGX_D3D12_QWAIT_CROSS: %s\n", SUCCEEDED(hr) && sa == 1 && sb == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && sa == 1 && sb == 1);
    }
    qwait_reset(&c);
    {   /* TEARDOWN: reported; a never-signalled Wait must not hang the process */
        QWAIT_RELEASE r = {NULL, 0};
        HANDLE t = NULL;
        int returned = 0, rescued = 0, nfence = 0;
        hr = qwait_queue(device, &q3);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &n);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(q3, n, 1);
        if (SUCCEEDED(hr)) qwait_exec(q3, &c, 0, 1);
        if (SUCCEEDED(hr)) {
            r.queue = q3; q3 = NULL;
            t = CreateThread(NULL, 0, qwait_release_thread, &r, 0, NULL);
            for (int i = 0; t && i < 600 && !r.done; ++i) Sleep(5);
            returned = (int)r.done;
            if (!returned) { qwait_signal_cpu(n, 1, "TEARDOWN"); rescued = 1; for (int i = 0; t && i < 400 && !r.done; ++i) Sleep(5); }
            nfence = (int)r.done;
        }
        printf("QWAIT TEARDOWN hr=0x%08lx released_unsignalled %d rescued %d released %d\n",
               (unsigned long)hr, returned, rescued, nfence);
        printf("AGX_D3D12_QWAIT_TEARDOWN: %s (%s)\n", SUCCEEDED(hr) && nfence ? "PASS" : "FAIL",
               returned ? "released without the signal" : rescued && nfence ? "runtime waited for the queue" : "hang");
        failed |= !(SUCCEEDED(hr) && nfence);
        if (t) { if (r.done) CloseHandle(t); /* else leaked: the process exit reclaims it */ }
    }
    if (f) ID3D12Fence_Release(f);
    if (g) ID3D12Fence_Release(g);
    if (h) ID3D12Fence_Release(h);
    if (fa) ID3D12Fence_Release(fa);
    if (fb) ID3D12Fence_Release(fb);
    if (ga) ID3D12Fence_Release(ga);
    if (gb) ID3D12Fence_Release(gb);
    if (n) ID3D12Fence_Release(n);
    if (q2) ID3D12CommandQueue_Release(q2);
    if (q3) ID3D12CommandQueue_Release(q3);
    qwait_free(&c);
    printf("AGX_D3D12_QWAIT: %s\n", failed ? "FAIL" : "PASS");
    return failed;
}
/* QWAITLIFE (named step, fresh device, opt-in). An application
 * may Reset a command list right after ExecuteCommandLists returns, and may reset its allocator and release the
 * list's resources right after its own fence after the Execute completes. With the bridge (APPLE_AGX_D3D12_QUEUE_INGRESS) the Execute is deferred behind a
 * pending queue Wait, so the driver must replay what was recorded at Execute (not the list's later content) and must
 * not touch anything after the application's fence has passed. Lines AGX_D3D12_QWAITLIFE_<V>:
 *   SNAP  Wait(F,1); Execute(L: chunk 0 <- U0); Reset(L) at once and record chunk 1 <- U1; Execute(L) again;
 *         Signal(G,1); 50 ms (both chunks still fill, G not reached); CPU Signal(F,1); await G: chunk 0 = U0's bytes and
 *         chunk 1 = U1's (a replay of the reset list's new content into chunk 0, or a lost first Execute, fails).
 *   FREE  right after G: reset both allocators, release L, U0, U1; new UPLOAD buffers of the same size filled with
 *         0x55; 50 ms: the READBACK is unchanged (no replay after the fence). Then a fresh Execute on the same queue
 *         copies a third chunk and completes (the device and queue still work).
 * Nothing is deferred without the bridge: the step must also be GREEN with it off. */
#define QWAITLIFE_GARBAGE 0x55u
static unsigned char qwaitlife_pattern(unsigned buffer, unsigned i) { return (unsigned char)(i * 13u + 7u + buffer * 101u); }
static ID3D12Resource *qwaitlife_upload(ID3D12Device *device, unsigned buffer, unsigned char fill_or_pattern) {
    ID3D12Resource *upload = committed_buffer(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    unsigned char *bytes = NULL;
    if (upload && SUCCEEDED(ID3D12Resource_Map(upload, 0, NULL, (void **)&bytes))) {
        for (unsigned i = 0; i < QWAIT_CHUNK; ++i) bytes[i] = fill_or_pattern ? fill_or_pattern : qwaitlife_pattern(buffer, i);
        ID3D12Resource_Unmap(upload, 0, NULL);
    }
    return upload;
}
/* chunk k of the READBACK against buffer b's pattern: 0 = all fill, 1 = all pattern, 2 = mixed */
static int qwaitlife_chunk(const unsigned char *rb, unsigned k, unsigned b) {
    unsigned fill = 0, pat = 0;
    for (unsigned i = 0; i < QWAIT_CHUNK; ++i) {
        fill += rb[k * QWAIT_CHUNK + i] == QWAIT_FILL;
        pat += rb[k * QWAIT_CHUNK + i] == qwaitlife_pattern(b, i);
    }
    return fill == QWAIT_CHUNK ? 0 : pat == QWAIT_CHUNK ? 1 : 2;
}
static int qwait_life(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *unused, UINT64 base) {
    ID3D12Resource *u0 = NULL, *u1 = NULL, *u2 = NULL, *rb = NULL;
    ID3D12CommandAllocator *a0 = NULL, *a1 = NULL, *a2 = NULL;
    ID3D12GraphicsCommandList *l = NULL, *l2 = NULL;
    ID3D12Fence *f = NULL, *g = NULL;
    unsigned char *bytes = NULL;
    int failed = 0, snap0 = -1, snap1 = -1, before0 = -1, before1 = -1, gbefore = -1;
    HRESULT hr;
    (void)unused; (void)base;
    u0 = qwaitlife_upload(device, 0, 0);
    u1 = qwaitlife_upload(device, 1, 0);
    u2 = qwaitlife_upload(device, 2, 0);
    rb = committed_buffer(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    hr = u0 && u1 && u2 && rb ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(rb, 0, NULL, (void **)&bytes);
    if (SUCCEEDED(hr)) memset(bytes, QWAIT_FILL, 3u * QWAIT_CHUNK);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&a0);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&a1);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&a2);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &f);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &g);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, a0, NULL,
                                                           &IID_ID3D12GraphicsCommandList, (void **)&l);
    printf("QWAITLIFE setup hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) { printf("AGX_D3D12_QWAITLIFE: FAIL setup\n"); failed = 1; goto done; }

    {   /* SNAP */
        ID3D12CommandList *one[] = {(ID3D12CommandList *)l};
        ID3D12GraphicsCommandList_CopyBufferRegion(l, rb, 0, u0, 0, QWAIT_CHUNK);
        hr = ID3D12GraphicsCommandList_Close(l);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, f, 1);
        if (SUCCEEDED(hr)) ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one);
        /* legal at once: the list (not its allocator a0) is reset onto a1 and re-recorded */
        if (SUCCEEDED(hr)) hr = ID3D12GraphicsCommandList_Reset(l, a1, NULL);
        if (SUCCEEDED(hr)) {
            ID3D12GraphicsCommandList_CopyBufferRegion(l, rb, QWAIT_CHUNK, u1, 0, QWAIT_CHUNK);
            hr = ID3D12GraphicsCommandList_Close(l);
        }
        if (SUCCEEDED(hr)) ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(queue, g, 1);
        Sleep(50);
        before0 = qwaitlife_chunk(bytes, 0, 0);
        before1 = qwaitlife_chunk(bytes, 1, 1);
        gbefore = (int)ID3D12Fence_GetCompletedValue(g);
        qwait_signal_cpu(f, 1, "QWAITLIFE");
        if (SUCCEEDED(hr) && qwait_await(g, 1, 2000)) {
            snap0 = qwaitlife_chunk(bytes, 0, 0);
            snap1 = qwaitlife_chunk(bytes, 1, 1);
        }
        printf("QWAITLIFE SNAP hr=0x%08lx before %d %d g_before %d after %d %d\n", (unsigned long)hr, before0, before1,
               gbefore, snap0, snap1);
        /* before: reported, not gated (a driver without C2 runs the lists before the Signal: QWAIT CPULATE gates that) */
        printf("AGX_D3D12_QWAITLIFE_SNAP: %s\n", SUCCEEDED(hr) && snap0 == 1 && snap1 == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && snap0 == 1 && snap1 == 1);
    }
    if (snap0 < 0) {
        /* G never reached: the deferred work may still be pending, so nothing is released early (that is SNAP's fail) */
        printf("AGX_D3D12_QWAITLIFE_FREE: FAIL (skipped: G not reached)\n");
        failed = 1;
    } else {   /* FREE: everything the deferred lists used goes right after the application's fence */
        ID3D12Resource *junk[2] = {NULL, NULL};
        unsigned char kept[2 * QWAIT_CHUNK];
        int unchanged, fresh = -1;
        memcpy(kept, bytes, sizeof(kept));
        hr = ID3D12CommandAllocator_Reset(a0);
        if (SUCCEEDED(hr)) hr = ID3D12CommandAllocator_Reset(a1);
        ID3D12GraphicsCommandList_Release(l); l = NULL;
        ID3D12Resource_Release(u0); u0 = NULL;
        ID3D12Resource_Release(u1); u1 = NULL;
        junk[0] = qwaitlife_upload(device, 0, QWAITLIFE_GARBAGE); /* likely to reuse the released memory */
        junk[1] = qwaitlife_upload(device, 1, QWAITLIFE_GARBAGE);
        Sleep(50);
        unchanged = !memcmp(kept, bytes, sizeof(kept));
        if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, a2, NULL,
                                                               &IID_ID3D12GraphicsCommandList, (void **)&l2);
        if (SUCCEEDED(hr)) {
            ID3D12CommandList *one[] = {(ID3D12CommandList *)l2};
            ID3D12GraphicsCommandList_CopyBufferRegion(l2, rb, 2u * QWAIT_CHUNK, u2, 0, QWAIT_CHUNK);
            hr = ID3D12GraphicsCommandList_Close(l2);
            if (SUCCEEDED(hr)) ID3D12CommandQueue_ExecuteCommandLists(queue, 1, one);
            if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(queue, g, 2);
            if (SUCCEEDED(hr) && qwait_await(g, 2, 2000)) fresh = qwaitlife_chunk(bytes, 2, 2);
        }
        unchanged &= !memcmp(kept, bytes, sizeof(kept));
        printf("QWAITLIFE FREE hr=0x%08lx unchanged %d fresh %d removed 0x%08lx\n", (unsigned long)hr, unchanged, fresh,
               (unsigned long)ID3D12Device_GetDeviceRemovedReason(device));
        printf("AGX_D3D12_QWAITLIFE_FREE: %s\n", SUCCEEDED(hr) && unchanged && fresh == 1 ? "PASS" : "FAIL");
        failed |= !(SUCCEEDED(hr) && unchanged && fresh == 1);
        if (junk[0]) ID3D12Resource_Release(junk[0]);
        if (junk[1]) ID3D12Resource_Release(junk[1]);
    }
    printf("AGX_D3D12_QWAITLIFE: %s\n", failed ? "FAIL" : "PASS");
done:
    if (l) ID3D12GraphicsCommandList_Release(l);
    if (l2) ID3D12GraphicsCommandList_Release(l2);
    if (a0) ID3D12CommandAllocator_Release(a0);
    if (a1) ID3D12CommandAllocator_Release(a1);
    if (a2) ID3D12CommandAllocator_Release(a2);
    if (f) ID3D12Fence_Release(f);
    if (g) ID3D12Fence_Release(g);
    if (rb) { if (bytes) ID3D12Resource_Unmap(rb, 0, NULL); ID3D12Resource_Release(rb); }
    if (u0) ID3D12Resource_Release(u0);
    if (u1) ID3D12Resource_Release(u1);
    if (u2) ID3D12Resource_Release(u2);
    return failed;
}
/* QWAITDROP (named step, fresh device and queue): the application gives a queue up whose work can never start.
 *   Wait(N,1) never signalled; Execute; Signal(G,1); Release(queue) in a thread.
 * The Release must return within 3 s without N, and neither then nor 200 ms later may G be reached (the work before it
 * never ran; a removed device reports ~0) or the READBACK be written. Afterwards the device still works: a fresh queue
 * copies and completes. On a hang N is signalled as a rescue, so that the process can end; that is a FAIL.
 * Needs the bridge: APPLE_AGX_D3D12_QUEUE_INGRESS=2. Without it the work runs at Execute (bytes 1, FAIL). */
static int qwait_drop(ID3D12Device *device, ID3D12CommandQueue *unused_queue, ID3D12Fence *unused, UINT64 base) {
    QWAIT_CTX c;
    QWAIT_RELEASE r = {NULL, 0};
    ID3D12CommandQueue *fresh = NULL;
    ID3D12Fence *n = NULL, *g = NULL, *k = NULL;
    HANDLE t = NULL;
    UINT64 at_release = 0, later = 0;
    int returned = 0, bytes = -1, works = -1, pass;
    (void)unused_queue; (void)unused; (void)base;
    HRESULT hr = qwait_setup(device, &c);
    if (SUCCEEDED(hr)) hr = qwait_queue(device, &r.queue);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &n);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &g);
    if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(r.queue, n, 1);
    if (SUCCEEDED(hr)) {
        qwait_exec(r.queue, &c, 0, 1);
        hr = ID3D12CommandQueue_Signal(r.queue, g, 1);
    }
    if (SUCCEEDED(hr)) {
        t = CreateThread(NULL, 0, qwait_release_thread, &r, 0, NULL);
        if (!t) hr = E_FAIL;
    }
    if (SUCCEEDED(hr)) {
        for (int i = 0; i < 600 && !r.done; ++i) Sleep(5);
        returned = (int)r.done;
        at_release = ID3D12Fence_GetCompletedValue(g);
        Sleep(200);
        later = ID3D12Fence_GetCompletedValue(g);
        bytes = qwait_state(&c, 0, 1);
        if (!returned) {
            qwait_signal_cpu(n, 1, "QWAITDROP");
            for (int i = 0; i < 400 && !r.done; ++i) Sleep(5);
        }
    }
    if (SUCCEEDED(hr) && returned) {
        hr = qwait_queue(device, &fresh);
        if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &k);
        if (SUCCEEDED(hr)) { qwait_exec(fresh, &c, 1, 1); hr = ID3D12CommandQueue_Signal(fresh, k, 1); }
        if (SUCCEEDED(hr) && qwait_await(k, 1, 2000)) works = qwait_state(&c, 1, 1);
    }
    pass = SUCCEEDED(hr) && returned && at_release == 0 && later == 0 && bytes == 0 && works == 1;
    printf("QWAITDROP hr=0x%08lx released %d fence %llu later %llu bytes %d fresh %d removed 0x%08lx\n", (unsigned long)hr,
           returned, (unsigned long long)at_release, (unsigned long long)later, bytes, works,
           (unsigned long)ID3D12Device_GetDeviceRemovedReason(device));
    printf("AGX_D3D12_QWAITDROP: %s\n", pass ? "PASS" : "FAIL");
    /* a release that never returned, or work that never completed, may still use everything: nothing goes */
    if ((t && !r.done) || (fresh && works < 0)) return 1;
    if (t) CloseHandle(t);
    else if (r.queue) ID3D12CommandQueue_Release(r.queue);
    if (fresh) ID3D12CommandQueue_Release(fresh);
    if (k) ID3D12Fence_Release(k);
    if (g) ID3D12Fence_Release(g);
    if (n) ID3D12Fence_Release(n);
    qwait_free(&c);
    return !pass;
}
/* QWAITX (named step, fresh device): the bridge in its default setting. Opening a shared texture arms it; then
 *   SHARED   the consumer queue takes Wait(F,1) and executes texture -> READBACK first; the producer queue executes
 *            UPLOAD -> texture and Signal(F,1) after it. The READBACK must hold the producer's bytes.
 * and every QWAIT and QWAITLIFE variant in the same process, all PASS. With APPLE_AGX_D3D12_QUEUE_INGRESS=0 SHARED,
 * CPULATE and OTHERQ fail. Two processes: step C76A. */
static HRESULT qwaitx_copy(ID3D12Device *device, ID3D12Resource *texture, ID3D12Resource *buffer, int to_texture,
                           ID3D12CommandAllocator **alloc, ID3D12GraphicsCommandList **list) {
    const D3D12_RESOURCE_STATES state = to_texture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
    D3D12_TEXTURE_COPY_LOCATION linear = c76_footprint(buffer), image = {0};
    HRESULT hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)alloc);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, *alloc, NULL,
                                                           &IID_ID3D12GraphicsCommandList, (void **)list);
    if (FAILED(hr)) return hr;
    image.pResource = texture;
    image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    transition(*list, texture, D3D12_RESOURCE_STATE_COMMON, state);
    if (to_texture) ID3D12GraphicsCommandList_CopyTextureRegion(*list, &image, 0, 0, 0, &linear, NULL);
    else ID3D12GraphicsCommandList_CopyTextureRegion(*list, &linear, 0, 0, 0, &image, NULL);
    transition(*list, texture, state, D3D12_RESOURCE_STATE_COMMON);
    return ID3D12GraphicsCommandList_Close(*list);
}
static unsigned char qwaitx_pattern(unsigned x, unsigned y) { return (unsigned char)(x * 7u + y * 11u + 41u); }
static int qwaitx(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    ID3D12Resource *created = NULL, *opened = NULL, *upload = NULL, *readback = NULL;
    ID3D12CommandAllocator *write_alloc = NULL, *read_alloc = NULL;
    ID3D12GraphicsCommandList *write = NULL, *read = NULL;
    ID3D12CommandQueue *producer = NULL;
    ID3D12Fence *f = NULL, *g = NULL;
    HANDLE shared = NULL;
    unsigned char *up = NULL, *back = NULL;
    unsigned bad = ~0u;
    int failed;
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = c76_description();
    HRESULT hr = ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_SHARED, &desc,
        D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource, (void **)&created);
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateSharedHandle(device, (ID3D12DeviceChild *)created, NULL, GENERIC_ALL, NULL, &shared);
    if (SUCCEEDED(hr)) hr = ID3D12Device_OpenSharedHandle(device, shared, &IID_ID3D12Resource, (void **)&opened);
    printf("QWAITX open hr=0x%08lx\n", (unsigned long)hr);
    if (SUCCEEDED(hr)) {
        upload = committed_buffer(device, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        readback = committed_buffer(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        hr = upload && readback ? S_OK : E_FAIL;
    }
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(upload, 0, NULL, (void **)&up);
    if (SUCCEEDED(hr)) hr = ID3D12Resource_Map(readback, 0, NULL, (void **)&back);
    if (SUCCEEDED(hr)) {
        for (unsigned y = 0; y < 29; ++y) for (unsigned x = 0; x < 37 * 4; ++x) up[y * 256 + x] = qwaitx_pattern(x, y);
        memset(back, QWAIT_FILL, 29 * 256);
        hr = qwaitx_copy(device, created, upload, 1, &write_alloc, &write);
    }
    if (SUCCEEDED(hr)) hr = qwaitx_copy(device, opened, readback, 0, &read_alloc, &read);
    if (SUCCEEDED(hr)) hr = qwait_queue(device, &producer);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &f);
    if (SUCCEEDED(hr)) hr = qwait_fence(device, 0, &g);
    if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Wait(queue, f, 1);
    if (SUCCEEDED(hr)) {
        ID3D12CommandList *consumer_list[] = {(ID3D12CommandList *)read}, *producer_list[] = {(ID3D12CommandList *)write};
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, consumer_list);
        hr = ID3D12CommandQueue_Signal(queue, g, 1);
        Sleep(50);
        ID3D12CommandQueue_ExecuteCommandLists(producer, 1, producer_list);
        if (SUCCEEDED(hr)) hr = ID3D12CommandQueue_Signal(producer, f, 1);
    }
    if (SUCCEEDED(hr) && !qwait_await(g, 1, 5000)) {
        /* the GPU may still use everything: nothing is released */
        printf("AGX_D3D12_QWAITX_SHARED: FAIL (consumer never completed)\nAGX_D3D12_QWAITX: FAIL\n");
        return 1;
    }
    if (SUCCEEDED(hr)) {
        bad = 0;
        for (unsigned y = 0; y < 29; ++y) for (unsigned x = 0; x < 37 * 4; ++x) bad += back[y * 256 + x] != qwaitx_pattern(x, y);
    }
    failed = FAILED(hr) || bad;
    printf("QWAITX SHARED hr=0x%08lx mismatches %u\n", (unsigned long)hr, bad);
    printf("AGX_D3D12_QWAITX_SHARED: %s\n", failed ? "FAIL" : "PASS");
    if (g) ID3D12Fence_Release(g);
    if (f) ID3D12Fence_Release(f);
    if (producer) ID3D12CommandQueue_Release(producer);
    if (read) ID3D12GraphicsCommandList_Release(read);
    if (write) ID3D12GraphicsCommandList_Release(write);
    if (read_alloc) ID3D12CommandAllocator_Release(read_alloc);
    if (write_alloc) ID3D12CommandAllocator_Release(write_alloc);
    if (readback) ID3D12Resource_Release(readback);
    if (upload) ID3D12Resource_Release(upload);
    if (opened) ID3D12Resource_Release(opened);
    if (shared) CloseHandle(shared);
    if (created) ID3D12Resource_Release(created);
    failed |= qwait(device, queue, fence, base);
    failed |= qwait_life(device, queue, fence, base);
    printf("AGX_D3D12_QWAITX: %s\n", failed ? "FAIL" : "PASS");
    return failed;
}
#endif
