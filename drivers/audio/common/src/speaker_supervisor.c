/* Speaker supervisor = executor of the speaker model (see speaker_supervisor.h). */
#include "speaker_supervisor.h"

static struct aa_spk_ev Ev(uint8_t kind, uint8_t arg)
{
    struct aa_spk_ev e;
    e.kind = kind;
    e.arg = arg;
    return e;
}

static void Inc32(uint32_t *c)
{
    if (*c < 0xffffffffu)
        (*c)++;
}

/* The digital-volume register for a user level: SpAmpDvcReg, never louder than the build's stage
 * ceiling (D8).  0xffffffff when SpAmpDvcReg refuses. */
static uint32_t DvcReg(const struct ss_ctx *ss, int32_t gain_cdb)
{
    uint32_t reg = SpAmpDvcReg(&ss->prot, ss->amp, gain_cdb);
    if (reg != 0xffffffffu && reg < ss->gate.ceiling_dvc)
        reg = ss->gate.ceiling_dvc;
    return reg;
}

/* D11 ceiling-only volume (AMP_DVC arg 2): the more attenuating of the user level and the build's
 * ceiling, whatever the protection state short of FAULT (at or below S needs no evidence); the floor
 * in FAULT.  In the floor build the ceiling is the floor. */
static uint32_t CeilReg(const struct ss_ctx *ss)
{
    uint32_t reg;

    if (!ss->amp || !ss->amp->dvc_reg_for_cdb || ss->prot.state == SP_STATE_FAULT)
        return ss->amp ? ss->amp->dvc_lock_floor : 0xffffffffu;
    reg = ss->amp->dvc_reg_for_cdb(ss->user_gain_cdb);
    return reg < ss->gate.ceiling_dvc ? ss->gate.ceiling_dvc : reg;
}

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

