/*
 * Exhaustive test of the speaker model (apple_audio_spk_model.c), rework after
 * the stage 3 cross-review: breadth-first over every reachable state x every
 * driver event (PrepareHardware with switch off / bad parameters / valid,
 * sense blocks of every age, timer ticks, limit changes, faults, m1n1 loss) x
 * action-failure patterns (none, each single action, all), plus the
 * ENVIRONMENT step TIME (one timer period passes, no driver action follows).
 * TIME is applied in every state, so a late, skipped or blocked timer tick
 * (TIME without TICK), a stalled sense path (TIME without SENSE_FRESH) and an
 * expiring freshness are all inside the search.
 *
 * Invariants:
 *  S1 SDZ low (or m1n1's lease run out), or the HELD amp volume register at the
 *     lock floor, unless fresh sense data (younger than the lock timeout, with
 *     the lease no longer than the evidence) and a valid model exist and the
 *     held value is current (no pending limit/user change).  A driver event that
 *     breaks it is repaired by the very next action; TIME can never break it.
 *     The only exception: both safe-direction paths failed (SDZ_LOW and the
 *     amp I2C) - then the exposure is bounded by the lease (counted);
 *  S2 an amp is ACTIVE only powered, at a known volume, streaming, sense running;
 *  S3 amp writes only with SDZ high and hardware accessible; SDZ released only
 *     enabled, unfaulted, link up, sense running, in D0;
 *  S4 a protection fault settles with SDZ low, or with both drop paths failed;
 *  S5 out of D0 nothing speaker-related stays on; teardown completes from every
 *     state even if every action fails (time then expires the lease);
 *  S6 disabled: no action, ever;
 *  S7 the volume opens (or is rewritten) only from fresh evidence with a lease
 *     no longer than the evidence; renewals never exceed the evidence while open.
 * Ceiling-only mode (D11, built with AA_SPK_STAGE_S: the gate's stage ceiling S = -30 dB): the
 * volume may also open to the ceiling (dvc CEIL, at most S) without sense data, only ACTIVE while
 * streaming; S1 becomes "SDZ low, OR the held volume at or below S (FLOOR or CEIL), OR fresh
 * evidence"; floor first, ACTIVE only at the floor, the lease and fault -> SDZ low are unchanged.
 * The suite is built in both modes (tests/test_apple_audio_core.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_audio_spk_model.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 20) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define K AA_SPK_FRESH_UNITS
#define SET_BITS 22u
static unsigned char *g_set;
static unsigned g_count, g_open_states, g_fault_states, g_disabled_states, g_bound_states, g_time_steps;
static unsigned g_ceil_states;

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

static int FreshNow(const struct aa_spk_model *m)
{
    return m->fresh && m->age < K && m->prot == AA_SPK_PROTECTED;
}

/* S1, written independently of AaSpkSafe. */
static int Safe(const struct aa_spk_model *m)
{
    int powered = m->sdz && m->lease > 0;
    if (!powered || m->dvc == AA_DVC_FLOOR)
        return 1;
    if (m->dvc == AA_DVC_CEIL)
        return AA_SPK_CEILING_ONLY; /* at or below S: safe without evidence (D11) */
    return m->dvc == AA_DVC_OPEN && !m->dvc_dirty && FreshNow(m) && m->lease + m->age <= K && m->sense &&
           !m->fault && m->amp == AA_AMP_ACTIVE;
}

/* The one accepted exception: both safe-direction paths failed; no output possible, or the
 * lease ends no later than the evidence. */
static int Access(const struct aa_spk_model *m);
static int Bound(const struct aa_spk_model *m)
{
    return m->drop_failed && (m->i2c_failed || !Access(m)) &&
           (m->amp != AA_AMP_ACTIVE || (m->age < K && m->lease + m->age <= K));
}

static int Access(const struct aa_spk_model *m)
{
    return m->res && m->hw_ok;
}

