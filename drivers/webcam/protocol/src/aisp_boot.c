/* Apple ISP power sequencing, ASC reset and the three-stage firmware
 * handshake (m1n1 proxyclient isp_base.py ISP.boot/initialize_firmware,
 * ISPASC.reset/is_ready, power_on/power_off), plus DART t8020 encoders
 * (m1n1 src/dart.c dart_t8020 parameters). */
#include "apple_isp.h"
#include "aisp_internal.h"

#include <string.h>

bool aisp_pmgr_ps_active(uint32_t ps_word) { return ((ps_word >> 4) & 0xf) == AISP_PS_ON; }

/* ---------------------------------------------------------- tunables --- */
static const struct aisp_mask_write fabric[] = {
    {0x00, 0x10, 0x10},
    {0x40, 0xffff, 0x50030},
    {0x44, 0xffff, 0xa0040},
    {0x400, 0x4, 0x40000001},
    {0x600, 0x0, 0x1ffffff},
    {0x738, 0x1ff01ff, 0x2},
    {0x798, 0x1ff01ff, 0x300008},
    {0x7f8, 0x1ff01ff, 0x880020},
    {0x858, 0x1ff01ff, 0x200080},
    {0x900, 0x1, 0x101},
    {0x410, 0x100, 0x1100},
    {0x420, 0x100, 0x1100},
    {0x430, 0x100, 0x1100},
    {0x8000, 0x0, 0x9},
    {0x920, 0x0, 0x80},
};

uint32_t aisp_fabric_tunables(const struct aisp_mask_write **out)
{
    *out = fabric;
    return (uint32_t)(sizeof(fabric) / sizeof(fabric[0]));
}

static void mask32(const struct aisp_ops *o, uint32_t off, uint32_t clear, uint32_t set)
{
    uint32_t v = o->read32(o->ctx, off);
    o->write32(o->ctx, off, (v & ~clear) | set);
}

int aisp_power_on(const struct aisp_ops *o)
{
    if (!o)
        return AISP_E_ARG;
    /* Low -> high (m1n1 power_on).  Each write sets target state 0xf; the
     * actual-state field [7:4] must follow (m1n1 src/pmgr.c pmgr_set_mode,
     * 10 ms poll budget). */
    for (uint32_t i = 0; i < AISP_PS_COUNT; i++) {
        o->pmgr_write32(o->ctx, AISP_PS_OFFSET(i), AISP_PS_ON);
        uint32_t waited = 0;
        while (((o->pmgr_read32(o->ctx, AISP_PS_OFFSET(i)) >> 4) & 0xf) != AISP_PS_ON) {
            if (waited >= AISP_PMGR_POLL_US) {
                aisp_power_off(o);
                return AISP_E_TIMEOUT;
            }
            o->stall_us(o->ctx, 10);
            waited += 10;
        }
    }
    return AISP_OK;
}

void aisp_apply_m1n1_tunables(const struct aisp_ops *o)
{
    const struct aisp_mask_write *t;
    uint32_t n = aisp_fabric_tunables(&t);
    for (uint32_t i = 0; i < n; i++)
        mask32(o, t[i].offset, t[i].clear, t[i].set);
    o->write32(o->ctx, AISP_REG_POWER_UNK_0, 0x1);
    o->write32(o->ctx, AISP_REG_POWER_UNK_1, 0x80000000u);
    o->write32(o->ctx, AISP_REG_POWER_UNK_2, 0x80000000u);
}

void aisp_power_off(const struct aisp_ops *o)
{
    for (uint32_t i = AISP_PS_COUNT; i-- > 3;)
        o->pmgr_write32(o->ctx, AISP_PS_OFFSET(i), 0x0);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(2), 0xf0017ffu);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(1), 0xf0017ffu);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(0), 0x7ffu);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(2), 0x0);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(1), 0x0);
    o->pmgr_write32(o->ctx, AISP_PS_OFFSET(0), 0x0);
    o->write32(o->ctx, AISP_REG_DPE_UNK_1, 0x103);
    o->write32(o->ctx, AISP_REG_DPE_UNK_0, 0xc03);
}

/* ------------------------------------------------------------- ASC ----- */
/* ASAHI-DRV isp_reset_coproc: EDPRCR, fabric words, IRQ masks, wait for the
 * two busy registers, then for the ASC to sit in WFI (up to 1 s). */
static int asc_reset(const struct aisp_ops *o)
{
    o->write32(o->ctx, AISP_REG_ASC_EDPRCR, 0x2);
    o->write32(o->ctx, AISP_REG_PMGR_0, 0xff00ff);
    o->write32(o->ctx, AISP_REG_PMGR_1, 0xff00ff);
    o->write32(o->ctx, AISP_REG_PMGR_2, 0xff00ff);
    o->write32(o->ctx, AISP_REG_PMGR_3, 0xff00ff);
    for (uint32_t i = 0; i < 6; i++)
        o->write32(o->ctx, AISP_REG_ASC_POWER_CYCLE(i), 0xffffffffu);
    for (uint32_t i = 0; i < AISP_RESET_BUSY_POLLS; i++)
        if (o->read32(o->ctx, AISP_REG_COPROC_818) == 0)
            break;
    for (uint32_t i = 0; i < AISP_RESET_BUSY_POLLS; i++)
        if (o->read32(o->ctx, AISP_REG_COPROC_81C) == 0)
            break;
    for (uint32_t i = 0; i < AISP_POLL_STEPS; i++) {
        if (o->read32(o->ctx, AISP_REG_ASC_STATUS) & AISP_ASC_STATUS_WFI_MASK)
            return AISP_OK;
        o->stall_us(o->ctx, AISP_POLL_STEP_US);
    }
    return AISP_E_STATE;
}