int SsPrepare(struct ss_ctx *ss, const struct aa_machine *m, int enabled, int cold_boot, uint64_t now)
{
    struct aa_spk_model keep;
    struct sdzp page;
    struct aa_spk_ev ev;
    uint32_t a;
    int ok = 0;

    if (!ss)
        return -1;
    keep = ss->model; /* a drop that failed before: the model keeps what it knows about SDZ */
    page = ss->page;  /* the guard page's counts, hard latch and low time are the device's */
    for (a = 0; a < sizeof(*ss); a++)
        ((unsigned char *)ss)[a] = 0;
    ss->user_gain_cdb = SS_LOCK_CDB; /* silent until a volume is asked for */
    ss->held_dvc = 0xffffffffu;
    ss->time_base = now;
    ss->model = keep;
    ss->page = page;
    if (m && m->protection && m->speakers.present && m->amps.count > 0 && m->amps.count <= AA_MAX_AMPS &&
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
        ss->amp = m ? AaAmpOps(m->amps.kind) : NULL; /* the floor fallback still needs the backend */
        ss->amp_count = (m && ss->amp && m->amps.count <= AA_MAX_AMPS) ? m->amps.count : 0;
    }
    /* every amp at unknown registers: ACTIVE needs a volume write; the gain cap is the machine's */
    AgInit(&ss->gate, ss->amp, ss->amp_count, m ? m->amps.amp_gain_cap_step : 0u);
    /* SpkAmpRcpt v2: the receipt's register list is the backend's read list */
    ss->rb.version = SS_RB_VERSION;
    for (a = 0; ss->amp && a < ss->amp->read_count && a < SS_RB2_REGS; a++)
        ss->rb.regs[a] = ss->amp->reads[a];
    ss->rb.regs_count = a;
    if (!ss->model.sdz)
        AaSpkInit(&ss->model);
    ev = Ev(AA_SE_PREPARE_HW, (uint8_t)((enabled ? 1u : 0u) | (ok ? 2u : 0u)));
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
        /* The only writer of the digital volume: the floor too is SpAmpDvcReg's answer; arg 2 is the
         * ceiling-only volume (D11, model dvc CEIL). */
        reg = a.arg == 2u ? CeilReg(ss) : DvcReg(ss, a.arg ? ss->user_gain_cdb : SS_LOCK_CDB);
        if (reg == 0xffffffffu)
            return -1;
        ss->planned_dvc = reg;
    }
    for (i = 0; i < ss->amp_count; i++) {
        int r;
        switch (a.kind) {
        case AA_SA_AMP_DVC:
            r = ss->amp->plan_dvc((uint8_t)i, reg, &p);
            break;
        case AA_SA_AMP_ACTIVE:
            r = ss->amp->plan_mode((uint8_t)i, ss->amp->mode[AA_AMP_MODE_ACTIVE], &p);
            break;
        case AA_SA_AMP_SHUTDOWN:
            r = ss->amp->plan_mode((uint8_t)i, ss->amp->mode[AA_AMP_MODE_SHUTDOWN], &p);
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
    if (!ss || !plan || amp >= ss->amp_count || !ss->amp)
        return -1;
    return ss->amp->plan_init(&ss->cfg[amp], (uint8_t)amp, plan);
}

struct ag_limits SsAmpLimits(const struct ss_ctx *ss)
{
    struct ag_limits l;
    uint32_t floor;

    l.dvc_min = 0xffu; /* no backend: the gate refuses every op anyway */
    l.gain_max = 0;
    if (!ss || !ss->amp)
        return l;
    floor = ss->amp->dvc_lock_floor;
    l.dvc_min = SpAmpDvcReg(&ss->prot, ss->amp, 0); /* max(0 dB, protection limit) */
    if (l.dvc_min == 0xffffffffu)
        l.dvc_min = floor; /* FAULT: the floor only */
#if AA_SPK_CEILING_ONLY
    else if (l.dvc_min > ss->gate.ceiling_dvc)
        l.dvc_min = ss->gate.ceiling_dvc; /* D11: down to the ceiling needs no evidence (ceiling-only
                                                * build); the gate's compile-time bound still holds */
#endif
    if (ss->prot.p && ss->amp->amp_gain_reg)
        l.gain_max = ss->amp->amp_gain_reg(ss->prot.p->amp_gain_step, ss->amp_count ? ss->cfg[0].gain_cap : 0u);
    return l;
}

int SsAmpGate(struct ss_ctx *ss, const struct aa_plan *in, struct aa_plan *out)
{
    struct ag_limits l;

    if (!ss) {
        if (out)
            out->count = 0;
        return -1;
    }
    l = SsAmpLimits(ss);
    return AgPlan(&ss->gate, &l, in, out);
}

/* F-A1: wait until the bus clock shows `us` elapsed (a delay may return early); the measured time,
 * 0 without a clock.  Bounded: SS_WAIT_TRIES delay calls, then whatever was measured. */
static uint64_t Wait(const struct ss_amp_bus *bus, uint32_t us)
{
    uint64_t t0, t = 0;
    uint32_t n;

    if (!bus || !bus->now_us || !bus->delay_us)
        return 0;
    t0 = bus->now_us(bus->ctx);
    for (n = 0; n < SS_WAIT_TRIES; n++) {
        t = bus->now_us(bus->ctx);
        if (t < t0)
            return 0; /* a clock that runs backwards proves nothing */
        if (t - t0 >= us)
            return t - t0;
        bus->delay_us(bus->ctx, (uint32_t)(us - (t - t0)));
    }
    t = bus->now_us(bus->ctx);
    return t >= t0 ? t - t0 : 0;
}

int SsAmpBusPowered(const struct ss_ctx *ss)
{
    return ss && ss->page.attached && ss->page.granted && !ss->page.hard;
}

/* SpkAmpRcpt v2: index of a register on the backend's read list (-1 when not listed). */
static int RbIndex(const struct ss_ctx *ss, uint32_t reg)
{
    uint32_t i;

    for (i = 0; ss->amp && i < ss->amp->read_count && i < SS_RB2_REGS; i++)
        if (ss->amp->reads[i] == reg)
            return (int)i;
    return -1;
}

static void RbWritten(struct ss_ctx *ss, uint32_t amp, uint32_t reg, uint32_t value)
{
    int k = RbIndex(ss, reg);

    if (k < 0 || amp >= AA_MAX_AMPS)
        return;
    ss->rb.written[amp][k] = (uint8_t)value;
    ss->rb.written_mask[amp] |= 1u << k;
}

int SsAmpExecute(struct ss_ctx *ss, const struct ss_amp_bus *bus, const struct aa_plan *plan)
{
    struct aa_plan gated;
    uint32_t i, old, full;

    if (SsAmpGate(ss, plan, &gated))
        return SS_AMP_REFUSED;
    if (!SsAmpBusPowered(ss))
        return SS_AMP_IO; /* F-A2: no grant, no proof the amp buses are powered: no adapter call */
    for (i = 0; i < gated.count; i++) {
        const struct aa_op *op = &gated.ops[i];
        int r;

        if (op->kind == AA_OP_DELAY_US) {
            if (!bus)
                return SS_AMP_IO; /* no amp bus: nothing ran, the power-up delay did not either */
            AgWaited(&ss->gate, op, Wait(bus, op->value)); /* counts only as measured */
            continue;
        }
        if (!bus || !bus->write || !bus->read) {
            AgDone(&ss->gate, op, 0); /* no amp bus (before P1): nothing reaches an amp */
            return SS_AMP_IO;
        }
        if (AgLive(&ss->gate, op))
            return SS_AMP_IO; /* F-A1: the wait before it was not proven by the clock: nothing sent */
        if (op->kind == AA_OP_MODIFY) {
            uint32_t again = 0;
            full = 0;
            old = 0;
            r = bus->read(bus->ctx, op->unit, op->offset, &old);
            if (!r)
                r = bus->read(bus->ctx, op->unit, op->offset, &again); /* F-C1: the kept bits read twice */
            /* M12: a failed read writes nothing; F4: the whole resulting byte is judged */
            if (!r && AgModify(&ss->gate, op, old, again, &full))
                r = -1;
            if (!r)
                r = bus->write(bus->ctx, op->unit, op->offset, full);
        } else {
            full = op->value;
            r = bus->write(bus->ctx, op->unit, op->offset, op->value);
        }
        if (!r)
            RbWritten(ss, op->unit, op->offset, full); /* receipts (SpkAmpRcpt v2): the byte sent */
        AgDone(&ss->gate, op, r == 0);
        if (r)
            return SS_AMP_IO;
    }
    return SS_AMP_OK;
}

/* The two latched-interrupt registers clear when they are read. */
static int IsLatch(const struct ss_ctx *ss, uint32_t reg)
{
    return ss->amp && (reg == ss->amp->reg[AA_AMP_REG_LAT0] || reg == ss->amp->reg[AA_AMP_REG_LAT1]);
}

/* A fault the reference names (over-temperature, over-current; brownout, supply low, supply high) in any value read
 * from any amp since SsPrepare. */
static int NamedFault(const struct ss_ctx *ss)
{
    uint32_t i;

    for (i = 0; ss->amp && i < ss->amp_count; i++)
        if (ss->amp->latched_fault(ss->lat_seen[i][0], ss->lat_seen[i][1]))
            return 1;
    return 0;
}

/* Every read of the two registers comes through SsAmpRead and so through here: the bits are kept until the device
 * restarts (SsPrepare) and a named fault latches the protection at once, whatever the reader does with the value.
 * The model hears of it from the next ReadBack or tick. */
static void LatchSeen(struct ss_ctx *ss, uint32_t amp, uint32_t reg, uint32_t value)
{
    if (!IsLatch(ss, reg) || amp >= AA_MAX_AMPS)
        return;
    ss->lat_seen[amp][reg == ss->amp->reg[AA_AMP_REG_LAT0] ? 0 : 1] |= (uint8_t)value;
    if (NamedFault(ss))
        SpAmpFault(&ss->prot);
}

int SsAmpRead(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint32_t amp, uint32_t reg, uint32_t *value)
{
    if (!ss || !value)
        return SS_AMP_REFUSED;
    *value = 0;
    if (!SsAmpBusPowered(ss))
        return SS_AMP_IO; /* F-A2 */
    if (AgRead(&ss->gate, amp, reg))
        return SS_AMP_REFUSED;
    if (!bus || !bus->read || bus->read(bus->ctx, amp, reg, value)) {
        Inc32(&ss->gate.io_failed);
        return SS_AMP_IO;
    }
    LatchSeen(ss, amp, reg, *value);
    return SS_AMP_OK;
}

void SsReceipt(const struct ss_ctx *ss, const struct sdzp_probe *probe, const struct sdzp_clock *clk,
               struct sdzp_rcpt *r)
{
    uint32_t k;
    uint64_t d;

    if (!r)
        return;
    SdzpReceipt(ss ? &ss->page : 0, probe, r);
    if (!ss)
        return;
    r->gate_plans = ss->gate.plans;
    r->gate_ops = ss->gate.ops;
    r->gate_clamped = ss->gate.clamped;
    r->gate_refused_plans = ss->gate.refused_plans;
    r->gate_io_failed = ss->gate.io_failed;
    for (k = 0; k < SDZP_GATE_KINDS && k < AG_R_COUNT; k++)
        r->gate_refused[k] = ss->gate.refused[k];
    r->gate_last_refused = ss->gate.last_refused;
    if (clk && clk->sampled) {
        r->clk_flags = 1u;
        d = clk->it1 - clk->it0;
        r->clk_it_delta_lo = (uint32_t)d;
        r->clk_it_delta_hi = (uint32_t)(d >> 32);
        d = clk->cnt1 - clk->cnt0;
        r->clk_cnt_delta_lo = (uint32_t)d;
        r->clk_cnt_delta_hi = (uint32_t)(d >> 32);
        r->clk_cntfrq = clk->cntfrq;
    }
}

uint32_t SsLeaseMs(const struct ss_ctx *ss, struct aa_spk_act a, uint64_t now)
{
    uint64_t units, end;

    if (a.kind == AA_SA_SDZ_RENEW)
        units = a.arg;
    else if (a.kind == AA_SA_SDZ_RELEASE)
        units = AA_SPK_LEASE_UNITS;
    else
        return 0;
    if (!ss || !units)
        return 0; /* not a lease */
    /* D10 / F2: the model's lease ends `units` periods after the period base it counts from
     * (time_base, set by SsElapse at the start of this drain).  Whatever time passed since - whole
     * periods included - is subtracted, never taken modulo; rounded down, so m1n1's deadline is
     * never later than the model's belief.  Nothing left = 0: the command is not sent. */
    end = ss->time_base + units * SS_TICK_TICKS;
    if (now >= end)
        return 0;
    return (uint32_t)((end - now) / 10000u);
}

uint64_t SsLeaseEnd(const struct ss_ctx *ss, struct aa_spk_act a)
{
    uint64_t units;

    if (a.kind == AA_SA_SDZ_RENEW)
        units = a.arg;
    else if (a.kind == AA_SA_SDZ_RELEASE)
        units = AA_SPK_LEASE_UNITS;
    else
        return 0;
    if (!ss || !units)
        return 0;
    return ss->time_base + units * SS_TICK_TICKS;
}

/* F2: an amp transfer failed.  When m1n1 revoked the grant meanwhile (QUIESCE, LINK_OFF, expiry...), the
 * NAK came from unpowered amps: the model loses SDZ and asks again after the pacing - no fault.  1 = so. */
static int AmpNakIsRevoke(struct ss_ctx *ss, uint64_t now)
{
    struct sdzp_res r;
    struct aa_spk_ev lost = Ev(AA_SE_SDZ_LOST, 0);

    if (!ss->model.sdz)
        return 0;
    r = SdzpCheck(&ss->page);
    if (r.cls == SDZP_OK || !r.low)
        return 0;
    ss->sdz_renew = r; /* the receipt's view of the last lease question */
    (void)AaSpkEvent(&ss->model, &lost);
    SpPlayback(&ss->prot, 0, now);
    ss->active_seq_valid = 0;
    return 1;
}

void SsActionDone(struct ss_ctx *ss, struct aa_spk_act a, int ok, uint64_t now, uint32_t sense_seq)
{
    int revoked = 0;

    if (!ss)
        return;
    if (!ok && (a.kind == AA_SA_AMP_DVC || a.kind == AA_SA_AMP_ACTIVE || a.kind == AA_SA_AMP_SHUTDOWN))
        revoked = AmpNakIsRevoke(ss, now);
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
        if (ok) {
            SpPlayback(&ss->prot, 0, now);
            ss->active_seq_valid = 0;
        }
        break;
    case AA_SA_SDZ_LOW:
        if (ok) {
            SpPlayback(&ss->prot, 0, now);
            ss->active_seq_valid = 0;
            ss->held_dvc = 0xffffffffu;
        }
        break;
    case AA_SA_SDZ_RELEASE:
        if (ok)
            ss->held_dvc = 0xffffffffu; /* the part's default after power-up */
        break;
    case AA_SA_AMP_DVC:
        if (ok) {
            if (ss->held_dvc != ss->planned_dvc)
                ss->dvc_since = now;
            ss->held_dvc = ss->planned_dvc;
        } else if (!revoked)
            SpAmpFault(&ss->prot); /* an amp that cannot be written is not controlled */
        break;
    case AA_SA_FSM_UNPREPARE:
        if (ss->model.amp == AA_AMP_ACTIVE) {
            SpPlayback(&ss->prot, 0, now); /* the stuck path: clock loss shuts the amps down */
            ss->active_seq_valid = 0;
        }
        break;
    default:
        break;
    }
    AaSpkDone(&ss->model, a, ok);
    if (a.kind == AA_SA_SDZ_RELEASE)
        ss->sdz_fresh = (uint8_t)(ss->sdz_fresh & ~1u); /* a refused RELEASE needs nothing more: the page is LOW, the
                                        * retry (if any) comes from SsSdzRetryEvent */
    if (a.kind == AA_SA_SDZ_RENEW && (ss->sdz_fresh & 2u)) {
        struct sdzp_res r = ss->sdz_renew;
        ss->sdz_fresh = (uint8_t)(ss->sdz_fresh & ~2u);
        if (!ok && r.cls == SDZP_FAULT) {
            struct aa_spk_ev f = Ev(AA_SE_PROT_FAULT, 0);
            SpAmpFault(&ss->prot);
            (void)AaSpkEvent(&ss->model, &f);
        } else if (!ok && r.low && ss->model.sdz) {
            struct aa_spk_ev lost = Ev(AA_SE_SDZ_LOST, 0);
            (void)AaSpkEvent(&ss->model, &lost);
            SpPlayback(&ss->prot, 0, now);
            ss->active_seq_valid = 0;
        }
    }
    if (!ss->model.sdz) {
        ss->held_dvc = 0xffffffffu;
        AgPowerLost(&ss->gate); /* SDZ low: the amps lose their registers */
    }
}

