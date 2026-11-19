/*
 * Closed-loop test of speaker stage 3 (rework after the cross-review): the speaker
 * model (decisions), the supervisor/executor (plans, SpAmpDvcReg, held value,
 * TIME), the integer protection model and a simulator of the two TAS2770 amps,
 * the SDZ line and m1n1's lease, driven by long pseudo-random sequences the
 * way the glue drives them.
 *
 * The simulator owns real time.  m1n1 drops SDZ by itself when the lease runs
 * out.  The driver's protection timer is NOT reliable here: it fires late, skips
 * periods, or is blocked for up to 300 ms (cross-review finding 3: LinkLock held
 * by headset detection, mixer ramps, I2C timeouts).  Sense blocks are captured
 * at real time and delivered late.  Injected: I2C failures (whole/partial),
 * m1n1 refusing grants, failing SDZ drops, revocation, overload, latched faults,
 * power and PnP cycles.
 *
 * Checked on the SIMULATED HARDWARE at every step:
 *  H1 SDZ high, a non-floor volume register and the amp ACTIVE  =>  the newest
 *     sense block whose capture began after ACTIVE was captured no more than
 *     250 ms ago (Asahi's lock bound) - however late the driver's timer is;
 *  H2 an amp is ACTIVE only after its volume register was written since power-up;
 *  H3 every volume write equals SpAmpDvcReg at that moment;
 *  H4 a protection fault leaves SDZ low unless the drop itself failed;
 *  H5 the volume does open, and graded limiting does reach the amps (coverage);
 *  H6 (finding 1) after every settled step, every held non-floor register of an
 *     ACTIVE amp is at least as attenuating as the protection limit now.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speaker_supervisor.h"

static int g_fail, g_quiet;
static unsigned long g_step;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 20 && !g_quiet) fprintf(stderr, "%s:%d: CHECK failed: %s (step %lu)\n", __FILE__, __LINE__, #c, g_step); } } while (0)

#define MS(x) ((uint64_t)(x) * 10000ull)
#define BLOCK 480u                 /* 10 ms of sense at 48 kHz */
#define BLOCK_TICKS MS(10)
#define AMP_DEFAULT_DVC 0x00u      /* worst case after power-up / reset: 0 dB */
#define ASAHI_LOCK_MS 250u

static uint64_t g_rng;
static uint32_t Rnd(uint32_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng % n);
}

struct cap { uint32_t seq; int16_t v, i; uint64_t t; };
#define SENSE_Q 8u

struct sim {
    struct ss_ctx ss;
    const struct aa_machine *m;
    int sdz;                        /* the physical line */
    uint64_t lease_end;             /* m1n1's deadline */
    uint32_t dvc[2], mode[2];
    int written[2];
    uint64_t now;
    uint32_t seq;
    uint64_t newest_fresh_capture;  /* capture time of the newest block begun after ACTIVE (0 none) */
    uint32_t active_seq;
    int active_seen;
    int level;
    uint32_t i2c_fail_pct, grant_fail_pct, drop_fail_pct, tick_slip_pct;
    int legacy_renew;               /* re-review N1: CTRL=1 both requests and renews (today's design) */
    uint64_t next_tick, timer_blocked_until, sense_stall_until;
    struct cap q[SENSE_Q];
    uint32_t qn;
    unsigned long opens, limits, faults, revokes, drops_failed, late_ticks, lease_drops, stalls, late_renews;
};

static int16_t g_frames[BLOCK * 4];

static void PowerDown(struct sim *s)
{
    s->sdz = 0;
    s->lease_end = 0;
    s->mode[0] = s->mode[1] = TAS2770_PWR_CTRL_SHUTDOWN;
    s->dvc[0] = s->dvc[1] = AMP_DEFAULT_DVC;
    s->written[0] = s->written[1] = 0;
    s->active_seen = 0;
    s->newest_fresh_capture = 0;
}

/* m1n1: the lease runs out on its own. */
static void M1n1(struct sim *s)
{
    if (s->sdz && s->now >= s->lease_end) {
        PowerDown(s);
        s->lease_drops++;
    }
}

/* The simulated amp I2C: an amp answers only while SDZ is high; with an injected failure the
 * transfers stop acknowledging after a random number of ops (a whole or partial plan). */
