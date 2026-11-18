/* Amp-write gate: the TAS2770 write list and the protection clamps (see speaker_amp_gate.h). */
#include "speaker_amp_gate.h"
#include "apple_audio_codecs.h"

/*
 * The write list (SPEAKER_STAGE3.md 4.8 documents the same table).  Derived from
 * Tas2770PlanInit / Tas2770PlanMode / Tas2770PlanDvc; the host test proves every op of those plans
 * matches exactly one row and every row is used.
 */
static const struct ag_rule g_list[] = {
    {TAS2770_REG_PAGE, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0},          /* page 0 */
    {TAS2770_REG_BOOK, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0},          /* book 0 */
    {TAS2770_REG_SW_RST, AA_OP_WRITE, 0xffu, AG_EXACT, 0x01u, 0},        /* software reset */
    {TAS2770_REG_PWR_CTRL, AA_OP_MODIFY, 0x0fu, AG_EXACT, TAS2770_PWR_CTRL_SHUTDOWN, 0}, /* bring-up: shutdown, V/I sense powered */
    {TAS2770_REG_PWR_CTRL, AA_OP_MODIFY, 0x03u, AG_MODE, 0, 0},          /* ACTIVE / MUTE / SHUTDOWN */
    {TAS2770_REG_PLAY_CFG0, AA_OP_MODIFY, 0x1fu, AG_GAIN, 0, 0},         /* amp gain <= protection gain */
    {TAS2770_REG_PLAY_CFG2, AA_OP_WRITE, 0xffu, AG_DVC, 0, 0},           /* digital volume >= protection limit */
    {TAS2770_REG_TDM_CFG0, AA_OP_MODIFY, 0x2fu, AG_ONE_OF, 0x06u, 0x26u}, /* 48 kHz / 44.1 kHz frame */
    {TAS2770_REG_TDM_CFG1, AA_OP_MODIFY, 0x3fu, AG_EXACT, 0x03u, 0},     /* RX edge, start slot */
    {TAS2770_REG_TDM_CFG2, AA_OP_MODIFY, 0x3fu, AG_EXACT, 0x1eu, 0},     /* 32-bit words and slots, ASI1 Left */
    {TAS2770_REG_TDM_CFG3, AA_OP_WRITE, 0xffu, AG_SLOT_PAIR, 0, 0},      /* this amp's RX slot */
    {TAS2770_REG_TDM_CFG4, AA_OP_MODIFY, 0x30u, AG_EXACT, 0x20u, 0},     /* idle SDOUT driven to zero */
    {TAS2770_REG_TDM_CFG5, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0},    /* V sense slot + enable */
    {TAS2770_REG_TDM_CFG6, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0},    /* I sense slot + enable */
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

void AgInit(struct ag_gate *g, uint32_t amp_count)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < sizeof(*g); i++)
        ((unsigned char *)g)[i] = 0;
    g->amp_count = amp_count > AG_MAX_AMPS ? AG_MAX_AMPS : amp_count;
}

void AgPowerLost(struct ag_gate *g)
{
    uint32_t i;

    if (!g)
        return;
    for (i = 0; i < AG_MAX_AMPS; i++)
        g->dvc_written[i] = 0;
}

static int Refuse(struct ag_gate *g, const struct aa_op *op, uint32_t why)
{
    Inc(&g->refused[why]);
    g->last_refused = (op->offset & 0xffu) | ((uint32_t)op->unit << 8) | ((uint32_t)op->kind << 16) | (why << 24);
    return -1;
}

