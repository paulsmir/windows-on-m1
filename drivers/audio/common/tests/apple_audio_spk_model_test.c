/*
 * Exhaustive test of the speaker model (apple_audio_spk_model.c): breadth-first
 * over every reachable state x every event (PrepareHardware with switch off,
 * on with bad parameters, on with valid parameters) x action-failure patterns
 * (none, each single action, all).  The model is deterministic per (state,
 * event, failure pattern), so every reachable state with every event covers
 * every event sequence of every length.
 *
 * Invariants (architect 2026-11-17 + design note SPEAKER_STAGE3.md):
 *  S1 SDZ low or the amp volume register at the lock floor, unless fresh sense
 *     data and a valid model exist; an event that breaks it is followed by
 *     AMP_DVC(floor) or SDZ_LOW as the very next action; settled states hold it;
 *  S2 an amp is ACTIVE only powered, at a known volume, with the TX stream
 *     streaming and the sense capture running;
 *  S3 amp register access only with SDZ high and hardware accessible;
 *     SDZ released only enabled, unfaulted, link up, sense running, in D0;
 *  S4 a protection fault settles with SDZ low (amps unpowered);
 *  S5 out of D0 nothing speaker-related stays on; teardown completes from
 *     every state even if every action fails;
 *  S6 disabled (build flag / INF switch off): no action, ever;
 *  S7 the volume opens only from PROTECTED with a block captured after the
 *     amps went ACTIVE.
 * The safety predicate is written here independently of AaSpkSafe and both
 * are compared in every state.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_audio_spk_model.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 20) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define SET_BITS 20u
static unsigned char *g_set;
static unsigned g_count, g_open_states, g_fault_states, g_disabled_states;

static uint64_t Hash(const struct aa_spk_model *m)
{
    const unsigned char *p = (const unsigned char *)m;
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < sizeof(*m); i++)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static int Insert(const struct aa_spk_model *m)
{
    size_t slot = 1u + sizeof(*m), mask = ((size_t)1 << SET_BITS) - 1u, i = (size_t)Hash(m) & mask;
    for (;;) {
        unsigned char *e = g_set + i * slot;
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

/* S1, independent of the model's own predicate. */
static int Safe(const struct aa_spk_model *m)
{
    if (!m->sdz || m->dvc == AA_DVC_FLOOR)
        return 1;
    return m->dvc == AA_DVC_OPEN && m->prot == AA_SPK_PROTECTED && m->fresh && m->sense && !m->fault &&
           m->amp == AA_AMP_ACTIVE;
}

static int Access(const struct aa_spk_model *m)
{
    return m->res && m->hw_ok;
}

/* Holds after every event and every action. */
static void CheckAlways(const struct aa_spk_model *m)
{
    CHECK(Safe(m) == AaSpkSafe(m));
    /* S2 */
    if (m->amp == AA_AMP_ACTIVE)
        CHECK(m->sdz && m->fsm.hw == AA_HW_STREAMING && m->sense && m->dvc != AA_DVC_UNKNOWN);
    CHECK((m->amp != AA_AMP_OFF) == (m->sdz != 0));
    if (!m->sdz)
        CHECK(m->dvc == AA_DVC_UNKNOWN && !m->fresh);
    if (m->fresh)
        CHECK(m->amp == AA_AMP_ACTIVE && m->prot == AA_SPK_PROTECTED);
    if (m->fault)
        CHECK(m->prot == AA_SPK_FAULT);
    /* S6 */
    if (!m->enabled)
        CHECK(!m->sdz && !m->sense && m->fsm.hw == AA_HW_OFF && !m->fsm.owned);
}