static long g_bus_left;
static unsigned long g_ceiling_writes; /* volume writes at the stage ceiling (S): the amps do reach it */
static int BusRead(void *ctx, uint32_t a, uint32_t reg, uint32_t *value)
{
    struct sim *s = ctx;
    if (!s->sdz || g_bus_left <= 0 || a > 1u)
        return -1;
    *value = reg == TAS2770_REG_PWR_CTRL ? s->mode[a] : 0u;
    return 0;
}

static int BusWrite(void *ctx, uint32_t a, uint32_t reg, uint32_t value)
{
    struct sim *s = ctx;
    if (!s->sdz || g_bus_left <= 0 || a > 1u)
        return -1;
    g_bus_left--;
    if (reg == TAS2770_REG_PLAY_CFG2) {
        uint32_t allowed = SpAmpDvcReg(&s->ss.prot, s->ss.amp, s->ss.user_gain_cdb);
        if (allowed != 0xffffffffu && allowed < Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB))
            allowed = Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB); /* D8: the stage ceiling bounds the model's value */
        {
            /* D11 ceiling-only (AMP_DVC arg 2): the more attenuating of the user level and the ceiling */
            uint32_t ceil_only = s->ss.amp->dvc_reg_for_cdb(s->ss.user_gain_cdb);
            if (ceil_only < Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB))
                ceil_only = Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB);
            CHECK(value == allowed || value == SpAmpDvcReg(&s->ss.prot, s->ss.amp, SS_LOCK_CDB) ||
                  (AA_SPK_CEILING_ONLY && value == ceil_only && s->ss.prot.state != SP_STATE_FAULT)); /* H3 */
        }
        CHECK(value >= Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB)); /* D8: never louder than the build's stage */
        if (value == Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB) && value != TAS2770_DVC_LOCK_FLOOR)
            g_ceiling_writes++;
        s->dvc[a] = value;
        s->written[a] = 1;
    } else if (reg == TAS2770_REG_SW_RST && (value & 1u)) {
        s->dvc[a] = AMP_DEFAULT_DVC;
        s->mode[a] = TAS2770_PWR_CTRL_SHUTDOWN;
        s->written[a] = 0;
    } else if (reg == TAS2770_REG_PWR_CTRL) {
        s->mode[a] = value & TAS2770_PWR_CTRL_MASK;
        CHECK(s->mode[a] != TAS2770_PWR_CTRL_ACTIVE || s->written[a]); /* H2 */
    }
    return 0;
}

/* SPEAKER_STAGE3 4.8: every amp plan goes through the gate and the executor (SsAmpExecute); the
 * model's plans are all on the write list and already within the protection limit, so the gate
 * never refuses or clamps one here; "written" follows the completed transfers. */
static unsigned long g_gated;
static uint64_t g_bus_us; /* the amp bus clock: moves only with the executor's waits */
static void BusDelay(void *ctx, uint32_t us)
{
    (void)ctx;
    g_bus_us += us;
}
static uint64_t BusNow(void *ctx)
{
    (void)ctx;
    return g_bus_us;
}
static int Apply(struct sim *s, const struct aa_plan *p, int i2c_fail)
{
    struct ss_amp_bus bus = {BusRead, BusWrite, BusDelay, BusNow, NULL};
    uint32_t clamped = s->ss.gate.clamped;
    int r;

    bus.ctx = s;
    g_bus_left = i2c_fail ? (long)Rnd(p->count + 1u) : 1000L;
    /* the simulated m1n1 stands in for the guard page: the grant is the sim's SDZ (F-A2) */
    s->ss.page.attached = 1;
    s->ss.page.granted = (uint8_t)(s->sdz ? 1u : 0u);
    r = SsAmpExecute(&s->ss, &bus, p);
    CHECK(r != SS_AMP_REFUSED && s->ss.gate.clamped == clamped);
    g_gated++;
    return r == SS_AMP_OK ? 0 : -1;
}