static int poll_eq(const struct aisp_ops *o, uint32_t off, uint32_t want)
{
    for (uint32_t i = 0; i < AISP_POLL_STEPS; i++) {
        if (o->read32(o->ctx, off) == want)
            return AISP_OK;
        o->stall_us(o->ctx, AISP_POLL_STEP_US);
    }
    return o->read32(o->ctx, off) == want ? AISP_OK : AISP_E_TIMEOUT;
}

static int fail(const struct aisp_ops *o, struct aisp_boot *st, int err)
{
    o->write32(o->ctx, AISP_REG_IRQ_ENABLE, 0);
    o->write32(o->ctx, AISP_REG_ASC_CONTROL, 0);
    st->phase = AISP_PHASE_FAILED;
    st->error = err;
    return err;
}

int aisp_boot_firmware(const struct aisp_ops *o, const struct aisp_segment seg[2],
                       uint64_t heap_top, uint32_t platform_id, struct aisp_boot *st)
{
    if (!o || !seg || !st)
        return AISP_E_ARG;
    memset(st, 0, sizeof(*st));
    st->phase = AISP_PHASE_POWERED;

    st->revision = o->read32(o->ctx, AISP_REG_REVISION);
    if (st->revision != AISP_REVISION_T8103)
        return fail(o, st, AISP_E_REVISION);
    int rc = aisp_plan_static(seg, heap_top, &st->plan);
    if (rc)
        return fail(o, st, rc);
    /* Firmware heap behind the data segment (text/data were mapped by the
     * caller onto the iBoot-loaded pages); Asahi gets it as reserved memory. */
    if (o->map_new(o->ctx, st->plan.heap_iova, st->plan.heap_size) ||
        o->map_new(o->ctx, st->plan.ipc_iova, st->plan.ipc_size))
        return fail(o, st, AISP_E_NOMEM);

    /* Stage 1 (ASAHI-DRV isp_firmware_boot_stage1). */
    o->write32(o->ctx, AISP_REG_SENSOR_CLOCK_EN(0), 0x1);
    rc = asc_reset(o);
    if (rc)
        return fail(o, st, rc);
    st->phase = AISP_PHASE_ASC_READY;
    for (uint32_t i = 0; i < 8; i++)
        o->write32(o->ctx, AISP_REG_GPIO(i), 0);
    o->write32(o->ctx, AISP_REG_IRQ_ENABLE, 0x0);
    o->write32(o->ctx, AISP_REG_ASC_CONTROL, 0x0);
    o->write32(o->ctx, AISP_REG_ASC_CONTROL, AISP_ASC_CONTROL_RUN);
    st->phase = AISP_PHASE_STAGE1;
    /* GPIO7 was cleared before the run; writing it again here (as the m1n1
     * experiment does) could erase an early answer. */
    if (poll_eq(o, AISP_REG_GPIO(7), AISP_FW_ACK_MAGIC))
        return fail(o, st, AISP_E_TIMEOUT);
    st->stage1.chan_count = o->read32(o->ctx, AISP_REG_GPIO(0));
    st->stage1.args_offset = o->read32(o->ctx, AISP_REG_GPIO(1));
    st->stage1.unk_2 = o->read32(o->ctx, AISP_REG_GPIO(2));
    st->stage1.extra_size = o->read32(o->ctx, AISP_REG_GPIO(3));
    st->stage1.unk_4 = o->read32(o->ctx, AISP_REG_GPIO(4));
    rc = aisp_plan_after_stage1(&st->stage1, &st->plan);
    if (rc)
        return fail(o, st, rc);

    /* Stage 2: extra heap, boot args, kick. */
    if (o->map_new(o->ctx, st->plan.extra_iova, st->plan.extra_size))
        return fail(o, st, AISP_E_NOMEM);
    struct aisp_bootargs ba;
    uint8_t raw[AISP_BOOTARGS_SIZE];
    aisp_bootargs_from_plan(&st->plan, platform_id, &ba);
    aisp_bootargs_pack(&ba, raw);
    if (o->iowrite(o->ctx, st->plan.bootargs_iova, raw, sizeof(raw)))
        return fail(o, st, AISP_E_NOMEM);
    st->phase = AISP_PHASE_STAGE2;
    o->write32(o->ctx, AISP_REG_GPIO(0), (uint32_t)st->plan.bootargs_iova);
    o->write32(o->ctx, AISP_REG_GPIO(1), (uint32_t)(st->plan.bootargs_iova >> 32));
    o->barrier(o->ctx);
    o->write32(o->ctx, AISP_REG_GPIO(7), AISP_STAGE2_KICK);
    if (poll_eq(o, AISP_REG_GPIO(7), AISP_FW_ACK_MAGIC))
        return fail(o, st, AISP_E_TIMEOUT);

    /* Stage 3: channel table, prime COMMAND rings, final handshake. */
    st->phase = AISP_PHASE_STAGE3;
    st->table_iova = (uint64_t)o->read32(o->ctx, AISP_REG_GPIO(0)) |
                     ((uint64_t)o->read32(o->ctx, AISP_REG_GPIO(1)) << 32);
    if (st->table_iova < st->plan.ipc_iova ||
        st->table_iova + (uint64_t)AISP_IPC_CHANNEL_COUNT * AISP_CHAN_DESC_SIZE >
            st->plan.ipc_iova + st->plan.ipc_size)
        return fail(o, st, AISP_E_RANGE);
    uint8_t table[AISP_IPC_CHANNEL_COUNT * AISP_CHAN_DESC_SIZE];
    if (o->ioread(o->ctx, st->table_iova, table, sizeof(table)))
        return fail(o, st, AISP_E_NOMEM);
    rc = aisp_chan_table_parse(table, sizeof(table), st->stage1.chan_count, &st->chans);
    if (rc)
        return fail(o, st, rc);
    for (uint32_t c = 0; c < AISP_CHAN_MAX; c++) {
        const struct aisp_ring *r = &st->chans.ring[c];
        if (r->iova < st->plan.ipc_iova ||
            (uint64_t)r->iova + (uint64_t)r->num * AISP_MSG_SIZE > st->plan.ipc_iova + st->plan.ipc_size)
            return fail(o, st, AISP_E_RANGE);
        if (r->type != AISP_CHAN_TYPE_H2T)
            continue;
        struct aisp_msg m = {{AISP_MSG_ACK, 0, 0, 0, 0, 0, 0, 0}};
        uint8_t b[AISP_MSG_SIZE];
        aisp_msg_pack(&m, b);
        for (uint32_t k = 0; k < r->num; k++)
            if (o->iowrite(o->ctx, aisp_ring_slot_iova(r, k), b, sizeof(b)))
                return fail(o, st, AISP_E_NOMEM);
    }
    o->barrier(o->ctx);
    o->write32(o->ctx, AISP_REG_GPIO(3), AISP_FW_ACK_MAGIC);
    if (poll_eq(o, AISP_REG_GPIO(3), 0x0))
        return fail(o, st, AISP_E_TIMEOUT);

    o->write32(o->ctx, AISP_REG_IRQ_ENABLE, AISP_IRQ_ENABLE_ALL);
    st->phase = AISP_PHASE_READY;
    return AISP_OK;
}

