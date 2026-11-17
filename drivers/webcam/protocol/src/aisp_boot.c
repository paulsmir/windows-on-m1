/* Apple ISP power sequencing, ASC reset and the three-stage firmware
 * handshake (m1n1 proxyclient isp_base.py ISP.boot/initialize_firmware,
 * ISPASC.reset/is_ready, power_on/power_off), plus format-driven DART
 * encoders (formats in aisp_dart_tables.c). */
#include "apple_isp.h"
#include "aisp_internal.h"
#include "apple_isp_diag.h"

#include <string.h>

bool aisp_pmgr_ps_active(uint32_t ps_word) { return ((ps_word >> 4) & 0xf) == AISP_PS_ON; }

/* Bounded wait.  Expired when now_us says the budget has passed, or (no
 * clock, or a clock that does not advance) when the requested stall time
 * reaches the budget times AISP_WAIT_SLACK. */
#define AISP_WAIT_SLACK 16u
struct wait {
    uint64_t start, spent;
};

static void wait_init(const struct aisp_ops *o, struct wait *w)
{
    w->start = o->now_us ? o->now_us(o->ctx) : 0;
    w->spent = 0;
}

static bool wait_expired(const struct aisp_ops *o, const struct wait *w, uint32_t budget_us)
{
    if (o->now_us && o->now_us(o->ctx) - w->start >= budget_us)
        return true;
    return w->spent >= (uint64_t)budget_us * (o->now_us ? AISP_WAIT_SLACK : 1u);
}

static void wait_step(const struct aisp_ops *o, struct wait *w, uint32_t us)
{
    o->stall_us(o->ctx, us);
    w->spent += us;
}

static void mask32(const struct aisp_ops *o, uint32_t off, uint32_t clear, uint32_t set)
{
    uint32_t v = o->read32(o->ctx, off);
    o->write32(o->ctx, off, (v & ~clear) | set);
}

int aisp_power_on(const struct aisp_ops *o)
{
    if (!o || !o->soc)
        return AISP_E_ARG;
    /* Low -> high (m1n1 power_on).  Each write sets target state 0xf; the
     * actual-state field [7:4] must follow (m1n1 src/pmgr.c pmgr_set_mode,
     * 10 ms poll budget). */
    for (uint32_t i = 0; i < o->soc->ps_count; i++) {
        o->pmgr_write32(o->ctx, aisp_ps_offset(o->soc, i), AISP_PS_ON);
        struct wait w;
        wait_init(o, &w);
        while (((o->pmgr_read32(o->ctx, aisp_ps_offset(o->soc, i)) >> 4) & 0xf) != AISP_PS_ON) {
            if (wait_expired(o, &w, AISP_PMGR_POLL_US)) {
                aisp_power_off(o);
                return AISP_E_TIMEOUT;
            }
            wait_step(o, &w, 10);
        }
    }
    return AISP_OK;
}

void aisp_apply_m1n1_tunables(const struct aisp_ops *o)
{
    const struct aisp_soc *soc = o->soc;
    for (uint32_t i = 0; i < soc->m1n1_tunable_count; i++)
        mask32(o, soc->m1n1_tunables[i].offset, soc->m1n1_tunables[i].clear, soc->m1n1_tunables[i].set);
    for (uint32_t i = 0; i < 3; i++)
        if (soc->reg.power_unk[i])
            o->write32(o->ctx, soc->reg.power_unk[i], soc->m1n1_power_unk_values[i]);
}

