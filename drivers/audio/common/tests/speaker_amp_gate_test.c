/*
 * Amp-write gate (speaker_amp_gate.c, SPEAKER_STAGE3.md 4.8): the write list is exactly what the
 * TAS2770 plans use, every op off the list is refused (and the whole plan with it), the volume
 * and gain fields are clamped to the protection model's limit, ACTIVE needs the volume written
 * since reset, and the supervisor derives the limits from the protection context.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speaker_amp_gate.h"
#include "speaker_supervisor.h"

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

static int Match(const struct ag_rule *r, const struct aa_op *o)
{
    return o->block == AA_BLOCK_AMP && r->reg == o->offset && r->kind == o->kind && r->mask == o->mask;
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

/* An amp bus that acknowledges everything (registers kept for read-modify-write). */
static uint32_t g_regs[2][256];
static int AckRead(void *ctx, uint32_t amp, uint32_t reg, uint32_t *value)
{
    (void)ctx;
    *value = g_regs[amp & 1u][reg & 0xffu];
    return 0;
}
static int AckWrite(void *ctx, uint32_t amp, uint32_t reg, uint32_t value)
{
    (void)ctx;
    g_regs[amp & 1u][reg & 0xffu] = value;
    return 0;
}
static const struct ss_amp_bus g_ack = {AckRead, AckWrite, NULL, NULL};

static void Prepared(struct ss_ctx *ss)
{
    memset(ss, 0, sizeof(*ss));
    CHECK(SsPrepare(ss, g_aa_machines[0], 1, 0, 1000000u) == 0);
    CHECK(ss->amp_count == 2u && ss->gate.amp_count == 2u);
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
    for (r = 0; r < count; r++)
        CHECK(used[r] > 0); /* nothing on the list that no plan uses */
}

static void TestPlansPass(void)
{
    static struct ss_ctx ss;
    static struct aa_plan plans[32];
    struct aa_plan out;
    unsigned n, p;

    Prepared(&ss);
    n = AllPlans(&ss, plans, 32);
    /* in plan order per amp: init, ACTIVE (refused: no volume yet), MUTE, SHUTDOWN, DVC floor */
    for (p = 0; p < n; p++) {
        int r = SsAmpGate(&ss, &plans[p], &out);
        CHECK(SsAmpExecute(&ss, &g_ack, &plans[p]) == (r ? SS_AMP_REFUSED : SS_AMP_OK));
        if (p % 5u == 1u) {
            CHECK(r == -1 && out.count == 0);
        } else {
            CHECK(r == 0 && out.count == plans[p].count &&
                  !memcmp(out.ops, plans[p].ops, sizeof(out.ops[0]) * out.count));
        }
    }
    CHECK(ss.gate.refused[AG_R_ACTIVE] == 4u && ss.gate.clamped == 0);
    /* the volume transfer completed on the bus: ACTIVE passes for both */
    CHECK(SsAmpGate(&ss, &plans[1], &out) == 0 && SsAmpGate(&ss, &plans[6], &out) == 0);
}

