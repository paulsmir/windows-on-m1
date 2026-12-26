#ifndef AGX_D3D12_INGRESS_GATE_H
#define AGX_D3D12_INGRESS_GATE_H
/* C84 (queue ingress bridge, agx_d3d12_ddi.cpp):
 * the per-queue owner FIFO and its state machine. Pure C, no Windows types: host-compiled and tested by
 * tests/test_d3d12_ingress_gate.py. The caller serialises every call with its own lock and never holds that lock across a
 * wait, a replay or a runtime callback.
 *
 * States (queue): IDLE (FIFO empty) -> DEFERRING (FIFO non-empty, the worker waits for the head's ingress) ->
 * DRAINING (the worker replays the head and every following entry whose ingress has passed) -> IDLE, plus the
 * terminal REMOVED (device removal: pending entries are dropped, later work is refused) and STOPPED (queue destroy:
 * entries whose ingress has passed still run, the rest is dropped).
 *
 * Ordering: an entry leaves the FIFO only after its replay (agx_c2_replayed), so an Execute that finds the FIFO
 * non-empty -- the head being replayed included -- queues behind it; immediate replay happens only on an empty FIFO
 * with a passed ingress. Egress values are handed out in FIFO order, one per entry. */
#define AGX_C2_FIFO_ENTRIES 4096u /* Executes and Presents pending on one queue */
#define AGX_C2_COMPLETED_REMOVED 0xffffffffffffffffull /* a monitored fence's value after device removal */

enum { AGX_C2_IDLE = 0, AGX_C2_DEFERRING = 1, AGX_C2_DRAINING = 2, AGX_C2_REMOVED = 3, AGX_C2_STOPPED = 4 };
/* agx_c2_admit: what the Execute (or Present) thread does with new queue work */
enum { AGX_C2_ADMIT_IMMEDIATE = 0,     /* ingress passed, FIFO empty: today's path */
       AGX_C2_ADMIT_DEFER_INGRESS = 1, /* FIFO empty, ingress not passed: defer (the worker waits for the event) */
       AGX_C2_ADMIT_DEFER_FIFO = 2,    /* FIFO non-empty: defer behind it whatever the ingress */
       AGX_C2_ADMIT_REMOVED = 3,       /* the device was removed: refuse with the removal error */
       AGX_C2_ADMIT_STOPPED = 4 };     /* the queue is being destroyed: refuse */
/* agx_c2_step: what the worker does next */
enum { AGX_C2_STEP_SLEEP = 0,  /* FIFO empty: wait for a push (or stop) */
       AGX_C2_STEP_WAIT = 1,   /* the head's ingress has not passed: wait on its event (or stop) */
       AGX_C2_STEP_REPLAY = 2, /* replay the head (ingress passed, or its wait could not be armed) */
       AGX_C2_STEP_DROP = 3,   /* REMOVED with entries pending: take and drop the head */
       AGX_C2_STEP_EXIT = 4 }; /* STOPPED, no entry that may run: leave the loop; the caller drains with agx_c2_take */
/* entry kinds */
enum { AGX_C2_KIND_EXECUTE = 1, AGX_C2_KIND_PRESENT = 2, AGX_C2_KIND_TILES = 3 };
/* entry flags */
#define AGX_C2_ENTRY_PASSED 0x1u     /* ingress had passed at issue (queued only because the FIFO was non-empty) */
#define AGX_C2_ENTRY_ARMED 0x2u      /* hAsyncEvent armed: the worker waits on event */
#define AGX_C2_ENTRY_ARM_FAILED 0x4u /* the OS wait could not be armed: replayed when it is the head (receipted) */
#define AGX_C2_ENTRY_NO_INGRESS 0x8u /* the ingress signal was refused: treated as an arm failure */