void aisp_power_off(const struct aisp_ops *o)
{
    const struct aisp_soc *soc = o->soc;
    /* Domains above the SoC's off list go straight to 0, high to low; the
     * listed ones then follow the list (m1n1 power_off order). */
    uint32_t highest_listed = 0;
    for (uint32_t k = 0; k < soc->ps_off_count; k++)
        if (soc->ps_off[k].offset > highest_listed)
            highest_listed = soc->ps_off[k].offset;
    uint32_t first_plain = soc->ps_off_count ? highest_listed + 1 : 0;
    for (uint32_t i = soc->ps_count; i-- > first_plain;)
        o->pmgr_write32(o->ctx, aisp_ps_offset(soc, i), 0x0);
    for (uint32_t k = 0; k < soc->ps_off_count; k++)
        o->pmgr_write32(o->ctx, aisp_ps_offset(soc, soc->ps_off[k].offset), soc->ps_off[k].value);
    for (uint32_t k = 0; k < soc->off_write_count; k++)
        o->write32(o->ctx, soc->off_writes[k].offset, soc->off_writes[k].value);
}

/* ------------------------------------------------------------- ASC ----- */
/* ASAHI-DRV isp_reset_coproc: EDPRCR, fabric words, IRQ masks, wait for the
 * two busy registers, then for the ASC to sit in WFI (up to 1 s). */
static int asc_reset(const struct aisp_ops *o)
{
    o->write32(o->ctx, o->soc->reg.edprcr, 0x2);
    o->write32(o->ctx, o->soc->reg.fabric[0], 0xff00ff);
    o->write32(o->ctx, o->soc->reg.fabric[1], 0xff00ff);
    o->write32(o->ctx, o->soc->reg.fabric[2], 0xff00ff);
    o->write32(o->ctx, o->soc->reg.fabric[3], 0xff00ff);
    for (uint32_t i = 0; i < 6; i++)
        o->write32(o->ctx, o->soc->reg.irq_mask0 + 4u * i, 0xffffffffu);
    for (uint32_t i = 0; i < AISP_RESET_BUSY_POLLS; i++)
        if (o->read32(o->ctx, o->soc->reg.busy[0]) == 0)
            break;
    for (uint32_t i = 0; i < AISP_RESET_BUSY_POLLS; i++)
        if (o->read32(o->ctx, o->soc->reg.busy[1]) == 0)
            break;
    struct wait w;
    wait_init(o, &w);
    while (!wait_expired(o, &w, AISP_POLL_STEPS * AISP_POLL_STEP_US)) {
        if (o->read32(o->ctx, o->soc->reg.status) & AISP_ASC_STATUS_WFI_MASK)
            return AISP_OK;
        wait_step(o, &w, AISP_POLL_STEP_US);
    }
    return AISP_E_STATE;
}

/* Asahi ISP_FIRMWARE_MAX_TRIES x ISP_FIRMWARE_MDELAY = 1 s, as a deadline. */
static int poll_eq(const struct aisp_ops *o, uint32_t off, uint32_t want)
{
    struct wait w;
    wait_init(o, &w);
    while (!wait_expired(o, &w, AISP_POLL_STEPS * AISP_POLL_STEP_US)) {
        if (o->read32(o->ctx, off) == want)
            return AISP_OK;
        wait_step(o, &w, AISP_POLL_STEP_US);
    }
    return o->read32(o->ctx, off) == want ? AISP_OK : AISP_E_TIMEOUT;
}

void aisp_diag_snapshot(const struct aisp_ops *o, enum aisp_boot_phase phase, int error, struct aisp_diag *d)
{
    const struct aisp_soc *soc = o->soc;
    d->taken = 1;
    d->fail_phase = (uint32_t)phase;
    d->fail_error = error;
    d->control = o->read32(o->ctx, soc->reg.control);
    d->status = o->read32(o->ctx, soc->reg.status);
    for (uint32_t i = 0; i < 8; i++)
        d->gpio[i] = o->read32(o->ctx, aisp_reg_gpio(soc, i));
    d->busy[0] = o->read32(o->ctx, soc->reg.busy[0]);
    d->busy[1] = o->read32(o->ctx, soc->reg.busy[1]);
    d->mbox_irq_status = o->read32(o->ctx, soc->reg.mbox_irq_status);
    d->mbox_irq_enable = o->read32(o->ctx, soc->reg.mbox_irq_enable);
    d->sensor_clock_en = o->read32(o->ctx, soc->reg.sensor_clock_en);
    d->ps_count = soc->ps_count < AISP_DIAG_PS_MAX ? soc->ps_count : AISP_DIAG_PS_MAX;
    for (uint32_t i = 0; i < d->ps_count; i++)
        d->ps[i] = o->pmgr_read32(o->ctx, aisp_ps_offset(soc, i));
    if (d->extra)
        d->extra(o->ctx);
}

