/* Speaker supervisor (see speaker_supervisor.h). */
#include "speaker_supervisor.h"

static int Append(struct aa_plan *dst, const struct aa_plan *src)
{
    uint32_t i;

    for (i = 0; i < src->count; i++) {
        if (dst->count >= AA_PLAN_MAX_OPS)
            return -1;
        dst->ops[dst->count++] = src->ops[i];
    }
    return 0;
}

static int ShutdownAll(struct ss_ctx *ss, struct aa_plan *plan)
{
    struct aa_plan p;
    uint32_t a;
    int r = 0;

    for (a = 0; a < ss->amp_count; a++) {
        r |= Tas2770PlanMode((uint8_t)a, TAS2770_PWR_CTRL_SHUTDOWN, &p) || Append(plan, &p);
        ss->last_dvc[a] = 0xffffffffu;
    }
    ss->sdz_low_requested = 1;
    ss->state = SS_FAULT;
    return r ? -1 : 0;
}

/* Bring every amp's volume register to what the protection allows now. */
static int Sync(struct ss_ctx *ss, struct aa_plan *plan)
{
    struct aa_plan p;
    uint32_t a, reg;

    if (ss->prot.state == SP_STATE_FAULT || ss->state == SS_FAULT)
        return ss->state == SS_FAULT ? 0 : ShutdownAll(ss, plan);
    reg = SpAmpDvcReg(&ss->prot, ss->amp, ss->user_gain_cdb);
    if (reg == 0xffffffffu)
        return ShutdownAll(ss, plan);
    for (a = 0; a < ss->amp_count; a++) {
        if (ss->last_dvc[a] == reg)
            continue;
        if (Tas2770PlanDvc((uint8_t)a, reg, &p) || Append(plan, &p))
            return -1;
        ss->last_dvc[a] = reg;
    }
    return 0;
}

enum ss_state SsInit(struct ss_ctx *ss, const struct aa_machine *m, int cold_boot)
{
    uint32_t a;

    if (!ss)
        return SS_FAULT;
    for (a = 0; a < sizeof(*ss); a++)
        ((unsigned char *)ss)[a] = 0;
    for (a = 0; a < SS_MAX_AMPS; a++)
        ss->last_dvc[a] = 0xffffffffu;
    ss->user_gain_cdb = -2000;
    if (!m || !m->protection || !m->speakers.present || m->amps.count == 0 || m->amps.count > SS_MAX_AMPS ||
        !(ss->amp = AaAmpOps(m->amps.kind)) ||
        m->protection->amp_gain_cap_step > m->amps.amp_gain_cap_step ||
        SpInit(&ss->prot, m->protection, cold_boot) != SP_STATE_LOCKED) {
        ss->state = SS_FAULT;
        ss->sdz_low_requested = 1;
        return SS_FAULT;
    }
    ss->amp_count = m->amps.count;
    ss->state = SS_OFF;
    return SS_OFF;
}

int SsStart(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan)
{
    struct aa_plan p;
    uint32_t a;

    if (!ss || !plan)
        return -1;
    plan->count = 0;
    if (ss->state == SS_FAULT)
        return -1; /* latched: no restart without device restart */
    SpSense(&ss->prot, 1, now);
    SpPlayback(&ss->prot, 1, now);
    /* Lock floor first, then ACTIVE: never an ACTIVE amp with an unknown volume. */
    for (a = 0; a < ss->amp_count; a++)
        ss->last_dvc[a] = 0xffffffffu;
    if (Sync(ss, plan))
        return -1;
    for (a = 0; a < ss->amp_count; a++) {
        if (Tas2770PlanMode((uint8_t)a, TAS2770_PWR_CTRL_ACTIVE, &p) || Append(plan, &p))
            return -1;
    }
    ss->state = SS_RUNNING;
    return 0;
}

int SsStop(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan)
{
    struct aa_plan p;
    uint32_t a;

    if (!ss || !plan)
        return -1;
    plan->count = 0;
    SpPlayback(&ss->prot, 0, now);
    SpSense(&ss->prot, 0, now);
    for (a = 0; a < ss->amp_count; a++) {
        if (Tas2770PlanDvc((uint8_t)a, ss->amp->dvc_lock_floor, &p) || Append(plan, &p) ||
            Tas2770PlanMode((uint8_t)a, TAS2770_PWR_CTRL_SHUTDOWN, &p) || Append(plan, &p))
            return -1;
        ss->last_dvc[a] = ss->amp->dvc_lock_floor;
    }
    if (ss->state != SS_FAULT)
        ss->state = SS_OFF;
    return 0;
}

int SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate, uint64_t now,
                 struct aa_plan *plan)
{
    if (!ss || !plan)
        return -1;
    plan->count = 0;
    if (ss->state != SS_RUNNING)
        return 0;
    (void)SpProcessBlock(&ss->prot, frames, nframes, rate, now);
    return Sync(ss, plan);
}

int SsTick(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan)
{
    if (!ss || !plan)
        return -1;
    plan->count = 0;
    SpTick(&ss->prot, now);
    if (ss->state == SS_OFF)
        return 0;
    return Sync(ss, plan);
}

int SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb, struct aa_plan *plan)
{
    if (!ss || !plan)
        return -1;
    plan->count = 0;
    ss->user_gain_cdb = gain_cdb > 0 ? 0 : gain_cdb;
    return ss->state == SS_RUNNING ? Sync(ss, plan) : 0;
}

int SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1, struct aa_plan *plan)
{
    if (!ss || !plan)
        return -1;
    plan->count = 0;
    if (amp >= ss->amp_count || !Tas2770LatchedFault(lat0, lat1))
        return 0;
    SpAmpFault(&ss->prot);
    return ShutdownAll(ss, plan);
}
