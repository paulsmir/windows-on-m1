/* SPDX-License-Identifier: MIT */
/* See bcmbt_boot.h.  Sequence follows Asahi hci_bcm4377.c (MIT option). */
#include "bcmbt_boot.h"

#include <string.h>

int bcmbt_boot_precheck(uint32_t bootstage, uint32_t rti)
{
    return (bootstage == BCMBT_BOOTSTAGE_ROM && rti == 0) ? BCMBT_OK : BCMBT_E_PROTO;
}

static void w(bcmbt_mmio_write *o, unsigned *n, uint8_t bar, uint32_t off, uint32_t v)
{
    o[*n].bar = bar;
    o[*n].offset = off;
    o[*n].value = v;
    (*n)++;
}

int bcmbt_fw_load_writes(const bcmbt_chip *c, uint64_t fw_dma, uint32_t fw_size,
                         bcmbt_mmio_write out[BCMBT_MAX_WRITES])
{
    unsigned n = 0;
    if (!c || !out || fw_size == 0)
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(fw_dma, fw_size))
        return BCMBT_E_DMA;
    w(out, &n, 0, BCMBT_BAR0_HOST_WINDOW_LO, 0);
    w(out, &n, 0, BCMBT_BAR0_HOST_WINDOW_HI, 0);
    w(out, &n, 0, BCMBT_BAR0_HOST_WINDOW_SIZE, BCMBT_DMA_MASK);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_FW_LO, (uint32_t)fw_dma);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_FW_HI, (uint32_t)(fw_dma >> 32));
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_FW_SIZE, fw_size);
    w(out, &n, 0, BCMBT_BAR0_FW_DOORBELL, 0);
    return (int)n;
}

int bcmbt_rti1_writes(bcmbt_mmio_write out[BCMBT_MAX_WRITES])
{
    unsigned n = 0;
    w(out, &n, 0, BCMBT_BAR0_RTI_CONTROL, 1);
    return (int)n;
}

int bcmbt_rti2_writes(const bcmbt_chip *c, uint64_t ctx_dma, bcmbt_mmio_write out[BCMBT_MAX_WRITES])
{
    unsigned n = 0;
    if (!c || !out)
        return BCMBT_E_INVAL;
    if (!bcmbt_dma_ok(ctx_dma, BCMBT_CONTEXT_SIZE))
        return BCMBT_E_DMA;
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_RTI_WINDOW_LO, 0);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_RTI_WINDOW_HI, 0);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_RTI_WINDOW_SIZE, BCMBT_DMA_MASK);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_CONTEXT_ADDR_LO, (uint32_t)ctx_dma);
    w(out, &n, 2, c->bar2_offset + BCMBT_BAR2_CONTEXT_ADDR_HI, (uint32_t)(ctx_dma >> 32));
    w(out, &n, 0, BCMBT_BAR0_RTI_CONTROL, 2);
    return (int)n;
}

int bcmbt_wait_bootstage(uint32_t bootstage, uint32_t elapsed_ms)
{
    /* Linux waits for any change, then demands 2.  Stage 1 is passed through on the
     * way; any other non-zero value that is not 1 or 2 is a failure. */
    if (bootstage == BCMBT_BOOTSTAGE_RUNNING)
        return BCMBT_WAIT_REACHED;
    if (bootstage > BCMBT_BOOTSTAGE_RUNNING)
        return BCMBT_E_PROTO;
    return elapsed_ms >= BCMBT_BOOT_TIMEOUT_MS ? BCMBT_E_TIMEOUT : 0;
}

int bcmbt_wait_rti(uint32_t rti, uint32_t want, uint32_t elapsed_ms)
{
    if (rti == want)
        return BCMBT_WAIT_REACHED;
    if (rti > BCMBT_RTI_MAX_OK || rti > want)
        return BCMBT_E_PROTO;
    return elapsed_ms >= BCMBT_TIMEOUT_MS ? BCMBT_E_TIMEOUT : 0;
}

static const bcmbt_ring_ref open_order[BCMBT_OPEN_STEPS] = {
    { 1, BCMBT_COMP_ACK_HCI_ACL }, { 1, BCMBT_COMP_EVENT_HCI_ACL },
    { 1, BCMBT_COMP_ACK_SCO }, { 1, BCMBT_COMP_EVENT_SCO },
    { 0, BCMBT_XFER_HCI_H2D }, { 0, BCMBT_XFER_HCI_D2H }, { 0, BCMBT_XFER_SCO_H2D },
    { 0, BCMBT_XFER_SCO_D2H }, { 0, BCMBT_XFER_ACL_H2D }, { 0, BCMBT_XFER_ACL_D2H },
};

const bcmbt_ring_ref *bcmbt_open_order(void)
{
    return open_order;
}

