/*
 * Apple DART first-generation layout planning (see apple_dart.h for the facts and their
 * source).  Independent implementation; m1n1 dart.c (MIT) is the reference
 * the host tests compare against.
 */
#include "apple_dart.h"

#define PTE_OFFSET_MASK 0x000000ffffffc000ull /* [39:14] */
#define PTE_SP_END_ALL 0x000fff0000000000ull  /* [51:40] = 0xfff */
#define PTE_DISABLE_SP 0x2ull
#define PTE_VALID 0x1ull

uint64_t AaDartPte(uint64_t pa)
{
    if ((pa & (AA_DART_PAGE - 1u)) || (pa & ~PTE_OFFSET_MASK))
        return 0;
    return pa | PTE_SP_END_ALL | PTE_DISABLE_SP | PTE_VALID;
}

uint64_t AaDartL1Entry(uint64_t l2_pa)
{
    if ((l2_pa & (AA_DART_PAGE - 1u)) || (l2_pa & ~PTE_OFFSET_MASK))
        return 0;
    return l2_pa | PTE_VALID;
}

uint32_t AaDartL1Index(uint64_t iova)
{
    return (uint32_t)((iova >> 25) & 0x7ffu);
}

uint32_t AaDartL2Index(uint64_t iova)
{
    return (uint32_t)((iova >> 14) & 0x7ffu);
}

static int Push(struct aa_plan *plan, uint8_t kind, uint32_t off, uint32_t mask, uint32_t value)
{
    struct aa_op *op;

    if (plan->count >= AA_PLAN_MAX_OPS)
        return -1;
    op = &plan->ops[plan->count++];
    op->kind = kind;
    op->block = kind == AA_OP_DELAY_US ? 0 : AA_BLOCK_DART;
    op->unit = 0;
    op->reserved = 0;
    op->offset = off;
    op->mask = mask;
    op->value = value;
    return 0;
}

static int Invalidate(uint32_t streams, struct aa_plan *plan)
{
    int r = 0;
    r |= Push(plan, AA_OP_WRITE, AA_DART_REG_STREAM_SELECT, 0xffffffffu, streams);
    r |= Push(plan, AA_OP_WRITE, AA_DART_REG_STREAM_COMMAND, 0xffffffffu, AA_DART_STREAM_COMMAND_INVALIDATE);
    /* EXPECT_CLEAR after a 100 us bound mirrors m1n1's poll32(..., BUSY, 0, 100). */
    r |= Push(plan, AA_OP_DELAY_US, 0, 0, 100u);
    r |= Push(plan, AA_OP_EXPECT_CLEAR, AA_DART_REG_STREAM_COMMAND, AA_DART_STREAM_COMMAND_BUSY, 0);
    return r;
}

int AaDartPlanStreamEnable(uint32_t sid, uint64_t l1_pa, struct aa_plan *plan)
{
    uint32_t ttbr, i;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (sid >= AA_DART_MAX_STREAMS || !AaDartL1Entry(l1_pa) || (l1_pa >> 12) > 0x7fffffffull)
        return -1;
    ttbr = AA_DART_TTBR_VALID | (uint32_t)(l1_pa >> 12);
    r |= Push(plan, AA_OP_MODIFY, AA_DART_REG_ENABLED_STREAMS, 1u << sid, 1u << sid);
    r |= Push(plan, AA_OP_WRITE, AA_DART_REG_TTBR(sid, 0), 0xffffffffu, ttbr);
    for (i = 1; i < 4u; i++)
        r |= Push(plan, AA_OP_WRITE, AA_DART_REG_TTBR(sid, i), 0xffffffffu, 0);
    r |= Push(plan, AA_OP_WRITE, AA_DART_REG_TCR(sid), 0xffffffffu, AA_DART_TCR_TRANSLATE_ENABLE);
    r |= Invalidate(1u << sid, plan);
    return r ? -1 : 0;
}

int AaDartPlanInvalidate(uint32_t sid, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (sid >= AA_DART_MAX_STREAMS)
        return -1;
    return Invalidate(1u << sid, plan) ? -1 : 0;
}

int AaDartPlanInvalidateAll(struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    return Invalidate((1u << AA_DART_MAX_STREAMS) - 1u, plan) ? -1 : 0;
}

int AaDartRangeBusy(const volatile uint64_t *l2, uint64_t iova, uint64_t pa, uint64_t bytes)
{
    uint64_t off, e;

    if (!l2 || !bytes || ((iova | pa | bytes) & (AA_DART_PAGE - 1u)) || AaDartL1Index(iova) != AaDartL1Index(iova + bytes - 1u))
        return 1;
    for (off = 0; off < bytes; off += AA_DART_PAGE) {
        e = l2[AaDartL2Index(iova + off)];
        if (e && e != AaDartPte(pa + off))
            return 1;
    }
    return 0;
}

int AaDartPlanStreamDisable(uint32_t sid, struct aa_plan *plan)
{
    uint32_t i;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (sid >= AA_DART_MAX_STREAMS)
        return -1;
    r |= Push(plan, AA_OP_WRITE, AA_DART_REG_TCR(sid), 0xffffffffu, 0); /* off, not bypass */
    for (i = 0; i < 4u; i++)
        r |= Push(plan, AA_OP_WRITE, AA_DART_REG_TTBR(sid, i), 0xffffffffu, 0);
    r |= Invalidate(1u << sid, plan);
    return r ? -1 : 0;
}

int AaDartLocked(uint32_t config_value)
{
    return (config_value & AA_DART_CONFIG_LOCK) != 0;
}

uint64_t AaDartEntryPa(uint64_t entry)
{
    return (entry & PTE_VALID) ? entry & PTE_OFFSET_MASK : 0;
}

uint64_t AaDartTtbrPa(uint32_t ttbr)
{
    return (ttbr & AA_DART_TTBR_VALID) ? (uint64_t)(ttbr & ~AA_DART_TTBR_VALID) << 12 : 0;
}

int AaDmaRangeAllowed(uint64_t pa, uint64_t len, uint64_t ram_base, uint64_t ram_end,
                      uint64_t alias_pa, uint64_t alias_size)
{
    if (!len || (pa & (AA_DART_PAGE - 1u)) || (len & (AA_DART_PAGE - 1u)) || pa + len < pa)
        return 0;
    if (pa < ram_base || pa + len > ram_end)
        return 0;
    if (pa < alias_pa + alias_size && alias_pa < pa + len)
        return 0;
    return 1;
}
