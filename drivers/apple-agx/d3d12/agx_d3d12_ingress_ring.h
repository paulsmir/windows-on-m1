#ifndef AGX_D3D12_INGRESS_RING_H
#define AGX_D3D12_INGRESS_RING_H
/* C84 receipt diagnostic (mode 2, D3D12-C84-incoming-queue-wait.md "C2 receipt"): the FIFO of Executes whose ingress
 * fence had not passed at issue, waiting for the worker. Pure C (host-tested, tests/test_d3d12_ingress_receipt.py); the
 * caller serialises push / pop with its own lock. Entries leave in push order: ingress values are monotonic per queue,
 * so the head always passes first. A full ring refuses the push (the caller writes the overflow receipt). */
#define AGX_D3D12_INGRESS_RING_ENTRIES 256u
#define AGX_D3D12_INGRESS_WAIT_OVERFLOW 0xfffffffdu   /* ring full: no wait armed */
#define AGX_D3D12_INGRESS_WAIT_SHUTDOWN 0xfffffffeu   /* the queue was destroyed with the entry pending */
#define AGX_D3D12_INGRESS_WAIT_ARM_FAILED 0xfffffffcu /* the OS wait could not be armed */

typedef struct {
    unsigned long long sequence; /* the queue's Execute number */
    unsigned long long value;    /* the ingress value signalled on the second context */
    unsigned long long qpc;      /* issue time */
    unsigned int swapchain;      /* a list of the Execute writes a swapchain buffer */
    unsigned int position;       /* Executes on this queue since the device's last Present */
    void *event;                 /* signalled by the OS when the ingress fence reaches value */
} AgxD3d12IngressEntry;

typedef struct {
    AgxD3d12IngressEntry entry[AGX_D3D12_INGRESS_RING_ENTRIES];
    unsigned int head, count;
    unsigned long long pushed, popped, refused;
} AgxD3d12IngressRing;

static inline int AgxD3d12IngressRingPush(AgxD3d12IngressRing *r, const AgxD3d12IngressEntry *e) {
    if (!r || !e || r->count >= AGX_D3D12_INGRESS_RING_ENTRIES ||
        (r->count && e->value <= r->entry[(r->head + r->count - 1u) % AGX_D3D12_INGRESS_RING_ENTRIES].value)) {
        if (r) ++r->refused;
        return 0;
    }
    r->entry[(r->head + r->count) % AGX_D3D12_INGRESS_RING_ENTRIES] = *e;
    ++r->count;
    ++r->pushed;
    return 1;
}
static inline int AgxD3d12IngressRingPeek(const AgxD3d12IngressRing *r, AgxD3d12IngressEntry *e) {
    if (!r || !e || !r->count) return 0;
    *e = r->entry[r->head];
    return 1;
}
static inline int AgxD3d12IngressRingPop(AgxD3d12IngressRing *r) {
    if (!r || !r->count) return 0;
    r->head = (r->head + 1u) % AGX_D3D12_INGRESS_RING_ENTRIES;
    --r->count;
    ++r->popped;
    return 1;
}
/* microseconds from issue to pass, saturated below the sentinel codes */
static inline unsigned int AgxD3d12IngressWaitUs(unsigned long long issue_qpc, unsigned long long pass_qpc,
                                                 unsigned long long hz) {
    unsigned long long d, us;
    if (!hz || pass_qpc < issue_qpc) return 0u;
    d = pass_qpc - issue_qpc;
    us = d / hz * 1000000ull + d % hz * 1000000ull / hz;
    return us >= 0xfffffff0ull ? 0xfffffff0u : (unsigned int)us;
}
#endif
