/*
 * Amp-write gate (speaker_amp_gate.c, SPEAKER_STAGE3.md 4.8, D8): the write list is exactly what the
 * TAS2770 plans use, every op off the list is refused (and the whole plan with it), the volume and
 * gain fields are clamped to the protection limit AND to the compile-time stage ceiling
 * (speaker_stage.h), ACTIVE needs a completed gain and volume write since reset, no transfer before
 * the power-up delay, MODIFY judged on the whole byte, listed reads only, and the executor writes
 * only the gated plan.  Built at the default ceiling (the floor) and with AA_SPK_STAGE_S.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speaker_amp_gate.h"
#include "speaker_supervisor.h"

/* The stage ceiling as the TAS2770 backend's code; the machine's gain cap (AgInit). */
#define STAGE_CEIL_DVC Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB)
#define CAP_STEP ((uint32_t)g_aa_machines[0]->amps.amp_gain_cap_step)
#define TAS AaAmpOps(AA_AMP_TAS2770)
static const struct ag_rule *AgWriteList(uint32_t *count)
{
    *count = TAS->rule_count;
    return TAS->rules;
}

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 40) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

static struct aa_op Op(uint8_t kind, uint8_t unit, uint32_t reg, uint32_t mask, uint32_t value)
{
    struct aa_op o;
    memset(&o, 0, sizeof(o));
    o.kind = kind;
    o.block = kind == AA_OP_DELAY_US ? 0 : AA_BLOCK_AMP;
    o.unit = unit;
    o.offset = reg;
    o.mask = mask;
    o.value = value;
    return o;
}

static uint32_t Max3(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}

static int Match(const struct ag_rule *r, const struct aa_op *o)
{
    return o->block == AA_BLOCK_AMP && r->reg == o->offset && r->kind == o->kind && r->mask == o->mask;
}

/* ------------------------------------------------------------------ a recording amp bus */
#define LOG_N 512u
struct bus {
    uint32_t regs[2][256];
    int fail_read, fail_write;  /* > 0: the n-th next read / write fails */
    uint32_t flip_second_read;  /* item 5 (F-C1): XORed into every second read of a register (an unstable byte) */
    unsigned reads;
    unsigned delays, delay_us_total, first_write_after_delay;
    unsigned n;
    /* F-A1: the bus clock (us).  delay_mode 0: a delay passes exactly its time; 1: returns early;
     * 2: passes no time.  first_xfer_us: the clock at the first transfer (~0: none). */
    uint64_t clock_us;
    unsigned delay_mode; /* 1: a long wait returns 400 us early */
    uint64_t first_xfer_us;
    struct { uint8_t w; uint8_t amp, reg; uint32_t v; uint64_t t_us; } log[LOG_N];
};
static struct bus g_b;

static int BRead(void *ctx, uint32_t amp, uint32_t reg, uint32_t *value)
{
    struct bus *b = ctx;
    if (b->fail_read > 0 && --b->fail_read == 0)
        return -1;
    *value = b->regs[amp & 1u][reg & 0xffu];
    if (b->flip_second_read && (++b->reads % 2u) == 0)
        *value ^= b->flip_second_read;
    if (!b->n)
        b->first_xfer_us = b->clock_us;
    if (b->n < LOG_N) {
        b->log[b->n].t_us = b->clock_us;
        b->log[b->n].w = 0;
        b->log[b->n].amp = (uint8_t)amp;
        b->log[b->n].reg = (uint8_t)reg;
        b->log[b->n].v = *value;
    }
    b->n++;
    return 0;
}

static int BWrite(void *ctx, uint32_t amp, uint32_t reg, uint32_t value)
{
    struct bus *b = ctx;
    if (b->fail_write > 0 && --b->fail_write == 0)
        return -1;
    if (!b->n && b->delays)
        b->first_write_after_delay = 1;
    if (!b->n)
        b->first_xfer_us = b->clock_us;
    b->regs[amp & 1u][reg & 0xffu] = value;
    if (b->n < LOG_N) {
        b->log[b->n].t_us = b->clock_us;
        b->log[b->n].w = 1;
        b->log[b->n].amp = (uint8_t)amp;
        b->log[b->n].reg = (uint8_t)reg;
        b->log[b->n].v = value;
    }
    b->n++;
    return 0;
}

static void BDelay(void *ctx, uint32_t us)
{
    struct bus *b = ctx;
    b->delays++;
    b->delay_us_total += us;
    /* mode 1: a timer wait that returns up to 400 us early (KeDelayExecutionThread granularity) */
    b->clock_us += b->delay_mode == 0 ? us : b->delay_mode == 1 ? (us > 400u ? us - 400u : us) : 0u;
}

static uint64_t BNow(void *ctx)
{
    return ((struct bus *)ctx)->clock_us;
}

static const struct ss_amp_bus g_bus = {BRead, BWrite, BDelay, BNow, &g_b};

static void BusReset(void)
{
    memset(&g_b, 0, sizeof(g_b));
    g_b.first_xfer_us = ~0ull;
}