int bcmbt_setup_plan_init(bcmbt_setup_plan *p, const bcmbt_chip *c, const char *stepping,
                          const uint8_t *cal_plain, size_t cal_plain_size,
                          const uint8_t *cal_bf, size_t cal_bf_size,
                          const uint8_t *ptb, size_t ptb_size)
{
    int sel;
    if (!p || !c || !stepping)
        return BCMBT_E_INVAL;
    memset(p, 0, sizeof(*p));
    p->chip = c;
    sel = bcmbt_cal_select(c, stepping);
    if (sel == 1) {
        p->cal = cal_bf;
        p->cal_size = cal_bf_size;
    } else if (sel == 0) {
        p->cal = cal_plain;
        p->cal_size = cal_plain_size;
    }
    if (sel >= 0 && (!p->cal || !p->cal_size))
        return BCMBT_E_NOENT;
    if (!ptb || !ptb_size)
        return BCMBT_E_NOENT;
    p->ptb = ptb;
    p->ptb_size = ptb_size;
    p->n_cal = p->cal ? bcmbt_chunks(p->cal_size, BCMBT_CAL_CHUNK) : 0;
    p->n_ptb = c->ptb_opcode == BCMBT_HCI_OP_VS_PTB_4377 ? 1 : bcmbt_chunks(ptb_size, BCMBT_PTB_CHUNK);
    if (p->n_cal > 0x10000u || p->n_ptb > 0x10000u)
        return BCMBT_E_TOOBIG;
    return BCMBT_OK;
}

size_t bcmbt_setup_steps(const bcmbt_setup_plan *p)
{
    return p->n_cal + p->n_ptb + 1u;
}

int bcmbt_setup_cmd(const bcmbt_setup_plan *p, size_t i, uint8_t *out, size_t cap,
                    uint16_t *opcode, int *fatal_on_fail)
{
    if (!p || !opcode || !fatal_on_fail)
        return BCMBT_E_INVAL;
    *fatal_on_fail = 1;
    if (i < p->n_cal) {
        *opcode = BCMBT_HCI_OP_VS_CALIBRATION;
        return bcmbt_cal_cmd(out, cap, p->cal, p->cal_size, i);
    }
    i -= p->n_cal;
    if (i < p->n_ptb) {
        *opcode = p->chip->ptb_opcode;
        *fatal_on_fail = bcmbt_ptb_failure_fatal(p->chip);
        return bcmbt_ptb_cmd(p->chip, out, cap, p->ptb, p->ptb_size, i);
    }
    i -= p->n_ptb;
    if (i == 0) {
        *opcode = BCMBT_HCI_OP_READ_BD_ADDR;
        return bcmbt_hci_cmd(out, cap, BCMBT_HCI_OP_READ_BD_ADDR, NULL, 0);
    }
    return BCMBT_E_INVAL;
}

int bcmbt_bdaddr_decide(const bcmbt_chip *c, const uint8_t *ret, size_t ret_len,
                        const uint8_t *adt_addr, uint8_t *cmd, size_t cap, int *cmd_len)
{
    uint8_t wire[6];
    int n;
    if (!c || !cmd_len)
        return BCMBT_E_INVAL;
    *cmd_len = 0;
    if (!ret || ret_len != 6)
        return BCMBT_E_PROTO;
    if (!bcmbt_bdaddr_is_default(c, ret))
        return 0;
    if (!adt_addr || !bcmbt_bdaddr_usable(c, adt_addr))
        return BCMBT_E_NOENT;
    bcmbt_bdaddr_from_adt(adt_addr, wire);
    n = bcmbt_hci_cmd(cmd, cap, BCMBT_HCI_OP_VS_SET_BDADDR, wire, 6);
    if (n < 0)
        return n;
    *cmd_len = n;
    return 1;
}

static int inside(uint64_t b, uint64_t l, uint64_t a, uint64_t n)
{
    return n != 0 && a >= b && a - b <= l && n <= l - (a - b);
}

int bcmbt_bar_posted_ok(uint64_t win_base, uint64_t win_len, uint64_t bar0, uint64_t bar0_len,
                        uint64_t bar2, uint64_t bar2_len)
{
    if (win_len == 0)
        return BCMBT_E_NOENT;
    if (win_base + win_len < win_base)
        return BCMBT_E_INVAL;
    if (!inside(win_base, win_len, bar0, bar0_len) || !inside(win_base, win_len, bar2, bar2_len))
        return BCMBT_E_DMA;
    return BCMBT_OK;
}

uint32_t bcmbt_par_attr(uint64_t par)
{
    return (par & 1u) ? BCMBT_ATTR_NONE : (uint32_t)(par >> 56);
}

int bcmbt_attr_posted_ok(uint32_t attr)
{
    return attr == 0x44u || attr == 0x04u;
}
