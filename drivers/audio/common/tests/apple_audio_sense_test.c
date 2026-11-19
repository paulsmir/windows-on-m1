/*
 * Host tests for the speaker V/I sense capture, stage 1 (SENSE_CAPTURE_STAGE0.md with its section-0 correction):
 *   - the sense link from the machine table: FE cluster 2 as a clock CONSUMER of the speaker link's ports 0/1,
 *     16 slots x 16 bits, 4 channels (L I, L V, R I, R V), RX port mask 0x3 - built only for the speaker
 *     model's own SENSE_START / SENSE_STOP (the named "speaker ports" review item);
 *   - the consumer plans against Linux mca.c (USE_RXB_FOR_CAPTURE: RXB SERDES, DMA adapter B; consumer FE:
 *     mca_fe_prepare SYNCGEN_MCLK_SEL = port + 7 and SYNCGEN_EN, mca_fe_hw_free SYNCGEN_EN off;
 *     mca_be_startup / mca_be_prepare write no port register for a consumer FE);
 *   - block 2 coexistence with the headphone path: every sense op stays inside cluster 2's cluster registers
 *     (+0x000..+0x5ff) or adapter B(2); none reaches the port registers (+0x600..) or the interrupt
 *     registers, another cluster, the NCO or another adapter; RX_SERDES_PORT = 0x3 never selects port 2;
 *   - provider plans refuse a consumer link and consumer plans refuse a provider link;
 *   - ADMAC channel 11 (rx2b) from the machine table, RX SRAM block 1, DART IOVA slots 0x180000 / 0x1c0000
 *     from the window base (0x280000 / 0x2c0000), every existing direction's slot unchanged.
 * No code from GPL sources; register facts cited in apple_audio_hw.h.
 */
#include <stdio.h>
#include <string.h>

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"

static int g_failures;
#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                            \
        }                                                                            \
    } while (0)

static const struct aa_machine *M(void)
{
    return AaMachineFind("j313", 4);
}

static int Ev(struct aa_spk_model *m, unsigned kind, unsigned arg)
{
    struct aa_spk_ev e;
    e.kind = (uint8_t)kind;
    e.arg = (uint8_t)arg;
    return AaSpkEvent(m, &e);
}

/* The speaker model after a successful FSM_PREPARE: its next action is SENSE_START. */
static void ModelAtSenseStart(struct aa_spk_model *m)
{
    struct aa_spk_act a;

    AaSpkInit(m);
    (void)Ev(m, AA_SE_PREPARE_HW, 3u);
    (void)Ev(m, AA_SE_D0_ENTRY, 0);
    (void)Ev(m, AA_SE_POST_IRQ, 0);
    (void)Ev(m, AA_SE_CREATE, 0);
    (void)Ev(m, AA_SE_PREPARE, 0);
    a = AaSpkNext(m);
    if (a.kind == AA_SA_FSM_PREPARE)
        AaSpkDone(m, a, 1);
}

static const struct aa_op *Find(const struct aa_plan *plan, uint8_t block, uint8_t unit, uint32_t offset,
                                uint32_t nth)
{
    uint32_t i;
    for (i = 0; i < plan->count; i++) {
        const struct aa_op *op = &plan->ops[i];
        if (op->block == block && op->unit == unit && op->offset == offset && op->kind != AA_OP_DELAY_US) {
            if (nth == 0)
                return op;
            nth--;
        }
    }
    return NULL;
}

/* Block-2 rule: cluster 2's cluster registers below the port registers, or adapter B(2); nothing else. */
static int OnlySenseRegisters(const struct aa_plan *plan)
{
    uint32_t i;
    for (i = 0; i < plan->count; i++) {
        const struct aa_op *op = &plan->ops[i];
        if (op->kind == AA_OP_DELAY_US)
            continue;
        if (op->block == AA_BLOCK_MCA_CLUSTER && op->unit == 2u && op->offset < AA_MCA_REG_PORT_ENABLES)
            continue;
        if (op->block == AA_BLOCK_MCA_SWITCH && op->unit == 2u && op->offset == 2u * AA_MCA_SWITCH_STRIDE + 0x4000u)
            continue;
        return 0;
    }
    return 1;
}