/* Every plan the supervisor can build, for every amp of the machine. */
static unsigned AllPlans(struct ss_ctx *ss, struct aa_plan *plans, unsigned max)
{
    static const uint32_t modes[] = {TAS2770_PWR_CTRL_ACTIVE, TAS2770_PWR_CTRL_MUTE, TAS2770_PWR_CTRL_SHUTDOWN};
    unsigned n = 0, i, k;

    for (i = 0; i < ss->amp_count && n < max; i++) {
        CHECK(SsAmpInitPlan(ss, i, &plans[n]) == 0);
        n++;
        for (k = 0; k < 3 && n < max; k++, n++)
            CHECK(Tas2770PlanMode((uint8_t)i, modes[k], &plans[n]) == 0);
        CHECK(Tas2770PlanDvc((uint8_t)i, ss->amp->dvc_lock_floor, &plans[n]) == 0);
        n++;
    }
    return n;
}

static void Prepared(struct ss_ctx *ss)
{
    memset(ss, 0, sizeof(*ss));
    CHECK(SsPrepare(ss, g_aa_machines[0], 1, 0, 1000000u) == 0);
    CHECK(ss->amp_count == 2u && ss->gate.amp_count == 2u && ss->gate.powerup_due);
    ss->page.attached = 1; /* a granted page: the amp buses are powered (F-A2; speaker_sdz_page_test) */
    ss->page.granted = 1;
}

static void Powered(struct ag_gate *g)
{
    struct aa_op d = Op(AA_OP_DELAY_US, 0, 0, 0, AG_POWERUP_DELAY_US);
    AgWaited(g, &d, AG_POWERUP_DELAY_US); /* a wait the clock measured */
}

/* ------------------------------------------------------------------ tests */
static void TestStageCeiling(void)
{
    int32_t c;

    struct ag_gate g;

    /* the gate's code is the backend's answer for the compile-time ceiling, in both builds */
    CHECK(AgCeilingDvc(TAS) == Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB) && AgCeilingDvc(0) == 0u);
    AgInit(&g, TAS, 2, CAP_STEP);
    CHECK(g.ceiling_dvc == AgCeilingDvc(TAS) && g.gain_cap == 10u && g.amp_count == 2u && g.amp == TAS);
    AgInit(&g, TAS, 3, CAP_STEP);
    CHECK(g.amp_count == AA_MAX_AMPS); /* the one capacity */
    AgInit(&g, 0, 2, CAP_STEP);
    CHECK(g.amp_count == 0u && g.amp == 0); /* no backend: every op refused */
    for (c = 100; c >= -20000; c -= 7)
        CHECK(Tas2770DvcRegForCentiDb(c) <= TAS2770_DVC_LOCK_FLOOR);
#ifdef AA_SPK_STAGE_S
    CHECK(STAGE_CEIL_DVC == 60u && AA_SPK_STAGE_ID == 1u); /* -30 dB */
#else
    CHECK(STAGE_CEIL_DVC == TAS2770_DVC_LOCK_FLOOR && AA_SPK_STAGE_ID == 0u);
#endif
}

static void TestListIsThePlans(void)
{
    static struct ss_ctx ss;
    static struct aa_plan plans[32];
    uint32_t count, r, used[32] = {0};
    const struct ag_rule *list = AgWriteList(&count);
    unsigned n, p, i;

    Prepared(&ss);
    CHECK(list && count >= 13u && count <= 32u);
    n = AllPlans(&ss, plans, 32);
    for (p = 0; p < n; p++) {
        for (i = 0; i < plans[p].count; i++) {
            const struct aa_op *o = &plans[p].ops[i];
            unsigned hits = 0;
            if (o->kind == AA_OP_DELAY_US)
                continue;
            for (r = 0; r < count; r++)
                if (Match(&list[r], o)) {
                    hits++;
                    used[r]++;
                }
            CHECK(hits == 1); /* every op on the list, once */
        }
    }
    for (r = 0; r < count; r++) {
        CHECK(used[r] > 0); /* nothing on the list that no plan uses */
        /* F4: MODIFY only where the reset default is not in the reference; never volume, gain, power */
        if (list[r].kind == AA_OP_MODIFY)
            CHECK(list[r].reg != TAS2770_REG_PWR_CTRL && list[r].reg != TAS2770_REG_PLAY_CFG0 &&
                  list[r].reg != TAS2770_REG_PLAY_CFG2 && (list[r].keep & list[r].mask) == 0);
        else
            CHECK(list[r].mask == 0xffu && list[r].keep == 0);
    }
}

