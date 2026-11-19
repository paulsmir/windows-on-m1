/*
 * Exhaustive test of the device model (apple_audio_dev_model.c): breadth-first
 * over every reachable state, every event (device, two directions x two ACX
 * stream objects, DPC fault, work items), each with all actions succeeding,
 * each single action failing, and all failing.  Since the model is
 * deterministic per (state, event, failure pattern), covering every reachable
 * state with every event covers every event sequence of every length.
 * Three directions (render, capture, speaker): the search runs once per PAIR of
 * directions, with the device events and the third direction idle.  The
 * directions interact only through the device state (power, resources, DART),
 * which every pair exercises; the full three-way product (~3M states x 18
 * failure patterns) is beyond a unit test.
 *
 * Invariants (architect's list):
 *  I1 output muted whenever not RUN with valid DMA (or, transiently after a DPC
 *     fault, no data at all: the DPC stopped SERDES + channel itself);
 *  I2 no DMA without a mapped DART (and translation on, resources, D0 + IRQ);
 *  I3 no hardware (MMIO) access outside D0 / without mapped resources;
 *  I4 one owner per direction, packet token only with the owner;
 *  I5 no resource held after cleanup / release (packets, DART, MMIO);
 * plus action-order rules and teardown liveness from every state.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "apple_audio_dev_model.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 20) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---------------------------------------------------------- state set -- */
#define SET_BITS 22u
static unsigned char *g_set;   /* open addressing over model bytes */
static size_t g_slot;
static unsigned g_count;

static uint64_t Hash(const struct aa_dev_model *m)
{
    const unsigned char *p = (const unsigned char *)m;
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < sizeof(*m); i++)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/* 1 if newly inserted. */
static int Insert(const struct aa_dev_model *m)
{
    size_t mask = ((size_t)1 << SET_BITS) - 1u, i = (size_t)Hash(m) & mask;
    for (;;) {
        unsigned char *e = g_set + i * g_slot;
        if (!e[0]) {
            e[0] = 1;
            memcpy(e + 1, m, sizeof(*m));
            g_count++;
            return 1;
        }
        if (!memcmp(e + 1, m, sizeof(*m)))
            return 0;
        i = (i + 1u) & mask;
    }
}

static int WantPk(const struct aa_dir_model *x)
{
    unsigned i;
    for (i = 0; i < AA_MODEL_STREAM_IDS; i++)
        if (x->tok_pk[i])
            return 1;
    return 0;
}

/* ----------------------------------------------------------- invariants -- */
/* forward use in EvF */
static void CheckAction(const struct aa_dev_model *m, struct aa_model_act a)
{
    const struct aa_dir_model *x = &m->d[a.dir];
    unsigned d;

    /* I3 */
    if (AaModelActionIsMmio(m, a))
        CHECK(m->res && m->hw_ok);
    switch (a.kind) {
    case AA_MA_FSM_START: /* I2 at the only DMA start edge */
        CHECK(x->pk_alloc && x->pk_mapped && m->dart_on && m->dart_tables && m->power == AA_PWR_D0);
        CHECK(x->fsm.acx == AA_ACX_RUN && !x->fsm.faulted && x->fsm.hw == AA_HW_PREPARED && !x->fault_pending);
        break;
    case AA_MA_UNMAP: case AA_MA_PK_FREE: /* never pull memory from under running DMA */
        CHECK(!x->dmarun && x->fsm.hw != AA_HW_STREAMING && !WantPk(x));
        break;
    case AA_MA_DART_DISABLE: case AA_MA_DART_FREE:
        for (d = 0; d < AA_RT_DIRS; d++)
            CHECK(!m->d[d].dmarun && m->d[d].fsm.hw != AA_HW_STREAMING);
        break;
    case AA_MA_MAP:
        CHECK(m->dart_on && x->pk_alloc && WantPk(x));
        break;
    case AA_MA_RES_UNMAP:
        CHECK(!m->hw_ok && !m->dart_tables && !m->dart_on);
        break;
    case AA_MA_HW_OFF:
        for (d = 0; d < AA_RT_DIRS; d++)
            CHECK(m->d[d].fsm.hw == AA_HW_OFF && !m->d[d].dmarun);
        CHECK(!m->dart_on);
        break;
    default:
        break;
    }
}