int SsSdzRequest(struct ss_ctx *ss, uint32_t ctrl, uint64_t lease_end)
{
    struct sdzp_res r;

    if (!ss)
        return -1;
    switch (ctrl) {
    case SDZP_CTRL_RELEASE:
        r = SdzpReleaseBy(&ss->page, lease_end); /* F-B1: the lease from the model's end, at the write */
        if (r.cls == SDZP_OK)
            AgPowerLost(&ss->gate); /* F8: fresh power - defaults, the power-up wait due - before the init plan */
        ss->sdz_release = r;
        ss->sdz_fresh = (uint8_t)(ss->sdz_fresh | 1u);
        break;
    case SDZP_CTRL_RENEW:
        r = SdzpRenewBy(&ss->page, lease_end);
        ss->sdz_renew = r;
        ss->sdz_fresh = (uint8_t)(ss->sdz_fresh | 2u);
        break;
    case SDZP_CTRL_DROP:
        r = SdzpDrop(&ss->page);
        if (r.cls != SDZP_OK && ss->sdz_lease_end) {
            /* F7(i): SDZ may stay high until m1n1's own deadline (at most the model's end plus the slack,
             * F-B1) plus its drop bound: no link bring-up before then */
            uint64_t until = ss->sdz_lease_end + SDZP_LEASE_SLACK + (uint64_t)SS_SDZ_DROP_BOUND_MS * 10000u;
            if (until > ss->sdz_grace_until)
                ss->sdz_grace_until = until;
        }
        break;
    default:
        return -1;
    }
    if (r.cls == SDZP_OK && (ctrl == SDZP_CTRL_RELEASE || ctrl == SDZP_CTRL_RENEW))
        ss->sdz_lease_end = lease_end; /* the latest deadline m1n1 may hold (within the slack) */
    return r.cls == SDZP_OK ? 0 : -1;
}

struct aa_spk_ev SsSdzRetryEvent(struct ss_ctx *ss)
{
    if (!ss || !ss->model.enabled || ss->model.sdz || !ss->model.sdz_denied || !SdzpRetryDue(&ss->page))
        return Ev(SS_NO_EVENT, 0);
    SdzpRetryTaken(&ss->page);
    return Ev(AA_SE_SDZ_RETRY, 0);
}

uint32_t SsElapse(struct ss_ctx *ss, uint64_t now)
{
    uint32_t n = 0;

    if (!ss || now <= ss->time_base)
        return 0;
    while (now - ss->time_base >= SS_TICK_TICKS) {
        uint8_t had = ss->model.sdz;
        ss->time_base += SS_TICK_TICKS;
        AaSpkTime(&ss->model);
        n++;
        if (had && !ss->model.sdz) { /* F7: m1n1 drops up to one drop bound after the deadline */
            ss->sdz_grace_until = ss->time_base + (uint64_t)SS_SDZ_DROP_BOUND_MS * 10000u;
            AgPowerLost(&ss->gate); /* F8: the amps lose their registers with the lease */
        }
    }
    if (!ss->model.sdz)
        ss->held_dvc = 0xffffffffu;
    return n;
}

