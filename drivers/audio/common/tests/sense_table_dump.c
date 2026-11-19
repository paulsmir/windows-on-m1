/*
 * Prints, for every SpkSenseRcpt read-back id (AaSnrRegAddr), what the sense plans the driver executes write there:
 * "id <n> mask <m> value <v>" (WRITE: mask all ones, last write wins; MODIFY: masks accumulate), or "id <n> none".
 * Plans: AaMcaPlanSenseConfigure, AaMcaPlanSenseClocksOn, AaMcaPlanRxArm, AaMcaPlanRxRun on the j313 sense link,
 * AaAdmacPlanChannelSetup and AaAdmacPlanStart on the sense channel (RX SRAM block 1).
 * tests/test_apple_audio_windows_package.py pins the decoder's S-SENSE expected table to this output.
 */
#include <stdio.h>
#include <string.h>

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"
#include "apple_audio_spk_sense.h"

static uint32_t g_mask[AA_SNR_REGS], g_val[AA_SNR_REGS];
static uint8_t g_blk[AA_SNR_REGS], g_unit[AA_SNR_REGS];
static uint32_t g_off[AA_SNR_REGS];

static void Apply(const struct aa_plan *p)
{
    uint32_t i, k;
    for (i = 0; i < p->count; i++) {
        const struct aa_op *o = &p->ops[i];
        if (o->kind != AA_OP_WRITE && o->kind != AA_OP_MODIFY)
            continue;
        for (k = 0; k < AA_SNR_REGS; k++) {
            /* a switch op carries the cluster as its unit but addresses by offset alone */
            int unit_ok = g_blk[k] == AA_BLOCK_MCA_CLUSTER ? o->unit == g_unit[k] : 1;
            if (o->block != g_blk[k] || !unit_ok || o->offset != g_off[k])
                continue;
            if (o->kind == AA_OP_WRITE) {
                g_mask[k] = 0xffffffffu;
                g_val[k] = o->value;
            } else {
                g_mask[k] |= o->mask;
                g_val[k] = (g_val[k] & ~o->mask) | (o->value & o->mask);
            }
        }
    }
}

static int Ev(struct aa_spk_model *m, unsigned kind, unsigned arg)
{
    struct aa_spk_ev e;
    e.kind = (uint8_t)kind;
    e.arg = (uint8_t)arg;
    return AaSpkEvent(m, &e);
}

int main(void)
{
    const struct aa_machine *m = AaMachineFind("j313", 4);
    struct aa_spk_model sm;
    struct aa_link_config l;
    struct aa_spk_act a;
    struct aa_plan p;
    uint32_t ch = 0, k, hp = 0;

    if (!m || AaMachineSenseAdmacChannel(m, &ch))
        return 2;
    AaSpkInit(&sm);
    (void)Ev(&sm, AA_SE_PREPARE_HW, 3u);
    (void)Ev(&sm, AA_SE_D0_ENTRY, 0);
    (void)Ev(&sm, AA_SE_POST_IRQ, 0);
    (void)Ev(&sm, AA_SE_CREATE, 0);
    (void)Ev(&sm, AA_SE_PREPARE, 0);
    a = AaSpkNext(&sm);
    if (a.kind == AA_SA_FSM_PREPARE)
        AaSpkDone(&sm, a, 1);
    a = AaSpkNext(&sm);
    if (AaMachineSenseLink(m, AA_SPK_RATE, &sm, a, &l))
        return 3;
    for (k = 0; k < 8u; k++)
        if (m->headphone.be_port_mask & (1u << k)) {
            hp = k;
            break;
        }
    for (k = 0; k < AA_SNR_REGS; k++)
        if (AaSnrRegAddr(k, l.fe_cluster, hp, ch, m->soc->admac_irq_index, &g_blk[k], &g_unit[k], &g_off[k]))
            return 4;
    memset(&p, 0, sizeof(p));
    if (AaMcaPlanSenseConfigure(&l, &p))
        return 5;
    Apply(&p);
    if (AaMcaPlanSenseClocksOn(&l, &p))
        return 5;
    Apply(&p);
    if (AaMcaPlanRxArm(&l, &p))
        return 5;
    Apply(&p);
    if (AaMcaPlanRxRun(&l, &p))
        return 5;
    Apply(&p);
    if (AaAdmacPlanChannelSetup(ch, AA_SENSE_SAMPLE_BYTES, AA_SENSE_CHANNELS, AaRtAdmacCarveoutBlock(AA_RT_SENSE),
                                0x4000u, &p))
        return 6;
    Apply(&p);
    if (AaAdmacPlanStart(ch, m->soc->admac_irq_index, &p))
        return 6;
    Apply(&p);
    for (k = 0; k < AA_SNR_REGS; k++) {
        if (g_mask[k])
            printf("id %u mask 0x%x value 0x%x\n", k, g_mask[k], g_val[k] & g_mask[k]);
        else
            printf("id %u none\n", k);
    }
    printf("sense_table_dump: done\n");
    return 0;
}
