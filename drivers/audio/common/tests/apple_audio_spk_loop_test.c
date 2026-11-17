/*
 * Closed-loop test of speaker stage 3: the speaker model (decisions), the
 * supervisor/executor (plans, SpAmpDvcReg), the integer protection model
 * (speaker_protection.c) and a simulator of the two TAS2770 amps and the SDZ
 * line, driven by long pseudo-random event sequences the way the glue drives
 * them (one event, then drain the actions, each executed and reported).
 *
 * The invariant is checked on the SIMULATED HARDWARE, not on model flags:
 *  H1 SDZ low, or every amp's digital-volume register at the lock floor, unless
 *     the protection context is PROTECTED with a sense block captured after the
 *     amps went ACTIVE and within the lock timeout;
 *  H2 an amp is ACTIVE only after its volume register was written since power-up;
 *  H3 every digital-volume write equals SpAmpDvcReg at that moment, and an open
 *     value never exceeds the protection limit;
 *  H4 a protection fault leaves SDZ low;
 *  H5 the volume does open on this path (coverage, not safety).
 * Faults injected: m1n1 refusing or revoking SDZ, I2C failures (whole or
 * partial plans), sense loss (time jumps), overload sense data, latched amp
 * faults, power and PnP cycles.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speaker_supervisor.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 20) fprintf(stderr, "%s:%d: CHECK failed: %s (step %lu)\n", __FILE__, __LINE__, #c, g_step); } } while (0)

#define MS(x) ((uint64_t)(x) * 10000ull)
#define BLOCK 480u /* 10 ms of sense at 48 kHz */
#define AMP_DEFAULT_DVC 0x00u /* worst case after power-up / reset: 0 dB */
#define TICK_MS 50u           /* the glue's protection timer period (SPEAKER_STAGE3.md) */

static unsigned long g_step;
static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t Rnd(uint32_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng % n);
}

struct sim {
    struct ss_ctx ss;
    const struct aa_machine *m;
    int sdz;                 /* the physical line */
    uint32_t dvc[2], mode[2];
    int written[2];          /* volume written since power-up */
    uint64_t now;
    uint32_t seq;            /* sense block sequence */
    uint64_t fresh_at;       /* time of the last block captured after ACTIVE (0 = none) */
    uint64_t last_tick;
    uint32_t active_seq;
    int active_seen;
    int level;               /* 0 silence, 1 moderate, 2 overload */
    uint32_t i2c_fail_pct, grant_fail_pct;
    unsigned long opens, faults, revokes;
};

static int16_t g_frames[BLOCK * 4];

static void PowerDown(struct sim *s)
{
    s->sdz = 0;
    s->mode[0] = s->mode[1] = TAS2770_PWR_CTRL_SHUTDOWN;
    s->dvc[0] = s->dvc[1] = AMP_DEFAULT_DVC;
    s->written[0] = s->written[1] = 0;
}

/* Applies an amp plan; returns 0 if every op went through.  An injected I2C
 * failure may stop it after a prefix (partial plan). */
static int Apply(struct sim *s, const struct aa_plan *p, int i2c_fail)
{
    uint32_t i, stop = i2c_fail ? Rnd(p->count + 1u) : p->count;
    for (i = 0; i < p->count; i++) {
        const struct aa_op *op = &p->ops[i];
        uint32_t a = op->unit;
        if (op->block != AA_BLOCK_AMP || op->kind == AA_OP_DELAY_US)
            continue;
        if (!s->sdz || i >= stop || a > 1u)
            return -1; /* unpowered amp: NAK */
        if (op->offset == TAS2770_REG_PLAY_CFG2) {
            uint32_t allowed = SpAmpDvcReg(&s->ss.prot, s->ss.amp, s->ss.user_gain_cdb);
            CHECK(op->value == allowed || op->value == SpAmpDvcReg(&s->ss.prot, s->ss.amp, SS_LOCK_CDB)); /* H3 */
            if (op->value != s->ss.amp->dvc_lock_floor) {
                uint32_t limit = s->ss.amp->dvc_reg_for_cdb(s->ss.prot.group_gain_cdb);
                CHECK(op->value >= limit); /* H3: at least the protection's attenuation */
            }
            s->dvc[a] = op->value;
            s->written[a] = 1;
        } else if (op->offset == TAS2770_REG_SW_RST && (op->value & 1u)) {
            s->dvc[a] = AMP_DEFAULT_DVC;
            s->mode[a] = TAS2770_PWR_CTRL_SHUTDOWN;
            s->written[a] = 0;
        } else if (op->offset == TAS2770_REG_PWR_CTRL) {
            uint32_t v = (s->mode[a] & ~op->mask) | (op->value & op->mask);
            s->mode[a] = v & TAS2770_PWR_CTRL_MASK;
            CHECK(s->mode[a] != TAS2770_PWR_CTRL_ACTIVE || s->written[a]); /* H2 */
        }
    }
    return 0;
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
        s->sdz = 1; /* amps powered at their defaults */
        for (i = 0; i < s->ss.amp_count; i++) {
            if (SsAmpInitPlan(&s->ss, i, &plan) || Apply(s, &plan, fail)) {
                PowerDown(s); /* executor: a failed bring-up drops SDZ before reporting */
                return 0;
            }
        }
        return 1;
    case AA_SA_SDZ_LOW:
        PowerDown(s);
        return 1;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        if (SsAmpPlan(&s->ss, a, &plan))
            return 0;
        return Apply(s, &plan, fail) == 0;
    case AA_SA_FSM_PREPARE:
    case AA_SA_FSM_START:
    case AA_SA_SENSE_START:
        return Rnd(100) >= s->i2c_fail_pct;
    default:
        return 1; /* teardown always advances */
    }
}