static void CheckAction(const struct aa_spk_model *m, struct aa_spk_act a)
{
    CHECK(m->enabled); /* S6 */
    CHECK(a.kind != AA_SA_NONE && a.kind < AA_SA_COUNT);
    /* S1: an unsafe state is repaired first. */
    if (!Safe(m))
        CHECK(a.kind == AA_SA_SDZ_LOW || (a.kind == AA_SA_AMP_DVC && a.arg == 0));
    switch (a.kind) {
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        CHECK(m->sdz && Access(m)); /* S3 */
        break;
    default:
        break;
    }
    switch (a.kind) {
    case AA_SA_AMP_DVC:
        if (a.arg) /* S7 */
            CHECK(m->prot == AA_SPK_PROTECTED && m->fresh && m->amp == AA_AMP_ACTIVE && m->sense && !m->fault);
        break;
    case AA_SA_AMP_ACTIVE:
        CHECK(m->dvc == AA_DVC_FLOOR && m->amp == AA_AMP_SHUT && m->fsm.hw == AA_HW_STREAMING && m->sense &&
              !m->fault && m->power == AA_PWR_D0);
        break;
    case AA_SA_SDZ_RELEASE: /* S3 */
        CHECK(Access(m) && m->power != AA_PWR_DX && !m->fault && m->prot != AA_SPK_FAULT && m->sense &&
              m->fsm.hw != AA_HW_OFF && !m->sdz && !m->sdz_denied);
        break;
    case AA_SA_SDZ_LOW:
        CHECK(m->sdz);
        break;
    case AA_SA_SENSE_START:
        CHECK(Access(m) && m->fsm.hw != AA_HW_OFF && !m->fault && !m->sense && m->power != AA_PWR_DX);
        break;
    case AA_SA_SENSE_STOP:
        CHECK(m->sense && m->amp != AA_AMP_ACTIVE && Access(m));
        break;
    case AA_SA_FSM_PREPARE:
        CHECK(Access(m) && m->power != AA_PWR_DX && m->fsm.hw == AA_HW_OFF);
        break;
    case AA_SA_FSM_START:
        CHECK(Access(m) && m->power == AA_PWR_D0 && m->fsm.hw == AA_HW_PREPARED);
        break;
    case AA_SA_FSM_STOP:
        CHECK(Access(m) && m->amp != AA_AMP_ACTIVE && m->fsm.hw == AA_HW_STREAMING);
        break;
    case AA_SA_FSM_UNPREPARE:
        CHECK(Access(m) && !m->sdz && !m->sense && m->fsm.hw == AA_HW_PREPARED);
        break;
    case AA_SA_HW_OFF:
        CHECK(m->hw_ok && m->power == AA_PWR_DX && !m->sdz && !m->sense && m->fsm.hw == AA_HW_OFF);
        break;
    case AA_SA_RES_RELEASE:
        CHECK(m->res && !m->res_wanted && !m->hw_ok);
        break;
    default:
        break;
    }
}

static void CheckSettled(const struct aa_spk_model *m)
{
    CHECK(Safe(m));                                 /* S1 */
    if (m->fault)
        CHECK(!m->sdz);                             /* S4 */
    if (m->power == AA_PWR_DX)                      /* S5 */
        CHECK(!m->sdz && !m->sense && m->fsm.hw == AA_HW_OFF && !m->hw_ok);
    if (!m->res_wanted)
        CHECK(!m->res);
    if (m->sdz && m->amp == AA_AMP_SHUT)            /* released amps never sit at an unknown volume */
        CHECK(m->dvc == AA_DVC_FLOOR);
}

/* bit k of fail = k-th action fails; bit 31 = all fail. */
static unsigned Drain(struct aa_spk_model *m, uint32_t fail, struct aa_spk_act *log)
{
    unsigned n = 0;
    struct aa_spk_act a;

    while ((a = AaSpkNext(m)).kind != AA_SA_NONE) {
        int ok = !((fail & 0x80000000u) || ((fail >> n) & 1u));
        CHECK(n < 24u);
        if (n >= 24u)
            break;
        CheckAction(m, a);
        if (log)
            log[n] = a;
        AaSpkDone(m, a, ok);
        CheckAlways(m);
        n++;
    }
    CheckSettled(m);
    return n;
}

static int Ev(struct aa_spk_model *m, unsigned kind, unsigned arg)
{
    struct aa_spk_ev e;
    int r;
    e.kind = (uint8_t)kind;
    e.arg = (uint8_t)arg;
    r = AaSpkEvent(m, &e);
    CheckAlways(m);
    return r;
}

/* Event index -> (kind, arg): PREPARE_HW three ways, every other event once. */
#define N_EVENTS (3u + AA_SE_COUNT - 1u)
static void Decode(unsigned i, unsigned *k, unsigned *arg)
{
    static const unsigned prep_args[3] = {0u, 1u, 3u};
    if (i < 3u) {
        *k = AA_SE_PREPARE_HW;
        *arg = prep_args[i];
        return;
    }
    *k = i - 2u;
    *arg = 0;
}