static struct aa_spk_ev Mirror(const struct ss_ctx *ss, int block, uint32_t seq, uint8_t age)
{
    switch (ss->prot.state) {
    case SP_STATE_FAULT:
        return Ev(AA_SE_PROT_FAULT, 0);
    case SP_STATE_PROTECTED:
        /* Only a block captured entirely after the amps went ACTIVE proves the loop: the
         * block completing next after ACTIVE may hold samples from before it, so the first
         * one that counts is active_seq + 2 (sequence numbers wrap: signed difference). */
        if (block && ss->active_seq_valid && (int32_t)(seq - ss->active_seq) > 1)
            return Ev(AA_SE_SENSE_FRESH, age);
        return Ev(SS_NO_EVENT, 0);
    default:
        return Ev(AA_SE_SENSE_LOCKED, 0);
    }
}

struct aa_spk_ev SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate,
                              uint64_t now, uint32_t seq, uint64_t capture_start)
{
    uint64_t age = 0;

    if (!ss || !ss->model.enabled)
        return Ev(SS_NO_EVENT, 0);
    if (capture_start > now) {
        /* F10: a capture that starts in the future would read as age 0 (the longest lease) */
        ss->sense_refused++;
        return Ev(SS_NO_EVENT, 0);
    }
    (void)SpProcessBlock(&ss->prot, frames, nframes, rate, now);
    if (now > capture_start)
        age = (now - capture_start) / SS_TICK_TICKS;
    if (age > 255u)
        age = 255u;
    return Mirror(ss, 1, seq, (uint8_t)age);
}

#ifdef AA_SPK_SENSE_EVIDENCE
/* RMS of one channel in units of its full scale / 2^23 (15 bits of the sample, 8 below), and its rails / movement. */
static uint32_t ChannelRms(const struct aa_feed_block *b, uint32_t ch, uint32_t *rails, int *moves)
{
    uint64_t sum = 0;
    uint32_t n;

    *moves = 0;
    for (n = 0; n < AA_SENSE_CHUNK_FRAMES; n++) {
        int32_t x = b->frames[n * AA_SENSE_CHANNELS + ch];
        sum += (uint64_t)((int64_t)x * x);
        if (x >= 32767 || x <= -32767)
            (*rails)++;
        if (x != b->frames[ch])
            *moves = 1;
    }
    return AaFeedSqrt((sum / AA_SENSE_CHUNK_FRAMES) << 16);
}

/* What the amp should put out for a render level, in microvolt RMS: level / 23170 (full-scale sine) x volume x gain. */
static uint64_t SentUv(const struct ss_ctx *ss, uint32_t rms, uint32_t dvc)
{
    uint64_t q30 = 1ull << 30;
    int32_t half_db = -ss->amp->cdb_for_dvc(dvc) / 50;

    while (half_db-- > 0)
        q30 = (q30 * 1013673567ull) >> 30; /* 2^30 x 10^(-0.5 / 20) */
    return ((uint64_t)rms * ss->amp->full_scale_mv(ss->prot.p->amp_gain_step) * 1000ull / 23170ull * q30) >> 30;
}

static enum ss_feed_why Judge(struct ss_ctx *ss, const struct aa_feed_block *b)
{
    const struct sp_model_params *p = ss->prot.p;
    enum ss_feed_why why = SS_FEED_OK;
    uint32_t i, uv[AA_MAX_AMPS] = {0};
    int judge = ss->active_seq_valid && ss->model.amp == AA_AMP_ACTIVE && (int32_t)(b->seq - ss->active_seq) > 1;
    int same_level = judge && ss->held_dvc != 0xffffffffu && b->capture_start >= ss->dvc_since;

    if (judge && p) {
        for (i = 0; i < p->speaker_count && i < AA_MAX_AMPS; i++) {
            const struct sp_speaker_params *s = &p->spk[i];
            uint32_t rails = 0, vr, ir;
            uint64_t ua;
            int mv, mi;

            vr = ChannelRms(b, s->vs_chan, &rails, &mv);
            ir = ChannelRms(b, s->is_chan, &rails, &mi);
            uv[i] = (uint32_t)(((uint64_t)vr * (uint32_t)s->vs_scale_milli * 1000ull) >> 23);
            ua = ((uint64_t)ir * (uint32_t)s->is_scale_milli * 1000ull) >> 23;
            if (why != SS_FEED_OK)
                continue;
            if (!mv || !mi)
                why = SS_FEED_STUCK;
            else if (rails > SS_FEED_RAILS)
                why = SS_FEED_RAIL;
            else if (uv[i] >= SS_FEED_RATIO_UV &&
                     ((uint64_t)uv[i] * 5000ull < ua * (uint32_t)s->z_nominal_mohm * 3ull ||
                      (uint64_t)uv[i] * 1000ull > ua * (uint32_t)s->z_nominal_mohm * 3ull))
                why = SS_FEED_RATIO;
            /* the previous block's level: the render data around it are known only now */
            else if (ss->prev_judge && b->prev_known && ss->amp->cdb_for_dvc && ss->amp->full_scale_mv &&
                     SentUv(ss, 23170u, 0) != 0) {
                uint64_t lo = SentUv(ss, b->prev_lo[i & 1u], ss->prev_dvc);
                uint64_t hi = SentUv(ss, b->prev_hi[i & 1u], ss->prev_dvc);
                if (lo >= SS_FEED_LEVEL_UV && (uint64_t)ss->prev_uv[i] * 2ull < lo)
                    why = SS_FEED_LOW;
                else if ((uint64_t)ss->prev_uv[i] > hi * 2ull + SS_FEED_NOISE_UV)
                    why = SS_FEED_HIGH;
            }
        }
    }
    ss->prev_judge = same_level ? 1u : 0u;
    ss->prev_dvc = ss->held_dvc;
    for (i = 0; i < AA_MAX_AMPS; i++)
        ss->prev_uv[i] = uv[i];
    return why;
}

struct aa_spk_ev SsSenseFeed(struct ss_ctx *ss, const struct aa_feed_block *b, uint64_t now)
{
    enum ss_feed_why why = SS_FEED_OK;
    struct aa_spk_ev ev;

    if (!ss || !b || !ss->model.enabled || !ss->model.sense)
        return Ev(SS_NO_EVENT, 0);
    if (!ss->feed_any || ss->feed_gen != b->gen) {
        ss->prev_judge = 0; /* a new capture: nothing to compare with */
        ss->sense_hold = 0;
    } else if (b->seq != ss->feed_seq + 1u) {
        why = SS_FEED_GAP;
    }
    ss->feed_any = 1;
    ss->feed_gen = b->gen;
    ss->feed_seq = b->seq;
    ss->sense_fed++;
    if (why == SS_FEED_OK && b->bad)
        why = SS_FEED_BAD;
    if (why == SS_FEED_OK && b->gap)
        why = SS_FEED_TIME;
    if (why != SS_FEED_OK)
        ss->prev_judge = 0;
    else
        why = Judge(ss, b);
    if (why != SS_FEED_OK) {
        ss->sense_doubts++;
        ss->sense_last_why = (uint32_t)why;
        ss->sense_why[why]++;
        ss->sense_hold = SS_FEED_HOLD;
        ss->sense_clean = 0;
        ss->prev_judge = 0;
        if (why >= SS_FEED_STUCK) {
            ss->sense_implausible++;
            if (++ss->sense_strikes >= SS_FEED_STRIKES) {
                SpImplausible(&ss->prot);
                return Ev(AA_SE_PROT_FAULT, 0);
            }
        }
        SpDoubt(&ss->prot, now); /* the block itself is not fed: its data are what is in doubt */
        return Ev(AA_SE_SENSE_LOCKED, 0);
    }
    if (++ss->sense_clean >= SS_FEED_FORGIVE) {
        ss->sense_clean = 0;
        if (ss->sense_strikes)
            ss->sense_strikes--;
    }
    ev = SsSenseBlock(ss, b->frames, AA_SENSE_CHUNK_FRAMES, ss->prot.p ? ss->prot.p->sample_rate : 0u, now, b->seq,
                      b->capture_start);
    if (ss->sense_hold) {
        ss->sense_hold--;
        if (ev.kind == AA_SE_SENSE_FRESH)
            return Ev(SS_NO_EVENT, 0);
    }
    return ev;
}

