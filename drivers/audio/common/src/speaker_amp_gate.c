/* Amp-write gate: the TAS2770 write list and the protection clamps (see speaker_amp_gate.h). */
#include "speaker_amp_gate.h"
#include "apple_audio_codecs.h"

/*
 * The write list (SPEAKER_STAGE3.md 4.8 documents the same table).  Derived from
 * Tas2770PlanInit / Tas2770PlanMode / Tas2770PlanDvc; the host test proves every op of those plans
 * matches exactly one row and every row is used.
 */
static const struct ag_rule g_list[] = {
    {TAS2770_REG_PAGE, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0, 0},          /* page 0 */
    {TAS2770_REG_BOOK, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0, 0},          /* book 0 */
    {TAS2770_REG_SW_RST, AA_OP_WRITE, 0xffu, AG_EXACT, 0x01u, 0, 0},        /* software reset */
    {TAS2770_REG_PWR_CTRL, AA_OP_WRITE, 0xffu, AG_MODE, 0, 0, 0},           /* ACTIVE/MUTE/SHUTDOWN, V/I sense powered */
    {TAS2770_REG_PLAY_CFG0, AA_OP_WRITE, 0xffu, AG_GAIN, 0, 0, 0},          /* amp gain <= min(limit, stage cap) */
    {TAS2770_REG_PLAY_CFG2, AA_OP_WRITE, 0xffu, AG_DVC, 0, 0, 0},           /* volume >= max(limit, stage ceiling) */
    {TAS2770_REG_TDM_CFG0, AA_OP_MODIFY, 0x2fu, AG_ONE_OF, 0x06u, 0x26u, 0xd0u}, /* 48 / 44.1 kHz frame */
    {TAS2770_REG_TDM_CFG1, AA_OP_WRITE, 0xffu, AG_EXACT, 0x03u, 0, 0},      /* RX edge, start slot (default 0x02) */
    {TAS2770_REG_TDM_CFG2, AA_OP_WRITE, 0xffu, AG_EXACT, 0x1eu, 0, 0},      /* 32-bit words/slots, ASI1 Left (default 0x0a) */
    {TAS2770_REG_TDM_CFG3, AA_OP_WRITE, 0xffu, AG_SLOT_PAIR, 0, 0, 0},      /* this amp's RX slot */
    {TAS2770_REG_TDM_CFG4, AA_OP_MODIFY, TAS2770_TDM_CFG4_TX_KEEPER | TAS2770_TDM_CFG4_TX_FILL, AG_EXACT,
     TAS2770_TDM_CFG4_TX_KEEPER, 0, 0xcfu}, /* idle mode "zero" (DT): keeper on, fill off */
    {TAS2770_REG_TDM_CFG5, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0, 0x80u}, /* V sense slot + enable */
    {TAS2770_REG_TDM_CFG6, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0, 0x80u}, /* I sense slot + enable */
};

/* Listed reads: the read-back of the B3 prepare step and the latched-fault registers. */
static const uint8_t g_reads[] = {
    TAS2770_REG_PAGE,      TAS2770_REG_BOOK,      TAS2770_REG_PWR_CTRL,  TAS2770_REG_PLAY_CFG0,
    TAS2770_REG_PLAY_CFG2, TAS2770_REG_TDM_CFG0,  TAS2770_REG_TDM_CFG1,  TAS2770_REG_TDM_CFG2,
    TAS2770_REG_TDM_CFG3,  TAS2770_REG_TDM_CFG4,  TAS2770_REG_TDM_CFG5,  TAS2770_REG_TDM_CFG6,
    TAS2770_REG_LAT_INT0,  TAS2770_REG_LAT_INT1,
};

#define AG_LIST_N (sizeof(g_list) / sizeof(g_list[0]))

static void Inc(uint32_t *c)
{
    if (*c < 0xffffffffu)
        (*c)++;
}

const struct ag_rule *AgWriteList(uint32_t *count)
{
    if (count)
        *count = (uint32_t)AG_LIST_N;
    return g_list;
}

const uint8_t *AgReadList(uint32_t *count)
{
    if (count)
        *count = (uint32_t)sizeof(g_reads);
    return g_reads;
}

void AgInit(struct ag_gate *g, uint32_t amp_count)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < sizeof(*g); i++)
        ((unsigned char *)g)[i] = 0;
    g->amp_count = amp_count > AG_MAX_AMPS ? AG_MAX_AMPS : amp_count;
    g->powerup_due = 1; /* SDZ state unknown at start: the first transfer waits for the delay */
}

void AgPowerLost(struct ag_gate *g)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < AG_MAX_AMPS; i++) {
        g->dvc_written[i] = 0;
        g->gain_written[i] = 0;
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
    uint8_t dvc[AG_MAX_AMPS];
    uint8_t gain[AG_MAX_AMPS];
    uint8_t powerup_due;
};

static void View(const struct ag_gate *g, struct ag_view *v)
{
    uint32_t i;
    for (i = 0; i < AG_MAX_AMPS; i++) {
        v->dvc[i] = g->dvc_written[i];
        v->gain[i] = g->gain_written[i];
    }
    v->powerup_due = g->powerup_due;
}

