/*
 * Host tests for the speaker render stream (Track B, P3 TX part; SPEAKER_STAGE3.md 5b, D9/D11):
 *   - the third RT direction: DART IOVA slots after the headphone window (headphone IOVAs unchanged),
 *     the ADMAC SRAM carve-out per direction (apple-admac.c: per-direction SRAM, 2 KiB blocks);
 *   - the speaker link built from the machine table (cluster 1 -> ports 0 and 1, 8 x 32-bit slots,
 *     BCLK 256 fs) and its TX plans against the Asahi mca.c / macaudio.c sequence;
 *   - the forbidden-port guard: the headphone link keeps refusing the speaker ports; only the speaker
 *     model's current link action may build the speaker link (named review item), and that link refuses
 *     the headphone port;
 *   - the speaker ADMAC channel from the machine table, fail closed when it collides or is not TX.
 * No code from GPL sources; register facts cited in apple_audio_hw.h and TRACK_B_HW_FACTS.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"
#include "apple_dart.h"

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

static int Ev(struct aa_spk_model *m, unsigned kind, unsigned arg)
{
    struct aa_spk_ev e;
    e.kind = (uint8_t)kind;
    e.arg = (uint8_t)arg;
    return AaSpkEvent(m, &e);
}

/* Speaker model in D0 with a stream prepared: its next action is FSM_PREPARE. */
static void ModelAtPrepare(struct aa_spk_model *m)
{
    AaSpkInit(m);
    CHECK(Ev(m, AA_SE_PREPARE_HW, 3u) == 0);
    CHECK(Ev(m, AA_SE_D0_ENTRY, 0) == 0 && Ev(m, AA_SE_POST_IRQ, 0) == 0);
    CHECK(Ev(m, AA_SE_CREATE, 0) == 0 && Ev(m, AA_SE_PREPARE, 0) == 0);
    CHECK(AaSpkNext(m).kind == AA_SA_FSM_PREPARE);
}

static void TestRtSlots(void)
{
    const uint32_t win = M()->dma_window_bytes;
    const uint64_t base = M()->dma.iova_base;
    uint64_t off[AA_RT_DIRS][AA_RT_RING_PACKETS];
    uint32_t d, p, e, q;

    CHECK(AA_RT_DIRS == 3u && AA_RT_SPEAKER == 2 && AA_RT_HP_DIRS == 2u);
    /* Headphone layout unchanged (hardware-proven, EXP2743-2748): 4 slots of 256 KiB in the 1 MiB window. */
    CHECK(win == 0x100000u && AaRtSlotBytes(win) == 0x40000u);
    for (d = 0; d < AA_RT_DIRS; d++)
        for (p = 0; p < AA_RT_RING_PACKETS; p++)
            CHECK(AaRtIovaOffset((enum aa_rt_dir)d, p, win, &off[d][p]) == 0);
    CHECK(off[AA_RT_RENDER][0] == 0 && off[AA_RT_RENDER][1] == 0x40000u);
    CHECK(off[AA_RT_CAPTURE][0] == 0x80000u && off[AA_RT_CAPTURE][1] == 0xc0000u);
    /* Speaker slots directly after the window: IOVA 0x200000 and 0x240000. */
    CHECK(base + off[AA_RT_SPEAKER][0] == 0x200000u && base + off[AA_RT_SPEAKER][1] == 0x240000u);
    CHECK(AaRtIovaSpan(win) == 0x180000u);
    /* No two slots overlap; every slot inside the span and inside the window's one L2 table (32 MiB). */
    for (d = 0; d < AA_RT_DIRS; d++)
        for (p = 0; p < AA_RT_RING_PACKETS; p++) {
            CHECK(off[d][p] + AaRtSlotBytes(win) <= AaRtIovaSpan(win));
            CHECK(AaDartL1Index(base + off[d][p] + AaRtSlotBytes(win) - 1u) == AaDartL1Index(base));
            for (e = 0; e < AA_RT_DIRS; e++)
                for (q = 0; q < AA_RT_RING_PACKETS; q++)
                    if (e != d || q != p)
                        CHECK(off[d][p] + AaRtSlotBytes(win) <= off[e][q] ||
                              off[e][q] + AaRtSlotBytes(win) <= off[d][p]);
        }
    CHECK(AaRtIovaOffset((enum aa_rt_dir)3, 0u, win, &off[0][0]) != 0);
    CHECK(AaRtIovaOffset(AA_RT_SPEAKER, 2u, win, &off[0][0]) != 0);
    /* Packet validation is per slot, the same for every direction. */
    CHECK(AaRtPacketValid(3840u, AA_HP_FRAME_BYTES, win) && !AaRtPacketValid(0x40008u, AA_HP_FRAME_BYTES, win));
}

