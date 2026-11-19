/* Amp-write gate: the backend's write list and the protection clamps (see speaker_amp_gate.h). */
#include "speaker_amp_gate.h"

static void Inc(uint32_t *c)
{
    if (*c < 0xffffffffu)
        (*c)++;
}

uint32_t AgCeilingDvc(const struct aa_amp_ops *amp)
{
    uint32_t c;

    if (!amp || !amp->dvc_reg_for_cdb)
        return 0;
    c = amp->dvc_reg_for_cdb(AA_SPK_STAGE_CEILING_CDB);
    return c > amp->dvc_lock_floor ? amp->dvc_lock_floor : c; /* the ceiling is never past the floor */
}

void AgInit(struct ag_gate *g, const struct aa_amp_ops *amp, uint32_t amp_count, uint32_t gain_cap)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < sizeof(*g); i++)
        ((unsigned char *)g)[i] = 0;
    g->amp = amp && amp->rules && amp->dvc_reg_for_cdb ? amp : 0;
    g->amp_count = !g->amp ? 0 : amp_count > AA_MAX_AMPS ? AA_MAX_AMPS : amp_count;
    g->gain_cap = gain_cap;
    g->ceiling_dvc = g->amp ? AgCeilingDvc(g->amp) : 0;
    g->powerup_due = 1; /* SDZ state unknown at start: the first transfer waits for the delay */
}

void AgPowerLost(struct ag_gate *g)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < AA_MAX_AMPS; i++) {
        g->dvc_written[i] = 0;
        g->gain_written[i] = 0;
        g->settle_due[i] = 0; /* the power-up wait covers a reset that came before it */
    }
    g->powerup_due = 1;
}

static int Refuse(struct ag_gate *g, const struct aa_op *op, uint32_t why)
{
    Inc(&g->refused[why]);
    g->last_refused = (op->offset & 0xffu) | ((uint32_t)op->unit << 8) | ((uint32_t)op->kind << 16) | (why << 24);
    return -1;
}

/* The state a check judges against: a copy, so a plan is judged as if its earlier ops complete. */
struct ag_view {
    uint8_t dvc[AA_MAX_AMPS];
    uint8_t gain[AA_MAX_AMPS];
    uint8_t settle[AA_MAX_AMPS];
    uint8_t powerup_due;
};

static void View(const struct ag_gate *g, struct ag_view *v)
{
    uint32_t i;
    for (i = 0; i < AA_MAX_AMPS; i++) {
        v->dvc[i] = g->dvc_written[i];
        v->gain[i] = g->gain_written[i];
        v->settle[i] = g->settle_due[i];
    }
    v->powerup_due = g->powerup_due;
}

static const struct ag_rule *Find(const struct ag_gate *g, const struct aa_op *op)
{
    uint32_t i;
    if (!g->amp)
        return 0;
    for (i = 0; i < g->amp->rule_count; i++) {
        const struct ag_rule *r = &g->amp->rules[i];
        if (r->reg == op->offset && r->kind == op->kind && r->mask == op->mask)
            return r;
    }
    return 0;
}

/* The rule's value check on `v` (the field for MODIFY, the whole byte for WRITE).  0 ok, -1 refused
 * (*why), 1 clamped (*v rewritten). */