static void TestSenseLink(void)
{
    const struct aa_machine *m = M();
    struct aa_spk_model sm;
    struct aa_link_config l, hp;
    struct aa_spk_act a;

    CHECK(m != NULL);
    if (!m)
        return;
    /* Only the model's current SENSE_START (or SENSE_STOP) builds it. */
    AaSpkInit(&sm);
    a.kind = AA_SA_SENSE_START;
    a.arg = 0;
    CHECK(AaMachineSenseLink(m, AA_SPK_RATE, &sm, a, &l) != 0); /* disabled model */
    ModelAtSenseStart(&sm);
    a = AaSpkNext(&sm);
    CHECK(a.kind == AA_SA_SENSE_START);
    CHECK(AaMachineSenseLink(m, AA_SPK_RATE, &sm, a, &l) == 0);
    {
        struct aa_spk_act other = a;
        other.kind = AA_SA_FSM_PREPARE;
        CHECK(AaMachineSenseLink(m, AA_SPK_RATE, &sm, other, &l) != 0); /* not the model's decision */
        other.kind = AA_SA_SENSE_STOP;
        CHECK(AaMachineSenseLink(m, AA_SPK_RATE, &sm, other, &l) != 0);
    }
    CHECK(AaMachineSenseLink(m, 44100u, &sm, a, &l) != 0); /* the protection model's rate only */
    CHECK(AaMachineSenseLink(NULL, AA_SPK_RATE, &sm, a, &l) != 0);
    CHECK(AaMachineSenseLink(m, AA_SPK_RATE, &sm, a, &l) == 0);
    CHECK(l.fe_cluster == 2u);
    CHECK(l.be_port == 0u && l.be_port_mask == 0x3u); /* the speaker link's ports: RX_SERDES_PORT 0x3 */
    CHECK(l.consumer == 1u);
    CHECK(l.channels == 4u && l.slots == 16u && l.slot_width == 16u && l.sample_width == 16u);
    CHECK(l.bclk_ratio == 256u && l.slot_mask == 0xffffu && l.sample_rate == 48000u);
    CHECK(l.forbidden_port_mask == 0x4u); /* the jack port */
    CHECK(AaMcaLinkPorts(&l) == 0x3u);
    /* The headphone and speaker links stay providers. */
    CHECK(AaMachineHeadphoneLink(m, 48000u, &hp) == 0 && hp.consumer == 0u);
}