static void TestPlansPass(void)
{
    static struct ss_ctx ss;
    static struct aa_plan plans[32];
    struct aa_plan out;
    unsigned n, p;

    Prepared(&ss);
    BusReset();
    n = AllPlans(&ss, plans, 32);
    /* in plan order per amp: init, ACTIVE (refused: no volume yet), MUTE, SHUTDOWN, DVC floor */
    for (p = 0; p < n; p++) {
        int r = SsAmpGate(&ss, &plans[p], &out);
        CHECK(SsAmpExecute(&ss, &g_bus, &plans[p]) == (r ? SS_AMP_REFUSED : SS_AMP_OK));
        if (p % 5u == 1u) {
            CHECK(r == -1 && out.count == 0);
        } else {
            CHECK(r == 0 && out.count == plans[p].count &&
                  !memcmp(out.ops, plans[p].ops, sizeof(out.ops[0]) * out.count));
        }
    }
    CHECK(ss.gate.refused[AG_R_ACTIVE] == 4u && ss.gate.clamped == 0);
    CHECK(g_b.first_write_after_delay && g_b.delays >= 4u); /* F6: delay before the first transfer */
    /* the gain and volume transfers completed on the bus: ACTIVE passes for both */
    CHECK(SsAmpGate(&ss, &plans[1], &out) == 0 && SsAmpGate(&ss, &plans[6], &out) == 0);
}

static void TestRefusals(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 4u};
    struct aa_op o;
    uint32_t reg, count, r;
    const struct ag_rule *list = AgWriteList(&count);

    AgInit(&g, TAS, 2, CAP_STEP);
    /* F6: nothing before the power-up delay; a short delay does not count */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PAGE, 0xffu, 0);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    o = Op(AA_OP_DELAY_US, 0, 0, 0, AG_POWERUP_DELAY_US - 1u);
    AgWaited(&g, &o, AG_POWERUP_DELAY_US - 1u);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PAGE, 0xffu, 0);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.refused[AG_R_POWERUP] == 2u);
    Powered(&g);
    /* every register, written with 0 as a whole byte */
    for (reg = 0; reg < 0x100u; reg++) {
        int listed = 0, res;
        for (r = 0; r < count; r++)
            listed |= list[r].reg == reg && list[r].kind == AA_OP_WRITE && list[r].mask == 0xffu;
        o = Op(AA_OP_WRITE, 0, reg, 0xffu, 0);
        res = AgOp(&g, &lim, &o);
        if (reg == TAS2770_REG_PAGE || reg == TAS2770_REG_BOOK || reg == TAS2770_REG_TDM_CFG3 ||
            reg == TAS2770_REG_PLAY_CFG0)
            CHECK(res == 0 && listed);
        else if (reg == TAS2770_REG_PLAY_CFG2)
            CHECK(res == 1 && o.value == TAS2770_DVC_LOCK_FLOOR && listed);
        else if (reg == TAS2770_REG_PWR_CTRL) /* 0 = ACTIVE: no gain/volume written */
            CHECK(res == -1 && listed && g.last_refused >> 24 == AG_R_ACTIVE);
        else if (reg == TAS2770_REG_SW_RST || reg == TAS2770_REG_TDM_CFG1 || reg == TAS2770_REG_TDM_CFG2)
            CHECK(res == -1 && listed && g.last_refused >> 24 == AG_R_VALUE);
        else
            CHECK(res == -1 && !listed && g.last_refused >> 24 == AG_R_NOT_LISTED);
    }
    /* M3b: PAGE and BOOK only 0 */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PAGE, 0xffu, 1u);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_BOOK, 0xffu, 0x8cu);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    /* F4: no MODIFY of power, gain or volume (whole bytes only) */
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_NOT_LISTED);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x0fu, TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PLAY_CFG0, 0x1fu, 1u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0xc8u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    /* values outside the rule */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, 0x03u); /* reserved mode */
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, 0x0eu); /* sense powered down */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, 0x12u); /* bits 7:4 */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG0, 0xffu, 0x23u); /* bits 7:5 */
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG0, 0x2fu, 0x07u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG0, 0x2fu, 0x26u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_TDM_CFG3, 0xffu, 0x12u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_TDM_CFG3, 0xffu, 0x33u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    /* idle mode "zero" only (DT dai-tdm-idle-mode): keeper on, fill off; Hi-Z fill or keeper off refused */
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG4, 0x30u, TAS2770_TDM_CFG4_TX_KEEPER | TAS2770_TDM_CFG4_TX_FILL);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG4, 0x30u, 0u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG4, 0x30u, TAS2770_TDM_CFG4_TX_KEEPER);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG5, 0x7fu, 0x04u); /* enable bit missing */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG6, 0x7fu, 0x47u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0xcau); /* beyond max attenuation */
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    /* units, other blocks, delays */
    o = Op(AA_OP_WRITE, 2, TAS2770_REG_PAGE, 0xffu, 0);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_UNIT);
    o = Op(AA_OP_EXPECT_CLEAR, 0, TAS2770_REG_LAT_INT0, 0xffu, 0);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_OP);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PAGE, 0xffu, 0);
    o.block = AA_BLOCK_CODEC;
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_OP);
    o = Op(AA_OP_DELAY_US, 0, 0, 0, 2000u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_DELAY_US, 0, 0, 0, AG_MAX_DELAY_US + 1u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    /* listed reads only */
    CHECK(AgRead(&g, 0, TAS2770_REG_PLAY_CFG2) == 0 && AgRead(&g, 1, TAS2770_REG_PAGE) == 0 &&
          AgRead(&g, 0, TAS2770_REG_PWR_CTRL) == 0 && AgRead(&g, 1, TAS2770_REG_LAT_INT0) == 0);
    CHECK(AgRead(&g, 0, 0x44u) == -1 && AgRead(&g, 2, TAS2770_REG_PAGE) == -1);
}