static const struct ag_rule *Find(const struct aa_op *op)
{
    uint32_t i;
    for (i = 0; i < AG_LIST_N; i++)
        if (g_list[i].reg == op->offset && g_list[i].kind == op->kind && g_list[i].mask == op->mask)
            return &g_list[i];
    return 0;
}

/* The rule's value check on `v` (the field for MODIFY, the whole byte for WRITE).  0 ok, -1 refused
 * (*why), 1 clamped (*v rewritten). */
static int Judge(const struct ag_rule *r, const struct ag_limits *lim, const struct aa_op *op,
                 const struct ag_view *view, uint32_t *v, uint32_t *why)
{
    uint32_t s, floor, gmax;

    *why = AG_R_VALUE;
    if (*v & ~(uint32_t)r->mask)
        return -1;
    switch (r->check) {
    case AG_EXACT:
        return *v == r->a ? 0 : -1;
    case AG_ONE_OF:
        return *v == r->a || *v == r->b ? 0 : -1;
    case AG_MODE:
        if (*v != TAS2770_PWR_CTRL_ACTIVE && *v != TAS2770_PWR_CTRL_MUTE && *v != TAS2770_PWR_CTRL_SHUTDOWN)
            return -1;
        if (*v == TAS2770_PWR_CTRL_ACTIVE && !(view->dvc[op->unit] && view->gain[op->unit])) {
            *why = AG_R_ACTIVE; /* D8: a gain and a volume transfer since reset / SDZ low */
            return -1;
        }
        return 0;
    case AG_GAIN:
        gmax = lim->gain_max < AA_SPK_STAGE_GAIN_CAP_STEP ? lim->gain_max : AA_SPK_STAGE_GAIN_CAP_STEP;
        if (*v > 0x1fu)
            return -1; /* bits 7:5 (reset default 0) */
        if (*v > gmax) {
            *v = gmax;
            return 1;
        }
        return 0;
    case AG_DVC:
        if (*v > TAS2770_DVC_MAX_ATTEN)
            return -1;
        /* D8: the compile-time stage ceiling, independent of the model and of any runtime state */
        floor = lim->dvc_min > AA_SPK_STAGE_CEILING_DVC ? lim->dvc_min : AA_SPK_STAGE_CEILING_DVC;
        if (floor > TAS2770_DVC_MAX_ATTEN)
            floor = TAS2770_DVC_MAX_ATTEN;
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
        if (op->value >= AG_POWERUP_DELAY_US)
            view->powerup_due = 0;
        return 0;
    }
    if (op->block != AA_BLOCK_AMP || (op->kind != AA_OP_WRITE && op->kind != AA_OP_MODIFY))
        return Refuse(g, op, AG_R_OP);
    if (op->unit >= g->amp_count)
        return Refuse(g, op, AG_R_UNIT);
    r = Find(op);
    if (!r)
        return Refuse(g, op, AG_R_NOT_LISTED);
    if (view->powerup_due)
        return Refuse(g, op, AG_R_POWERUP); /* F6: 2 ms after SDZ high before the first transfer */
    v = op->value;
    res = Judge(r, lim, op, view, &v, &why);
    if (res < 0)
        return Refuse(g, op, why);
    if (op->offset == TAS2770_REG_SW_RST) {
        view->dvc[op->unit] = 0; /* registers back at their defaults: 0 dB volume, 19 dBV gain */
        view->gain[op->unit] = 0;
    } else if (op->offset == TAS2770_REG_PLAY_CFG2) {
        view->dvc[op->unit] = 1;
    } else if (op->offset == TAS2770_REG_PLAY_CFG0) {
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

int AgModify(struct ag_gate *g, const struct aa_op *op, uint32_t old, uint32_t *full)
{
    const struct ag_rule *r;

    if (!g || !op || !full || op->kind != AA_OP_MODIFY || !(r = Find(op)))
        return g && op ? Refuse(g, op, AG_R_NOT_LISTED) : -1;
    if (old > 0xffu)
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
    if (g->powerup_due)
        return Refuse(g, &op, AG_R_POWERUP);
    for (i = 0; i < sizeof(g_reads); i++) {
        if (g_reads[i] == reg) {
            Inc(&g->reads);
            return 0;
        }
    }
    return Refuse(g, &op, AG_R_NOT_LISTED);
}

void AgDone(struct ag_gate *g, const struct aa_op *op, int acked)
{
    if (!g || !op)
        return;
    if (op->kind == AA_OP_DELAY_US) {
        if (acked && op->value >= AG_POWERUP_DELAY_US)
            g->powerup_due = 0;
        return;
    }
    if (op->unit >= AG_MAX_AMPS)
        return;
    if (!acked)
        Inc(&g->io_failed);
    if (op->offset == TAS2770_REG_SW_RST) {
        g->dvc_written[op->unit] = 0; /* attempted: the part may have reset either way */
        g->gain_written[op->unit] = 0;
    } else if (op->offset == TAS2770_REG_PLAY_CFG2) {
        g->dvc_written[op->unit] = acked ? 1u : 0u; /* unacknowledged: the register is unknown */
    } else if (op->offset == TAS2770_REG_PLAY_CFG0) {
        g->gain_written[op->unit] = acked ? 1u : 0u;
    }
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