static void CheckTeardown(const struct aa_spk_model *s)
{
    struct aa_spk_model m = *s;
    (void)Ev(&m, AA_SE_PRE_IRQ, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    (void)Ev(&m, AA_SE_D0_EXIT, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    (void)Ev(&m, AA_SE_RELEASE_HW, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    CHECK(!m.res && !m.hw_ok && !m.sdz && !m.sense && m.fsm.hw == AA_HW_OFF);
}

/* Enabled, valid parameters, D0 with interrupts, stream created + prepared + running. */
static void Up(struct aa_spk_model *m, struct aa_spk_act *log, unsigned *n)
{
    AaSpkInit(m);
    CHECK(Ev(m, AA_SE_PREPARE_HW, 3u) == 0 && Drain(m, 0, NULL) == 0);
    CHECK(Ev(m, AA_SE_D0_ENTRY, 0) == 0 && Drain(m, 0, NULL) == 0);
    CHECK(Ev(m, AA_SE_POST_IRQ, 0) == 0 && Drain(m, 0, NULL) == 0);
    CHECK(Ev(m, AA_SE_CREATE, 0) == 0 && Drain(m, 0, NULL) == 0);
    CHECK(Ev(m, AA_SE_PREPARE, 0) == 0);
    *n = Drain(m, 0, log);
    CHECK(Ev(m, AA_SE_RUN, 0) == 0);
    *n += Drain(m, 0, log + *n);
}

static void NamedSequences(void)
{
    struct aa_spk_model m;
    struct aa_spk_act log[48];
    unsigned n;

    /* Bring-up order: link, sense, SDZ, floor, then data, then ACTIVE at the floor. */
    Up(&m, log, &n);
    CHECK(n == 6);
    CHECK(log[0].kind == AA_SA_FSM_PREPARE && log[1].kind == AA_SA_SENSE_START && log[2].kind == AA_SA_SDZ_RELEASE &&
          log[3].kind == AA_SA_AMP_DVC && log[3].arg == 0 && log[4].kind == AA_SA_FSM_START &&
          log[5].kind == AA_SA_AMP_ACTIVE);
    CHECK(m.amp == AA_AMP_ACTIVE && m.dvc == AA_DVC_FLOOR && m.prot == AA_SPK_LOCKED);
    /* S7: the volume opens on the first fresh block, not before. */
    CHECK(Ev(&m, AA_SE_USER_VOLUME, 0) == 0 && Drain(&m, 0, NULL) == 0);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 1);
    CHECK(m.dvc == AA_DVC_OPEN);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, NULL) == 0);       /* no rewrite per block */
    CHECK(Ev(&m, AA_SE_USER_VOLUME, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 1);
    /* Sense loss: the floor first, then it reopens only on a new fresh block. */
    CHECK(Ev(&m, AA_SE_SENSE_LOCKED, 0) == 0 && !AaSpkSafe(&m));
    CHECK(Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 0 && m.amp == AA_AMP_ACTIVE);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].arg == 1);
    /* Pause: floor, shutdown, data stop; SDZ stays released (prepared). */
    CHECK(Ev(&m, AA_SE_PAUSE, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 3 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 0 && log[1].kind == AA_SA_AMP_SHUTDOWN &&
          log[2].kind == AA_SA_FSM_STOP && m.sdz);
    /* Run again: ACTIVE at the floor; a block from before ACTIVE does not open. */
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 2 && log[0].kind == AA_SA_FSM_START && log[1].kind == AA_SA_AMP_ACTIVE && !m.fresh);
    /* Protection fault: SDZ low first (no I2C needed), latched across Run. */
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, NULL) == 1);
    CHECK(Ev(&m, AA_SE_PROT_FAULT, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n >= 1 && log[0].kind == AA_SA_SDZ_LOW && !m.sdz && m.fault);
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0 && Drain(&m, 0, NULL) == 0 && !m.sdz);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, NULL) == 0 && m.prot == AA_SPK_FAULT);
    /* Only a device restart clears it. */
    CHECK(Ev(&m, AA_SE_PRE_IRQ, 0) == 0);
    (void)Drain(&m, 0, NULL);
    CHECK(Ev(&m, AA_SE_D0_EXIT, 0) == 0);
    (void)Drain(&m, 0, NULL);
    CHECK(Ev(&m, AA_SE_RELEASE_HW, 0) == 0);
    (void)Drain(&m, 0, NULL);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && !m.fault && m.prot == AA_SPK_LOCKED);

    /* m1n1 refuses SDZ: the stream runs, amps stay unpowered, no retry until the next Prepare. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) == 0 && Ev(&m, AA_SE_PREPARE, 0) == 0);
    n = Drain(&m, 1u << 2, log); /* SDZ_RELEASE fails */
    CHECK(log[2].kind == AA_SA_SDZ_RELEASE && !m.sdz && m.sdz_denied && n == 3);
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_FSM_START && !m.sdz);
    /* m1n1 drops SDZ on its own while open: amps lost, nothing re-requested in this prepare. */
    Up(&m, log, &n);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && Drain(&m, 0, NULL) == 1 && m.dvc == AA_DVC_OPEN);
    CHECK(Ev(&m, AA_SE_SDZ_LOST, 0) == 0 && !m.sdz && m.amp == AA_AMP_OFF && m.dvc == AA_DVC_UNKNOWN);
    CHECK(Drain(&m, 0, NULL) == 0);
    /* Amp write fails (I2C): fault, then SDZ low. */
    Up(&m, log, &n);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0);
    n = Drain(&m, 1u, log); /* AMP_DVC(open) fails */
    CHECK(n == 3 && log[0].kind == AA_SA_AMP_DVC && log[1].kind == AA_SA_SDZ_LOW && log[2].kind == AA_SA_SENSE_STOP &&
          m.fault && !m.sdz && !m.sense && m.fsm.hw == AA_HW_STREAMING); /* data keeps flowing into unpowered amps */

    /* S6: switch off: the speaker stream does not exist, nothing ever acts. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 0u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) != 0 && Ev(&m, AA_SE_PREPARE, 0) != 0 && Drain(&m, 0, NULL) == 0);
    /* Enabled with invalid parameters: fault latched at PrepareHardware, SDZ never requested. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 1u) == 0 && m.fault && m.prot == AA_SPK_FAULT);
    CHECK(Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0 && Ev(&m, AA_SE_CREATE, 0) == 0);
    CHECK(Ev(&m, AA_SE_PREPARE, 0) == 0 && Ev(&m, AA_SE_RUN, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 2 && log[0].kind == AA_SA_FSM_PREPARE && log[1].kind == AA_SA_FSM_START && !m.sdz && !m.sense);
}

int main(void)
{
    struct aa_spk_model *queue, m;
    size_t head = 0, tail = 0, cap = (size_t)1 << SET_BITS;
    unsigned i, f, transitions = 0;

    g_set = calloc(cap, 1u + sizeof(struct aa_spk_model));
    queue = malloc(cap * sizeof(*queue));
    if (!g_set || !queue)
        return 2;
    AaSpkInit(&m);
    Insert(&m);
    queue[tail++] = m;
    while (head < tail) {
        struct aa_spk_model cur = queue[head++];
        CheckAlways(&cur);
        CheckTeardown(&cur);
        if (cur.dvc == AA_DVC_OPEN)
            g_open_states++;
        if (cur.fault)
            g_fault_states++;
        if (cur.res && !cur.enabled)
            g_disabled_states++;
        for (i = 0; i < N_EVENTS; i++) {
            unsigned k, arg;
            Decode(i, &k, &arg);
            for (f = 0; f < 18u; f++) {
                struct aa_spk_model n = cur;
                uint32_t fail = f == 0 ? 0u : f == 17u ? 0x80000000u : (1u << (f - 1u));
                if (Ev(&n, k, arg)) {
                    CHECK(!memcmp(&n, &cur, sizeof(n))); /* refused: unchanged */
                    if (!cur.enabled && k >= AA_SE_CREATE && k <= AA_SE_DMA_FAULT)
                        CHECK(1);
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
    printf("spk model states %u transitions %u open %u fault %u disabled %u\n", g_count, transitions,
           g_open_states, g_fault_states, g_disabled_states);
    CHECK(g_count > 100u && g_open_states > 0u && g_fault_states > 0u && g_disabled_states > 0u);

    NamedSequences();

    if (g_fail) {
        fprintf(stderr, "apple_audio_spk_model_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("apple_audio_spk_model_test: ok\n");
    return 0;
}