static void TestClamp(void)
{
    struct ag_gate g;
    struct ag_limits lim = {0x20u, 20u};
    struct aa_op o;
    const uint32_t ceil = STAGE_CEIL_DVC;
    uint32_t v;

    AgInit(&g, TAS, 2, CAP_STEP);
    Powered(&g);
    /* D8: the volume floor is max(limit passed in, stage ceiling), whatever the limit says */
    for (v = 0; v <= TAS2770_DVC_MAX_ATTEN; v++) {
        uint32_t want = Max3(v, lim.dvc_min, ceil);
        int res;
        o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG2, 0xffu, v);
        res = AgOp(&g, &lim, &o);
        CHECK(o.value == want && res == (want != v ? 1 : 0));
    }
    lim.dvc_min = 0; /* a protection limit at 0 dB (cool, mis-mapped sense, F1): the ceiling still holds */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0x00u);
    CHECK(AgOp(&g, &lim, &o) == (ceil ? 1 : 0) && o.value == ceil);
    /* gain: min(limit, the machine's cap 10) */
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG0, 0xffu, 0x14u);
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == CAP_STEP);
    lim.gain_max = 4u;
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG0, 0xffu, 0x0au);
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == 4u);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG0, 0xffu, 0x03u);
    CHECK(AgOp(&g, &lim, &o) == 0 && o.value == 3u);
}

static void TestActiveNeedsGainAndVolume(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 10u};
    struct aa_op act = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_ACTIVE);
    struct aa_op dvc = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_LOCK_FLOOR);
    struct aa_op gain = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG0, 0xffu, 10u);
    struct aa_op rst = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 1u);
    struct aa_op o;

    AgInit(&g, TAS, 2, CAP_STEP);
    Powered(&g);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_ACTIVE);
    o = dvc;
    CHECK(AgOp(&g, &lim, &o) == 0);
    AgDone(&g, &dvc, 1);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1); /* volume without gain: the reset gain 19 dBV is above the cap */
    AgDone(&g, &gain, 0);            /* an unacknowledged gain write does not count */
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1);
    AgDone(&g, &gain, 1);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = act;
    o.unit = 1; /* the other amp's registers were not written */
    CHECK(AgOp(&g, &lim, &o) == -1);
    AgDone(&g, &rst, 0); /* an attempted reset (even unacknowledged) clears both */
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1);
    AgDone(&g, &dvc, 1);
    AgDone(&g, &gain, 1);
    AgPowerLost(&g); /* SDZ low: both cleared, the power-up delay due again */
    CHECK(!g.dvc_written[0] && !g.gain_written[0] && g.powerup_due);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    Powered(&g);
    /* MUTE and SHUTDOWN never need it */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_MUTE);
    CHECK(AgOp(&g, &lim, &o) == 0);
}

static void TestPlanAllOrNothing(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 10u};
    struct aa_plan in, out;

    AgInit(&g, TAS, 2, CAP_STEP);
    Powered(&g);
    in.count = 4;
    in.ops[0] = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG0, 0xffu, 10u);
    in.ops[1] = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_LOCK_FLOOR);
    in.ops[2] = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_ACTIVE);
    in.ops[3] = Op(AA_OP_WRITE, 0, 0x44u, 0xffu, 0); /* not listed */
    out.count = 7;
    CHECK(AgPlan(&g, &lim, &in, &out) == -1 && out.count == 0 && g.refused_plans == 1);
    CHECK(!g.dvc_written[0] && !g.gain_written[0]); /* nothing of a refused plan counts as written */
    in.count = 3;
    in.ops[1].value = 0x05u; /* raised to the floor */
    CHECK(AgPlan(&g, &lim, &in, &out) == 0 && out.count == 3 && out.ops[1].value == TAS2770_DVC_LOCK_FLOOR &&
          g.clamped == 1);
    /* passing the gate is not "written": only a completed transfer is */
    CHECK(!g.dvc_written[0] && !g.gain_written[0]);
    in.count = AA_PLAN_MAX_OPS + 1u;
    CHECK(AgPlan(&g, &lim, &in, &out) == -1 && out.count == 0);
    CHECK(AgPlan(&g, &lim, NULL, &out) == -1);
}

/* M12, F4: a MODIFY is a read, then the whole byte judged, then the write; a failed read writes
 * nothing; the executor writes the gated copy, never the plan as asked (M14). */