static int fail(const struct aisp_ops *o, struct aisp_boot *st, struct aisp_diag *d, int err)
{
    /* Diagnostics only: read everything before the halt below changes it. */
    if (d && !d->taken)
        aisp_diag_snapshot(o, st->phase, err, d);
    o->write32(o->ctx, o->soc->reg.mbox_irq_enable, 0);
    o->write32(o->ctx, o->soc->reg.control, 0);
    st->phase = AISP_PHASE_FAILED;
    st->error = err;
    return err;
}

int aisp_boot_firmware(const struct aisp_ops *o, const struct aisp_segment seg[2],
                       uint64_t heap_top, uint32_t platform_id, struct aisp_boot *st)
{
    return aisp_boot_firmware_diag(o, seg, heap_top, platform_id, st, NULL);
}

int aisp_boot_firmware_diag(const struct aisp_ops *o, const struct aisp_segment seg[2], uint64_t heap_top,
                            uint32_t platform_id, struct aisp_boot *st, struct aisp_diag *d)
{
    if (!o || !o->soc || !seg || !st)
        return AISP_E_ARG;
    memset(st, 0, sizeof(*st));
    st->phase = AISP_PHASE_POWERED;

    st->revision = o->read32(o->ctx, o->soc->reg.revision);
    if (st->revision != o->soc->revision)
        return fail(o, st, d, AISP_E_REVISION);
    int rc = aisp_plan_static(seg, heap_top, &st->plan);
    if (rc)
        return fail(o, st, d, rc);
    /* Firmware heap behind the data segment (text/data were mapped by the
     * caller onto the iBoot-loaded pages); Asahi gets it as reserved memory. */
    if (o->map_new(o->ctx, st->plan.heap_iova, st->plan.heap_size) ||
        o->map_new(o->ctx, st->plan.ipc_iova, st->plan.ipc_size))
        return fail(o, st, d, AISP_E_NOMEM);

    /* Stage 1 (ASAHI-DRV isp_firmware_boot_stage1). */
    o->write32(o->ctx, o->soc->reg.sensor_clock_en, 0x1);
    rc = asc_reset(o);
    if (rc)
        return fail(o, st, d, rc);
    st->phase = AISP_PHASE_ASC_READY;
    for (uint32_t i = 0; i < 8; i++)
        o->write32(o->ctx, aisp_reg_gpio(o->soc, i), 0);
    o->write32(o->ctx, o->soc->reg.mbox_irq_enable, 0x0);
    o->write32(o->ctx, o->soc->reg.control, 0x0);
    o->write32(o->ctx, o->soc->reg.control, AISP_ASC_CONTROL_RUN);
    st->phase = AISP_PHASE_STAGE1;
    /* GPIO7 was cleared before the run; writing it again here (as the m1n1
     * experiment does) could erase an early answer. */
    if (poll_eq(o, aisp_reg_gpio(o->soc, 7), AISP_FW_ACK_MAGIC))
        return fail(o, st, d, AISP_E_TIMEOUT);
    st->stage1.chan_count = o->read32(o->ctx, aisp_reg_gpio(o->soc, 0));
    st->stage1.args_offset = o->read32(o->ctx, aisp_reg_gpio(o->soc, 1));
    st->stage1.unk_2 = o->read32(o->ctx, aisp_reg_gpio(o->soc, 2));
    st->stage1.extra_size = o->read32(o->ctx, aisp_reg_gpio(o->soc, 3));
    st->stage1.unk_4 = o->read32(o->ctx, aisp_reg_gpio(o->soc, 4));
    rc = aisp_plan_after_stage1(&st->stage1, o->soc->dart_vm_size, &st->plan);
    if (rc)
        return fail(o, st, d, rc);

    /* Stage 2: extra heap, boot args, kick. */
    if (o->map_new(o->ctx, st->plan.extra_iova, st->plan.extra_size))
        return fail(o, st, d, AISP_E_NOMEM);
    struct aisp_bootargs ba;
    uint8_t raw[AISP_BOOTARGS_SIZE];
    aisp_bootargs_from_plan(&st->plan, platform_id, &ba);
    aisp_bootargs_pack(&ba, raw);
    if (o->iowrite(o->ctx, st->plan.bootargs_iova, raw, sizeof(raw)))
        return fail(o, st, d, AISP_E_NOMEM);
    st->phase = AISP_PHASE_STAGE2;
    o->write32(o->ctx, aisp_reg_gpio(o->soc, 0), (uint32_t)st->plan.bootargs_iova);
    o->write32(o->ctx, aisp_reg_gpio(o->soc, 1), (uint32_t)(st->plan.bootargs_iova >> 32));
    o->barrier(o->ctx);
    o->write32(o->ctx, aisp_reg_gpio(o->soc, 7), AISP_STAGE2_KICK);
    if (poll_eq(o, aisp_reg_gpio(o->soc, 7), AISP_FW_ACK_MAGIC))
        return fail(o, st, d, AISP_E_TIMEOUT);

    /* Stage 3: channel table, prime COMMAND rings, final handshake. */
    st->phase = AISP_PHASE_STAGE3;
    st->table_iova = (uint64_t)o->read32(o->ctx, aisp_reg_gpio(o->soc, 0)) |
                     ((uint64_t)o->read32(o->ctx, aisp_reg_gpio(o->soc, 1)) << 32);
    if (st->table_iova < st->plan.ipc_iova ||
        st->table_iova + (uint64_t)AISP_IPC_CHANNEL_COUNT * AISP_CHAN_DESC_SIZE >
            st->plan.ipc_iova + st->plan.ipc_size)
        return fail(o, st, d, AISP_E_RANGE);
    uint8_t table[AISP_IPC_CHANNEL_COUNT * AISP_CHAN_DESC_SIZE];
    if (o->ioread(o->ctx, st->table_iova, table, sizeof(table)))
        return fail(o, st, d, AISP_E_NOMEM);
    rc = aisp_chan_table_parse(table, sizeof(table), st->stage1.chan_count, &st->chans);
    if (rc)
        return fail(o, st, d, rc);
    for (uint32_t c = 0; c < AISP_CHAN_MAX; c++) {
        const struct aisp_ring *r = &st->chans.ring[c];
        if (r->iova < st->plan.ipc_iova ||
            (uint64_t)r->iova + (uint64_t)r->num * AISP_MSG_SIZE > st->plan.ipc_iova + st->plan.ipc_size)
            return fail(o, st, d, AISP_E_RANGE);
        if (r->type != AISP_CHAN_TYPE_H2T)
            continue;
        struct aisp_msg m = {{AISP_MSG_ACK, 0, 0, 0, 0, 0, 0, 0}};
        uint8_t b[AISP_MSG_SIZE];
        aisp_msg_pack(&m, b);
        for (uint32_t k = 0; k < r->num; k++)
            if (o->iowrite(o->ctx, aisp_ring_slot_iova(r, k), b, sizeof(b)))
                return fail(o, st, d, AISP_E_NOMEM);
    }
    o->barrier(o->ctx);
    o->write32(o->ctx, aisp_reg_gpio(o->soc, 3), AISP_FW_ACK_MAGIC);
    if (poll_eq(o, aisp_reg_gpio(o->soc, 3), 0x0))
        return fail(o, st, d, AISP_E_TIMEOUT);

    o->write32(o->ctx, o->soc->reg.mbox_irq_enable, AISP_IRQ_ENABLE_ALL);
    st->phase = AISP_PHASE_READY;
    return AISP_OK;
}