static void TestCarveout(void)
{
    struct aa_plan plan;
    const struct aa_op *op;

    /* Linux admac_alloc_sram_carveout: one 2 KiB block per channel, per-direction SRAM.  Headphone TX keeps
     * TX block 0 (proven), capture RX block 0 (separate SRAM), the speaker TX channel TX block 1. */
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_RENDER) == 0u);
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_CAPTURE) == 0u);
    CHECK(AaRtAdmacCarveoutBlock(AA_RT_SPEAKER) == 1u);
    CHECK(AaRtAdmacCarveoutBlock((enum aa_rt_dir)3) == 0xffffffffu);
    CHECK(AaAdmacPlanChannelSetup(4u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 1u, 0x1000u, &plan) == 0);
    op = Find(&plan, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CARVEOUT(4u), 0);
    CHECK(op && op->value == 0x08000800u && AA_ADMAC_REG_CARVEOUT(4u) == 0x8850u);
    op = Find(&plan, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CHAN_CTL(4u), 0);
    CHECK(op && op->value == AA_ADMAC_CHAN_CTL_RST_RINGS && AA_ADMAC_REG_CHAN_CTL(4u) == 0x8800u);
    /* An SRAM with one block (or an unreadable 0) cannot hold block 1: fail closed. */
    CHECK(AaAdmacPlanChannelSetup(4u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 1u, 0x800u, &plan) != 0);
    CHECK(AaAdmacPlanChannelSetup(4u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 1u, 0u, &plan) != 0);
    /* TX start bit of channel 4 = bit 2 of TX_START (ch / 2). */
    CHECK(AaAdmacPlanStart(4u, 1u, &plan) == 0 && plan.ops[2].offset == AA_ADMAC_REG_TX_START &&
          plan.ops[2].value == 0x4u);
}

static void TestAdmacChannel(void)
{
    struct aa_machine m = *M();
    uint32_t ch = 0xdead;

    /* The generated table must name the speaker TX channel: 4 x cluster 1 + 0 (t8103.dtsi tx1a; live ADT
     * mca1a).  Until the generator emits it (request to the config owner) the builder fails closed. */
    m.speakers.admac_tx_channel = 4u;
    CHECK(AaMachineSpeakerAdmacChannel(&m, &ch) == 0 && ch == 4u);
    m.speakers.admac_tx_channel = 0u; /* = the headphone TX channel: a collision */
    CHECK(AaMachineSpeakerAdmacChannel(&m, &ch) != 0);
    m.speakers.admac_tx_channel = 3u; /* odd = RX */
    CHECK(AaMachineSpeakerAdmacChannel(&m, &ch) != 0);
    m.speakers.admac_tx_channel = 24u; /* beyond the controller */
    CHECK(AaMachineSpeakerAdmacChannel(&m, &ch) != 0);
    m.speakers.admac_tx_channel = 4u;
    m.speakers.present = 0;
    CHECK(AaMachineSpeakerAdmacChannel(&m, &ch) != 0);
    CHECK(AaMachineSpeakerAdmacChannel(NULL, &ch) != 0);
}