static void TestExecutor(void)
{
    static struct ss_ctx ss;
    struct aa_plan plan;
    uint32_t v, full;
    struct aa_op m = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG4, 0x30u, 0x20u);

    Prepared(&ss);
    BusReset();
    /* no transfer before the power-up delay: the init plan carries it first */
    CHECK(SsAmpInitPlan(&ss, 0, &plan) == 0 && SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_OK);
    CHECK(g_b.first_write_after_delay && g_b.delay_us_total >= AG_POWERUP_DELAY_US && !ss.gate.powerup_due);
    /* M12: the MODIFY read fails -> nothing written, a failed transfer */
    BusReset();
    plan.count = 1;
    plan.ops[0] = m;
    g_b.fail_read = 1;
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_IO && g_b.n == 0 && ss.gate.io_failed == 1u);
    /* a read-back byte: the field is the rule's, the kept bits come back unchanged */
    BusReset();
    g_b.regs[0][TAS2770_REG_TDM_CFG4] = 0xdfu;
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_OK && g_b.regs[0][TAS2770_REG_TDM_CFG4] == 0xefu);
    CHECK(AgModify(&ss.gate, &m, 0x0fu, 0x0fu, &full) == 0 && full == 0x2fu);
    {
        struct aa_op bad = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG0, 0x2fu, 0x06u);
        /* TDM_CFG0 keeps bits 7:6,4 from the read; a byte with bits in the field is the rule's */
        CHECK(AgModify(&ss.gate, &bad, 0xffu, 0xffu, &full) == 0 && full == 0xd6u);
    }
    /* M14: the executor writes the gated copy (raised to the ceiling), never the plan as asked */
    BusReset();
    CHECK(Tas2770PlanDvc(1, 0x00u, &plan) == 0);
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_OK);
    v = g_b.regs[1][TAS2770_REG_PLAY_CFG2];
    /* LOCKED: the floor; in the ceiling-only build (S, D11) the ceiling */
    CHECK(v >= STAGE_CEIL_DVC && v == (AA_SPK_CEILING_ONLY ? STAGE_CEIL_DVC : TAS2770_DVC_LOCK_FLOOR));
    /* a refused plan never reaches the bus */
    BusReset();
    plan.count = 1;
    plan.ops[0] = Op(AA_OP_WRITE, 0, 0x44u, 0xffu, 0);
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_REFUSED && g_b.n == 0);
    /* listed reads through the supervisor; others never reach the bus */
    BusReset();
    g_b.regs[1][TAS2770_REG_PLAY_CFG2] = 0xc8u;
    CHECK(SsAmpRead(&ss, &g_bus, 1, TAS2770_REG_PLAY_CFG2, &v) == SS_AMP_OK && v == 0xc8u && g_b.n == 1);
    CHECK(SsAmpRead(&ss, &g_bus, 1, 0x44u, &v) == SS_AMP_REFUSED && g_b.n == 1);
    g_b.fail_read = 1;
    CHECK(SsAmpRead(&ss, &g_bus, 0, TAS2770_REG_PAGE, &v) == SS_AMP_IO);
    CHECK(SsAmpRead(&ss, NULL, 0, TAS2770_REG_PAGE, &v) == SS_AMP_IO);
    /* SDZ low: the power-up delay is due again */
    AgPowerLost(&ss.gate);
    BusReset();
    CHECK(Tas2770PlanDvc(0, TAS2770_DVC_LOCK_FLOOR, &plan) == 0);
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_REFUSED && g_b.n == 0);
}

/* Track B request (D11): AMP_DVC arg 2 ("ceiling-only", model dvc CEIL) writes the more attenuating of
 * the user level and the build's ceiling, whatever the protection state short of FAULT; the gate lets
 * that write through at the ceiling, never louder than STAGE_CEIL_DVC; the floor build still
 * passes only the floor. */
static void TestCeilingWrites(void)
{
    static struct ss_ctx ss;
    struct aa_spk_act a;
    struct aa_plan plan, out;
    const uint32_t ceil = STAGE_CEIL_DVC;

    Prepared(&ss);
    Powered(&ss.gate);
    a.kind = AA_SA_AMP_DVC;
    a.arg = 2;
    CHECK(ss.prot.state == SP_STATE_LOCKED);
    ss.user_gain_cdb = -2000; /* code 40: louder than S -> the ceiling */
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.count == 2 && plan.ops[0].value == Max3(40u, ceil, 0) &&
          plan.ops[1].value == plan.ops[0].value);
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == plan.ops[0].value && ss.gate.clamped == 0);
    ss.user_gain_cdb = -4000; /* code 80: quieter than S -> the user level */
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == Max3(80u, ceil, 0));
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == plan.ops[0].value && ss.gate.clamped == 0);
    ss.user_gain_cdb = 0;
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == ceil);
    /* a forged write louder than the ceiling is raised to it, in every protection state */
    plan.ops[0].value = 2u;
    plan.ops[1].value = 2u;
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == ceil && out.ops[1].value == ceil);
    ss.prot.state = SP_STATE_PROTECTED;
    ss.prot.group_gain_cdb = -4000; /* a protection limit quieter than S: a ceiling write may still be S (D11) */
    ss.user_gain_cdb = -2000;
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == Max3(40u, ceil, 0));
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == Max3(40u, ceil, 0));
#ifdef AA_SPK_STAGE_S
    CHECK(ceil == 60u && out.ops[0].value == 60u);