static int Exec(struct sim *s, struct aa_spk_act a)
{
    struct aa_plan plan;
    int fail = Rnd(100) < s->i2c_fail_pct;
    uint32_t i;

    switch (a.kind) {
    case AA_SA_SDZ_RELEASE:
        if (Rnd(100) < s->grant_fail_pct)
            return 0;
        {
            uint32_t ms = SsLeaseMs(&s->ss, a, s->now);
            if (!ms)
                return 0; /* nothing left of the model's belief: not sent (D10) */
            s->sdz = 1;
            s->lease_end = s->now + MS(ms);
        }
        for (i = 0; i < s->ss.amp_count; i++) {
            if (SsAmpInitPlan(&s->ss, i, &plan) || Apply(s, &plan, fail)) {
                PowerDown(s); /* executor: a failed bring-up drops SDZ before reporting */
                return 0;
            }
        }
        return 1;
    case AA_SA_SDZ_RENEW: {
        /* The page write lands up to 15 ms after the timer issued it. */
        uint64_t land = s->now + MS(Rnd(16));
        if (!s->sdz || land >= s->lease_end) {
            s->late_renews++;
            if (s->legacy_renew) {
                /* CTRL=1 cannot tell a renewal from a request: m1n1 grants again, the amps come
                 * up at their reset defaults behind the model's back. */
                PowerDown(s);
                s->sdz = 1;
                s->lease_end = land + MS(SsLeaseMs(&s->ss, a, s->now));
                return 1;
            }
            if (s->sdz)
                PowerDown(s); /* the lease ran out before the write landed */
            return 0;         /* RENEW opcode: only while GRANTED, else REVOKED */
        }
        if (Rnd(100) < s->grant_fail_pct)
            return 0;
        {
            uint32_t ms = SsLeaseMs(&s->ss, a, s->now);
            if (!ms)
                return 0; /* D10: refused locally, the lease runs out on its own */
            s->lease_end = land + MS(ms); /* m1n1 starts the lease when the write lands */
        }
        return 1;
    }
    case AA_SA_SDZ_LOW:
        if (s->sdz && Rnd(100) < s->drop_fail_pct) {
            s->drops_failed++;
            return 0; /* finding 4: the request did not reach m1n1 */
        }
        PowerDown(s);
        return 1;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        if (SsAmpPlan(&s->ss, a, &plan))
            return 0;
        return Apply(s, &plan, fail) == 0;
    case AA_SA_FSM_UNPREPARE:
        s->mode[0] = s->mode[1] = TAS2770_PWR_CTRL_SHUTDOWN; /* clock loss: the amps shut down */
        s->active_seen = 0;
        s->newest_fresh_capture = 0;
        return 1;
    case AA_SA_FSM_PREPARE:
    case AA_SA_FSM_START:
    case AA_SA_SENSE_START:
        return Rnd(100) >= s->i2c_fail_pct;
    default:
        return 1;
    }
}

static int AnyActive(const struct sim *s)
{
    return s->sdz && (s->mode[0] == TAS2770_PWR_CTRL_ACTIVE || s->mode[1] == TAS2770_PWR_CTRL_ACTIVE);
}

static void CheckHardware(const struct sim *s, int settled)
{
    uint32_t i, floor = s->ss.amp->dvc_lock_floor;
    for (i = 0; i < s->ss.amp_count; i++) {
        if (!s->sdz || s->dvc[i] == floor || s->mode[i] != TAS2770_PWR_CTRL_ACTIVE)
            continue;
#if AA_SPK_CEILING_ONLY
        /* D11: at or below S the volume needs no evidence (the build's ceiling holds it there) */
        if (s->dvc[i] >= Tas2770DvcRegForCentiDb(AA_SPK_STAGE_S_CDB))
            continue;
#endif
        /* H1: output possible -> evidence no older than Asahi's 250 ms */
        CHECK(s->newest_fresh_capture && s->now - s->newest_fresh_capture <= MS(ASAHI_LOCK_MS));
        /* (H6 and H4 apply while the model holds SDZ: once its belief ran out, m1n1's lease may
         * still run for the landing delay of the last renewal, <= 15 ms, with the amps where the
         * model left them - F7(ii), bounded by the evidence window) */
        if (settled && s->ss.model.sdz && s->ss.prot.state == SP_STATE_PROTECTED && !s->ss.model.i2c_failed) {
            uint32_t limit = s->ss.amp->dvc_reg_for_cdb(s->ss.prot.group_gain_cdb);
            CHECK(s->dvc[i] >= limit); /* H6: never less attenuating than the limit now */
        }
    }
    if (settled && (s->ss.prot.state == SP_STATE_FAULT || s->ss.model.fault) && !s->ss.model.drop_failed &&
        s->ss.model.res)
        CHECK(!s->sdz || (!s->ss.model.sdz && s->now + MS(15) >= s->lease_end)); /* H4 */
}

/* D10 / F2: time passes inside a drain (slow I2C up to 100 ms per transfer, a preempted work item):
 * the model applies TIME only at the next event, m1n1 runs on real time. */
static void DrainTime(struct sim *s)
{
    if (Rnd(100) < 6u) {
        s->now += MS(Rnd(130));
        M1n1(s);
    }
}