static void CheckSettled(const struct aa_dev_model *m)
{
    const struct aa_dir_model *r = &m->d[AA_RT_RENDER];
    unsigned d, i, n;

    CHECK(!m->hw_ok || m->res);
    for (d = 0; d < AA_RT_DIRS; d++) {
        const struct aa_dir_model *x = &m->d[d];
        /* I2 */
        if (x->dmarun)
            CHECK(x->pk_alloc && x->pk_mapped && m->dart_on && m->dart_tables && m->res && m->hw_ok &&
                  m->power == AA_PWR_D0 && x->fsm.hw == AA_HW_STREAMING && x->fsm.acx == AA_ACX_RUN);
        if (x->pk_mapped)
            CHECK(m->dart_tables && x->pk_alloc);
        /* I4 */
        for (i = 0, n = 0; i < AA_MODEL_STREAM_IDS; i++) {
            n += x->exists[i];
            if (x->tok_pk[i])
                CHECK(x->exists[i] && x->owner == i + 1u);
        }
        CHECK(n <= 1u);
        CHECK(x->owner == 0 || x->exists[x->owner - 1u]);
        CHECK((x->owner != 0) == (x->fsm.owned != 0));
        /* I5: nothing held once nobody holds the token */
        if (!WantPk(x))
            CHECK(!x->pk_alloc && !x->pk_mapped);
        if (!x->owner)
            CHECK(x->fsm.acx == AA_ACX_STOP && x->fsm.hw == AA_HW_OFF);
        CHECK(!x->restore_failed); /* receipts always written */
        /* settled: hardware follows the table unless DMA is unavailable */
        if (m->res && m->hw_ok)
            CHECK(x->fsm.hw == AaFsmDesired(&x->fsm) ||
                  (AaFsmDesired(&x->fsm) == AA_HW_STREAMING && x->fsm.hw == AA_HW_PREPARED &&
                   !(x->pk_mapped && m->dart_on)));
    }
    /* I1 */
    if (!m->mixer_muted)
        CHECK(r->fsm.hw == AA_HW_STREAMING && r->fsm.acx == AA_ACX_RUN && (r->dmarun || r->fault_pending));
    if (!m->mixer_muted && r->dmarun)
        CHECK(r->pk_mapped && m->dart_on && m->power == AA_PWR_D0 && !r->fsm.faulted);
    /* out of D0: nothing on */
    if (m->power == AA_PWR_DX)
        for (d = 0; d < AA_RT_DIRS; d++)
            CHECK(m->d[d].fsm.hw == AA_HW_OFF && !m->d[d].dmarun);
    if (m->power == AA_PWR_DX && m->res)
        CHECK(!m->hw_ok && !m->dart_on);
    /* I5 resources */
    if (!m->res_wanted)
        CHECK(!m->res && !m->dart_tables && !m->dart_on && !m->hw_ok);
}

/* Drains the actions; bit k of fail = k-th action fails (bit 31: all fail). */
static unsigned Drain(struct aa_dev_model *m, uint32_t fail, struct aa_model_act *log)
{
    unsigned n = 0;
    struct aa_model_act a;

    while ((a = AaModelNext(m)).kind != AA_MA_NONE) {
        int ok = !((fail & 0x80000000u) || ((fail >> n) & 1u));
        CHECK(n < 40u);
        if (n >= 40u)
            break;
        CheckAction(m, a);
        if (log)
            log[n] = a;
        AaModelDone(m, a, ok);
        n++;
    }
    CheckSettled(m);
    return n;
}

static unsigned Drain(struct aa_dev_model *m, uint32_t fail, struct aa_model_act *log);

