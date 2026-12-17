#ifndef AGX_D3D12_INGRESS_PROBE_H
#define AGX_D3D12_INGRESS_PROBE_H
/* C84 premise diagnostic (D3D12-C84-incoming-queue-wait.md, revision 1), default off
 * (APPLE_AGX_D3D12_INGRESS_PROBE=1, sampled at queue creation). Hypothesis under test: the
 * runtime applies ID3D12CommandQueue::Wait to every kernel context the queue owns. Each probed
 * queue owns a second context; every Execute signals one UMD monitored fence on each of the two
 * contexts, and the CPU-visible values tell whether a pending runtime Wait held the second
 * context. Include after windows.h / d3dumddi.h. No behaviour change: nothing waits on these
 * fences; the poll is bounded. */
struct AgxD3d12IngressProbe {
    HANDLE second;                 /* the queue's second kernel context (DDI creates/destroys it) */
    D3DKMT_HANDLE fence[2];        /* [0] signalled on the queue context, [1] on the second */
    volatile UINT64 *value[2];     /* their CPU-visible completed values */
    UINT64 sequence;               /* the last value signalled on both */
};

static inline HRESULT AgxD3d12IngressProbeDestroyFences(const D3DDDI_DEVICECALLBACKS *k, HANDLE device,
                                                        AgxD3d12IngressProbe *p) {
    HRESULT result = S_OK;
    for (unsigned i = 0; p && i < 2u; ++i) {
        if (!p->fence[i]) continue;
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy = {};
        destroy.hSyncObject = p->fence[i];
        const HRESULT one = k && k->pfnDestroySynchronizationObjectCb
                                ? k->pfnDestroySynchronizationObjectCb(device, &destroy) : E_FAIL;
        if (FAILED(one)) result = one;
        p->fence[i] = 0;
        p->value[i] = nullptr;
    }
    return result;
}

/* Both fences or neither: a half-created pair is destroyed. */
static inline HRESULT AgxD3d12IngressProbeCreateFences(const D3DDDI_DEVICECALLBACKS *k, HANDLE device,
                                                       AgxD3d12IngressProbe *p) {
    if (!k || !device || !p || !k->pfnCreateSynchronizationObject2Cb || !k->pfnSignalSynchronizationObjectFromGpuCb ||
        !k->pfnDestroySynchronizationObjectCb)
        return E_INVALIDARG;
    for (unsigned i = 0; i < 2u; ++i) {
        D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 create = {};
        create.Info.Type = D3DDDI_MONITORED_FENCE;
        create.Info.MonitoredFence.InitialFenceValue = 0;
        create.Info.MonitoredFence.EngineAffinity = 1;
        const HRESULT result = k->pfnCreateSynchronizationObject2Cb(device, &create);
        if (FAILED(result) || !create.hSyncObject || !create.Info.MonitoredFence.FenceValueCPUVirtualAddress) {
            if (SUCCEEDED(result) && create.hSyncObject) {
                D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy = {};
                destroy.hSyncObject = create.hSyncObject;
                (void)k->pfnDestroySynchronizationObjectCb(device, &destroy);
            }
            (void)AgxD3d12IngressProbeDestroyFences(k, device, p);
            return FAILED(result) ? result : E_FAIL;
        }
        p->fence[i] = create.hSyncObject;
        p->value[i] = static_cast<volatile UINT64 *>(create.Info.MonitoredFence.FenceValueCPUVirtualAddress);
    }
    p->sequence = 0;
    return S_OK;
}

/* Signals sequence + 1 on the queue context (fence 0) and on the second context (fence 1).
 * Returns the value, or 0 when either signal was refused (the receipt records the status). */
static inline UINT64 AgxD3d12IngressProbeSignal(const D3DDDI_DEVICECALLBACKS *k, HANDLE device,
                                                AgxD3d12IngressProbe *p, HANDLE queue_context,
                                                HRESULT *status) {
    HRESULT result = E_INVALIDARG;
    UINT64 value = 0;
    if (k && device && p && queue_context && p->second && p->fence[0] && p->fence[1] &&
        k->pfnSignalSynchronizationObjectFromGpuCb) {
        value = p->sequence + 1u;
        const HANDLE contexts[2] = {queue_context, p->second};
        result = S_OK;
        for (unsigned i = 0; i < 2u && SUCCEEDED(result); ++i) {
            D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU signal = {};
            signal.hContext = contexts[i];
            signal.ObjectCount = 1;
            signal.ObjectHandleArray = &p->fence[i];
            signal.MonitoredFenceValueArray = &value;
            result = k->pfnSignalSynchronizationObjectFromGpuCb(device, &signal);
        }
        if (SUCCEEDED(result)) p->sequence = value;
        else value = 0;
    }
    if (status) *status = result;
    return value;
}

/* Polls until both fences reach value or timeout_us passes on the caller's clock (microseconds).
 * passed_us[i] = microseconds until fence i passed, 0xffffffff when it did not. */
template<class Clock>
static inline void AgxD3d12IngressProbePoll(const AgxD3d12IngressProbe *p, UINT64 value, UINT timeout_us,
                                            Clock now_us, UINT passed_us[2]) {
    passed_us[0] = passed_us[1] = 0xffffffffu;
    if (!p || !value || !p->value[0] || !p->value[1]) return;
    const UINT64 start = now_us();
    for (;;) {
        const UINT64 elapsed = now_us() - start;
        for (unsigned i = 0; i < 2u; ++i)
            if (passed_us[i] == 0xffffffffu && *p->value[i] >= value && *p->value[i] != ~static_cast<UINT64>(0))
                passed_us[i] = static_cast<UINT>(elapsed > 0xfffffffeull ? 0xfffffffeull : elapsed);
        if ((passed_us[0] != 0xffffffffu && passed_us[1] != 0xffffffffu) || elapsed >= timeout_us) return;
    }
}
#endif