static void TestSpeakerLinkGrant(void)
{
    struct aa_spk_model sm, off;
    struct aa_spk_act a, other;
    struct aa_link_config l, hp;
    struct aa_plan plan;

    ModelAtPrepare(&sm);
    a = AaSpkNext(&sm);
    /* The model's current link action builds the link. */
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, a, &l) == 0);
    CHECK(l.fe_cluster == 1u && l.be_port_mask == 0x3u && l.be_port == 0u);
    CHECK(l.channels == 2u && l.slots == 8u && l.slot_width == 32u && l.sample_width == 32u);
    CHECK(l.bclk_ratio == 256u && l.slot_mask == 0xffu && l.nco_channel == 1u && l.sample_rate == 48000u);
    CHECK(l.forbidden_port_mask == M()->headphone.be_port_mask); /* the speaker link refuses the jack port */
    CHECK(AaMcaLinkValid(&l) && AaMcaNcoRate(&l) == 12288000u);
    /* Anything else is refused: another action, a disabled model, another rate, no model. */
    other = a;
    other.kind = AA_SA_FSM_START;
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, other, &l) != 0);
    other.kind = AA_SA_AMP_DVC;
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, other, &l) != 0);
    CHECK(AaMachineSpeakerLink(M(), 44100u, &sm, a, &l) != 0); /* protection alphas are for 48 kHz */
    CHECK(AaMachineSpeakerLink(M(), 48000u, NULL, a, &l) != 0);
    AaSpkInit(&off);
    CHECK(Ev(&off, AA_SE_PREPARE_HW, 0u) == 0); /* switch off */
    CHECK(AaMachineSpeakerLink(M(), 48000u, &off, a, &l) != 0);
    /* A settled model (no link action pending) grants nothing. */
    AaSpkInit(&off);
    CHECK(AaMachineSpeakerLink(M(), 48000u, &off, a, &l) != 0);

    /* The headphone link still refuses the speaker ports in every TX/RX plan. */
    CHECK(AaMachineHeadphoneLink(M(), 48000u, &hp) == 0 && hp.forbidden_port_mask == 0x3u && hp.be_port_mask == 0x4u);
    hp.be_port_mask |= 0x1u;
    CHECK(AaMcaPlanTxConfigure(&hp, &plan) != 0 && plan.count == 0);
    CHECK(AaMcaPlanRxConfigure(&hp, &plan) != 0);
    /* And the speaker link refuses the headphone port. */
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, a, &l) == 0);
    l.be_port_mask |= 0x4u;
    CHECK(AaMcaPlanTxConfigure(&l, &plan) != 0 && AaMcaPlanClocksOn(&l, &plan) != 0);
    CHECK(AaMcaPlanTxShutdown(&l, &plan) != 0);
}