static void TestSensePlans(void)
{
    const struct aa_machine *m = M();
    struct aa_spk_model sm;
    struct aa_link_config l, hp;
    struct aa_plan p;
    const struct aa_op *op;
    struct aa_spk_act a;
    uint32_t conf, adapter;

    ModelAtSenseStart(&sm);
    a = AaSpkNext(&sm);
    if (!m || AaMachineSenseLink(m, AA_SPK_RATE, &sm, a, &l) != 0) {
        CHECK(0);
        return;
    }
    /* Configure = mca_fe_set_fmt (I2S, IB_IF) + mca_fe_hw_params (capture, RXB) on cluster 2. */
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanSenseConfigure(&l, &p) == 0);
    CHECK(OnlySenseRegisters(&p));
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_TXA_OFF + AA_MCA_TX_SERDES_CONF, 0);
    CHECK(op && op->kind == AA_OP_MODIFY && op->mask == AA_MCA_CONF_BCLK_POL && op->value == 0);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_CONF, 0);
    CHECK(op && op->kind == AA_OP_MODIFY && op->mask == AA_MCA_CONF_BCLK_POL && op->value == 0);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_TXA_OFF + AA_MCA_TX_SERDES_BITSTART, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 1u);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_BITSTART, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 1u);
    conf = 15u | AA_MCA_CONF_WIDTH_16 | (3u << AA_MCA_CONF_SYNC_SEL_SHIFT) | AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 |
           AA_MCA_CONF_NO_DATA_FEEDBACK;
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_CONF, 1);
    CHECK(op && op->kind == AA_OP_MODIFY && op->value == conf &&
          op->mask == (AA_MCA_CONF_WIDTH_MASK | AA_MCA_CONF_NCHANS_MASK | AA_MCA_CONF_SYNC_SEL_MASK |
                       AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 | AA_MCA_CONF_UNK3 | AA_MCA_CONF_NO_DATA_FEEDBACK));
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_SLOTMASK, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 0xffffffffu);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_SLOTMASK + 4u, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == ~0xfu); /* mca_crop_mask(0xffff, 4) */
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXB_OFF + AA_MCA_RX_SERDES_PORT, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 0x3u); /* pinned: never port 2 (the jack) */
    adapter = (4u << AA_MCA_DMA_ADAPTER_NCHANS_SHIFT) | (2u << AA_MCA_DMA_ADAPTER_TX_NCHANS_SHIFT) |
              (2u << AA_MCA_DMA_ADAPTER_RX_NCHANS_SHIFT) | (16u << AA_MCA_DMA_ADAPTER_TX_LSB_PAD_SHIFT) |
              (16u << AA_MCA_DMA_ADAPTER_RX_MSB_PAD_SHIFT);
    op = Find(&p, AA_BLOCK_MCA_SWITCH, 2, 2u * AA_MCA_SWITCH_STRIDE + 0x4000u, 0); /* REG_DMA_ADAPTER_B(2) */
    CHECK(op && op->kind == AA_OP_WRITE && op->value == adapter);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_SYNCGEN_HI_PERIOD, 0);
    CHECK(op && op->value == 127u);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_SYNCGEN_LO_PERIOD, 0);
    CHECK(op && op->value == 127u);
    op = Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_MCLK_CONF, 0);
    CHECK(op && op->value == AA_MCA_MCLK_CONF_DIV1);
    CHECK(Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_RXA_OFF + AA_MCA_RX_SERDES_CONF, 0) == NULL); /* not RXA */
    CHECK(Find(&p, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_SYNCGEN_STATUS, 0) == NULL); /* clocks: prepare only */

    /* ClocksOn = mca_fe_prepare (consumer): MCLK_SEL = first port + 7, then SYNCGEN_EN. */
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanSenseClocksOn(&l, &p) == 0);
    CHECK(OnlySenseRegisters(&p) && p.count == 2u);
    CHECK(p.ops[0].kind == AA_OP_WRITE && p.ops[0].offset == AA_MCA_REG_SYNCGEN_MCLK_SEL && p.ops[0].value == 7u);
    CHECK(p.ops[1].kind == AA_OP_MODIFY && p.ops[1].offset == AA_MCA_REG_SYNCGEN_STATUS &&
          p.ops[1].mask == AA_MCA_SYNCGEN_EN && p.ops[1].value == AA_MCA_SYNCGEN_EN);
    /* ClocksOff = mca_fe_hw_free (consumer): SYNCGEN_EN off. */
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanSenseClocksOff(&l, &p) == 0);
    CHECK(OnlySenseRegisters(&p) && p.count == 1u);
    CHECK(p.ops[0].kind == AA_OP_MODIFY && p.ops[0].offset == AA_MCA_REG_SYNCGEN_STATUS &&
          p.ops[0].mask == AA_MCA_SYNCGEN_EN && p.ops[0].value == 0);

    /* Trigger: the shared RXB arm / run / stop on cluster 2 (mca_fe_early_trigger, mca_fe_trigger). */
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanRxArm(&l, &p) == 0 && OnlySenseRegisters(&p));
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanRxRun(&l, &p) == 0 && OnlySenseRegisters(&p) && p.count == 1u &&
          p.ops[0].offset == AA_MCA_RXB_OFF + AA_MCA_SERDES_STATUS);
    memset(&p, 0, sizeof(p));
    CHECK(AaMcaPlanRxStop(&l, &p) == 0 && OnlySenseRegisters(&p) && p.count == 1u &&
          p.ops[0].offset == AA_MCA_RXB_OFF + AA_MCA_SERDES_STATUS && p.ops[0].value == 0);

    /* Provider plans refuse the consumer link: no port, clock or NCO write can come from it. */
    CHECK(AaMcaPlanTxConfigure(&l, &p) != 0);
    CHECK(AaMcaPlanClocksOn(&l, &p) != 0);
    CHECK(AaMcaPlanTxArm(&l, &p) != 0);
    CHECK(AaMcaPlanTxRun(&l, &p) != 0);
    CHECK(AaMcaPlanTxStop(&l, &p) != 0);
    CHECK(AaMcaPlanTxShutdown(&l, &p) != 0);
    CHECK(AaMcaPlanRxConfigure(&l, &p) != 0);
    /* Consumer plans refuse a provider link (headphones). */
    CHECK(AaMachineHeadphoneLink(m, 48000u, &hp) == 0);
    CHECK(AaMcaPlanSenseConfigure(&hp, &p) != 0);
    CHECK(AaMcaPlanSenseClocksOn(&hp, &p) != 0);
    CHECK(AaMcaPlanSenseClocksOff(&hp, &p) != 0);
    /* A consumer link that would reach the jack port is refused (forbidden-port guard). */
    {
        struct aa_link_config bad = l;
        bad.be_port_mask = 0x7u;
        CHECK(AaMcaPlanSenseConfigure(&bad, &p) != 0);
        CHECK(AaMcaPlanSenseClocksOn(&bad, &p) != 0);
        CHECK(AaMcaPlanRxArm(&bad, &p) != 0);
    }
}