static void TestRefusals(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 4u};
    struct aa_op o;
    uint32_t reg, count, r;
    const struct ag_rule *list = AgWriteList(&count);

    AgInit(&g, 2);
    /* every register, written with 0: only PAGE, BOOK and TDM_CFG3 (slot 0) pass, PLAY_CFG2 is
     * raised to the floor, SW_RST needs its reset bit, everything else is not on the list */
    for (reg = 0; reg < 0x100u; reg++) {
        int listed = 0, res;
        for (r = 0; r < count; r++)
            listed |= list[r].reg == reg && list[r].kind == AA_OP_WRITE && list[r].mask == 0xffu;
        o = Op(AA_OP_WRITE, 0, reg, 0xffu, 0);
        res = AgOp(&g, &lim, &o);
        if (reg == TAS2770_REG_PAGE || reg == TAS2770_REG_BOOK || reg == TAS2770_REG_TDM_CFG3)
            CHECK(res == 0 && listed);
        else if (reg == TAS2770_REG_PLAY_CFG2)
            CHECK(res == 1 && o.value == TAS2770_DVC_LOCK_FLOOR && listed);
        else if (reg == TAS2770_REG_SW_RST)
            CHECK(res == -1 && listed && g.last_refused >> 24 == AG_R_VALUE);
        else
            CHECK(res == -1 && !listed && g.last_refused >> 24 == AG_R_NOT_LISTED);
    }
    /* wrong kind or mask for a listed register */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0xc8u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PLAY_CFG0, 0xffu, 1u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    /* values outside the rule */
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 0x00u);
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG0, 0x2fu, 0x07u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG0, 0x2fu, 0x26u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_TDM_CFG3, 0xffu, 0x12u);
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_TDM_CFG3, 0xffu, 0x33u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG5, 0x7fu, 0x04u); /* enable bit missing */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_TDM_CFG6, 0x7fu, 0x47u);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PLAY_CFG0, 0x1fu, 0x23u); /* bits outside the mask */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, 0x03u); /* reserved mode */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x0fu, 0x00u); /* ACTIVE through the bring-up rule */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x0fu, 0x0eu); /* sense powered down */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0xcau); /* beyond max attenuation */
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_VALUE);
    /* units, reads, other blocks, delays */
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
    CHECK(g.refused[AG_R_NOT_LISTED] > 200u && g.refused[AG_R_VALUE] >= 8u && g.refused[AG_R_UNIT] == 1u &&
          g.refused[AG_R_OP] == 3u);
}

static void TestClamp(void)
{
    struct ag_gate g;
    struct ag_limits lim = {0x20u, 4u};
    struct aa_op o;

    AgInit(&g, 2);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG2, 0xffu, 0x10u);
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == 0x20u && g.clamped == 1);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG2, 0xffu, 0x00u); /* 0 dB */
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == 0x20u);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG2, 0xffu, 0x30u);
    CHECK(AgOp(&g, &lim, &o) == 0 && o.value == 0x30u);
    o = Op(AA_OP_WRITE, 1, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_MAX_ATTEN);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_MODIFY, 1, TAS2770_REG_PLAY_CFG0, 0x1fu, 0x0au);
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == 4u);
    o = Op(AA_OP_MODIFY, 1, TAS2770_REG_PLAY_CFG0, 0x1fu, 0x03u);
    CHECK(AgOp(&g, &lim, &o) == 0 && o.value == 3u);
    /* a limit at the floor: every volume write ends at the floor or more attenuation */
    lim.dvc_min = TAS2770_DVC_LOCK_FLOOR;
    o = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, 0x40u);
    CHECK(AgOp(&g, &lim, &o) == 1 && o.value == TAS2770_DVC_LOCK_FLOOR);
}

static void TestActiveNeedsVolume(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 4u};
    struct aa_op act = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, TAS2770_PWR_CTRL_ACTIVE);
    struct aa_op dvc = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_LOCK_FLOOR);
    struct aa_op rst = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 1u);
    struct aa_op o;

    AgInit(&g, 2);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1 && g.last_refused >> 24 == AG_R_ACTIVE);
    o = dvc;
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1); /* passing the gate is not a completed transfer */
    AgDone(&g, &dvc, 1);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = act;
    o.unit = 1; /* the other amp's volume was not written */
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = rst;
    CHECK(AgOp(&g, &lim, &o) == 0);
    AgDone(&g, &rst, 1);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1);
    o = dvc;
    CHECK(AgOp(&g, &lim, &o) == 0);
    AgDone(&g, &dvc, 1);
    AgPowerLost(&g);
    o = act;
    CHECK(AgOp(&g, &lim, &o) == -1);
    /* MUTE and SHUTDOWN never need it */
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(AgOp(&g, &lim, &o) == 0);
    o = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, TAS2770_PWR_CTRL_MUTE);
    CHECK(AgOp(&g, &lim, &o) == 0);
}