/* Submits an event like the glue: a taken DPC fault is drained first, then resubmitted. */
static int EvF(struct aa_dev_model *m, unsigned kind, unsigned dir, unsigned id, uint32_t fail)
{
    struct aa_model_ev e;
    int r, guard = 0;
    e.kind = (uint8_t)kind;
    e.dir = (uint8_t)dir;
    e.id = (uint8_t)id;
    while ((r = AaModelEvent(m, &e)) == 1 && guard++ < 4)
        (void)Drain(m, fail, NULL);
    CHECK(r != 1);
    return r;
}
#define Ev(m, k, d, i) EvF((m), (k), (d), (i), 0u)

/* Directions the current search may drive (bit per direction). */
static unsigned g_dir_mask = (1u << AA_RT_DIRS) - 1u;

/* Event index -> (kind, dir, id). */
#define N_DEV 6u
#define N_STREAM_KINDS 8u /* CREATE..CLEANUP */
#define N_EVENTS (N_DEV + AA_RT_DIRS * AA_MODEL_STREAM_IDS * N_STREAM_KINDS + AA_RT_DIRS + 1u)
static void Decode(unsigned i, unsigned *k, unsigned *d, unsigned *id)
{
    *d = 0;
    *id = 0;
    if (i < N_DEV) {
        *k = i;
        return;
    }
    i -= N_DEV;
    if (i < AA_RT_DIRS * AA_MODEL_STREAM_IDS * N_STREAM_KINDS) {
        *k = AA_ME_CREATE + i % N_STREAM_KINDS;
        i /= N_STREAM_KINDS;
        *id = i % AA_MODEL_STREAM_IDS;
        *d = i / AA_MODEL_STREAM_IDS;
        return;
    }
    i -= AA_RT_DIRS * AA_MODEL_STREAM_IDS * N_STREAM_KINDS;
    if (i < AA_RT_DIRS) {
        *k = AA_ME_DPC_FAULT;
        *d = i;
        return;
    }
    *k = AA_ME_FAULT_WORK;
}