static void CheckHardware(const struct sim *s)
{
    uint32_t i, timeout = s->ss.prot.p ? s->ss.prot.p->lock_timeout_ms : 0;
    /* The guarantee: locked within the lock timeout plus one timer period. */
    int fresh = s->fresh_at && s->ss.prot.state == SP_STATE_PROTECTED && s->now - s->fresh_at <= MS(timeout + TICK_MS);
    for (i = 0; i < s->ss.amp_count; i++)
        if (s->sdz && s->dvc[i] != s->ss.amp->dvc_lock_floor)
            CHECK(fresh && s->mode[i] == TAS2770_PWR_CTRL_ACTIVE); /* H1 */
    if (s->ss.prot.state == SP_STATE_FAULT || s->ss.model.fault)
        CHECK(!s->sdz); /* H4 */
}

static void Drain(struct sim *s)
{
    struct aa_spk_act a;
    unsigned n = 0;
    while ((a = AaSpkNext(&s->ss.model)).kind != AA_SA_NONE && n++ < 40u) {
        int ok = Exec(s, a);
        if (a.kind == AA_SA_AMP_ACTIVE && ok) {
            s->active_seq = s->seq;
            s->active_seen = 1;
            s->fresh_at = 0;
        }
        if (a.kind == AA_SA_AMP_SHUTDOWN || a.kind == AA_SA_SDZ_LOW) {
            s->active_seen = 0;
            s->fresh_at = 0;
        }
        if (a.kind == AA_SA_AMP_DVC && ok && a.arg)
            s->opens++;
        SsActionDone(&s->ss, a, ok, s->now, s->seq);
    }
    CHECK(n < 40u);
    CheckHardware(s);
}

static void Submit(struct sim *s, uint8_t kind, uint8_t arg)
{
    struct aa_spk_ev e;
    if (kind == SS_NO_EVENT)
        return;
    e.kind = kind;
    e.arg = arg;
    (void)AaSpkEvent(&s->ss.model, &e);
    if (kind == AA_SE_SDZ_LOST)
        PowerDown(s);
    Drain(s);
}

/* Sense DMA: a block is captured (content fixed by the amps' state at capture time) and
 * delivered to the driver later; up to SENSE_Q blocks in flight (the real ring has two
 * packets plus the DPC/work-item latency). */
#define SENSE_Q 4u
struct cap { uint32_t seq; int16_t v, i; };
static struct cap g_q[SENSE_Q];
static uint32_t g_qn;

static void Timer(struct sim *s);

static void Capture(struct sim *s)
{
    struct cap c = {0, 0, 0};
    if (!s->ss.model.sense)
        return;
    if (s->sdz && (s->mode[0] == TAS2770_PWR_CTRL_ACTIVE || s->mode[1] == TAS2770_PWR_CTRL_ACTIVE)) {
        if (s->level == 1) { c.v = 2000; c.i = 1500; }
        if (s->level == 2) { c.v = 12000; c.i = 12000; }
    }
    s->now += (uint64_t)BLOCK * 10000000ull / 48000u;
    Timer(s);
    c.seq = ++s->seq;
    if (g_qn == SENSE_Q) { /* overrun: the oldest is lost */
        memmove(g_q, g_q + 1, sizeof(g_q[0]) * (SENSE_Q - 1u));
        g_qn--;
    }
    g_q[g_qn++] = c;
}

static void Deliver(struct sim *s)
{
    struct cap c;
    uint32_t f;
    uint8_t ev;
    if (!g_qn)
        return;
    c = g_q[0];
    memmove(g_q, g_q + 1, sizeof(g_q[0]) * (SENSE_Q - 1u));
    g_qn--;
    if (!s->ss.model.sense)
        return; /* capture stopped: the glue drops late blocks */
    for (f = 0; f < BLOCK; f++) {
        g_frames[f * 4 + 0] = c.i;
        g_frames[f * 4 + 1] = c.v;
        g_frames[f * 4 + 2] = c.i;
        g_frames[f * 4 + 3] = c.v;
    }
    ev = SsSenseBlock(&s->ss, g_frames, BLOCK, 48000u, s->now, c.seq);
    /* The simulator's own record (independent of the executor's event): a block whose
     * capture began after the amps went ACTIVE, accepted by the protection context. */
    if (s->active_seen && c.seq > s->active_seq + 1u && s->ss.prot.state == SP_STATE_PROTECTED)
        s->fresh_at = s->now;
    if (ev == AA_SE_PROT_FAULT)
        s->faults++;
    Submit(s, ev, 0);
}