typedef struct {
    unsigned long long sequence; /* the queue's Execute / Present number */
    unsigned long long ingress;  /* the ingress value signalled on the queue context */
    unsigned long long egress;   /* the egress value the queue context waits for (agx_c2_push) */
    unsigned long long qpc;      /* issue time */
    unsigned int kind, flags;
    unsigned int lists;          /* command lists in the entry (receipt) */
    unsigned int depth;          /* FIFO depth after the push (receipt) */
    void *event;                 /* signalled by the OS when the ingress reaches the value (ARMED) */
    void *payload;               /* the caller's deferred work (list snapshots / presentation record) */
} AgxC2Entry;

typedef struct {
    AgxC2Entry entry[AGX_C2_FIFO_ENTRIES];
    unsigned int head, count;
    int state;
    unsigned long long egress;  /* the last egress value handed out */
    unsigned int batch;         /* entries replayed since the worker last entered DRAINING */
    unsigned long long immediate, deferred, replayed, dropped, refused, batches;
    unsigned int max_depth;
} AgxC2Gate;

static inline int agx_c2_passed(unsigned long long completed, unsigned long long value) {
    return completed != AGX_C2_COMPLETED_REMOVED && completed >= value;
}
static inline int agx_c2_terminal(const AgxC2Gate *g) {
    return g->state == AGX_C2_REMOVED || g->state == AGX_C2_STOPPED;
}

/* Execute / Present thread: completed is the single read of the ingress fence after the signal. Pure: the caller acts
 * (IMMEDIATE counts itself through agx_c2_immediate, a removal read through agx_c2_remove). */
static inline int agx_c2_admit(const AgxC2Gate *g, unsigned long long completed, unsigned long long ingress) {
    if (!g || g->state == AGX_C2_REMOVED) return AGX_C2_ADMIT_REMOVED;
    if (g->state == AGX_C2_STOPPED) return AGX_C2_ADMIT_STOPPED;
    if (completed == AGX_C2_COMPLETED_REMOVED) return AGX_C2_ADMIT_REMOVED;
    if (g->count) return AGX_C2_ADMIT_DEFER_FIFO;
    return agx_c2_passed(completed, ingress) ? AGX_C2_ADMIT_IMMEDIATE : AGX_C2_ADMIT_DEFER_INGRESS;
}
static inline void agx_c2_immediate(AgxC2Gate *g) {
    if (g) ++g->immediate;
}

/* Appends e and gives it the next egress value (e->egress, e->depth are written). Refused (0, counted) when terminal,
 * full, or when e's ingress is below the tail's (ingress values are monotonic per queue). */
static inline int agx_c2_push(AgxC2Gate *g, AgxC2Entry *e) {
    if (!g || !e) return 0;
    if (agx_c2_terminal(g) || g->count >= AGX_C2_FIFO_ENTRIES ||
        (g->count && e->ingress < g->entry[(g->head + g->count - 1u) % AGX_C2_FIFO_ENTRIES].ingress)) {
        ++g->refused;
        return 0;
    }
    e->egress = ++g->egress;
    e->depth = g->count + 1u;
    g->entry[(g->head + g->count) % AGX_C2_FIFO_ENTRIES] = *e;
    ++g->count;
    ++g->deferred;
    if (g->count > g->max_depth) g->max_depth = g->count;
    if (g->state == AGX_C2_IDLE) g->state = AGX_C2_DEFERRING;
    return 1;
}

/* Worker: decides on the head. completed is a fresh read of the ingress fence. *closed receives the size of the drain
 * batch that this step ends (0 when none ends): a batch ends when the FIFO empties (SLEEP), the worker re-arms on an
 * entry whose ingress has not passed (WAIT), or the ingress read reports removal (DROP). */