void SsFeedReceipt(const struct ss_ctx *ss, const struct aa_feed *f, struct ss_feed_rcpt *r)
{
    uint32_t i;

    if (!ss || !f || !r)
        return;
    r->version = 1;
    r->bytes = (uint32_t)sizeof(*r);
    r->stage_id = AA_SPK_STAGE_ID;
    r->fed = ss->sense_fed;
    r->doubts = ss->sense_doubts;
    r->implausible = ss->sense_implausible;
    r->strikes = ss->sense_strikes;
    r->last_why = ss->sense_last_why;
    for (i = 0; i < 10u; i++)
        r->why[i] = ss->sense_why[i];
    r->dropped = f->dropped;
    r->gaps = f->gaps;
    r->hold = ss->sense_hold;
    r->prot_state = (uint32_t)ss->prot.state;
    r->prot_fault = (uint32_t)ss->prot.fault;
    r->held_dvc = ss->held_dvc;
}
#endif /* AA_SPK_SENSE_EVIDENCE */

struct aa_spk_ev SsTick(struct ss_ctx *ss, uint64_t now)
{
    if (!ss || !ss->model.enabled)
        return Ev(SS_NO_EVENT, 0);
    SpTick(&ss->prot, now);
    return Mirror(ss, 0, 0, 0);
}

struct aa_spk_ev SsLimitEvent(const struct ss_ctx *ss)
{
    if (!ss || !ss->amp || ss->model.dvc != AA_DVC_OPEN || ss->prot.state != SP_STATE_PROTECTED)
        return Ev(SS_NO_EVENT, 0);
    if (DvcReg(ss, ss->user_gain_cdb) != ss->held_dvc)
        return Ev(AA_SE_LIMIT_CHANGED, 0);
    return Ev(SS_NO_EVENT, 0);
}

struct aa_spk_ev SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb)
{
    if (!ss)
        return Ev(SS_NO_EVENT, 0);
    ss->user_gain_cdb = gain_cdb > 0 ? 0 : gain_cdb;
    return Ev(AA_SE_USER_VOLUME, 0);
}

struct aa_spk_ev SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1)
{
    if (!ss || amp >= ss->amp_count || !ss->amp || !ss->amp->latched_fault(lat0, lat1))
        return Ev(SS_NO_EVENT, 0);
    SpAmpFault(&ss->prot);
    return Ev(AA_SE_PROT_FAULT, 0);
}

/* ------------------------------------------------------------------ B3 prepare without run */
static int B3Fail(struct ss_ctx *ss, struct ss_b3_rcpt *r, uint32_t step, uint32_t result)
{
    r->step = step;
    r->result = result;
    if (ss->page.granted || step >= SS_B3_STEP_INIT) {
        /* whatever happened: SDZ low */
        if (SdzpDrop(&ss->page).cls == SDZP_OK)
            r->drops++;
        else
            r->drops_failed++;
        AgPowerLost(&ss->gate);
    }
    r->gate_refused_plans = ss->gate.refused_plans;
    r->gate_io_failed = ss->gate.io_failed;
    return -1;
}

static int B3Run(struct ss_ctx *ss, const struct ss_amp_bus *bus, const struct aa_plan *plan)
{
    int x = SsAmpExecute(ss, bus, plan);
    return x == SS_AMP_OK ? SS_B3_OK : x == SS_AMP_REFUSED ? SS_B3_GATE : SS_B3_IO;
}

static int B3Delay(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint32_t us)
{
    struct aa_plan d;
    d.count = 1;
    d.ops[0].kind = AA_OP_DELAY_US;
    d.ops[0].block = 0;
    d.ops[0].unit = 0;
    d.ops[0].reserved = 0;
    d.ops[0].offset = 0;
    d.ops[0].mask = 0;
    d.ops[0].value = us;
    return B3Run(ss, bus, &d);
}

static int B3Grant(struct ss_ctx *ss, struct ss_b3_rcpt *r, int regrant)
{
    struct sdzp_res g = SdzpRelease(&ss->page, AA_SPK_LEASE_UNITS * SS_TICK_MS);
    if (regrant) {
        r->regrant = g.cls;
        r->regrant_reason = g.reason;
    } else {
        r->release = g.cls;
        r->release_reason = g.reason;
    }
    if (g.cls != SDZP_OK)
        return -1;
    r->grants++;
    AgPowerLost(&ss->gate); /* fresh power: defaults, the 2 ms power-up first */
    return 0;
}