int aisp_wait_suspended(const struct aisp_ops *o)
{
    return poll_eq(o, aisp_reg_gpio(o->soc, 0), AISP_FW_ACK_MAGIC);
}

void aisp_shutdown(const struct aisp_ops *o, struct aisp_boot *st)
{
    /* ASAHI-DRV isp_firmware_shutdown after the suspend handshake:
     * IRQs off + GPIO1 mark, ASC halt, domains off. */
    o->write32(o->ctx, o->soc->reg.mbox_irq_enable, 0x0);
    o->write32(o->ctx, aisp_reg_gpio(o->soc, 1), AISP_IRQ_OFF_MARK);
    o->write32(o->ctx, o->soc->reg.control, 0x0);
    aisp_power_off(o);
    if (st)
        st->phase = AISP_PHASE_OFF;
}

/* ------------------------------------------------------------ DART ----- */
uint64_t aisp_dart_l1_entry(const struct aisp_dart_format *f, uint64_t l2_table_pa)
{
    return (((l2_table_pa >> 14) << f->offset_lsb) & f->offset_mask) | AISP_DART_PTE_VALID;
}

uint64_t aisp_dart_pte(const struct aisp_dart_format *f, uint64_t page_pa)
{
    return (((page_pa >> 14) << f->offset_lsb) & f->offset_mask) | f->pte_flags;
}