static inline int agx_c2_step(AgxC2Gate *g, unsigned long long completed, AgxC2Entry *head, unsigned int *closed) {
    unsigned int ended = 0;
    int action;
    if (closed) *closed = 0;
    if (!g) return AGX_C2_STEP_EXIT;
    if (g->state == AGX_C2_STOPPED) {
        if (!g->count || (g->entry[g->head].flags & AGX_C2_ENTRY_NO_INGRESS) ||
            !agx_c2_passed(completed, g->entry[g->head].ingress))
            return AGX_C2_STEP_EXIT;
        if (head) *head = g->entry[g->head];
        return AGX_C2_STEP_REPLAY;
    }
    if (g->state == AGX_C2_REMOVED) {
        if (!g->count) return AGX_C2_STEP_SLEEP;
        if (head) *head = g->entry[g->head];
        return AGX_C2_STEP_DROP;
    }
    if (!g->count) {
        if (g->state == AGX_C2_DRAINING) ended = g->batch;
        g->state = AGX_C2_IDLE;
        action = AGX_C2_STEP_SLEEP;
    } else if (completed == AGX_C2_COMPLETED_REMOVED) {
        if (g->state == AGX_C2_DRAINING) ended = g->batch;
        g->state = AGX_C2_REMOVED;
        if (head) *head = g->entry[g->head];
        action = AGX_C2_STEP_DROP;
    } else {
        const AgxC2Entry *h = &g->entry[g->head];
        if (head) *head = *h;
        if ((h->flags & (AGX_C2_ENTRY_ARM_FAILED | AGX_C2_ENTRY_NO_INGRESS)) || agx_c2_passed(completed, h->ingress)) {
            if (g->state != AGX_C2_DRAINING) g->batch = 0;
            g->state = AGX_C2_DRAINING;
            return AGX_C2_STEP_REPLAY;
        }
        if (g->state == AGX_C2_DRAINING) ended = g->batch;
        g->state = AGX_C2_DEFERRING;
        action = AGX_C2_STEP_WAIT;
    }
    if (ended) {
        ++g->batches;
        g->batch = 0;
    }
    if (closed) *closed = ended;
    return action;
}

/* Worker, after replaying the head returned by agx_c2_step (REPLAY): the head leaves the FIFO. removed != 0: the replay
 * reported device removal -> REMOVED (the following entries are dropped through STEP_DROP). Returns the size of the
 * batch this ends on removal (0 otherwise) through *closed. */
static inline int agx_c2_replayed(AgxC2Gate *g, int removed, unsigned int *closed) {
    if (closed) *closed = 0;
    if (!g || !g->count || (g->state != AGX_C2_DRAINING && g->state != AGX_C2_STOPPED)) return 0;
    g->head = (g->head + 1u) % AGX_C2_FIFO_ENTRIES;
    --g->count;
    ++g->replayed;
    ++g->batch;
    if (removed) {
        if (closed) *closed = g->batch;
        ++g->batches;
        g->batch = 0;
        g->state = AGX_C2_REMOVED;
    }
    return 1;
}

/* Removes the head without replaying it (STEP_DROP, or the drain after STEP_EXIT). 0 when the FIFO is empty. */
static inline int agx_c2_take(AgxC2Gate *g, AgxC2Entry *out) {
    if (!g || !g->count) return 0;
    if (out) *out = g->entry[g->head];
    g->head = (g->head + 1u) % AGX_C2_FIFO_ENTRIES;
    --g->count;
    ++g->dropped;
    return 1;
}

/* Device removal seen by an Execute thread (ingress read, or a failed immediate replay). Returns the entries pending
 * (the worker drops them through STEP_DROP). STOPPED stays STOPPED. */
static inline unsigned int agx_c2_remove(AgxC2Gate *g) {
    if (!g) return 0;
    if (g->state != AGX_C2_STOPPED) g->state = AGX_C2_REMOVED;
    return g->count;
}
/* Queue destroy. Terminal; returns the entries pending. After a removal nothing runs any more: REMOVED stays. */
static inline unsigned int agx_c2_stop(AgxC2Gate *g) {
    if (!g) return 0;
    if (g->state != AGX_C2_REMOVED) g->state = AGX_C2_STOPPED;
    return g->count;
}
#endif