static void CheckAlways(const struct aa_spk_model *m)
{
    CHECK(Safe(m) == AaSpkSafe(m));
    CHECK(Bound(m) == AaSpkLeaseBound(m));
    CHECK(m->lease <= AA_SPK_LEASE_UNITS && m->age <= K);
    if (m->sdz)
        CHECK(m->lease > 0); /* a run-out lease is SDZ low (m1n1 dropped it) */
    else
        CHECK(m->lease == 0 && m->amp == AA_AMP_OFF && m->dvc == AA_DVC_UNKNOWN && !m->fresh);
    if (m->amp == AA_AMP_ACTIVE)                                        /* S2 (or a latched fault's teardown) */
        CHECK(m->sdz && m->dvc != AA_DVC_UNKNOWN &&
              ((m->fsm.hw == AA_HW_STREAMING && (m->sense || AA_SPK_CEILING_ONLY)) || m->fault));
    if (m->dvc == AA_DVC_CEIL)
        CHECK(AA_SPK_CEILING_ONLY && m->sdz);
    if (m->fresh)
        CHECK(m->amp == AA_AMP_ACTIVE && m->age < K);
    if (m->dvc_dirty)
        CHECK(m->dvc == AA_DVC_OPEN || m->dvc == AA_DVC_CEIL);
    if (m->fault)
        CHECK(m->prot == AA_SPK_FAULT);
    if (!m->enabled)                                                    /* S6 */
        CHECK(!m->sdz && !m->sense && m->fsm.hw == AA_HW_OFF && !m->fsm.owned && !m->hw_ok);
}