static void TestSpeakerTxPlans(void)
{
    struct aa_spk_model sm;
    struct aa_link_config l;
    struct aa_plan plan;
    const struct aa_op *op;
    uint32_t p;

    ModelAtPrepare(&sm);
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, AaSpkNext(&sm), &l) == 0);
    CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0);
    /* FE set_fmt (I2S, IB_IF): no BCLK_POL, bit start 1, on cluster 1. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART, 0);
    CHECK(op && op->value == 1u);
    /* BE startup on both speaker ports (mca.c mca_be_startup): TXA data of cluster 1, clock of cluster 1. */
    for (p = 0; p < 2u; p++) {
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL, 0);
        CHECK(op && op->kind == AA_OP_WRITE && op->value == 0x4u);
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES, 0);
        CHECK(op && op->kind == AA_OP_WRITE && op->value == AA_MCA_PORT_ENABLES_TX_DATA); /* candidate a: whole */
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_CLOCK_SEL, 0);
        CHECK(op && op->value == 0x200u);
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES, 1);
        CHECK(op && op->kind == AA_OP_WRITE && op->value == (AA_MCA_PORT_ENABLES_TX_DATA | AA_MCA_PORT_ENABLES_CLOCKS));
    }
    /* The headphone port is never addressed. */
    CHECK(!Find(&plan, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_DATA_SEL, 0));
    CHECK(!Find(&plan, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_ENABLES, 0));
    /* TX SERDES: 8 slots (7), 32-bit, sync cluster 1 + 1, UNK1..3. */
    CHECK(!Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, 1)); /* one whole write */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 0x27107u && op->mask == 0xffffffffu); /* candidate a */
    /* Slot masks: FE TX mask 0xff (macaudio_fe_init), cropped to 2 channels: slots 0 and 1. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 4u, 0);
    CHECK(op && op->value == 0xfffffffcu);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0xcu, 0);
    CHECK(op && op->value == 0xffffff00u);
    /* DMA adapter A of cluster 1 (switch + 0x8000). */
    op = Find(&plan, AA_BLOCK_MCA_SWITCH, 1, 0x8000u, 0);
    CHECK(op && op->value == 0x204040u);
    /* Frame sync 256 BCLK, 50 % duty. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_SYNCGEN_HI_PERIOD, 0);
    CHECK(op && op->value == 127u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_SYNCGEN_LO_PERIOD, 0);
    CHECK(op && op->value == 127u);
    /* NCO channel 1 at 12.288 MHz: div 146, inc1 = 2 * 900 MHz - 146 * 12.288 MHz. */
    op = Find(&plan, AA_BLOCK_NCO, 1, AA_NCO_REG_INC1, 0);
    CHECK(op && op->value == 5952000u);
    CHECK(!Find(&plan, AA_BLOCK_NCO, 0, AA_NCO_REG_CTRL, 0)); /* the headphone NCO is not touched */
    {
        struct aa_nco_regs r;
        op = Find(&plan, AA_BLOCK_NCO, 1, AA_NCO_REG_DIV, 0);
        CHECK(op != NULL);
        if (op) {
            r.div = op->value;
            op = Find(&plan, AA_BLOCK_NCO, 1, AA_NCO_REG_INC1, 0);
            r.inc1 = op ? op->value : 0;
            op = Find(&plan, AA_BLOCK_NCO, 1, AA_NCO_REG_INC2, 0);
            r.inc2 = op ? op->value : 0;
            CHECK(AaNcoRate(M()->soc->nco_ref_hz, &r) == 12288000u);
        }
    }

    /* Clocks on: NCO 1, SYNCGEN MCLK select = cluster 1 + 1, SYNCGEN and MCLK enable on cluster 1. */
    CHECK(AaMcaPlanClocksOn(&l, &plan) == 0 && plan.count == 4);
    CHECK(plan.ops[0].block == AA_BLOCK_NCO && plan.ops[0].unit == 1u && plan.ops[0].value == AA_NCO_CTRL_ENABLE);
    CHECK(plan.ops[1].unit == 1u && plan.ops[1].offset == AA_MCA_REG_SYNCGEN_MCLK_SEL && plan.ops[1].value == 2u);

    /* Arm / run / stop on the FE cluster only. */
    CHECK(AaMcaPlanTxArm(&l, &plan) == 0 && plan.count == 8 && plan.ops[6].value == 0x27107u);
    for (p = 0; p < plan.count; p++)
        CHECK(plan.ops[p].kind == AA_OP_DELAY_US || plan.ops[p].unit == 1u);
    CHECK(AaMcaPlanTxRun(&l, &plan) == 0 && plan.count == 1 && plan.ops[0].unit == 1u);
    CHECK(AaMcaPlanTxStop(&l, &plan) == 0 && plan.count == 1 && plan.ops[0].unit == 1u && plan.ops[0].value == 0u);

    /* Shutdown: FE clocks off, NCO 1 off, then both ports' data and clocks (4 ops each). */
    CHECK(AaMcaPlanTxShutdown(&l, &plan) == 0 && plan.count == 11);
    for (p = 0; p < 2u; p++) {
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL, 0);
        CHECK(op && op->value == 0u);
        op = Find(&plan, AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_CLOCK_SEL, 0);
        CHECK(op && op->value == 0u);
    }
    op = Find(&plan, AA_BLOCK_NCO, 1, AA_NCO_REG_CTRL, 0);
    CHECK(op && op->value == 0u);
}

/* The headphone plans are byte-identical to the single-port layout (hardware-proven). */
static void TestHeadphonePlansUnchanged(void)
{
    struct aa_link_config l;
    struct aa_plan plan;

    CHECK(AaMachineHeadphoneLink(M(), 48000u, &l) == 0 && l.be_port == 2u && l.be_port_mask == 0x4u);
    CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0 && plan.count == 22u);
    CHECK(plan.ops[4].unit == 2u && plan.ops[4].offset == AA_MCA_REG_PORT_DATA_SEL && plan.ops[4].value == 1u);
    CHECK(plan.ops[5].unit == 2u && plan.ops[5].offset == AA_MCA_REG_PORT_ENABLES);
    CHECK(plan.ops[6].unit == 2u && plan.ops[6].offset == AA_MCA_REG_PORT_CLOCK_SEL && plan.ops[6].value == 0x100u);
    CHECK(plan.ops[7].unit == 2u && plan.ops[7].offset == AA_MCA_REG_PORT_ENABLES && plan.ops[7].value == 0x6u);
    CHECK(AaMcaPlanTxShutdown(&l, &plan) == 0 && plan.count == 7u);
    CHECK(AaMcaPlanRxConfigure(&l, &plan) == 0);
    {
        const struct aa_op *op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_PORT, 0);
        CHECK(op && op->value == 0x4u);
    }
}