#else
    CHECK(out.ops[0].value == TAS2770_DVC_LOCK_FLOOR); /* the floor build passes only the floor */
#endif
    /* FAULT: the floor only */
    ss.prot.state = SP_STATE_FAULT;
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == TAS2770_DVC_LOCK_FLOOR);
    plan.ops[0].value = ceil;
    plan.ops[1].value = ceil;
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == TAS2770_DVC_LOCK_FLOOR);
}

static void TestSupervisorLimits(void)
{
    static struct ss_ctx ss;
    struct ag_limits lim;
    struct aa_spk_act a;
    struct aa_plan plan, out;
    uint32_t cap;

    Prepared(&ss);
    Powered(&ss.gate);
    cap = Tas2770AmpGainReg(ss.prot.p->amp_gain_step, g_aa_machines[0]->amps.amp_gain_cap_step);
    lim = SsAmpLimits(&ss);
    CHECK(ss.prot.state == SP_STATE_LOCKED && lim.gain_max == cap &&
          lim.dvc_min == (AA_SPK_CEILING_ONLY ? STAGE_CEIL_DVC : TAS2770_DVC_LOCK_FLOOR));
    /* PROTECTED with a group limit of -6 dB: the protection's least attenuation is 12 steps */
    ss.prot.state = SP_STATE_PROTECTED;
    ss.prot.group_gain_cdb = -600;
    lim = SsAmpLimits(&ss);
    CHECK(lim.dvc_min == 12u);
    /* the model's open volume at 0 dB user level: the plan already carries max(limit, ceiling) */
    ss.user_gain_cdb = 0;
    a.kind = AA_SA_AMP_DVC;
    a.arg = 1;
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == Max3(12u, STAGE_CEIL_DVC, 0));
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == plan.ops[0].value && ss.gate.clamped == 0);
    /* the limit event compares against the same ceiling-bounded value: no endless rewrites */
    ss.model.dvc = AA_DVC_OPEN;
    ss.held_dvc = plan.ops[0].value;
    CHECK(SsLimitEvent(&ss).kind == SS_NO_EVENT);
    /* a register value louder than both is raised */
    plan.ops[0].value = 2u;
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == Max3(12u, STAGE_CEIL_DVC, 0) &&
          ss.gate.clamped == 1);
    /* FAULT: only the floor */
    ss.prot.state = SP_STATE_FAULT;
    lim = SsAmpLimits(&ss);
    CHECK(lim.dvc_min == TAS2770_DVC_LOCK_FLOOR);
    /* no protection parameters: gain 0, floor */
    ss.prot.p = NULL;
    lim = SsAmpLimits(&ss);
    CHECK(lim.gain_max == 0 && lim.dvc_min == TAS2770_DVC_LOCK_FLOOR);
    CHECK(SsAmpGate(NULL, &plan, &out) == -1 && out.count == 0);
}

/* F-A1 (review track A item 1): the 2 ms power-up and post-reset waits are clock facts.  The executor
 * waits until the bus clock shows the time (a delay may return early), the gate counts a wait only by
 * its measured length (AgWaited) and checks every transfer at execution (AgLive), and a reset needs
 * its own wait before the next transfer to that amp. */