static int Judge(const struct ag_gate *g, const struct ag_rule *r, const struct ag_limits *lim,
                 const struct aa_op *op, const struct ag_view *view, uint32_t *v, uint32_t *why)
{
    const struct aa_amp_ops *amp = g->amp;
    uint32_t s, floor, gmax;

    *why = AG_R_VALUE;
    if (*v & ~(uint32_t)r->mask)
        return -1;
    switch (r->check) {
    case AG_EXACT:
    case AG_RESET:
        return *v == r->a ? 0 : -1;
    case AG_ONE_OF:
        return *v == r->a || *v == r->b ? 0 : -1;
    case AG_MODE:
        if (*v != amp->mode[AA_AMP_MODE_ACTIVE] && *v != amp->mode[AA_AMP_MODE_MUTE] &&
            *v != amp->mode[AA_AMP_MODE_SHUTDOWN])
            return -1;
        if (*v == amp->mode[AA_AMP_MODE_ACTIVE] && !(view->dvc[op->unit] && view->gain[op->unit])) {
            *why = AG_R_ACTIVE; /* D8: a gain and a volume transfer since reset / SDZ low */
            return -1;
        }
        return 0;
    case AG_GAIN:
        /* the machine's cap: the gain the stage ceiling's power was computed at (generator check) */
        gmax = lim->gain_max < g->gain_cap ? lim->gain_max : g->gain_cap;
        if (*v > amp->gain_field_max)
            return -1; /* bits outside the gain field (reset default 0) */
        if (*v > gmax) {
            *v = gmax;
            return 1;
        }
        return 0;
    case AG_DVC:
        if (*v > amp->dvc_max_atten)
            return -1;
        /* D8: the compile-time stage ceiling, independent of the model and of any runtime state */
        floor = lim->dvc_min > g->ceiling_dvc ? lim->dvc_min : g->ceiling_dvc;
        if (floor > amp->dvc_max_atten)
            floor = amp->dvc_max_atten;
        if (*v < floor) {
            *v = floor;
            return 1;
        }
        return 0;
    case AG_SLOT_PAIR:
        s = *v & 0x0fu;
        return *v == ((s << 4) | s) ? 0 : -1;
    case AG_SENSE_SLOT:
        return (*v & 0x40u) ? 0 : -1; /* enable set; the slot is the 6-bit field below it */
    default:
        *why = AG_R_NOT_LISTED;
        return -1;
    }
}

/* One op against the view; the view follows as if the op completes. */
static int Check(struct ag_gate *g, struct ag_view *view, const struct ag_limits *lim, struct aa_op *op)
{
    const struct ag_rule *r;
    uint32_t v, why;
    int res;

    if (op->kind == AA_OP_DELAY_US) {
        if (op->value > AG_MAX_DELAY_US)
            return Refuse(g, op, AG_R_OP);
        if (op->value >= AG_POWERUP_DELAY_US) {
            uint32_t i;
            view->powerup_due = 0; /* structure only: execution counts the measured wait (AgWaited) */
            for (i = 0; i < AA_MAX_AMPS; i++)
                view->settle[i] = 0;
        }
        return 0;
    }
    if (op->block != AA_BLOCK_AMP || (op->kind != AA_OP_WRITE && op->kind != AA_OP_MODIFY))
        return Refuse(g, op, AG_R_OP);
    if (op->unit >= g->amp_count)
        return Refuse(g, op, AG_R_UNIT);
    r = Find(g, op);
    if (!r)
        return Refuse(g, op, AG_R_NOT_LISTED);
    if (view->powerup_due || view->settle[op->unit])
        return Refuse(g, op, AG_R_POWERUP); /* F6 / F-A1: 2 ms after SDZ high and after a reset */
    v = op->value;
    res = Judge(g, r, lim, op, view, &v, &why);
    if (res < 0)
        return Refuse(g, op, why);
    if (r->check == AG_RESET) {
        view->dvc[op->unit] = 0; /* registers back at the part's defaults (loud: 0 dB volume) */
        view->gain[op->unit] = 0;
        view->settle[op->unit] = 1; /* the part needs its wait before the next transfer */
    } else if (r->check == AG_DVC) {
        view->dvc[op->unit] = 1;
    } else if (r->check == AG_GAIN) {
        view->gain[op->unit] = 1;
    }
    op->value = v;
    if (res > 0)
        Inc(&g->clamped);
    return res;
}

int AgOp(struct ag_gate *g, const struct ag_limits *lim, struct aa_op *op)
{
    struct ag_view view;

    if (!g || !lim || !op)
        return -1;
    Inc(&g->ops);
    View(g, &view);
    return Check(g, &view, lim, op); /* checks only: the state moves through AgDone */
}