static void TestSenseDma(void)
{
    const struct aa_machine *m = M();
    uint32_t ch = 0, win;
    uint64_t off = 0;
    struct aa_plan p;
    const struct aa_op *op;

    if (!m) {
        CHECK(0);
        return;
    }
    win = m->dma_window_bytes;
    CHECK(AaMachineSenseAdmacChannel(m, &ch) == 0 && ch == 11u); /* rx2b = 4 x 2 + 3 */
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_SENSE) == 1u);             /* RX SRAM block 1 (headset capture: 0) */
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_CAPTURE) == 0u);
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_RENDER) == 0u && AaRtAdmacCarveoutBlock(AA_RT_SPEAKER) == 1u);
    CHECK(AaRtIovaOffset(AA_RT_SENSE, 0u, win, &off) == 0 && off == 0x180000u);
    CHECK(AaRtIovaOffset(AA_RT_SENSE, 1u, win, &off) == 0 && off == 0x1c0000u);
    CHECK(m->dma.iova_base + 0x180000u == 0x280000u);
    CHECK(AaRtIovaOffset(AA_RT_SENSE, 2u, win, &off) != 0);
    CHECK(AaRtIovaOffset((enum aa_rt_dir)(AA_RT_SENSE + 1), 0u, win, &off) != 0);
    CHECK(AaRtIovaOffset(AA_RT_RENDER, 1u, win, &off) == 0 && off == 0x40000u);   /* unchanged */
    CHECK(AaRtIovaOffset(AA_RT_CAPTURE, 0u, win, &off) == 0 && off == 0x80000u);  /* unchanged */
    CHECK(AaRtIovaOffset(AA_RT_SPEAKER, 1u, win, &off) == 0 && off == 0x140000u); /* unchanged */
    CHECK(AA_SENSE_CHUNK_FRAMES == 2400u && AA_SENSE_FRAME_BYTES == 8u);          /* 50 ms of 4 x 16 bit */
    CHECK(AA_SENSE_CHUNK_BYTES <= AaRtSlotBytes(win));
    /* Channel 11: 16-bit words, 4-word frames (4 channels), RX SRAM block 1. */
    memset(&p, 0, sizeof(p));
    CHECK(AaAdmacPlanChannelSetup(ch, 2u, 4u, AaRtAdmacCarveoutBlock(AA_RT_SENSE), 0x4000u, &p) == 0);
    op = Find(&p, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CARVEOUT(11u), 0);
    CHECK(op && op->value == ((AA_ADMAC_SRAM_BLOCK << 16) | AA_ADMAC_SRAM_BLOCK));
    op = Find(&p, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_BUS_WIDTH(11u), 0);
    CHECK(op && op->value == (0x1u | 0x20u));
}

int main(void)
{
    TestSenseLink();
    TestSensePlans();
    TestSenseDma();
    if (g_failures) {
        fprintf(stderr, "apple_audio_sense_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_sense_test: ok\n");
    return 0;
}