/* EXP2758 (live J313 reads at guest entry): the boot firmware leaves the speaker ports routed to cluster 1
 * (+0x600 PORT_ENABLES 0, +0x604 CLOCK_SEL 0x200, +0x608 DATA_SEL 0x4), NCO 1 running (CTRL 0x80300000) and
 * ADMAC channel 4 with CHAN_CTL 0x30000 and CARVEOUT 0x08000000.  The speaker plans, executed in the driver's
 * order (FSM_PREPARE: TxConfigure, ClocksOn; FSM_START: TxArm, channel setup, start, TxRun) on a register
 * model starting from that state: NCO 1 is disabled before its DIV write and enabled again at the end with
 * its other bits (0x300000) kept; the ports end at the cluster-1 selects with both enable groups set; and
 * CARVEOUT(4) holds block 1 (0x08000800) before TX_START is written (review track A item 10). */
#define FAKE_N 128u
struct fake_reg { uint8_t used, block, unit; uint32_t off, v; };
static struct fake_reg g_regs[FAKE_N];
static uint32_t *Reg(uint8_t block, uint8_t unit, uint32_t off)
{
    uint32_t i;
    for (i = 0; i < FAKE_N; i++)
        if (g_regs[i].used && g_regs[i].block == block && g_regs[i].unit == unit && g_regs[i].off == off)
            return &g_regs[i].v;
    for (i = 0; i < FAKE_N; i++)
        if (!g_regs[i].used) {
            g_regs[i].used = 1;
            g_regs[i].block = block;
            g_regs[i].unit = unit;
            g_regs[i].off = off;
            g_regs[i].v = 0;
            return &g_regs[i].v;
        }
    return NULL;
}

struct exp2758_trace {
    unsigned n, nco_off_at, nco_div_at, nco_on_at, tx_start_at;
    uint32_t carveout_at_tx_start;
};

static void Apply(const struct aa_plan *plan, struct exp2758_trace *tr)
{
    uint32_t i;
    for (i = 0; i < plan->count; i++, tr->n++) {
        const struct aa_op *op = &plan->ops[i];
        uint32_t *r;
        if (op->kind == AA_OP_DELAY_US) {
            uint32_t k;
            for (k = 0; k < FAKE_N; k++) /* the SERDES reset bit clears itself while the plan waits */
                if (g_regs[k].used && g_regs[k].block == AA_BLOCK_MCA_CLUSTER &&
                    g_regs[k].off == AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS)
                    g_regs[k].v &= ~AA_MCA_SERDES_RST;
            continue;
        }
        r = Reg(op->block, op->unit, op->offset);
        CHECK(r != NULL);
        if (!r)
            return;
        if (op->block == AA_BLOCK_NCO && op->unit == 1u && op->offset == AA_NCO_REG_CTRL && op->kind == AA_OP_MODIFY &&
            (op->mask & AA_NCO_CTRL_ENABLE)) {
            if (op->value & AA_NCO_CTRL_ENABLE)
                tr->nco_on_at = tr->n;
            else if (!tr->nco_off_at)
                tr->nco_off_at = tr->n;
        }
        if (op->block == AA_BLOCK_NCO && op->unit == 1u && op->offset == AA_NCO_REG_DIV && !tr->nco_div_at)
            tr->nco_div_at = tr->n;
        if (op->block == AA_BLOCK_ADMAC && op->offset == AA_ADMAC_REG_TX_START && (op->value & 0x4u)) {
            tr->tx_start_at = tr->n;
            tr->carveout_at_tx_start = *Reg(AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CARVEOUT(4u));
        }
        switch (op->kind) {
        case AA_OP_WRITE:
            *r = op->value;
            break;
        case AA_OP_MODIFY:
            *r = (*r & ~op->mask) | (op->value & op->mask);
            break;
        case AA_OP_EXPECT_CLEAR:
            CHECK((*r & op->mask) == 0); /* the firmware state must not trip a fail-closed check */
            break;
        case AA_OP_POLL_SET:
            *r |= op->mask; /* the hardware answers */
            break;
        default:
            CHECK(0);
        }
    }
}