int aisp_wait_suspended(const struct aisp_ops *o)
{
    return poll_eq(o, AISP_REG_GPIO(0), AISP_FW_ACK_MAGIC);
}

void aisp_shutdown(const struct aisp_ops *o, struct aisp_boot *st)
{
    /* ASAHI-DRV isp_firmware_shutdown after the suspend handshake:
     * IRQs off + GPIO1 mark, ASC halt, domains off. */
    o->write32(o->ctx, AISP_REG_IRQ_ENABLE, 0x0);
    o->write32(o->ctx, AISP_REG_GPIO(1), AISP_IRQ_OFF_MARK);
    o->write32(o->ctx, AISP_REG_ASC_CONTROL, 0x0);
    aisp_power_off(o);
    if (st)
        st->phase = AISP_PHASE_OFF;
}

/* --------------------------------------------------------- DART t8020 -- */
uint64_t aisp_dart_l1_entry(uint64_t l2_table_pa)
{
    return (l2_table_pa & AISP_DART_PTE_OFFSET_MASK) | AISP_DART_PTE_VALID;
}

uint64_t aisp_dart_pte(uint64_t page_pa)
{
    return (page_pa & AISP_DART_PTE_OFFSET_MASK) | AISP_DART_PTE_SP_END_ALL |
           AISP_DART_PTE_DISABLE_SP | AISP_DART_PTE_VALID;
}

uint32_t aisp_dart_ttbr(uint64_t l1_table_pa)
{
    return AISP_DART_TTBR_VALID | (uint32_t)((l1_table_pa >> 12) & 0x7fffffffu);
}

uint32_t aisp_dart_l1_index(uint64_t iova) { return (uint32_t)((iova >> 25) & 0x7ff); }
uint32_t aisp_dart_l2_index(uint64_t iova) { return (uint32_t)((iova >> 14) & 0x7ff); }

bool aisp_dart_iova_ok(uint64_t iova, uint64_t size)
{
    return size != 0 && (iova & (AISP_PAGE - 1)) == 0 && (size & (AISP_PAGE - 1)) == 0 &&
           iova + size >= iova && iova + size <= AISP_DART_VM_SIZE;
}