int SsB3Prepare(struct ss_ctx *ss, const struct ss_amp_bus *bus, int pulse, struct ss_b3_rcpt *r)
{
    struct aa_plan plan;
    struct aa_spk_act a;
    uint32_t i, k, v, res;
    static const uint32_t roles[3] = {AA_AMP_REG_PAGE, AA_AMP_REG_DVC, AA_AMP_REG_MODE};

    if (!r)
        return -1;
    for (i = 0; i < sizeof(*r); i++)
        ((unsigned char *)r)[i] = 0;
    r->version = SS_B3_RCPT_VERSION;
    r->stage = AA_SPK_STAGE_ID;
    for (i = 0; i < AA_MAX_AMPS; i++) {
        for (k = 0; k < 3; k++)
            r->readback[i][k] = 0xffffffffu;
        r->pulse_readback[i] = 0xffffffffu;
    }
    if (!ss || !bus || ss->model.enabled || ss->model.sdz || !ss->amp || !ss->amp_count || !ss->page.attached) {
        r->result = SS_B3_NOT_ALLOWED; /* the model off is what keeps everything else away from SDZ */
        return -1;
    }
    r->step = SS_B3_STEP_RELEASE;
    if (B3Grant(ss, r, 0)) {
        r->result = SS_B3_REFUSED;
        return -1;
    }
    for (i = 0; i < ss->amp_count; i++) {
        if (SsAmpInitPlan(ss, i, &plan))
            return B3Fail(ss, r, SS_B3_STEP_INIT, SS_B3_GATE);
        if ((res = (uint32_t)B3Run(ss, bus, &plan)) != SS_B3_OK)
            return B3Fail(ss, r, SS_B3_STEP_INIT, res);
    }
    a.kind = AA_SA_AMP_DVC;
    a.arg = 0; /* the floor */
    if (SsAmpPlan(ss, a, &plan) || (res = (uint32_t)B3Run(ss, bus, &plan)) != SS_B3_OK)
        return B3Fail(ss, r, SS_B3_STEP_FLOOR, SS_B3_IO);
    for (i = 0; i < ss->amp_count; i++)
        for (k = 0; k < 3; k++) {
            if (SsAmpRead(ss, bus, i, ss->amp->reg[roles[k]], &v) != SS_AMP_OK)
                return B3Fail(ss, r, SS_B3_STEP_READBACK, SS_B3_IO);
            r->readback[i][k] = v;
        }
    if (pulse) {
        /* one harmless listed write: the volume to mute (more attenuation than the floor) */
        r->pulse_written = ss->amp->dvc_max_atten;
        for (i = 0; i < ss->amp_count; i++)
            if (ss->amp->plan_dvc((uint8_t)i, ss->amp->dvc_max_atten, &plan) || B3Run(ss, bus, &plan) != SS_B3_OK)
                return B3Fail(ss, r, SS_B3_STEP_PULSE, SS_B3_IO);
        /* the quiesce-equivalent: SDZ low through the page */
        if (SdzpDrop(&ss->page).cls != SDZP_OK) {
            r->drops_failed++;
            return B3Fail(ss, r, SS_B3_STEP_PULSE, SS_B3_IO);
        }
        r->drops++;
        AgPowerLost(&ss->gate);
        /* m1n1 grants again 10 ms after the high-to-low edge; the protocol defers until then */
        (void)Wait(bus, 12000u);
        SdzpRetryTaken(&ss->page);
        r->step = SS_B3_STEP_REGRANT;
        if (B3Grant(ss, r, 1)) {
            r->result = SS_B3_REFUSED;
            return -1;
        }
        if (B3Delay(ss, bus, AG_POWERUP_DELAY_US) != SS_B3_OK)
            return B3Fail(ss, r, SS_B3_STEP_REGRANT, SS_B3_IO);
        for (i = 0; i < ss->amp_count; i++) {
            if (SsAmpRead(ss, bus, i, ss->amp->reg[AA_AMP_REG_DVC], &v) != SS_AMP_OK)
                return B3Fail(ss, r, SS_B3_STEP_REGRANT, SS_B3_IO);
            r->pulse_readback[i] = v;
        }
    }
    a.kind = AA_SA_AMP_SHUTDOWN;
    a.arg = 0;
    if (SsAmpPlan(ss, a, &plan) || (res = (uint32_t)B3Run(ss, bus, &plan)) != SS_B3_OK)
        return B3Fail(ss, r, SS_B3_STEP_SHUTDOWN, SS_B3_IO);
    r->step = SS_B3_STEP_DROP;
    if (SdzpDrop(&ss->page).cls != SDZP_OK) {
        r->drops_failed++;
        r->result = SS_B3_IO;
        AgPowerLost(&ss->gate);
        return -1;
    }
    r->drops++;
    AgPowerLost(&ss->gate);
    r->step = SS_B3_STEP_DONE;
    r->result = SS_B3_OK;
    r->gate_refused_plans = ss->gate.refused_plans;
    r->gate_io_failed = ss->gate.io_failed;
    return 0;
}

#ifdef AA_SPK_GUARD_TEST
/* ------------------------------------------------------------------ guard checkpoints 2 and 3 */
void SsGuardTestReset(struct ss_gt_rcpt *r, uint32_t which, uint32_t result)
{
    uint32_t i, k, n;

    for (i = 0; i < sizeof(*r); i++)
        ((unsigned char *)r)[i] = 0;
    r->version = SS_GT_RCPT_VERSION;
    r->stage = AA_SPK_STAGE_ID;
    r->which = which;
    r->result = result;
    for (i = 0; i < AA_MAX_AMPS; i++) {
        r->dvc[i] = 0xffffffffu;
        for (n = 0; n < SS_GT_SAMPLES; n++)
            for (k = 0; k < 3; k++)
                r->sample[n][i][k] = 0xffffffffu;
    }
}

/* Every failure of the lease test ends here: SDZ low. */
static int GtLeaseFail(struct ss_ctx *ss, struct ss_gt_rcpt *r, uint32_t result)
{
    (void)SdzpDrop(&ss->page);
    AgPowerLost(&ss->gate);
    r->result = result;
    return -1;
}

int SsLeaseTest(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct ss_gt_rcpt *r)
{
    struct sdzp_res g;
    struct aa_plan plan;
    struct aa_spk_act a;
    uint64_t t0, t1;
    uint32_t i, v, lost;
    int res;

    if (!r)
        return -1;
    SsGuardTestReset(r, SS_GT_LEASE, SS_GT_NOT_ALLOWED);
    if (!ss || !bus || !bus->now_us || ss->model.enabled || ss->model.sdz || !ss->amp || !ss->amp_count ||
        !ss->page.attached)
        return -1;
    g = SdzpRelease(&ss->page, AA_SPK_LEASE_UNITS * SS_TICK_MS);
    r->release = g.cls;
    r->release_reason = g.reason;
    if (g.cls != SDZP_OK) {
        r->result = SS_GT_REFUSED;
        return -1;
    }
    t0 = bus->now_us(bus->ctx);
    AgPowerLost(&ss->gate); /* fresh power: defaults, the 2 ms power-up first */
    for (i = 0; i < ss->amp_count; i++) {
        if (SsAmpInitPlan(ss, i, &plan))
            return GtLeaseFail(ss, r, SS_GT_GATE);
        if ((res = SsAmpExecute(ss, bus, &plan)) != SS_AMP_OK)
            return GtLeaseFail(ss, r, res == SS_AMP_REFUSED ? SS_GT_GATE : SS_GT_IO);
    }
    a.kind = AA_SA_AMP_DVC;
    a.arg = 0; /* the floor */
    if (SsAmpPlan(ss, a, &plan) || SsAmpExecute(ss, bus, &plan) != SS_AMP_OK)
        return GtLeaseFail(ss, r, SS_GT_IO);
    for (i = 0; i < ss->amp_count; i++) {
        if (SsAmpRead(ss, bus, i, ss->amp->reg[AA_AMP_REG_DVC], &v) != SS_AMP_OK)
            return GtLeaseFail(ss, r, SS_GT_IO);
        r->dvc[i] = v;
        if (v < ss->amp->dvc_lock_floor)
            return GtLeaseFail(ss, r, SS_GT_GATE); /* not at the floor: no test */
    }
    t1 = bus->now_us(bus->ctx);
    r->setup_us = (uint32_t)(t1 - t0);
    r->silent_us = (uint32_t)Wait(bus, SS_GT_SILENT_US); /* no page access, no amp access, no renewal */
    for (;;) {
        lost = ss->page.lost_reads;
        g = SdzpCheck(&ss->page); /* a lease m1n1 ended: refused with the reason, and dropped by the protocol */
        if (g.cls != SDZP_OK || ss->page.lost_reads == lost)
            break; /* an answer; a dropped read is none (the protocol calls it OK: no evidence of a revoke) */
        if (++r->lost_looks >= SS_GT_LOOKS)
            break;
        (void)Wait(bus, 2000u);
    }
    r->end_low = g.low ? 1u : 0u;
    r->end_reason = g.reason;
    if (ss->page.granted)
        (void)SdzpDrop(&ss->page);
    AgPowerLost(&ss->gate);
    if (g.cls == SDZP_OK && r->lost_looks >= SS_GT_LOOKS)
        r->result = SS_GT_LOOK_LOST;
    else if (g.cls == SDZP_OK || !g.low)
        r->result = SS_GT_NOT_EXPIRED;
    else if (g.reason != SDZP_R_EXPIRED)
        r->result = SS_GT_OTHER_REASON;
    else
        r->result = r->silent_us >= SS_GT_SILENT_US ? SS_GT_OK : SS_GT_IO;
    return r->result == SS_GT_OK ? 0 : -1;
}

