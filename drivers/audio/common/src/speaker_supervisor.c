/* Speaker supervisor = executor of the speaker model (see speaker_supervisor.h). */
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

int SsPrepare(struct ss_ctx *ss, const struct aa_machine *m, int enabled, int cold_boot)
{
    struct aa_spk_ev ev;
    uint32_t a;
    int ok = 0;

    if (!ss)
        return -1;
    for (a = 0; a < sizeof(*ss); a++)
        ((unsigned char *)ss)[a] = 0;
    ss->user_gain_cdb = -2000;
    AaSpkInit(&ss->model);
    if (m && m->protection && m->speakers.present && m->amps.count > 0 && m->amps.count <= SS_MAX_AMPS &&
        (ss->amp = AaAmpOps(m->amps.kind)) != NULL &&
        m->protection->amp_gain_cap_step <= m->amps.amp_gain_cap_step &&
        m->protection->speaker_count == m->amps.count &&
        SpInit(&ss->prot, m->protection, cold_boot) == SP_STATE_LOCKED) {
        ok = 1;
        ss->amp_count = m->amps.count;
        for (a = 0; a < ss->amp_count; a++) {
            const struct aa_amp_link *l = &m->amps.link[a];
            ss->cfg[a].rx_slot = l->rx_slot;
            ss->cfg[a].vsense_slot = l->vsense_slot;
            ss->cfg[a].isense_slot = l->isense_slot;
            ss->cfg[a].gain_step = (uint8_t)m->protection->amp_gain_step;
            ss->cfg[a].gain_cap = m->amps.amp_gain_cap_step;
            ss->cfg[a].sample_rate = m->protection->sample_rate;
        }
    } else {
        (void)SpInit(&ss->prot, NULL, cold_boot); /* FAULT: no entry point uses parameters */
    }
    ev.kind = AA_SE_PREPARE_HW;
    ev.arg = (uint8_t)((enabled ? 1u : 0u) | (ok ? 2u : 0u));
    return AaSpkEvent(&ss->model, &ev);
}

int SsAmpPlan(struct ss_ctx *ss, struct aa_spk_act a, struct aa_plan *plan)
{
    struct aa_plan p;
    uint32_t i, reg = 0;

    if (!ss || !plan)
        return -1;
    plan->count = 0;
    if (!ss->amp || !ss->amp_count)
        return -1;
    if (a.kind == AA_SA_AMP_DVC) {
        /* The only writer of the digital volume: the floor too is SpAmpDvcReg's answer. */
        reg = SpAmpDvcReg(&ss->prot, ss->amp, a.arg ? ss->user_gain_cdb : SS_LOCK_CDB);
        if (reg == 0xffffffffu)
            return -1;
    }
    for (i = 0; i < ss->amp_count; i++) {
        int r;
        switch (a.kind) {
        case AA_SA_AMP_DVC:
            r = Tas2770PlanDvc((uint8_t)i, reg, &p);
            break;
        case AA_SA_AMP_ACTIVE:
            r = Tas2770PlanMode((uint8_t)i, TAS2770_PWR_CTRL_ACTIVE, &p);
            break;
        case AA_SA_AMP_SHUTDOWN:
            r = Tas2770PlanMode((uint8_t)i, TAS2770_PWR_CTRL_SHUTDOWN, &p);
            break;
        default:
            return -1;
        }
        if (r || Append(plan, &p))
            return -1;
    }
    return 0;
}

int SsAmpInitPlan(const struct ss_ctx *ss, uint32_t amp, struct aa_plan *plan)
{
    if (!ss || !plan || amp >= ss->amp_count)
        return -1;
    return Tas2770PlanInit(&ss->cfg[amp], (uint8_t)amp, plan);
}

void SsActionDone(struct ss_ctx *ss, struct aa_spk_act a, int ok, uint64_t now, uint32_t sense_seq)
{
    if (!ss)
        return;
    switch (a.kind) {
    case AA_SA_SENSE_START:
        if (ok)
            SpSense(&ss->prot, 1, now);
        break;
    case AA_SA_SENSE_STOP:
        SpSense(&ss->prot, 0, now);
        break;
    case AA_SA_AMP_ACTIVE:
        if (ok) {
            SpPlayback(&ss->prot, 1, now);
            ss->active_seq = sense_seq;
            ss->active_seq_valid = 1;
        }
        break;
    case AA_SA_AMP_SHUTDOWN:
    case AA_SA_SDZ_LOW:
        SpPlayback(&ss->prot, 0, now);
        ss->active_seq_valid = 0;
        break;
    case AA_SA_AMP_DVC:
        if (!ok)
            SpAmpFault(&ss->prot); /* an amp that cannot be written is not controlled */
        break;
    default:
        break;
    }
    AaSpkDone(&ss->model, a, ok);
}

static uint8_t Mirror(const struct ss_ctx *ss, int block, uint32_t seq)
{
    switch (ss->prot.state) {
    case SP_STATE_FAULT:
        return AA_SE_PROT_FAULT;
    case SP_STATE_PROTECTED:
        /* Only a block captured entirely after the amps went ACTIVE proves the loop: the
         * block completing next after ACTIVE may hold samples from before it, so the first
         * one that counts is active_seq + 2 (sequence numbers wrap: signed difference). */
        if (block && ss->active_seq_valid && (int32_t)(seq - ss->active_seq) > 1)
            return AA_SE_SENSE_FRESH;
        return SS_NO_EVENT;
    default:
        return AA_SE_SENSE_LOCKED;
    }
}

uint8_t SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate, uint64_t now,
                     uint32_t seq)
{
    if (!ss || !ss->model.enabled)
        return SS_NO_EVENT;
    (void)SpProcessBlock(&ss->prot, frames, nframes, rate, now);
    return Mirror(ss, 1, seq);
}

uint8_t SsTick(struct ss_ctx *ss, uint64_t now)
{
    if (!ss || !ss->model.enabled)
        return SS_NO_EVENT;
    SpTick(&ss->prot, now);
    return Mirror(ss, 0, 0);
}

uint8_t SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb)
{
    if (!ss)
        return SS_NO_EVENT;
    ss->user_gain_cdb = gain_cdb > 0 ? 0 : gain_cdb;
    return AA_SE_USER_VOLUME;
}

uint8_t SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1)
{
    if (!ss || amp >= ss->amp_count || !Tas2770LatchedFault(lat0, lat1))
        return SS_NO_EVENT;
    SpAmpFault(&ss->prot);
    return AA_SE_PROT_FAULT;
}