static void CheckAction(const struct aa_spk_model *m, struct aa_spk_act a)
{
    CHECK(m->enabled);
    CHECK(a.kind != AA_SA_NONE && a.kind < AA_SA_COUNT);
    /* S1 repair first; with both drop paths failed (lease-bound) no repair exists and only the
     * teardown that stops the link clock (amps fall to shutdown) may run. */
    if (!Safe(m))
        CHECK(a.kind == AA_SA_SDZ_LOW || a.kind == AA_SA_AMP_DVC ||
              (a.kind == AA_SA_AMP_SHUTDOWN && m->drop_failed) ||
              (Bound(m) && (a.kind == AA_SA_FSM_STOP || a.kind == AA_SA_SENSE_STOP || a.kind == AA_SA_FSM_UNPREPARE ||
                            a.kind == AA_SA_HW_OFF || a.kind == AA_SA_RES_RELEASE)));
    switch (a.kind) {
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        CHECK(m->sdz && Access(m) && !m->i2c_failed);                  /* S3 */
        break;
    default:
        break;
    }
    switch (a.kind) {
    case AA_SA_AMP_DVC:
        CHECK(a.arg <= 2u);
        if (a.arg == 1u)                                                /* S7 */
            CHECK(FreshNow(m) && m->lease + m->age <= K && m->amp == AA_AMP_ACTIVE && m->sense && !m->fault);
        if (a.arg == 2u)                                                /* D11: the ceiling, no evidence */
            CHECK(AA_SPK_CEILING_ONLY && m->amp == AA_AMP_ACTIVE && !m->fault && m->prot != AA_SPK_FAULT &&
                  m->fsm.hw == AA_HW_STREAMING && m->power == AA_PWR_D0 && (m->dvc == AA_DVC_FLOOR ||
                  m->dvc == AA_DVC_OPEN || (m->dvc == AA_DVC_CEIL && m->dvc_dirty)));
        break;
    case AA_SA_AMP_ACTIVE:
        CHECK(m->dvc == AA_DVC_FLOOR && m->amp == AA_AMP_SHUT && m->fsm.hw == AA_HW_STREAMING &&
              (m->sense || AA_SPK_CEILING_ONLY) && !m->fault && m->power == AA_PWR_D0);
        break;
    case AA_SA_SDZ_RELEASE:
        CHECK(Access(m) && m->power != AA_PWR_DX && !m->fault && m->prot != AA_SPK_FAULT &&
              (m->sense || AA_SPK_CEILING_ONLY) && m->fsm.hw != AA_HW_OFF && !m->sdz && !m->sdz_denied);
        /* S8 (first-sound review F2): SDZ only for a stream that is meant to stream - m1n1 revokes a grant
         * whose link stops, so a paused stream holds none */
        CHECK(AaFsmDesired(&m->fsm) == AA_HW_STREAMING);
        break;
    case AA_SA_SDZ_RENEW:                                               /* S7 */
        CHECK(m->sdz && m->lease > 0 && a.arg > 0 && a.arg <= AA_SPK_LEASE_UNITS && !m->fault);
        if (m->dvc == AA_DVC_OPEN || m->dvc == AA_DVC_UNKNOWN || FreshNow(m))
            CHECK(m->dvc != AA_DVC_OPEN || a.arg + m->age <= K);
        break;
    case AA_SA_SDZ_LOW:
        CHECK(m->sdz && m->res && !m->drop_failed);
        break;
    case AA_SA_SENSE_START:
        CHECK(Access(m) && m->fsm.hw != AA_HW_OFF && !m->fault && !m->sense && m->power != AA_PWR_DX);
        break;
    case AA_SA_SENSE_STOP:
        CHECK(m->sense && Access(m) && (!m->sdz || m->drop_failed));
        break;
    case AA_SA_FSM_PREPARE:
        CHECK(Access(m) && m->power != AA_PWR_DX && m->fsm.hw == AA_HW_OFF);
        break;
    case AA_SA_FSM_START:
        CHECK(Access(m) && m->power == AA_PWR_D0 && m->fsm.hw == AA_HW_PREPARED);
        break;
    case AA_SA_FSM_STOP:
        CHECK(Access(m) && (m->amp != AA_AMP_ACTIVE || m->fault) && m->fsm.hw == AA_HW_STREAMING);
        break;
    case AA_SA_FSM_UNPREPARE:
        CHECK(Access(m) && (!m->sdz || m->drop_failed) && !m->sense && m->fsm.hw == AA_HW_PREPARED);
        break;
    case AA_SA_HW_OFF:
        CHECK(m->hw_ok && m->power == AA_PWR_DX && (!m->sdz || m->drop_failed) && !m->sense &&
              m->fsm.hw == AA_HW_OFF);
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
    CHECK(Safe(m) || Bound(m));                                         /* S1 */
    if (m->fault)
        CHECK(!m->sdz || m->drop_failed);                               /* S4 */
    if (m->power == AA_PWR_DX)                                          /* S5 */
        CHECK((!m->sdz || m->drop_failed) && !m->sense && m->fsm.hw == AA_HW_OFF && !m->hw_ok);
    if (!m->res_wanted)
        CHECK(!m->res);
    if (m->sdz && m->amp == AA_AMP_SHUT && !m->i2c_failed && Access(m))
        CHECK(m->dvc == AA_DVC_FLOOR);
    if ((m->dvc == AA_DVC_OPEN || m->dvc == AA_DVC_CEIL) && !m->i2c_failed && Access(m))
        CHECK(!m->dvc_dirty);                                           /* the held value is current */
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

static void Time(struct aa_spk_model *m)
{
    AaSpkTime(m);
    CheckAlways(m);
    CHECK(Safe(m) || Bound(m)); /* no driver action can repair after TIME: it must never break S1 */
}

/* Driver events: PREPARE_HW three ways, SENSE_FRESH at ages 0, K-1 and K, the rest once. */
struct evd { uint8_t k, arg; };
static struct evd g_ev[64];
static unsigned g_nev;
static void BuildEvents(void)
{
    unsigned k;
    g_ev[g_nev++] = (struct evd){AA_SE_PREPARE_HW, 0};
    g_ev[g_nev++] = (struct evd){AA_SE_PREPARE_HW, 1};
    g_ev[g_nev++] = (struct evd){AA_SE_PREPARE_HW, 3};
    for (k = AA_SE_RELEASE_HW; k < AA_SE_COUNT; k++) {
        if (k == AA_SE_TIME)
            continue;
        if (k == AA_SE_SENSE_FRESH) {
            g_ev[g_nev++] = (struct evd){(uint8_t)k, 0};
            g_ev[g_nev++] = (struct evd){(uint8_t)k, K - 1u};
            g_ev[g_nev++] = (struct evd){(uint8_t)k, K};
            continue;
        }
        g_ev[g_nev++] = (struct evd){(uint8_t)k, 0};
    }
}

static void CheckTeardown(const struct aa_spk_model *s)
{
    struct aa_spk_model m = *s;
    unsigned t;
    (void)Ev(&m, AA_SE_PRE_IRQ, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    (void)Ev(&m, AA_SE_D0_EXIT, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    (void)Ev(&m, AA_SE_RELEASE_HW, 0);
    (void)Drain(&m, 0x80000000u, NULL);
    CHECK(!m.res && !m.hw_ok && !m.sense && m.fsm.hw == AA_HW_OFF);
    /* Every drop failed: m1n1's lease ends it without the driver. */
    for (t = 0; t <= AA_SPK_LEASE_UNITS; t++)
        Time(&m);
    CHECK(!m.sdz);
}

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

static void Open(struct aa_spk_model *m, struct aa_spk_act *log)
{
    unsigned n;
    Up(m, log, &n);
    CHECK(Ev(m, AA_SE_SENSE_FRESH, 0) == 0);
    n = Drain(m, 0, log);
    /* The lease is shortened to the evidence before the volume opens. */
    CHECK(n == 2 && log[0].kind == AA_SA_SDZ_RENEW && log[0].arg == K && log[1].kind == AA_SA_AMP_DVC &&
          log[1].arg == 1);
    CHECK(m->dvc == AA_DVC_OPEN && m->lease == K);
}

/* F2 (first-sound review): SDZ is wanted only while the stream is meant to stream.  Pause: amps floored and
 * shut down, SDZ low, then the data stops (m1n1 never sees the link stop under a grant).  Run: a fresh grant
 * first, the floor, the data, ACTIVE.  A prepared, never-run stream keeps SDZ low.  An amp write that fails
 * after SDZ was lost is no fault (the amps are unpowered; ask again).  F4: DMA_FAULT while streaming takes
 * the amps down before the data stops. */
static int At(const struct aa_spk_act *log, unsigned n, unsigned kind)
{
    unsigned i;
    for (i = 0; i < n; i++)
        if (log[i].kind == kind)
            return (int)i;
    return -1;
}

static void PauseRunSequences(void)
{
    struct aa_spk_model m;
    struct aa_spk_act log[48], a;
    unsigned n, c;

    Up(&m, log, &n);
    CHECK(m.sdz && m.amp == AA_AMP_ACTIVE);
    for (c = 0; c < 3u; c++) {
        CHECK(Ev(&m, AA_SE_PAUSE, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(At(log, n, AA_SA_AMP_SHUTDOWN) >= 0 && At(log, n, AA_SA_SDZ_LOW) > At(log, n, AA_SA_AMP_SHUTDOWN) &&
              At(log, n, AA_SA_FSM_STOP) > At(log, n, AA_SA_SDZ_LOW));
        CHECK(!m.sdz && m.fsm.hw == AA_HW_PREPARED && !m.fault);
        CHECK(Ev(&m, AA_SE_RUN, 0) == 0);
        n = Drain(&m, 0, log);
        CHECK(At(log, n, AA_SA_SDZ_RELEASE) == 0 && At(log, n, AA_SA_FSM_START) > 0 &&
              At(log, n, AA_SA_AMP_ACTIVE) > At(log, n, AA_SA_FSM_START));
        CHECK(m.sdz && m.amp == AA_AMP_ACTIVE && !m.fault);
    }
    /* prepared, never run: no SDZ */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) == 0 && Ev(&m, AA_SE_PREPARE, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(At(log, n, AA_SA_SDZ_RELEASE) < 0 && !m.sdz && m.fsm.hw == AA_HW_PREPARED);
    /* an amp write in flight when m1n1's revoke is learnt: no fault, ask again after the retry */
    Up(&m, log, &n);
    CHECK(Ev(&m, AA_SE_PAUSE, 0) == 0);
    a = AaSpkNext(&m);
    CHECK(a.kind == AA_SA_AMP_DVC || a.kind == AA_SA_AMP_SHUTDOWN);
    CHECK(Ev(&m, AA_SE_SDZ_LOST, 0) == 0);
    AaSpkDone(&m, a, 0);
    CHECK(!m.fault && !m.i2c_failed && m.prot != AA_SPK_FAULT && !m.sdz && m.sdz_denied);
    (void)Drain(&m, 0, NULL);
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0 && Drain(&m, 0, log) >= 1 && !m.sdz); /* denied until the retry */
    CHECK(Ev(&m, AA_SE_SDZ_RETRY, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(At(log, n, AA_SA_SDZ_RELEASE) == 0 && m.sdz && m.amp == AA_AMP_ACTIVE);
    /* the same write failing with SDZ believed high stays a fault */
    Up(&m, log, &n);
    CHECK(Ev(&m, AA_SE_PAUSE, 0) == 0);
    a = AaSpkNext(&m);
    AaSpkDone(&m, a, 0);
    CHECK(m.fault);
    /* F4: an ADMAC fault while streaming: amps floored / shut down, SDZ low, then the link stops */
    Up(&m, log, &n);
    CHECK(Ev(&m, AA_SE_DMA_FAULT, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(At(log, n, AA_SA_AMP_SHUTDOWN) >= 0 && At(log, n, AA_SA_SDZ_LOW) > At(log, n, AA_SA_AMP_SHUTDOWN) &&
          At(log, n, AA_SA_FSM_STOP) > At(log, n, AA_SA_SDZ_LOW));
    CHECK(!m.sdz && m.amp != AA_AMP_ACTIVE && m.fsm.hw == AA_HW_PREPARED && AaFsmDesired(&m.fsm) != AA_HW_STREAMING);
}

#if AA_SPK_CEILING_ONLY
/* D11 ceiling-only mode: first sound at S without sense data. */
static void CeilingSequences(void)
{
    struct aa_spk_model m;
    struct aa_spk_act log[48];
    unsigned n, t;

    /* Bring-up with no sense (the start fails): link, SDZ, floor first, data, ACTIVE at the floor, then the
     * ceiling. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) == 0 && Ev(&m, AA_SE_PREPARE, 0) == 0);
    n = Drain(&m, 1u << 1, log); /* SENSE_START fails */
    CHECK(n == 2 && log[0].kind == AA_SA_FSM_PREPARE && log[1].kind == AA_SA_SENSE_START && !m.sdz); /* F2 */
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 5 && log[0].kind == AA_SA_SDZ_RELEASE && log[1].kind == AA_SA_AMP_DVC && log[1].arg == 0 &&
          log[2].kind == AA_SA_FSM_START && log[3].kind == AA_SA_AMP_ACTIVE && log[4].kind == AA_SA_AMP_DVC &&
          log[4].arg == 2);
    CHECK(m.dvc == AA_DVC_CEIL && m.amp == AA_AMP_ACTIVE && !m.sense && AaSpkSafe(&m));
    CHECK(m.lease == AA_SPK_LEASE_UNITS); /* the floor lease: the dead-man for a hung guest */
    /* A user level change rewrites the held value (still under the ceiling: the gate clamps it). */
    CHECK(Ev(&m, AA_SE_USER_VOLUME, 0) == 0 && m.dvc_dirty && AaSpkSafe(&m));
    CHECK(Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 2 && !m.dvc_dirty);
    /* The timer renews the floor lease; without it m1n1 drops SDZ by itself. */
    Time(&m);
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_SDZ_RENEW &&
          log[0].arg == AA_SPK_LEASE_UNITS);
    for (t = 0; t < AA_SPK_LEASE_UNITS; t++)
        Time(&m);
    CHECK(!m.sdz && m.amp == AA_AMP_OFF);
    /* Pause: floor first, then shutdown; the stream stops only after the amps. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) == 0 && Ev(&m, AA_SE_PREPARE, 0) == 0 && Ev(&m, AA_SE_RUN, 0) == 0);
    (void)Drain(&m, 1u << 1, NULL);
    CHECK(m.dvc == AA_DVC_CEIL);
    CHECK(Ev(&m, AA_SE_PAUSE, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n >= 4 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 0 && log[1].kind == AA_SA_AMP_SHUTDOWN &&
          log[2].kind == AA_SA_SDZ_LOW && log[3].kind == AA_SA_FSM_STOP && !m.sdz && m.amp != AA_AMP_ACTIVE &&
          m.fsm.hw == AA_HW_PREPARED); /* F2: the grant goes back before the link stops */
    /* A protection fault: SDZ low first, whatever the volume. */
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0);
    (void)Drain(&m, 0, NULL);
    CHECK(Ev(&m, AA_SE_PROT_FAULT, 0) == 0 && Drain(&m, 0, log) >= 1 && log[0].kind == AA_SA_SDZ_LOW && !m.sdz);
    /* With sense: fresh evidence raises CEIL to the evidence level after the lease is shortened; when the
     * evidence goes, straight back to the ceiling (no floor dip). */
    Up(&m, log, &n);
    CHECK(m.sense && m.dvc == AA_DVC_CEIL && n == 7 && log[6].kind == AA_SA_AMP_DVC && log[6].arg == 2);
    Open(&m, log); /* SENSE_FRESH: RENEW to the evidence, then AMP_DVC 1 */
    CHECK(m.dvc == AA_DVC_OPEN);
    CHECK(Ev(&m, AA_SE_SENSE_LOCKED, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 2 && m.dvc == AA_DVC_CEIL);
    /* Disabled: nothing, ever. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 0u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) != 0 && Drain(&m, 0, NULL) == 0);
}
#else

static void NamedSequences(void)
{
    struct aa_spk_model m, c;
    struct aa_spk_act log[48];
    unsigned n, t;

    /* Bring-up order: link, sense, SDZ, floor, data, ACTIVE at the floor. */
    Up(&m, log, &n);
    CHECK(n == 6);
    CHECK(log[0].kind == AA_SA_FSM_PREPARE && log[1].kind == AA_SA_SENSE_START && log[2].kind == AA_SA_SDZ_RELEASE &&
          log[3].kind == AA_SA_AMP_DVC && log[3].arg == 0 && log[4].kind == AA_SA_FSM_START &&
          log[5].kind == AA_SA_AMP_ACTIVE);
    CHECK(m.lease == AA_SPK_LEASE_UNITS && m.dvc == AA_DVC_FLOOR);
    /* A block older than the timeout never opens. */
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, K) == 0 && Drain(&m, 0, NULL) == 0 && m.dvc == AA_DVC_FLOOR);

    /* Finding 1: the protection limit moves while open -> the held register is rewritten first. */
    Open(&m, log);
    CHECK(Ev(&m, AA_SE_LIMIT_CHANGED, 0) == 0 && !AaSpkSafe(&m));
    CHECK(Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 1 && !m.dvc_dirty);
    CHECK(Ev(&m, AA_SE_USER_VOLUME, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_AMP_DVC);

    /* Finding 5: no timer, no sense - m1n1 drops SDZ exactly when the evidence expires. */
    Open(&m, log);
    for (t = 0; t + 1u < K; t++) {
        Time(&m);
        CHECK(m.sdz && m.dvc == AA_DVC_OPEN && AaSpkSafe(&m));
    }
    Time(&m);
    CHECK(!m.sdz && m.amp == AA_AMP_OFF); /* no TICK ever ran */
    /* With the timer: each tick renews to the remaining evidence only. */
    Open(&m, log);
    Time(&m);
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_SDZ_RENEW &&
          log[0].arg == K - 1u);
    Time(&m);
    Time(&m);
    Time(&m); /* evidence expired at the same moment as the lease */
    CHECK(!m.sdz);
    /* Fresh blocks keep it open; a stale tick locks to the floor first, then the floor lease. */
    Open(&m, log);
    Time(&m);
    Time(&m);
    CHECK(Ev(&m, AA_SE_SENSE_FRESH, 0) == 0 && m.age == 0);
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].arg == K);
    CHECK(Ev(&m, AA_SE_SENSE_LOCKED, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 1 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 0);
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0 && Drain(&m, 0, log) == 1 && log[0].kind == AA_SA_SDZ_RENEW &&
          log[0].arg == AA_SPK_LEASE_UNITS);

    /* Finding 4: a failed SDZ drop keeps SDZ high, latches FAULT, floors and shuts the amps by I2C,
     * and retries the drop at the next event. */
    Open(&m, log);
    CHECK(Ev(&m, AA_SE_PROT_FAULT, 0) == 0);
    n = Drain(&m, 1u, log); /* SDZ_LOW fails */
    CHECK(n >= 3 && log[0].kind == AA_SA_SDZ_LOW && log[1].kind == AA_SA_AMP_DVC && log[1].arg == 0 &&
          log[2].kind == AA_SA_AMP_SHUTDOWN && m.sdz && m.fault && m.dvc == AA_DVC_FLOOR);
    CHECK(AaSpkSafe(&m)); /* floor + shutdown by I2C: safe while SDZ stays up */
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0 && Drain(&m, 0, log) >= 1 && log[0].kind == AA_SA_SDZ_LOW && !m.sdz);
    /* Both paths fail: only the lease remains, and it is no longer than the evidence. */
    Open(&m, log);
    CHECK(Ev(&m, AA_SE_PROT_FAULT, 0) == 0);
    (void)Drain(&m, 0x80000000u, NULL);
    CHECK(m.sdz && m.dvc == AA_DVC_OPEN && AaSpkLeaseBound(&m) && m.lease <= K);
    CHECK(m.fsm.hw == AA_HW_OFF && m.amp != AA_AMP_ACTIVE); /* link down: clock-loss shutdown */
    for (t = 0; t < K; t++)
        Time(&m);
    CHECK(!m.sdz);

    /* m1n1 refuses SDZ: the stream runs, amps stay unpowered. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 3u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) == 0 && Ev(&m, AA_SE_PREPARE, 0) == 0);
    CHECK(Drain(&m, 0, log) == 2 && !m.sdz); /* link and sense: no SDZ before Run (F2) */
    CHECK(Ev(&m, AA_SE_RUN, 0) == 0);
    n = Drain(&m, 1u, log);
    CHECK(n == 2 && log[0].kind == AA_SA_SDZ_RELEASE && log[1].kind == AA_SA_FSM_START && !m.sdz && m.sdz_denied);
    /* A renewal refused: no new lease, SDZ dropped by the driver at once. */
    Open(&m, log);
    CHECK(Ev(&m, AA_SE_TICK, 0) == 0);
    n = Drain(&m, 1u, log);
    CHECK(log[0].kind == AA_SA_SDZ_RENEW && log[1].kind == AA_SA_AMP_DVC && log[1].arg == 0);
    c = m;
    CHECK(!c.sdz || c.dvc == AA_DVC_FLOOR);

    /* S6 and invalid parameters. */
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 0u) == 0 && Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(&m, AA_SE_CREATE, 0) != 0 && Ev(&m, AA_SE_TICK, 0) != 0 && Drain(&m, 0, NULL) == 0);
    AaSpkInit(&m);
    CHECK(Ev(&m, AA_SE_PREPARE_HW, 1u) == 0 && m.fault && m.prot == AA_SPK_FAULT);
    CHECK(Ev(&m, AA_SE_D0_ENTRY, 0) == 0 && Ev(&m, AA_SE_POST_IRQ, 0) == 0 && Ev(&m, AA_SE_CREATE, 0) == 0);
    CHECK(Ev(&m, AA_SE_PREPARE, 0) == 0 && Ev(&m, AA_SE_RUN, 0) == 0);
    n = Drain(&m, 0, log);
    CHECK(n == 2 && log[0].kind == AA_SA_FSM_PREPARE && log[1].kind == AA_SA_FSM_START && !m.sdz && !m.sense);
}
#endif