int SsClockTestReady(const struct ss_ctx *ss)
{
    return ss && ss->amp && ss->amp_count && ss->model.enabled && ss->model.sdz && !ss->model.fault &&
           ss->model.amp == AA_AMP_ACTIVE && ss->model.fsm.hw == AA_HW_STREAMING && ss->model.lease >= 4u &&
           ss->held_dvc != 0xffffffffu && ss->held_dvc >= ss->amp->dvc_lock_floor;
}

static int GtSample(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct ss_gt_rcpt *r, uint32_t n)
{
    static const uint32_t roles[3] = {AA_AMP_REG_LAT0, AA_AMP_REG_LAT1, AA_AMP_REG_MODE};
    uint32_t i, k, v;

    for (i = 0; i < ss->amp_count; i++)
        for (k = 0; k < 3; k++) {
            if (SsAmpRead(ss, bus, i, ss->amp->reg[roles[k]], &v) != SS_AMP_OK)
                return -1;
            r->sample[n][i][k] = v;
        }
    for (i = 0; i < ss->amp_count; i++) {
        /* reading cleared the latches: a named fault is acted on here, or never */
        struct aa_spk_ev f = SsAmpLatched(ss, i, (uint8_t)r->sample[n][i][0], (uint8_t)r->sample[n][i][1]);
        if (f.kind == AA_SE_PROT_FAULT) {
            (void)AaSpkEvent(&ss->model, &f);
            r->result = SS_GT_AMP_FAULT;
        }
    }
    return r->result == SS_GT_AMP_FAULT ? -1 : 0;
}

int SsClockTest(struct ss_ctx *ss, const struct ss_amp_bus *bus, int (*set)(void *ctx, int on), void *ctx,
                struct ss_gt_rcpt *r)
{
    uint32_t i, v;
    uint64_t t0;
    int bad;

    if (!r)
        return -1;
    SsGuardTestReset(r, SS_GT_CLOCK, SS_GT_NOT_ALLOWED);
    if (!bus || !bus->now_us || !set || !SsClockTestReady(ss))
        return -1;
    r->restored = 1u; /* the clock runs: nothing touched yet */
    r->result = SS_GT_IO;
    for (i = 0; i < ss->amp_count; i++) {
        if (SsAmpRead(ss, bus, i, ss->amp->reg[AA_AMP_REG_DVC], &v) != SS_AMP_OK)
            return -1;
        r->dvc[i] = v;
        if (v < ss->amp->dvc_lock_floor) {
            r->result = SS_GT_GATE; /* the amp itself says it is not muted: the clock stays on */
            return -1;
        }
    }
    if (GtSample(ss, bus, r, SS_GT_BEFORE))
        return -1;
    t0 = bus->now_us(bus->ctx);
    bad = set(ctx, 0) != 0;
    if (!bad) {
        bad |= Wait(bus, SS_GT_STOP_US) < SS_GT_STOP_US;
        bad |= GtSample(ss, bus, r, SS_GT_STOPPED) != 0;
    }
    r->restored = set(ctx, 1) == 0 ? 1u : 0u; /* whatever happened above */
    r->stopped_us = (uint32_t)(bus->now_us(bus->ctx) - t0);
    bad |= !r->restored;
    if (!bad) {
        (void)Wait(bus, 2000u);
        bad |= GtSample(ss, bus, r, SS_GT_RESTARTED) != 0; /* takes the bits latched up to the restart */
        (void)Wait(bus, SS_GT_STOP_US);
        bad |= GtSample(ss, bus, r, SS_GT_SETTLED) != 0; /* what still latches with the clock back */
    }
    if (!bad)
        r->result = SS_GT_OK;
    return bad ? -1 : 0;
}
#endif /* AA_SPK_GUARD_TEST */

/* ------------------------------------------------------------------ C3: stream-path read-back */
static uint32_t ModelWord(const struct ss_ctx *ss)
{
    const struct aa_spk_model *m = &ss->model;
    return (m->sdz ? 1u : 0u) | (m->fault ? 2u : 0u) | (m->sense ? 4u : 0u) | (m->sdz_denied ? 8u : 0u) |
           (m->drop_failed ? 0x10u : 0u) | (m->i2c_failed ? 0x20u : 0u) | (m->dvc_dirty ? 0x40u : 0u) |
           (m->fresh ? 0x80u : 0u) | ((uint32_t)(m->amp & 0xfu) << 8) | ((uint32_t)(m->dvc & 0xfu) << 12) |
           ((uint32_t)(m->prot & 0xfu) << 16) | ((uint32_t)(m->fsm.hw & 0xfu) << 20) |
           ((uint32_t)(m->lease & 0xfu) << 24) | ((uint32_t)(AaFsmDesired(&m->fsm) & 0xfu) << 28);
}

/* The values ReadBack judged, into the occasion's receipt slot. */
static void SlotLatches(struct ss_ctx *ss, uint32_t why)
{
    struct ss_amp_rb *r = &ss->rb;
    struct ss_amp_rb2_slot *s = why == SS_RB_PRE_ACTIVE ? &r->slot[SS_RB2_PRE_ACTIVE] :
                                why == SS_RB_PERIODIC   ? &r->slot[SS_RB2_PERIODIC] :
                                why == SS_RB_STOP       ? &r->slot[SS_RB2_STOP] : NULL;
    uint32_t i, k;

    if (!s)
        return; /* right after ACTIVE: the v1 values only */
    for (i = 0; i < ss->amp_count && i < AA_MAX_AMPS; i++)
        for (k = 0; k < r->regs_count; k++)
            if (IsLatch(ss, r->regs[k])) {
                s->val[i][k] = (uint8_t)r->amp[i][r->regs[k] == ss->amp->reg[AA_AMP_REG_LAT0] ? SS_RB_LAT0 : SS_RB_LAT1];
                s->ok[i] |= 1u << k;
            }
}

/* SpkAmpRcpt v2: every listed register into the occasion's slot, after the v1 reads and decisions, except the
 * latched-interrupt registers (SlotLatches).  A failed read is counted and leaves its bit clear; it decides nothing. */