int AgModify(struct ag_gate *g, const struct aa_op *op, uint32_t old, uint32_t again, uint32_t *full)
{
    const struct ag_rule *r;

    if (!g || !op || !full || op->kind != AA_OP_MODIFY || !(r = Find(g, op)))
        return g && op ? Refuse(g, op, AG_R_NOT_LISTED) : -1;
    if (old > 0xffu || again > 0xffu || ((old ^ again) & (uint32_t)r->keep))
        return Refuse(g, op, AG_R_VALUE);
    /* F4: the whole byte: the (already judged) field, and only declared bits from the read */
    *full = (old & (uint32_t)r->keep) | (op->value & op->mask);
    if (old & ~((uint32_t)r->keep | (uint32_t)r->mask) & 0xffu)
        return Refuse(g, op, AG_R_VALUE);
    return 0;
}

int AgRead(struct ag_gate *g, uint32_t unit, uint32_t reg)
{
    struct aa_op op;
    uint32_t i;

    if (!g)
        return -1;
    op.kind = 0;
    op.block = AA_BLOCK_AMP;
    op.unit = (uint8_t)unit;
    op.reserved = 0;
    op.offset = reg;
    op.mask = 0;
    op.value = 0;
    if (unit >= g->amp_count)
        return Refuse(g, &op, AG_R_UNIT);
    if (g->powerup_due || g->settle_due[unit])
        return Refuse(g, &op, AG_R_POWERUP);
    for (i = 0; g->amp && i < g->amp->read_count; i++) {
        if (g->amp->reads[i] == reg) {
            Inc(&g->reads);
            return 0;
        }
    }
    return Refuse(g, &op, AG_R_NOT_LISTED);
}

void AgDone(struct ag_gate *g, const struct aa_op *op, int acked)
{
    const struct ag_rule *r;

    if (!g || !op || op->kind == AA_OP_DELAY_US)
        return; /* F-A1: a delay proves nothing here; only a measured wait does (AgWaited) */
    if (op->unit >= AA_MAX_AMPS)
        return;
    if (!acked)
        Inc(&g->io_failed);
    r = Find(g, op);
    if (!r)
        return;
    if (r->check == AG_RESET) {
        g->dvc_written[op->unit] = 0; /* attempted: the part may have reset either way */
        g->gain_written[op->unit] = 0;
        g->settle_due[op->unit] = 1;
    } else if (r->check == AG_DVC) {
        g->dvc_written[op->unit] = acked ? 1u : 0u; /* unacknowledged: the register is unknown */
    } else if (r->check == AG_GAIN) {
        g->gain_written[op->unit] = acked ? 1u : 0u;
    }
}

void AgWaited(struct ag_gate *g, const struct aa_op *op, uint64_t elapsed_us)
{
    uint32_t i;

    if (!g || !op || op->kind != AA_OP_DELAY_US || elapsed_us < AG_POWERUP_DELAY_US)
        return;
    g->powerup_due = 0;
    for (i = 0; i < AA_MAX_AMPS; i++)
        g->settle_due[i] = 0;
}

int AgLive(struct ag_gate *g, const struct aa_op *op)
{
    if (!g || !op)
        return -1;
    if (op->unit >= g->amp_count)
        return Refuse(g, op, AG_R_UNIT);
    if (g->powerup_due || g->settle_due[op->unit])
        return Refuse(g, op, AG_R_POWERUP);
    return 0;
}

int AgPlan(struct ag_gate *g, const struct ag_limits *lim, const struct aa_plan *in, struct aa_plan *out)
{
    struct ag_view view;
    uint32_t i;

    if (out)
        out->count = 0;
    if (!g || !lim || !in || !out || in->count > AA_PLAN_MAX_OPS) {
        if (g)
            Inc(&g->refused_plans);
        return -1;
    }
    Inc(&g->plans);
    View(g, &view);
    for (i = 0; i < in->count; i++) {
        struct aa_op op = in->ops[i];
        Inc(&g->ops);
        if (Check(g, &view, lim, &op) < 0) {
            out->count = 0;
            Inc(&g->refused_plans);
            return -1;
        }
        out->ops[i] = op;
    }
    out->count = in->count;
    return 0;
}