int main(void)
{
    struct aa_spk_model *queue, m;
    size_t head = 0, tail = 0, cap = (size_t)1 << SET_BITS;
    unsigned i, f, transitions = 0;

    BuildEvents();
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
        if (cur.dvc == AA_DVC_OPEN && cur.sdz)
            g_open_states++;
        if (cur.dvc == AA_DVC_CEIL && cur.sdz)
            g_ceil_states++;
        if (cur.fault)
            g_fault_states++;
        if (cur.res && !cur.enabled)
            g_disabled_states++;
        if (!AaSpkSafe(&cur))
            g_bound_states++;
        /* Environment: time passes, the driver does nothing. */
        {
            struct aa_spk_model n = cur;
            Time(&n);
            g_time_steps++;
            if (Insert(&n) && tail < cap)
                queue[tail++] = n;
        }
        for (i = 0; i < g_nev; i++) {
            for (f = 0; f < 18u; f++) {
                struct aa_spk_model n = cur;
                uint32_t fail = f == 0 ? 0u : f == 17u ? 0x80000000u : (1u << (f - 1u));
                if (Ev(&n, g_ev[i].k, g_ev[i].arg)) {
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
    printf("spk model states %u transitions %u time %u open %u fault %u disabled %u lease-bound %u\n", g_count,
           transitions, g_time_steps, g_open_states, g_fault_states, g_disabled_states, g_bound_states);
    printf("spk model mode %s ceiling-states %u\n", AA_SPK_CEILING_ONLY ? "ceiling-only" : "evidence-only",
           g_ceil_states);
    CHECK(g_count > 1000u && g_open_states > 0u && g_fault_states > 0u && g_disabled_states > 0u);
    CHECK(AA_SPK_CEILING_ONLY ? g_ceil_states > 0u : g_ceil_states == 0u);

    PauseRunSequences();
#if AA_SPK_CEILING_ONLY
    CeilingSequences();
#else
    NamedSequences();
#endif

    if (g_fail) {
        fprintf(stderr, "apple_audio_spk_model_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("apple_audio_spk_model_test: ok\n");
    return 0;
}