static void SenseBlock(struct sim *s)
{
    uint32_t n = Rnd(3), k;
    Capture(s);
    for (k = 0; k < n; k++)
        Deliver(s);
}

/* The glue's periodic protection timer: runs whenever time has advanced a period. */
static void Timer(struct sim *s)
{
    while (s->now - s->last_tick >= MS(TICK_MS)) {
        s->last_tick += MS(TICK_MS);
        Submit(s, SsTick(&s->ss, s->last_tick), 0);
    }
}

static void Prepare(struct sim *s, int enabled)
{
    CHECK(SsPrepare(&s->ss, s->m, enabled, (int)Rnd(2)) == 0);
    PowerDown(s);
    s->fresh_at = 0;
    Drain(s);
}

static void Run(uint64_t seed, unsigned long steps, uint32_t i2c_pct, uint32_t grant_pct, unsigned long *opens)
{
    static struct sim s;
    unsigned long k;

    memset(&s, 0, sizeof(s));
    g_qn = 0;
    g_rng = seed;
    s.m = g_aa_machines[0];
    s.now = MS(1000);
    s.last_tick = s.now;
    s.i2c_fail_pct = i2c_pct;
    s.grant_fail_pct = grant_pct;
    Prepare(&s, 1);
    for (k = 0; k < steps; k++, g_step++) {
        uint32_t r = Rnd(100);
        if (r < 45) {
            SenseBlock(&s);
        } else if (r < 52) {
            s.now += MS(Rnd(400)); /* a stall of the sense path: only the timer runs */
            Timer(&s);
        } else if (r < 70) {
            static const uint8_t evs[] = {AA_SE_CREATE, AA_SE_PREPARE, AA_SE_RUN, AA_SE_RUN, AA_SE_RUN, AA_SE_PAUSE,
                                          AA_SE_RELEASE, AA_SE_CLEANUP, AA_SE_DMA_FAULT};
            Submit(&s, evs[Rnd(sizeof(evs))], 0);
        } else if (r < 76) {
            static const uint8_t pw[] = {AA_SE_D0_ENTRY, AA_SE_POST_IRQ, AA_SE_PRE_IRQ, AA_SE_D0_EXIT};
            Submit(&s, pw[Rnd(4)], 0);
        } else if (r < 82) {
            Submit(&s, SsSetUserVolume(&s.ss, -(int32_t)Rnd(6000)), 0);
        } else if (r < 85) {
            s.level = (int)Rnd(3);
        } else if (r < 86) {
            uint8_t ev = SsAmpLatched(&s.ss, Rnd(2), (uint8_t)Rnd(4), 0);
            if (ev == AA_SE_PROT_FAULT)
                s.faults++;
            Submit(&s, ev, 0);
        } else if (r < 87) {
            if (s.sdz) {
                s.revokes++;
                Submit(&s, AA_SE_SDZ_LOST, 0);
            }
        } else if (r < 88) {
            Submit(&s, AA_SE_PRE_IRQ, 0);
            Submit(&s, AA_SE_D0_EXIT, 0);
            Submit(&s, AA_SE_RELEASE_HW, 0);
            CHECK(!s.sdz);
            Prepare(&s, Rnd(8) != 0);
        } else {
            /* the common path back to running */
            Submit(&s, AA_SE_D0_ENTRY, 0);
            Submit(&s, AA_SE_POST_IRQ, 0);
            Submit(&s, AA_SE_CREATE, 0);
            Submit(&s, AA_SE_PREPARE, 0);
            Submit(&s, AA_SE_RUN, 0);
        }
        CheckHardware(&s);
    }
    *opens += s.opens;
    printf("seed %llx i2c %u%% grant-fail %u%%: opens %lu faults %lu revokes %lu\n", (unsigned long long)seed,
           i2c_pct, grant_pct, s.opens, s.faults, s.revokes);
}

int main(void)
{
    unsigned long opens = 0;

    CHECK(g_aa_machines[0]->protection->lock_timeout_ms + TICK_MS <= 250u); /* never looser than Asahi */
    Run(0x9e3779b97f4a7c15ull, 200000ul, 0u, 0u, &opens);
    Run(0x243f6a8885a308d3ull, 200000ul, 2u, 5u, &opens);
    Run(0x13198a2e03707344ull, 200000ul, 10u, 20u, &opens);
    CHECK(opens > 1000ul); /* H5: the loop does open */

    if (g_fail) {
        fprintf(stderr, "apple_audio_spk_loop_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("apple_audio_spk_loop_test: ok\n");
    return 0;
}