static void TestRealWait(void)
{
    static struct ss_ctx ss;
    struct aa_plan plan, cut;
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 10u};
    struct aa_op d = Op(AA_OP_DELAY_US, 0, 0, 0, AG_POWERUP_DELAY_US);
    struct aa_op w0 = Op(AA_OP_WRITE, 0, TAS2770_REG_PAGE, 0xffu, 0);
    struct aa_op w1 = Op(AA_OP_WRITE, 1, TAS2770_REG_PAGE, 0xffu, 0);
    struct aa_op rst = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 1u);
    struct ss_amp_bus noclock = g_bus;
    unsigned i, k, r = 0;

    /* a delay that returns early: the executor waits again; the first transfer and the one after the
     * reset come only when the bus clock shows the full 2 ms */
    Prepared(&ss);
    BusReset();
    g_b.delay_mode = 1;
    CHECK(SsAmpInitPlan(&ss, 0, &plan) == 0 && SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_OK);
    CHECK(g_b.first_xfer_us >= AG_POWERUP_DELAY_US && g_b.delays > 2u);
    for (i = 0; i < g_b.n && i + 1u < LOG_N; i++)
        if (g_b.log[i].w && g_b.log[i].reg == TAS2770_REG_SW_RST)
            r = i + 1u;
    CHECK(r && g_b.log[r].t_us - g_b.log[r - 1u].t_us >= AG_POWERUP_DELAY_US);
    /* a delay that passes no time: nothing reaches the amp, counted as a power-up refusal, an I/O
     * failure for the model */
    Prepared(&ss);
    BusReset();
    g_b.delay_mode = 2;
    CHECK(SsAmpInitPlan(&ss, 0, &plan) == 0 && SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_IO);
    CHECK(g_b.n == 0 && ss.gate.powerup_due && ss.gate.refused[AG_R_POWERUP] >= 1u);
    /* a bus without a clock proves no wait: nothing transferred */
    noclock.now_us = NULL;
    Prepared(&ss);
    BusReset();
    CHECK(SsAmpExecute(&ss, &noclock, &plan) == SS_AMP_IO && g_b.n == 0 && ss.gate.powerup_due);
    /* the gate: a wait counts only by its measured length; AgDone of a delay proves nothing */
    AgInit(&g, TAS, 2, CAP_STEP);
    AgDone(&g, &d, 1);
    CHECK(g.powerup_due && AgLive(&g, &w0) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    AgWaited(&g, &d, AG_POWERUP_DELAY_US - 1u);
    CHECK(g.powerup_due && AgLive(&g, &w0) == -1);
    AgWaited(&g, &d, AG_POWERUP_DELAY_US);
    CHECK(!g.powerup_due && AgLive(&g, &w0) == 0 && AgLive(&g, &w1) == 0);
    /* a reset (attempted) needs its own wait before the next transfer to that amp */
    AgDone(&g, &rst, 1);
    CHECK(AgLive(&g, &w0) == -1 && g.last_refused >> 24 == AG_R_POWERUP && AgLive(&g, &w1) == 0);
    AgWaited(&g, &d, AG_POWERUP_DELAY_US);
    CHECK(AgLive(&g, &w0) == 0);
    /* plan structure: a transfer right after a reset without a delay op is refused */
    plan.count = 2;
    plan.ops[0] = rst;
    plan.ops[1] = w0;
    CHECK(AgPlan(&g, &lim, &plan, &cut) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    plan.count = 3;
    plan.ops[1] = d;
    plan.ops[2] = w0;
    CHECK(AgPlan(&g, &lim, &plan, &cut) == 0);
    /* deleting either wait from the init plan is refused (the review's mutant) */
    for (k = 0; k < 2u; k++) {
        unsigned seen = 0;
        Prepared(&ss);
        CHECK(SsAmpInitPlan(&ss, 0, &plan) == 0);
        cut.count = 0;
        for (i = 0; i < plan.count; i++) {
            if (plan.ops[i].kind == AA_OP_DELAY_US && seen++ == k)
                continue;
            cut.ops[cut.count++] = plan.ops[i];
        }
        CHECK(seen == 2u && cut.count + 1u == plan.count);
        if (k == 1u)
            Powered(&ss.gate); /* even with the power-up proven, the post-reset wait is still needed */
        CHECK(SsAmpGate(&ss, &cut, &plan) == -1 && ss.gate.last_refused >> 24 == AG_R_POWERUP);
    }
}

/* F-B3 (review track A item 4): mutants that survived every suite.  (1) A software reset inside a plan
 * or executed must clear ACTIVE eligibility: after it, ACTIVE is refused for the ACTIVE reason (not
 * only for the settle wait) until a new gain and volume write.  (2) A listed read waits for the
 * power-up and for that amp's reset settle. */
static void TestResetAndReadMutants(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 10u};
    struct aa_op act = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_ACTIVE);
    struct aa_op dvc = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_LOCK_FLOOR);
    struct aa_op gain = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG0, 0xffu, 10u);
    struct aa_op rst = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 1u);
    struct aa_op wait = Op(AA_OP_DELAY_US, 0, 0, 0, AG_POWERUP_DELAY_US);
    struct aa_op o;
    struct aa_plan in, out;

    AgInit(&g, TAS, 2, CAP_STEP);
    Powered(&g);
    AgDone(&g, &dvc, 1);
    AgDone(&g, &gain, 1);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == 0); /* eligible before the reset */
    /* in-plan reset: ACTIVE after it refused for the ACTIVE reason */
    in.count = 3;
    in.ops[0] = rst;
    in.ops[1] = wait;
    in.ops[2] = act;
    CHECK(AgPlan(&g, &lim, &in, &out) == -1 && g.last_refused >> 24 == AG_R_ACTIVE);
    in.count = 5;
    in.ops[2] = gain;
    in.ops[3] = dvc;
    in.ops[4] = act;
    CHECK(AgPlan(&g, &lim, &in, &out) == 0);
    /* executed reset (acknowledged): the same after its wait */
    AgDone(&g, &rst, 1);
    AgWaited(&g, &wait, AG_POWERUP_DELAY_US);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_ACTIVE);
    /* reads: the power-up first, then that amp's settle */
    AgInit(&g, TAS, 2, CAP_STEP);
    CHECK(AgRead(&g, 0, TAS2770_REG_PAGE) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    Powered(&g);
    CHECK(AgRead(&g, 0, TAS2770_REG_PAGE) == 0);
    AgDone(&g, &rst, 1);
    CHECK(AgRead(&g, 0, TAS2770_REG_PAGE) == -1 && g.last_refused >> 24 == AG_R_POWERUP);
    CHECK(AgRead(&g, 1, TAS2770_REG_PAGE) == 0);
}