/* Teardown liveness: from any state, removal ends with nothing held but ACX's packets. */
static void CheckTeardown(const struct aa_dev_model *s)
{
    struct aa_dev_model m = *s;
    unsigned d, id;

    (void)Ev(&m, AA_ME_PRE_IRQ, 0, 0);
    (void)Drain(&m, 0x80000000u, NULL); /* even if every action fails */
    (void)Ev(&m, AA_ME_D0_EXIT, 0, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    (void)Ev(&m, AA_ME_RELEASE_HW, 0, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    CHECK(!m.res && !m.hw_ok && !m.dart_tables && !m.dart_on);
    /* ACX closes the streams later (FreeRtPackets may come after ReleaseHardware). */
    for (d = 0; d < AA_RT_DIRS; d++)
        for (id = 0; id < AA_MODEL_STREAM_IDS; id++)
            if (m.d[d].exists[id]) {
                CHECK(Ev(&m, AA_ME_CLEANUP, d, id) == 0);
                (void)Drain(&m, 0, NULL);
            }
    for (d = 0; d < AA_RT_DIRS; d++)
        CHECK(!m.d[d].owner && !m.d[d].pk_alloc && m.d[d].fsm.hw == AA_HW_OFF);
}

static unsigned Search(unsigned dir_mask)
{
    struct aa_dev_model *queue;
    struct aa_dev_model m;
    size_t head = 0, tail = 0, cap = (size_t)1 << SET_BITS;
    unsigned i, f, d0, transitions = 0, before = g_count;

    g_dir_mask = dir_mask;
    memset(g_set, 0, cap * g_slot);
    queue = malloc(cap * sizeof(*queue));
    if (!queue)
        return 0;
    AaModelInit(&m);
    Insert(&m);
    queue[tail++] = m;
    while (head < tail) {
        struct aa_dev_model cur = queue[head++];
        CheckTeardown(&cur);
        for (d0 = 0; d0 < AA_RT_DIRS; d0++)
            if (!(dir_mask & (1u << d0)))
                CHECK(!cur.d[d0].owner && cur.d[d0].fsm.hw == AA_HW_OFF && !cur.d[d0].pk_alloc);
        for (i = 0; i < N_EVENTS; i++) {
            unsigned k, d, id, pend = 0;
            Decode(i, &k, &d, &id);
            if (k >= AA_ME_CREATE && k != AA_ME_FAULT_WORK && !(dir_mask & (1u << d)))
                continue;
            for (d0 = 0; d0 < AA_RT_DIRS; d0++)
                pend |= cur.d[d0].fault_pending;
            for (f = 0; f < 18u; f++) {
                struct aa_dev_model n = cur;
                uint32_t fail = f == 0 ? 0u : f == 17u ? 0x80000000u : (1u << (f - 1u));
                if (EvF(&n, k, d, id, fail)) {
                    /* refused: unchanged, unless a pending fault was taken (and drained) first */
                    if (!pend)
                        CHECK(!memcmp(&n, &cur, sizeof(n)));
                    break;
                }
                (void)Drain(&n, fail, NULL);
                transitions++;
                if (Insert(&n)) {
                    CHECK(tail < cap);
                    if (tail < cap)
                        queue[tail++] = n;
                }
            }
        }
    }
    free(queue);
    printf("model pair 0x%x states %u transitions %u\n", dir_mask, g_count - before, transitions);
    return g_count - before;
}

int main(void)
{
    struct aa_dev_model m;
    size_t cap = (size_t)1 << SET_BITS;
    unsigned pr, total = 0, per[3];
    static const unsigned pairs[3] = {0x3u, 0x5u, 0x6u}; /* render+capture, render+speaker, capture+speaker */

    g_slot = 1u + sizeof(struct aa_dev_model);
    g_set = calloc(cap, g_slot);
    if (!g_set)
        return 2;
    for (pr = 0; pr < 3u; pr++) {
        per[pr] = Search(pairs[pr]);
        total += per[pr];
        CHECK(per[pr] > 1000u);
    }
    g_dir_mask = (1u << AA_RT_DIRS) - 1u;
    printf("model states %u (three pairs)\n", total);

    /* ModelState receipt layout (AUDIO-H3 decodes these bytes): all uint8_t, no padding; the speaker
     * direction appends d[2] (bytes 45..62), the earlier offsets are unchanged. */
    CHECK(AA_RT_DIRS == 3u && sizeof(struct aa_dev_model) == 9u + AA_RT_DIRS * 18u && sizeof(struct aa_dir_model) == 18u);
    CHECK(offsetof(struct aa_dev_model, power) == 3u && offsetof(struct aa_dev_model, dart_on) == 6u &&
          offsetof(struct aa_dev_model, mixer_muted) == 7u && offsetof(struct aa_dev_model, d) == 9u);
    CHECK(offsetof(struct aa_dir_model, fsm) == 0u && sizeof(struct aa_stream_fsm) == 7u &&
          offsetof(struct aa_dir_model, pk_mapped) == 13u && offsetof(struct aa_dir_model, dmarun) == 15u &&
          offsetof(struct aa_dir_model, restore_failed) == 17u);
    CHECK(AA_ME_D0_ENTRY == 2 && AA_ME_POST_IRQ == 3 && AA_ME_PRE_IRQ == 4 && AA_ME_D0_EXIT == 5 &&
          AA_ME_CLEANUP == 13 && AA_ME_COUNT == 16);

    /* Named sequences. */
    {
        struct aa_model_act log[40];
        unsigned n;
        AaModelInit(&m);
        CHECK(Ev(&m, AA_ME_PREPARE_HW, 0, 0) == 0 && Drain(&m, 0, NULL) == 0);
        CHECK(Ev(&m, AA_ME_D0_ENTRY, 0, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_PROBE);
        CHECK(Ev(&m, AA_ME_POST_IRQ, 0, 0) == 0 && Drain(&m, 0, NULL) == 0);
        CHECK(Ev(&m, AA_ME_CREATE, AA_RT_RENDER, 0) == 0 && Ev(&m, AA_ME_CREATE, AA_RT_RENDER, 1) != 0);
        CHECK(Ev(&m, AA_ME_ALLOC, AA_RT_RENDER, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_PK_ALLOC && log[1].kind == AA_MA_DART_ENABLE && log[2].kind == AA_MA_MAP);
        CHECK(Ev(&m, AA_ME_PREPARE, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_PREPARE);
        CHECK(Ev(&m, AA_ME_RUN, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_START);
        CHECK(!m.mixer_muted && m.d[0].dmarun);
        /* Sleep and restore: stop before the IRQ goes, start only after it is back. */
        CHECK(Ev(&m, AA_ME_PRE_IRQ, 0, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_STOP && m.mixer_muted);
        CHECK(Ev(&m, AA_ME_D0_EXIT, 0, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_FSM_UNPREPARE && log[1].kind == AA_MA_DART_DISABLE && log[2].kind == AA_MA_HW_OFF);
        CHECK(m.d[0].pk_mapped && m.dart_tables); /* tables and PTEs kept across Dx */
        /* ACX Run while out of D0 (ordering undocumented): accepted, nothing touches hardware. */
        CHECK(Ev(&m, AA_ME_RUN, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, NULL) == 0);
        CHECK(Ev(&m, AA_ME_D0_ENTRY, 0, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_PROBE && log[1].kind == AA_MA_DART_ENABLE && log[2].kind == AA_MA_FSM_PREPARE);
        CHECK(Ev(&m, AA_ME_POST_IRQ, 0, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_START);
        /* Failed restore: receipt, ACX state kept, the next Run retries. */
        CHECK(Ev(&m, AA_ME_PRE_IRQ, 0, 0) == 0 && Drain(&m, 0, NULL) == 1);
        CHECK(Ev(&m, AA_ME_D0_EXIT, 0, 0) == 0 && Drain(&m, 0, NULL) == 3);
        CHECK(Ev(&m, AA_ME_D0_ENTRY, 0, 0) == 0);
        n = Drain(&m, 1u << 2, log); /* PREPARE fails */
        CHECK(log[2].kind == AA_MA_FSM_PREPARE && log[n - 1].kind == AA_MA_RECEIPT_RESTORE);
        CHECK(m.d[0].fsm.acx == AA_ACX_RUN && m.d[0].fsm.prep_failed && m.d[0].fsm.hw == AA_HW_OFF);
        CHECK(Ev(&m, AA_ME_POST_IRQ, 0, 0) == 0 && Drain(&m, 0, NULL) == 0); /* no start without prepare */
        CHECK(Ev(&m, AA_ME_RUN, AA_RT_RENDER, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 2 && log[0].kind == AA_MA_FSM_PREPARE && log[1].kind == AA_MA_FSM_START);
        /* DPC fault: data stopped by the DPC, the next event mutes; Run restarts. */
        CHECK(Ev(&m, AA_ME_DPC_FAULT, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, NULL) == 0 && !m.d[0].dmarun);
        CHECK(m.d[0].fault_pending && !m.mixer_muted); /* bounded window: no data, mixer not yet muted */
        CHECK(Ev(&m, AA_ME_FAULT_WORK, 0, 0) == 0 && Drain(&m, 0, NULL) == 0); /* STOP drained before the resubmit */
        CHECK(m.mixer_muted && m.d[0].fsm.faulted && m.d[0].fsm.hw == AA_HW_PREPARED && !m.d[0].fault_pending);
        CHECK(Ev(&m, AA_ME_RUN, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_START);
        /* FreeRtPackets while running (order undocumented): stop first, then unmap, free. */
        CHECK(Ev(&m, AA_ME_FREE, AA_RT_RENDER, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_FSM_STOP && log[1].kind == AA_MA_UNMAP && log[2].kind == AA_MA_PK_FREE);
        /* Cleanup after free, then free again (both orders): nothing left, nothing twice. */
        CHECK(Ev(&m, AA_ME_CLEANUP, AA_RT_RENDER, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_MA_FSM_UNPREPARE);
        CHECK(Ev(&m, AA_ME_FREE, AA_RT_RENDER, 0) != 0); /* object gone */
        CHECK(Ev(&m, AA_ME_CREATE, AA_RT_RENDER, 1) == 0);
    }

    /* Speaker direction: memory, DART slots and the DMA grant like render; the mixer is never involved. */
    {
        struct aa_model_act log[40];
        unsigned n;
        AaModelInit(&m);
        CHECK(Ev(&m, AA_ME_PREPARE_HW, 0, 0) == 0 && Drain(&m, 0, NULL) == 0);
        CHECK(Ev(&m, AA_ME_D0_ENTRY, 0, 0) == 0 && Drain(&m, 0, NULL) == 1);
        CHECK(Ev(&m, AA_ME_POST_IRQ, 0, 0) == 0 && Drain(&m, 0, NULL) == 0);
        CHECK(Ev(&m, AA_ME_CREATE, AA_RT_SPEAKER, 0) == 0 && Ev(&m, AA_ME_ALLOC, AA_RT_SPEAKER, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_PK_ALLOC && log[0].dir == AA_RT_SPEAKER &&
              log[1].kind == AA_MA_DART_ENABLE && log[2].kind == AA_MA_MAP && log[2].dir == AA_RT_SPEAKER);
        CHECK(Ev(&m, AA_ME_PREPARE, AA_RT_SPEAKER, 0) == 0 && Drain(&m, 0, log) == 1 &&
              log[0].kind == AA_MA_FSM_PREPARE && log[0].dir == AA_RT_SPEAKER && m.mixer_muted);
        CHECK(Ev(&m, AA_ME_RUN, AA_RT_SPEAKER, 0) == 0 && Drain(&m, 0, log) == 1 &&
              log[0].kind == AA_MA_FSM_START && log[0].dir == AA_RT_SPEAKER);
        CHECK(m.d[AA_RT_SPEAKER].dmarun && m.mixer_muted); /* granted; the headphone mixer stays muted */
        /* Headphone render alongside: the speaker grant is independent. */
        CHECK(Ev(&m, AA_ME_CREATE, AA_RT_RENDER, 0) == 0 && Ev(&m, AA_ME_ALLOC, AA_RT_RENDER, 0) == 0);
        CHECK(Drain(&m, 0, log) == 2 && log[1].kind == AA_MA_MAP && log[1].dir == AA_RT_RENDER);
        CHECK(Ev(&m, AA_ME_PREPARE, AA_RT_RENDER, 0) == 0 && Ev(&m, AA_ME_RUN, AA_RT_RENDER, 0) == 0);
        (void)Drain(&m, 0, NULL);
        CHECK(!m.mixer_muted && m.d[AA_RT_RENDER].dmarun && m.d[AA_RT_SPEAKER].dmarun);
        /* FreeRtPackets on the speaker stream while granted: revoke (STOP) before unmap and free. */
        CHECK(Ev(&m, AA_ME_FREE, AA_RT_SPEAKER, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(n == 3 && log[0].kind == AA_MA_FSM_STOP && log[0].dir == AA_RT_SPEAKER && log[1].kind == AA_MA_UNMAP &&
              log[2].kind == AA_MA_PK_FREE && !m.mixer_muted && m.d[AA_RT_RENDER].dmarun);
        /* Sleep: every direction stops before the IRQ goes. */
        CHECK(Ev(&m, AA_ME_PRE_IRQ, 0, 0) == 0);
        (void)Drain(&m, 0, NULL);
        CHECK(!m.d[AA_RT_RENDER].dmarun && !m.d[AA_RT_SPEAKER].dmarun && m.mixer_muted);
    }

    if (g_fail) {
        fprintf(stderr, "apple_audio_model_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("apple_audio_model_test: ok\n");
    return 0;
}