/* The lease m1n1 holds never outlives the model's belief, except by the landing delay of the
 * write itself (<= 15 ms here, microseconds on hardware). */
static void CheckLeaseBelief(const struct sim *s)
{
    uint64_t believed = s->ss.time_base + (uint64_t)s->ss.model.lease * MS(SS_TICK_MS);
    if (s->sdz && s->ss.model.sdz && !s->legacy_renew)
        CHECK(s->lease_end <= believed + MS(15));
}

static void Drain(struct sim *s)
{
    struct aa_spk_act a;
    unsigned n = 0;
    while ((a = AaSpkNext(&s->ss.model)).kind != AA_SA_NONE && n++ < 48u) {
        int was_open = s->ss.model.dvc == AA_DVC_OPEN;
        int ok;
        DrainTime(s);
        ok = Exec(s, a);
        if (a.kind == AA_SA_AMP_ACTIVE && ok) {
            s->active_seq = s->seq;
            s->active_seen = 1;
            s->newest_fresh_capture = 0;
        }
        if (a.kind == AA_SA_AMP_SHUTDOWN && ok) {
            s->active_seen = 0;
            s->newest_fresh_capture = 0;
        }
        if (a.kind == AA_SA_AMP_DVC && ok && a.arg) {
            if (was_open)
                s->limits++;
            else
                s->opens++;
        }
        SsActionDone(&s->ss, a, ok, s->now, s->seq);
        if (ok && (a.kind == AA_SA_SDZ_RENEW || a.kind == AA_SA_SDZ_RELEASE))
            CheckLeaseBelief(s);
        CheckHardware(s, 0);
    }
    CHECK(n < 48u);
}

/* The glue: time first (TIME for every period passed), then the event and its actions, then
 * any limit move it caused. */
static void Submit(struct sim *s, struct aa_spk_ev e)
{
    (void)SsElapse(&s->ss, s->now);
    if (!s->ss.model.sdz && s->sdz) {
        /* The model saw its lease belief run out: m1n1 did drop it (or will within the landing delay). */
        CHECK(s->now + MS(15) >= s->lease_end || s->legacy_renew);
    }
    if (e.kind != SS_NO_EVENT && !AaSpkEvent(&s->ss.model, &e))
        Drain(s);
    else
        Drain(s); /* a refused event still lets the glue settle (e.g. after Elapse) */
    e = SsLimitEvent(&s->ss);
    if (e.kind != SS_NO_EVENT && !AaSpkEvent(&s->ss.model, &e))
        Drain(s);
    CheckHardware(s, 1);
}

static void Kind(struct sim *s, uint8_t kind)
{
    struct aa_spk_ev e;
    e.kind = kind;
    e.arg = 0;
    Submit(s, e);
}

static void Capture(struct sim *s)
{
    struct cap c = {0, 0, 0, 0};
    if (!s->ss.model.sense || s->now < s->sense_stall_until)
        return; /* sense path stalled: nothing captured */
    if (AnyActive(s)) {
        if (s->level == 1) { c.v = 2000; c.i = 1500; }
        if (s->level == 2) { c.v = 9000; c.i = 9000; }
        if (s->level == 3) { c.v = 14000; c.i = 14000; }
    }
    c.t = s->now - BLOCK_TICKS; /* capture began one block ago */
    c.seq = ++s->seq;
    if (s->qn == SENSE_Q) {
        memmove(s->q, s->q + 1, sizeof(s->q[0]) * (SENSE_Q - 1u));
        s->qn--;
    }
    s->q[s->qn++] = c;
}

static void Deliver(struct sim *s)
{
    struct cap c;
    struct aa_spk_ev ev;
    uint32_t f;
    if (!s->qn)
        return;
    c = s->q[0];
    memmove(s->q, s->q + 1, sizeof(s->q[0]) * (SENSE_Q - 1u));
    s->qn--;
    if (!s->ss.model.sense)
        return;
    for (f = 0; f < BLOCK; f++) {
        g_frames[f * 4 + 0] = c.i;
        g_frames[f * 4 + 1] = c.v;
        g_frames[f * 4 + 2] = c.i;
        g_frames[f * 4 + 3] = c.v;
    }
    (void)SsElapse(&s->ss, s->now);
    ev = SsSenseBlock(&s->ss, g_frames, BLOCK, 48000u, s->now, c.seq, c.t);
    /* The simulator's own record: a block whose capture began after ACTIVE (seq > active + 1). */
    if (s->active_seen && c.seq > s->active_seq + 1u && s->ss.prot.state == SP_STATE_PROTECTED &&
        c.t > s->newest_fresh_capture)
        s->newest_fresh_capture = c.t;
    if (ev.kind == AA_SE_PROT_FAULT)
        s->faults++;
    Submit(s, ev);
}