/* Review track A item 5 (F-C1): the whole-byte judgement of a MODIFY can refuse.  Every bit outside the
 * field is declared kept for the four TAS2770 MODIFYs (keep | mask = 0xff), so the read decides them: the
 * executor reads twice and a kept bit that differs between the reads refuses the write (an unstable or
 * misdirected read is not written back); a field bit that differs does not matter (the field is ours). */
static void TestModifyCanRefuse(void)
{
    static struct ss_ctx ss;
    struct aa_plan plan;
    struct aa_op m = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG4, 0x30u, 0x20u);
    uint32_t full;

    Prepared(&ss);
    Powered(&ss.gate);
    plan.count = 1;
    plan.ops[0] = m;
    BusReset();
    g_b.regs[0][TAS2770_REG_TDM_CFG4] = 0x0fu;
    g_b.flip_second_read = 0x01u; /* a kept bit differs between the two reads */
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_IO && g_b.reads == 2u);
    CHECK(g_b.regs[0][TAS2770_REG_TDM_CFG4] == 0x0fu && ss.gate.refused[AG_R_VALUE] == 1u);
    BusReset();
    g_b.regs[0][TAS2770_REG_TDM_CFG4] = 0x0fu;
    g_b.flip_second_read = 0x10u; /* a field bit differs: overwritten by the rule's value anyway */
    CHECK(SsAmpExecute(&ss, &g_bus, &plan) == SS_AMP_OK && g_b.regs[0][TAS2770_REG_TDM_CFG4] == 0x2fu);
    /* the gate's form: both reads given */
    CHECK(AgModify(&ss.gate, &m, 0x0fu, 0x0eu, &full) == -1);
    CHECK(AgModify(&ss.gate, &m, 0x0fu, 0x1fu, &full) == 0 && full == 0x2fu);
    CHECK(AgModify(&ss.gate, &m, 0x100u, 0x100u, &full) == -1);
}

/* Review track A item 5 (F-C3): each amp bus's speed comes from the machine table. */
static void TestAmpBusSpeed(void)
{
    const struct aa_machine *mc = g_aa_machines[0];
    CHECK(AaMachineI2cHz(mc, AA_MMIO_CODEC_I2C) == mc->hp_codec.i2c_bus_hz);
    CHECK(AaMachineI2cHz(mc, AA_MMIO_AMP_I2C) == mc->amps.link[0].i2c_bus_hz && mc->amps.link[0].i2c_bus_hz == 100000u);
    CHECK(mc->amps.link[1].i2c_bus_hz == mc->hp_codec.i2c_bus_hz); /* the right amp shares the codec's bus */
    CHECK(AaMachineI2cHz(mc, AA_MMIO_DART) == 0u && AaMachineI2cHz(NULL, AA_MMIO_CODEC_I2C) == 0u);
}

/* Candidate (c), EXP2770: the speaker endpoint starts at its lowest step (the volume element's Minimum, -96 dB),
 * not at S: before the first user volume request the ceiling-only volume is the lowest step (0xc0) - or the
 * floor in the floor build - and S is reached only by a deliberate volume change. */
static void TestInitialLevelIsTheLowestStep(void)
{
    static struct ss_ctx ss;
    struct aa_spk_act a = {AA_SA_AMP_DVC, 2};
    struct aa_plan plan;
    uint32_t lowest = Max3(Tas2770DvcRegForCentiDb(-9600), STAGE_CEIL_DVC, 0);

    Prepared(&ss);
    CHECK(SS_INITIAL_USER_CDB == -9600 && ss.user_gain_cdb == SS_INITIAL_USER_CDB);
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == lowest && lowest >= 0xc0u);
    CHECK(SsLimitEvent(&ss).kind == SS_NO_EVENT || ss.held_dvc == 0xffffffffu);
    (void)SsSetUserVolume(&ss, -3000);
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == Max3(Tas2770DvcRegForCentiDb(-3000), STAGE_CEIL_DVC, 0));
    /* a re-prepare starts low again */
    Prepared(&ss);
    CHECK(ss.user_gain_cdb == SS_INITIAL_USER_CDB);
}

int main(void)
{
    TestInitialLevelIsTheLowestStep();
    TestRealWait();
    TestModifyCanRefuse();
    TestAmpBusSpeed();
    TestResetAndReadMutants();
    TestStageCeiling();
    TestListIsThePlans();
    TestPlansPass();
    TestRefusals();
    TestClamp();
    TestActiveNeedsGainAndVolume();
    TestPlanAllOrNothing();
    TestExecutor();
    TestSupervisorLimits();
    TestCeilingWrites();
    if (g_fail) {
        fprintf(stderr, "speaker_amp_gate_test: %d failures\n", g_fail);
        return 1;
    }
    printf("speaker_amp_gate_test: ok (ceiling 0x%02x)\n", (unsigned)STAGE_CEIL_DVC);
    return 0;
}