static void TestPlanAllOrNothing(void)
{
    struct ag_gate g;
    struct ag_limits lim = {TAS2770_DVC_LOCK_FLOOR, 4u};
    struct aa_plan in, out;

    AgInit(&g, 2);
    in.count = 3;
    in.ops[0] = Op(AA_OP_WRITE, 0, TAS2770_REG_PLAY_CFG2, 0xffu, TAS2770_DVC_LOCK_FLOOR);
    in.ops[1] = Op(AA_OP_MODIFY, 0, TAS2770_REG_PWR_CTRL, 0x03u, TAS2770_PWR_CTRL_ACTIVE);
    in.ops[2] = Op(AA_OP_WRITE, 0, 0x44u, 0xffu, 0); /* not listed */
    out.count = 7;
    CHECK(AgPlan(&g, &lim, &in, &out) == -1 && out.count == 0 && g.refused_plans == 1);
    CHECK(!g.dvc_written[0]); /* nothing of a refused plan counts as written */
    in.count = 2;
    in.ops[0].value = 0x05u; /* raised to the floor */
    CHECK(AgPlan(&g, &lim, &in, &out) == 0 && out.count == 2 && out.ops[0].value == TAS2770_DVC_LOCK_FLOOR &&
          g.clamped == 1);
    /* passing the gate is not "written": only a completed transfer is (architect 2026-11-19) */
    CHECK(!g.dvc_written[0]);
    AgDone(&g, &out.ops[0], 0); /* NAK / no acknowledge */
    CHECK(!g.dvc_written[0] && g.io_failed == 1);
    AgDone(&g, &out.ops[0], 1);
    CHECK(g.dvc_written[0]);
    AgDone(&g, &out.ops[0], 0); /* a later failed volume write: the register is unknown again */
    CHECK(!g.dvc_written[0]);
    AgDone(&g, &out.ops[0], 1);
    {
        struct aa_op rst = Op(AA_OP_WRITE, 0, TAS2770_REG_SW_RST, 0xffu, 1u);
        AgDone(&g, &rst, 0); /* even an unacknowledged reset may have reset the part */
        CHECK(!g.dvc_written[0]);
    }
    in.count = AA_PLAN_MAX_OPS + 1u;
    CHECK(AgPlan(&g, &lim, &in, &out) == -1 && out.count == 0);
    CHECK(AgPlan(&g, &lim, NULL, &out) == -1);
}

static void TestSupervisorLimits(void)
{
    static struct ss_ctx ss;
    struct ag_limits lim;
    struct aa_spk_act a;
    struct aa_plan plan, out;
    uint32_t cap;

    Prepared(&ss);
    cap = Tas2770AmpGainReg(ss.prot.p->amp_gain_step, g_aa_machines[0]->amps.amp_gain_cap_step);
    lim = SsAmpLimits(&ss);
    CHECK(ss.prot.state == SP_STATE_LOCKED && lim.dvc_min == TAS2770_DVC_LOCK_FLOOR && lim.gain_max == cap);
    /* PROTECTED with a group limit of -6 dB: the least attenuation is 12 steps */
    ss.prot.state = SP_STATE_PROTECTED;
    ss.prot.group_gain_cdb = -600;
    lim = SsAmpLimits(&ss);
    CHECK(lim.dvc_min == 12u);
    /* the model's open volume at 0 dB user level is exactly the limit: passes unclamped */
    ss.user_gain_cdb = 0;
    a.kind = AA_SA_AMP_DVC;
    a.arg = 1;
    CHECK(SsAmpPlan(&ss, a, &plan) == 0 && plan.ops[0].value == 12u);
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == 12u && ss.gate.clamped == 0);
    /* a register value louder than the limit is raised to it */
    plan.ops[0].value = 2u;
    CHECK(SsAmpGate(&ss, &plan, &out) == 0 && out.ops[0].value == 12u && ss.gate.clamped == 1);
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

int main(void)
{
    TestListIsThePlans();
    TestPlansPass();
    TestRefusals();
    TestClamp();
    TestActiveNeedsVolume();
    TestPlanAllOrNothing();
    TestSupervisorLimits();
    if (g_fail) {
        fprintf(stderr, "speaker_amp_gate_test: %d failures\n", g_fail);
        return 1;
    }
    printf("speaker_amp_gate_test: ok\n");
    return 0;
}