/* Rule check on a copy of the dvc_written state (committed by the caller). */
static int Check(struct ag_gate *g, uint8_t *written, const struct ag_limits *lim, struct aa_op *op)
{
    const struct ag_rule *r = 0;
    uint32_t i, v, s;
    int clamped = 0;

    if (op->kind == AA_OP_DELAY_US)
        return op->value <= AG_MAX_DELAY_US ? 0 : Refuse(g, op, AG_R_OP);
    if (op->block != AA_BLOCK_AMP || (op->kind != AA_OP_WRITE && op->kind != AA_OP_MODIFY))
        return Refuse(g, op, AG_R_OP);
    if (op->unit >= g->amp_count)
        return Refuse(g, op, AG_R_UNIT);
    for (i = 0; i < AG_LIST_N; i++) {
        if (g_list[i].reg == op->offset && g_list[i].kind == op->kind && g_list[i].mask == op->mask) {
            r = &g_list[i];
            break;
        }
    }
    if (!r)
        return Refuse(g, op, AG_R_NOT_LISTED);
    v = op->value;
    if (v & ~(uint32_t)r->mask)
        return Refuse(g, op, AG_R_VALUE);
    switch (r->check) {
    case AG_EXACT:
        if (v != r->a)
            return Refuse(g, op, AG_R_VALUE);
        break;
    case AG_ONE_OF:
        if (v != r->a && v != r->b)
            return Refuse(g, op, AG_R_VALUE);
        break;
    case AG_MODE:
        if (v != TAS2770_PWR_CTRL_ACTIVE && v != TAS2770_PWR_CTRL_MUTE && v != TAS2770_PWR_CTRL_SHUTDOWN)
            return Refuse(g, op, AG_R_VALUE);
        if (v == TAS2770_PWR_CTRL_ACTIVE && !written[op->unit])
            return Refuse(g, op, AG_R_ACTIVE);
        break;
    case AG_GAIN:
        if (v > lim->gain_max) {
            v = lim->gain_max;
            clamped = 1;
        }
        break;
    case AG_DVC:
        if (v > TAS2770_DVC_MAX_ATTEN)
            return Refuse(g, op, AG_R_VALUE);
        if (v < lim->dvc_min) {
            v = lim->dvc_min > TAS2770_DVC_MAX_ATTEN ? TAS2770_DVC_MAX_ATTEN : lim->dvc_min;
            clamped = 1;
        }
        written[op->unit] = 1;
        break;
    case AG_SLOT_PAIR:
        s = v & 0x0fu;
        if (v != ((s << 4) | s))
            return Refuse(g, op, AG_R_VALUE);
        break;
    case AG_SENSE_SLOT:
        if (!(v & 0x40u)) /* enable set; the slot is the 6-bit field below it */
            return Refuse(g, op, AG_R_VALUE);
        break;
    default:
        return Refuse(g, op, AG_R_NOT_LISTED);
    }
    if (op->offset == TAS2770_REG_SW_RST)
        written[op->unit] = 0; /* registers back at their defaults: 0 dB volume */
    op->value = v;
    if (clamped)
        Inc(&g->clamped);
    return clamped;
}

int AgOp(struct ag_gate *g, const struct ag_limits *lim, struct aa_op *op)
{
    uint8_t written[AG_MAX_AMPS];
    uint32_t i;

    if (!g || !lim || !op)
        return -1;
    Inc(&g->ops);
    for (i = 0; i < AG_MAX_AMPS; i++)
        written[i] = g->dvc_written[i];
    return Check(g, written, lim, op); /* checks only: the state moves through AgDone */
}

void AgDone(struct ag_gate *g, const struct aa_op *op, int acked)
{
    if (!g || !op || op->kind == AA_OP_DELAY_US || op->unit >= AG_MAX_AMPS)
        return;
    if (!acked)
        Inc(&g->io_failed);
    if (op->offset == TAS2770_REG_SW_RST)
        g->dvc_written[op->unit] = 0; /* attempted: the part may have reset either way */
    else if (op->offset == TAS2770_REG_PLAY_CFG2)
        g->dvc_written[op->unit] = acked ? 1u : 0u; /* unacknowledged: the register is unknown */
}

int AgPlan(struct ag_gate *g, const struct ag_limits *lim, const struct aa_plan *in, struct aa_plan *out)
{
    uint8_t written[AG_MAX_AMPS];
    uint32_t i;

    if (out)
        out->count = 0;
    if (!g || !lim || !in || !out || in->count > AA_PLAN_MAX_OPS) {
        if (g)
            Inc(&g->refused_plans);
        return -1;
    }
    Inc(&g->plans);
    for (i = 0; i < AG_MAX_AMPS; i++)
        written[i] = g->dvc_written[i];
    for (i = 0; i < in->count; i++) {
        struct aa_op op = in->ops[i];
        Inc(&g->ops);
        if (Check(g, written, lim, &op) < 0) {
            out->count = 0;
            Inc(&g->refused_plans);
            return -1;
        }
        out->ops[i] = op;
    }
    out->count = in->count;
    return 0;
}