uint32_t aisp_dart_ttbr(const struct aisp_dart_format *f, uint64_t l1_table_pa)
{
    return f->ttbr_valid | (uint32_t)(((l1_table_pa >> f->ttbr_shift) << f->ttbr_addr_lsb) & f->ttbr_addr_mask);
}

uint32_t aisp_dart_tcr_reg(const struct aisp_dart_format *f, uint32_t sid) { return f->tcr_off + 4u * sid; }

uint32_t aisp_dart_ttbr_reg(const struct aisp_dart_format *f, uint32_t sid, uint32_t idx)
{
    return f->ttbr_off + 4u * f->ttbr_count * sid + 4u * idx;
}

void aisp_dart_inval(const struct aisp_dart_format *f, uint32_t sid, uint32_t *select_value,
                     uint32_t *cmd_value)
{
    if (f->gen == AISP_DART_GEN2) {
        *select_value = 0;
        *cmd_value = f->inval_cmd | (sid & 0xff);
    } else {
        *select_value = 1u << (sid & 0x1f);
        *cmd_value = f->inval_cmd;
    }
}

uint32_t aisp_dart_l1_index(uint64_t iova) { return (uint32_t)((iova >> 25) & 0x7ff); }
uint32_t aisp_dart_l2_index(uint64_t iova) { return (uint32_t)((iova >> 14) & 0x7ff); }

bool aisp_dart_iova_ok(uint64_t iova, uint64_t size, uint64_t vm_size)
{
    return size != 0 && (iova & (AISP_PAGE - 1)) == 0 && (size & (AISP_PAGE - 1)) == 0 &&
           iova + size >= iova && iova + size <= vm_size;
}

int aisp_dart_map_precheck(const uint64_t *const *l2, uint32_t max_l1, uint64_t iova, uint64_t size,
                           uint64_t vm_size, uint32_t *need_l2)
{
    uint32_t mask = 0;
    if (!l2 || !need_l2 || max_l1 == 0 || max_l1 > 32u || !aisp_dart_iova_ok(iova, size, vm_size))
        return AISP_E_ARG;
    for (uint64_t o = 0; o < size; o += AISP_PAGE) {
        uint32_t i1 = aisp_dart_l1_index(iova + o);
        if (i1 >= max_l1)
            return AISP_E_RANGE;
        if (l2[i1] && (l2[i1][aisp_dart_l2_index(iova + o)] & AISP_DART_PTE_VALID))
            return AISP_E_STATE;
        mask |= 1u << i1;
    }
    *need_l2 = mask;
    return AISP_OK;
}