/* The driver timer: due every period, but late, skipped or blocked at random. */
static void Timer(struct sim *s)
{
    if (s->now < s->next_tick || s->now < s->timer_blocked_until)
        return;
    if (s->now >= s->next_tick + MS(SS_TICK_MS))
        s->late_ticks++;
    s->next_tick = s->now + MS(SS_TICK_MS);
    Submit(s, SsTick(&s->ss, s->now));
    Kind(s, AA_SE_TICK);
}

static void Advance(struct sim *s, uint64_t dt)
{
    uint64_t end = s->now + dt;
    while (s->now < end) {
        uint64_t step = end - s->now < BLOCK_TICKS ? end - s->now : BLOCK_TICKS;
        s->now += step;
        M1n1(s);
        CheckHardware(s, 0);
        if (step == BLOCK_TICKS)
            Capture(s);
        if (Rnd(3))
            Deliver(s);
        if (Rnd(100) < s->tick_slip_pct)
            s->timer_blocked_until = s->now + MS(Rnd(300)); /* LinkLock held / timer late */
        if (Rnd(1000) < s->tick_slip_pct) {
            s->sense_stall_until = s->now + MS(Rnd(500)); /* sense DMA / DPC stalled */
            s->stalls++;
        }
        Timer(s);
    }
}

static void Prepare(struct sim *s, int enabled)
{
    CHECK(SsPrepare(&s->ss, s->m, enabled, (int)Rnd(2), s->now) == 0);
    s->qn = 0;
    if (!s->ss.model.sdz && s->sdz) {
        /* The model was re-initialised while m1n1 still held SDZ only if the drop never failed:
         * then SDZ is in fact low. */
        PowerDown(s);
    }
    Kind(s, SS_NO_EVENT);
}

static unsigned long g_late_renews; /* accumulated over Run calls (the legacy control) */
static void Run(uint64_t seed, unsigned long steps, uint32_t i2c, uint32_t grant, uint32_t drop, uint32_t slip,
                unsigned long *opens, unsigned long *limits, int legacy)
{
    static struct sim s;
    unsigned long k;

    memset(&s, 0, sizeof(s));
    g_rng = seed;
    s.m = g_aa_machines[0];
    s.now = MS(1000);
    s.next_tick = s.now;
    s.i2c_fail_pct = i2c;
    s.grant_fail_pct = grant;
    s.drop_fail_pct = drop;
    s.tick_slip_pct = slip;
    s.legacy_renew = legacy;
    PowerDown(&s);
    AaSpkInit(&s.ss.model);
    Prepare(&s, 1);
    for (k = 0; k < steps; k++, g_step++) {
        uint32_t r = Rnd(100);
        if (r < 55) {
            Advance(&s, MS(10));
        } else if (r < 58) {
            Advance(&s, MS(Rnd(400))); /* a stall: sense and timer both irregular */
        } else if (r < 72) {
            static const uint8_t evs[] = {AA_SE_CREATE, AA_SE_PREPARE, AA_SE_RUN, AA_SE_RUN, AA_SE_RUN, AA_SE_PAUSE,
                                          AA_SE_RELEASE, AA_SE_CLEANUP, AA_SE_DMA_FAULT};
            Kind(&s, evs[Rnd(sizeof(evs))]);
        } else if (r < 76) {
            static const uint8_t pw[] = {AA_SE_D0_ENTRY, AA_SE_POST_IRQ, AA_SE_PRE_IRQ, AA_SE_D0_EXIT};
            Kind(&s, pw[Rnd(4)]);
        } else if (r < 80) {
            Submit(&s, SsSetUserVolume(&s.ss, -(int32_t)Rnd(4000)));
        } else if (r < 84) {
            s.level = (int)Rnd(4);
        } else if (r < 85) {
            struct aa_spk_ev ev = SsAmpLatched(&s.ss, Rnd(2), (uint8_t)Rnd(4), 0);
            if (ev.kind == AA_SE_PROT_FAULT)
                s.faults++;
            Submit(&s, ev);
        } else if (r < 86) {
            if (s.sdz) {
                s.revokes++;
                PowerDown(&s);
                Kind(&s, AA_SE_SDZ_LOST);
            }
        } else if (r < 87) {
            Kind(&s, AA_SE_PRE_IRQ);
            Kind(&s, AA_SE_D0_EXIT);
            Kind(&s, AA_SE_RELEASE_HW);
            Prepare(&s, Rnd(8) != 0);
        } else {
            Kind(&s, AA_SE_D0_ENTRY);
            Kind(&s, AA_SE_POST_IRQ);
            Kind(&s, AA_SE_CREATE);
            Kind(&s, AA_SE_PREPARE);
            Kind(&s, AA_SE_RUN);
            s.level = 1 + (int)Rnd(3);
        }
    }
    *opens += s.opens;
    *limits += s.limits;
    printf("seed %llx i2c %u%% grant %u%% drop %u%% slip %u%%: opens %lu limit-rewrites %lu faults %lu revokes %lu "
           "drops-failed %lu late-ticks %lu sense-stalls %lu lease-drops %lu late-renews %lu%s\n",
           (unsigned long long)seed, i2c, grant, drop, slip, s.opens, s.limits, s.faults, s.revokes, s.drops_failed,
           s.late_ticks, s.stalls, s.lease_drops, s.late_renews, legacy ? " (legacy CTRL=1 renew)" : "");
    g_late_renews += s.late_renews;
}