static void TestFromFirmwareState(void)
{
    struct aa_spk_model sm;
    struct aa_link_config l;
    struct aa_plan plan;
    struct exp2758_trace tr;
    uint32_t p;

    memset(g_regs, 0, sizeof(g_regs));
    memset(&tr, 0, sizeof(tr));
    tr.n = 1; /* 0 = never */
    for (p = 0; p < 2u; p++) {
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES) = 0u;
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_CLOCK_SEL) = 0x200u;
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL) = 0x4u;
    }
    *Reg(AA_BLOCK_NCO, 1, AA_NCO_REG_CTRL) = 0x80300000u;
    *Reg(AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CHAN_CTL(4u)) = 0x30000u;
    *Reg(AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_CARVEOUT(4u)) = 0x08000000u;

    ModelAtPrepare(&sm);
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, AaSpkNext(&sm), &l) == 0);
    CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanClocksOn(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanTxArm(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaAdmacPlanChannelSetup(4u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, AaRtAdmacCarveoutBlock(AA_RT_SPEAKER), 0x4000u,
                                  &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaAdmacPlanStart(4u, 1u, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanTxRun(&l, &plan) == 0);
    Apply(&plan, &tr);

    CHECK(tr.nco_off_at && tr.nco_div_at && tr.nco_on_at);
    CHECK(tr.nco_off_at < tr.nco_div_at && tr.nco_div_at < tr.nco_on_at);
    CHECK(*Reg(AA_BLOCK_NCO, 1, AA_NCO_REG_CTRL) == 0x80300000u); /* enabled, 0x300000 kept */
    for (p = 0; p < 2u; p++) {
        CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL) == 0x4u);
        CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_CLOCK_SEL) == 0x200u);
        CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES) ==
              (AA_MCA_PORT_ENABLES_TX_DATA | AA_MCA_PORT_ENABLES_CLOCKS));
    }
    CHECK(tr.tx_start_at && tr.carveout_at_tx_start == 0x08000800u);
    /* the headphone NCO and port were never touched */
    CHECK(*Reg(AA_BLOCK_NCO, 0, AA_NCO_REG_CTRL) == 0u && *Reg(AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_DATA_SEL) == 0u);
}

/* Candidate (a), EXP2770: the headphone plans stay byte-identical (cluster 0, port 2): FNV-1a over every op of
 * every headphone MCA plan at 44.1 and 48 kHz and of the ADMAC setups of channels 0 and 3, pinned at d21165b56. */
#ifndef HP_PLANS_HASH
#define HP_PLANS_HASH 0xe856a9c9u /* the headphone plans at d21165b56 */
#endif
static uint32_t Fnv(uint32_t h, const struct aa_plan *plan)
{
    uint32_t i, k;
    for (i = 0; i < plan->count; i++) {
        const struct aa_op *o = &plan->ops[i];
        uint32_t w[6] = {o->kind, o->block, o->unit, o->offset, o->mask, o->value};
        for (k = 0; k < 6u; k++) {
            h ^= w[k];
            h *= 16777619u;
        }
    }
    return h ^ plan->count;
}