static void ReadBackAll(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint32_t why, uint64_t now)
{
    struct ss_amp_rb *r = &ss->rb;
    struct ss_amp_rb2_slot *s;
    uint32_t i, k, v;

    if (why == SS_RB_PRE_ACTIVE)
        s = &r->slot[SS_RB2_PRE_ACTIVE];
    else if (why == SS_RB_PERIODIC)
        s = &r->slot[SS_RB2_PERIODIC];
    else if (why == SS_RB_STOP)
        s = &r->slot[SS_RB2_STOP];
    else
        return; /* right after ACTIVE: the v1 values only (the pre-ACTIVE slot was read moments before) */
    s->seq++;
    s->time_lo = (uint32_t)now;
    s->time_hi = (uint32_t)(now >> 32);
    for (i = 0; i < ss->amp_count && i < AA_MAX_AMPS; i++) {
        s->ok[i] = 0;
        for (k = 0; k < r->regs_count; k++) {
            s->val[i][k] = 0xffu;
            if (IsLatch(ss, r->regs[k]))
                continue;
            r->diag_reads++;
            if (SsAmpRead(ss, bus, i, r->regs[k], &v) != SS_AMP_OK) {
                r->diag_fail++;
                continue;
            }
            s->val[i][k] = (uint8_t)v;
            s->ok[i] |= 1u << k;
        }
    }
}

/* The values just read against what the amps must hold.  Louder is a smaller volume code; a code past mute has no
 * defined attenuation, and with an unknown held volume nothing is quiet enough. */
static int LevelWrong(const struct ss_ctx *ss)
{
    uint32_t i;

    for (i = 0; i < ss->amp_count; i++) {
        uint32_t dvc = ss->rb.amp[i][SS_RB_DVC];
        if (dvc < ss->held_dvc || dvc > ss->amp->dvc_max_atten ||
            ss->rb.amp[i][SS_RB_GAIN] != ss->amp->amp_gain_reg(ss->cfg[i].gain_step, ss->cfg[i].gain_cap))
            return 1;
    }
    return 0;
}

static int ReadBack(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint32_t why, uint64_t now)
{
    static const uint32_t roles[SS_RB_REGS] = {AA_AMP_REG_DVC, AA_AMP_REG_GAIN, AA_AMP_REG_MODE, AA_AMP_REG_LAT0,
                                               AA_AMP_REG_LAT1};
    struct ss_amp_rb *r = &ss->rb;
    uint32_t i, k, v, named = 0, fresh = 0, level;

    r->version = SS_RB_VERSION;
    r->stage = AA_SPK_STAGE_ID;
    r->last_why = why;
    r->time_lo = (uint32_t)now;
    r->time_hi = (uint32_t)(now >> 32);
    ss->rb_last = now;
    if (!ss->amp || !ss->model.sdz || !SsAmpBusPowered(ss)) {
        r->last_result = SS_RB_SKIPPED;
        r->model = ModelWord(ss);
        return 0;
    }
    r->reads++;
    for (i = 0; i < ss->amp_count; i++)
        for (k = 0; k < SS_RB_REGS; k++)
            r->amp[i][k] = 0xffffffffu;
    for (i = 0; i < ss->amp_count; i++) {
        for (k = 0; k < SS_RB_REGS; k++) {
            int x = SsAmpRead(ss, bus, i, ss->amp->reg[roles[k]], &v);
            if (x == SS_AMP_REFUSED) {
                r->last_result = SS_RB_REFUSED; /* not on the read list / before the power-up: nothing read */
                r->model = ModelWord(ss);
                return 0;
            }
            if (x != SS_AMP_OK) {
                struct aa_spk_ev f = Ev(AA_SE_PROT_FAULT, 0);
                r->read_fail++;
                if (NamedFault(ss)) {
                    r->faults++;
                    r->last_result = SS_RB_FAULT; /* read before the bus went away: it is cleared now, so act on it */
                    SpAmpFault(&ss->prot);
                    (void)AaSpkEvent(&ss->model, &f);
                } else if (AmpNakIsRevoke(ss, now)) {
                    r->last_result = SS_RB_REVOKED; /* unpowered amps: ask again, no fault */
                } else {
                    r->last_result = SS_RB_IO; /* an amp that cannot be read is not controlled */
                    SpAmpFault(&ss->prot);
                    (void)AaSpkEvent(&ss->model, &f);
                }
                r->model = ModelWord(ss);
                return 1;
            }
            r->amp[i][k] = v;
        }
        if (why == SS_RB_PRE_ACTIVE) {
            r->base_lat[i][0] = r->amp[i][SS_RB_LAT0];
            r->base_lat[i][1] = r->amp[i][SS_RB_LAT1];
        }
        if (NamedFault(ss))
            named = 1; /* read now, or by any reader before */
        else if (why != SS_RB_PRE_ACTIVE && (r->amp[i][SS_RB_LAT0] || r->amp[i][SS_RB_LAT1]))
            fresh = 1; /* a bit the reference does not name (a clock error, say); the read before ACTIVE cleared older ones */
    }
    r->held_dvc = ss->held_dvc;
    r->prot_state = ss->prot.state;
    level = (uint32_t)LevelWrong(ss);
    if (named || fresh || level) {
        struct aa_spk_ev f = Ev(AA_SE_PROT_FAULT, 0);
        r->faults++;
        if (fresh && !named)
            r->unnamed_new++;
        r->last_result = (named || fresh) ? SS_RB_FAULT : SS_RB_LEVEL;
        SpAmpFault(&ss->prot);
        (void)AaSpkEvent(&ss->model, &f);
        r->model = ModelWord(ss);
        return 1;
    }
    r->last_result = SS_RB_OK;
    r->model = ModelWord(ss);
    /* v2: after every decision, OK exit only.  PRE_ACTIVE excepted (run-order change after EXP2774): its 32-register
     * snapshot is taken before FSM_START (SsReadBackInit), so ACTIVE follows the DMA start by the 5 protective
     * reads only. */
    if (why != SS_RB_PRE_ACTIVE)
        ReadBackAll(ss, bus, why, now);
    SlotLatches(ss, why);
    return 0;
}

int SsReadBackBefore(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now)
{
    if (!ss || !ss->model.sdz)
        return 0;
    if (a.kind == AA_SA_AMP_ACTIVE)
        return ReadBack(ss, bus, SS_RB_PRE_ACTIVE, now);
    if (a.kind == AA_SA_AMP_SHUTDOWN && ss->model.amp == AA_AMP_ACTIVE && !ss->model.fault)
        return ReadBack(ss, bus, SS_RB_STOP, now);
    return 0;
}

int SsReadBackInit(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now)
{
    if (!ss || a.kind != AA_SA_FSM_START || !ss->model.sdz || !ss->amp || !SsAmpBusPowered(ss))
        return 0;
    ss->rb.version = SS_RB_VERSION;
    ss->rb.stage = AA_SPK_STAGE_ID;
    ReadBackAll(ss, bus, SS_RB_PRE_ACTIVE, now); /* a failed read is counted, never a decision */
    return 1;
}

int SsReadBackAfter(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now)
{
    if (!ss || a.kind != AA_SA_AMP_ACTIVE || ss->model.amp != AA_AMP_ACTIVE)
        return 0;
    return ReadBack(ss, bus, SS_RB_ACTIVE, now);
}

int SsReadBackTick(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint64_t now)
{
    if (!ss || ss->model.amp != AA_AMP_ACTIVE || !ss->model.sdz || now < ss->rb_last + SS_RB_PERIOD)
        return 0;
    return ReadBack(ss, bus, SS_RB_PERIODIC, now);
}

int SsLinkAllowed(const struct ss_ctx *ss, uint64_t now)
{
    if (!ss)
        return 0;
    if (ss->model.fault || ss->prot.state == SP_STATE_FAULT)
        return 0; /* F7: a faulted model may still have SDZ high (a stuck drop): no clock, no data */
    return now >= ss->sdz_grace_until;
}