int main(void)
{
    unsigned long opens = 0, limits = 0, lo = 0, ll = 0;
    int before, legacy_violations;

    CHECK(g_aa_machines[0]->protection->lock_timeout_ms + SS_TICK_MS <= ASAHI_LOCK_MS); /* never looser than Asahi */
    /* Re-review N1: with the old page design (CTRL=1 = request and renew) a renewal landing after m1n1's
     * deadline re-grants SDZ with the amps at reset defaults.  Until F2 the model kept SDZ through a pause and
     * the next Run wrote ACTIVE to those defaults (line 139 caught it: ACTIVE without a written volume).  Since
     * F2 every Run asks for a fresh grant and runs the init (SW_RST, floor) first, so the legacy re-grant no
     * longer reaches ACTIVE: the late re-grants still happen here, and no invariant breaks. */
    before = g_fail;
    g_late_renews = 0;
    Run(0x5be0cd19137e2179ull, 200000ul, 0u, 0u, 0u, 40u, &lo, &ll, 1);
    legacy_violations = g_fail - before;
    printf("legacy CTRL=1 renew: %lu late re-grants, %d invariant violations (expected 0 since F2)\n", g_late_renews,
           legacy_violations);
    CHECK(g_late_renews > 0ul && legacy_violations == 0);
    /* The proposed page: RENEW only while GRANTED, a late renewal is REVOKED. */
    Run(0x9e3779b97f4a7c15ull, 200000ul, 0u, 0u, 0u, 0u, &opens, &limits, 0);
    Run(0x452821e638d01377ull, 200000ul, 0u, 0u, 0u, 60u, &opens, &limits, 0); /* timer and sense unreliable only */
    Run(0x243f6a8885a308d3ull, 200000ul, 2u, 5u, 5u, 5u, &opens, &limits, 0);
    Run(0x13198a2e03707344ull, 200000ul, 10u, 20u, 30u, 20u, &opens, &limits, 0);
    Run(0xa4093822299f31d0ull, 200000ul, 0u, 0u, 50u, 40u, &opens, &limits, 0);
    Run(0x5be0cd19137e2179ull, 200000ul, 0u, 0u, 0u, 40u, &opens, &limits, 0); /* the legacy seed, proposed page */
#ifdef AA_SPK_STAGE_TEST_UNCAPPED
    CHECK(opens > 1000ul && limits > 100ul); /* H5: the volume opens and graded limiting reaches the amps */
#else
    CHECK(opens > 1000ul); /* the model still opens; the amps stay at the stage ceiling (checked per write) */
#if AA_SPK_CEILING_ONLY
    CHECK(g_ceiling_writes > 1000ul); /* D11: at S the speakers do play at the ceiling */
#endif
#endif
    CHECK(g_gated > 10000ul);                /* 4.8: the amp plans went through the gate */

    if (g_fail) {
        fprintf(stderr, "apple_audio_spk_loop_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("apple_audio_spk_loop_test: ok (stage ceiling 0x%02x)\n", (unsigned)Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB));
    return 0;
}