static uint32_t HeadphonePlansHash(void)
{
    static const uint32_t rates[2] = {44100u, 48000u};
    struct aa_link_config l;
    struct aa_plan plan;
    uint32_t h = 2166136261u, r;

    for (r = 0; r < 2u; r++) {
        CHECK(AaMachineHeadphoneLink(M(), rates[r], &l) == 0);
        CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanClocksOn(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanTxArm(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanTxRun(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanTxStop(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanTxShutdown(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanRxConfigure(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanRxArm(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanRxRun(&l, &plan) == 0); h = Fnv(h, &plan);
        CHECK(AaMcaPlanRxStop(&l, &plan) == 0); h = Fnv(h, &plan);
    }
    CHECK(AaAdmacPlanChannelSetup(0u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 0u, 0x4000u, &plan) == 0); h = Fnv(h, &plan);
    CHECK(AaAdmacPlanChannelSetup(3u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 0u, 0x4000u, &plan) == 0); h = Fnv(h, &plan);
    return h;
}

/* Candidate (a), EXP2770 analysis 2.3: the speaker plans write every register of cluster 1, its ports and the
 * DMA adapter in full (no MODIFY there), so firmware residue in bits a MODIFY keeps cannot survive.  Linux gets a
 * clean block from reset_control_reset(ps_audio_p) at probe, which also resets the headphone cluster and the
 * ADMAC; we cannot do that while the headphones run.  Seeded with residue in every kept bit. */
static void TestNoKeptBitsInCluster1(void)
{
    struct aa_spk_model sm;
    struct aa_link_config l;
    struct aa_plan plan;
    struct exp2758_trace tr;
    uint32_t p, i;
    int (*const tx[])(const struct aa_link_config *, struct aa_plan *) = {
        AaMcaPlanTxConfigure, AaMcaPlanClocksOn, AaMcaPlanTxArm, AaMcaPlanTxRun, AaMcaPlanTxStop, AaMcaPlanTxShutdown};

    ModelAtPrepare(&sm);
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, AaSpkNext(&sm), &l) == 0);
    /* no MODIFY on cluster 1, ports 0/1 or the switch in any speaker TX plan (the NCO keeps Linux's RMW) */
    for (i = 0; i < sizeof(tx) / sizeof(tx[0]); i++) {
        CHECK(tx[i](&l, &plan) == 0);
        for (p = 0; p < plan.count; p++)
            if (plan.ops[p].block == AA_BLOCK_MCA_CLUSTER || plan.ops[p].block == AA_BLOCK_MCA_SWITCH)
                CHECK(plan.ops[p].kind != AA_OP_MODIFY ||
                      plan.ops[p].offset == AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF); /* RX unused by this link */
    }
    /* firmware residue in every bit the old MODIFYs kept */
    memset(g_regs, 0, sizeof(g_regs));
    memset(&tr, 0, sizeof(tr));
    tr.n = 1;
    for (p = 0; p < 2u; p++) {
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES) = 0x1u;
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_CLOCK_SEL) = 0x200u;
        *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL) = 0x4u;
    }
    *Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF) = 0xfff88e00u; /* bits 9, 11, 15, 19..31 */
    *Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_STATUS) = 0x80000000u;
    *Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_SYNCGEN_STATUS) = 0x80000000u;
    *Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS) = 0x80000000u;
    *Reg(AA_BLOCK_NCO, 1, AA_NCO_REG_CTRL) = 0x80300000u;
    CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanClocksOn(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanTxArm(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanTxRun(&l, &plan) == 0);
    Apply(&plan, &tr);
    /* exactly Linux's values after its reset (residue gone): 8 slots, 32 bit, SYNC_SEL 2, UNK1..3 */
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF) == 0x27107u);
    for (p = 0; p < 2u; p++)
        CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES) ==
              (AA_MCA_PORT_ENABLES_TX_DATA | AA_MCA_PORT_ENABLES_CLOCKS));
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_STATUS) == AA_MCA_STATUS_MCLK_EN);
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_SYNCGEN_STATUS) == AA_MCA_SYNCGEN_EN);
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS) == AA_MCA_SERDES_EN);
    CHECK(*Reg(AA_BLOCK_NCO, 1, AA_NCO_REG_CTRL) == 0x80300000u); /* the NCO keeps its bits, as Linux */
    /* stop and shutdown leave nothing behind either */
    CHECK(AaMcaPlanTxStop(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(AaMcaPlanTxShutdown(&l, &plan) == 0);
    Apply(&plan, &tr);
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS) == 0u);
    CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_STATUS) == 0u && *Reg(AA_BLOCK_MCA_CLUSTER, 1, AA_MCA_REG_SYNCGEN_STATUS) == 0u);
    for (p = 0; p < 2u; p++)
        CHECK(*Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_ENABLES) == 0u &&
              *Reg(AA_BLOCK_MCA_CLUSTER, (uint8_t)p, AA_MCA_REG_PORT_DATA_SEL) == 0u);
    /* the headphone plans: byte-identical to d21165b56 */
    CHECK(HeadphonePlansHash() == HP_PLANS_HASH);
}

int main(void)
{
    if (getenv("AA_PRINT_HP_HASH"))
        printf("hp plans hash 0x%08x\n", (unsigned)HeadphonePlansHash());
    TestNoKeptBitsInCluster1();
    TestFromFirmwareState();
    TestRtSlots();
    TestCarveout();
    TestAdmacChannel();
    TestSpeakerLinkGrant();
    TestSpeakerTxPlans();
    TestHeadphonePlansUnchanged();
    if (g_failures) {
        fprintf(stderr, "apple_audio_spk_stream_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_spk_stream_test: ok\n");
    return 0;
}
