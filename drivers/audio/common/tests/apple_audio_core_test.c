/*
 * Host tests for the audio deterministic core, run against the j313 entry of
 * the generated machine table.  Expected values are the
 * reference sequences derived in docs/drivers/audio/DESIGN.md section 2
 * (Asahi mca.c / cs42l42.c behaviour, m1n1 MCA/NCO tools).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple_audio_codecs.h"
#include "apple_audio_hw.h"
#include "apple_audio_i2c.h"
#include "apple_audio_stream_fsm.h"
#include "speaker_protection.h"
#include "apple_audio_machine.h"
#include "apple_dart.h"
#include "speaker_supervisor.h"
#include "apple_audio_spk_link.h"

static int g_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                        \
        }                                                                        \
    } while (0)

#define NCO_FIN 900000000ull

static const struct aa_machine *M(void)
{
    return AaMachineFind("j313", 4);
}

static struct aa_link_config HeadphoneLink(uint32_t rate)
{
    struct aa_link_config l;
    memset(&l, 0, sizeof(l));
    if (AaMachineHeadphoneLink(M(), rate, &l))
        memset(&l, 0, sizeof(l));
    return l;
}

static const struct aa_op *Find(const struct aa_plan *plan, uint8_t block, uint8_t unit,
                                uint32_t offset, uint32_t nth)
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

static void TestMachineTable(void)
{
    const struct aa_machine *m = M();
    struct aa_link_config l;
    uint32_t i, j;

    CHECK(m != NULL && g_aa_machine_count >= 1u);
    CHECK(AaMachineFind("j31", 3) == NULL && AaMachineFind("j313x", 5) == NULL && AaMachineFind(NULL, 4) == NULL);
    CHECK(AaMachineFind("j313xx", 4) == m); /* length-bounded compare */
    for (i = 0; i < g_aa_machine_count; i++) {
        const struct aa_machine *x = g_aa_machines[i];
        CHECK(x->speakers_enabled == 0);
        CHECK(AaHpCodecOps(x->hp_codec.kind) != NULL && AaAmpOps(x->amps.kind) != NULL);
        CHECK((x->headphone.be_port_mask & x->speakers.be_port_mask) == 0);
        CHECK(x->protection && x->protection->amp_gain_step <= x->amps.amp_gain_cap_step);
        for (j = 0; j < AA_MMIO_COUNT; j++)
            CHECK(x->mmio[j].base && x->mmio[j].size && !(x->mmio[j].base & 0x3fffu));
        CHECK(AaMachineHeadphoneLink(x, 48000u, &l) == 0);
        CHECK(l.forbidden_port_mask == x->speakers.be_port_mask);
        CHECK(l.nco_channel == x->soc->nco_for_cluster[l.fe_cluster]);
    }
    /* j313 routing as recorded in config/j313-audio.json (Asahi DT). */
    CHECK(m->headphone.fe_cluster == 0 && m->headphone.be_port_mask == 0x4u);
    CHECK(m->speakers.be_port_mask == 0x3u && m->hp_codec.kind == AA_CODEC_CS42L83);
    CHECK(m->headphone.admac_tx_channel == 0 && m->headphone.admac_rx_channel == 3);
    CHECK(m->soc->nco_for_cluster[5] == 4 && m->soc->nco_ref_hz == NCO_FIN);
    CHECK(AaHpCodecOps(AA_CODEC_NONE) == NULL && AaAmpOps(AA_AMP_NONE) == NULL);
}

/* The driver's _CRS memory loop (device.c AaEvtPrepareHardware) over a descriptor list: 1 = the
 * device would start (every range accepted, the set complete), with the accepted role set. */
static int CrsParse(const struct aa_machine *m, const struct aa_mmio_desc *d, uint32_t n, uint32_t *seen_out)
{
    uint32_t i, seen = 0;

    for (i = 0; i < n; i++) {
        int role = AaMachineMemAccept(m, seen, d[i].base, d[i].size);
        if (role < 0)
            return 0;
        seen |= 1u << role;
    }
    if (seen_out)
        *seen_out = seen;
    return AaMachineMemSetOk(m, seen);
}

/* P1/P2: the _CRS memory contract.  The six required ranges plus any subset of the machine's
 * optional roles (amp I2C bus, SDZ guard page), each with its exact base and size, once, in any
 * order; everything else fails closed. */
static void TestOptionalMmio(void)
{
    const struct aa_machine *m = M();
    const struct aa_mmio_desc *amp = &m->mmio[AA_MMIO_AMP_I2C], *guard = &m->mmio[AA_MMIO_SDZ_GUARD];
    struct aa_mmio_desc d[AA_MMIO_MAX + 2];
    struct aa_machine no_opt;
    uint32_t i, j, seen;

    CHECK(AA_MMIO_AMP_I2C == AA_MMIO_COUNT && AA_MMIO_SDZ_GUARD == AA_MMIO_COUNT + 1 &&
          AA_MMIO_MAX == AA_MMIO_COUNT + 2);
    /* j313 carries both optional roles (config/j313-audio.json): a 16 KiB I2C block and the 4 KiB
     * guard page on a 16 KiB aligned base; no role overlaps another. */
    CHECK(amp->base && amp->size == 0x4000u && !(amp->base & 0x3fffu));
    CHECK(guard->base && guard->size == 0x1000u && !(guard->base & 0x3fffu));
    for (i = 0; i < AA_MMIO_MAX; i++)
        for (j = i + 1; j < AA_MMIO_MAX; j++)
            CHECK(m->mmio[i].base + m->mmio[i].size <= m->mmio[j].base ||
                  m->mmio[j].base + m->mmio[j].size <= m->mmio[i].base);

    for (i = 0; i < AA_MMIO_COUNT; i++)
        d[i] = m->mmio[i];
    /* 6 (default ACPI table, MUAUD004) */
    CHECK(CrsParse(m, d, AA_MMIO_COUNT, &seen) == 1 && seen == 0x3fu);
    /* 6 + amp (AmpBus) */
    d[6] = *amp;
    CHECK(CrsParse(m, d, 7, &seen) == 1 && seen == 0x7fu);
    /* 6 + both (SpeakerPrereq) */
    d[7] = *guard;
    CHECK(CrsParse(m, d, 8, &seen) == 1 && seen == 0xffu);
    /* 6 + guard */
    d[6] = *guard;
    CHECK(CrsParse(m, d, 7, &seen) == 1 && seen == 0xbfu);
    /* any order: optional first, required reversed */
    d[0] = *guard; d[1] = *amp;
    for (i = 0; i < AA_MMIO_COUNT; i++)
        d[2 + i] = m->mmio[AA_MMIO_COUNT - 1u - i];
    CHECK(CrsParse(m, d, 8, &seen) == 1 && seen == 0xffu);
    /* a duplicate (same range twice) */
    for (i = 0; i < AA_MMIO_COUNT; i++)
        d[i] = m->mmio[i];
    d[6] = *amp; d[7] = *amp;
    CHECK(CrsParse(m, d, 8, NULL) == 0);
    d[6] = m->mmio[AA_MMIO_ADMAC];
    CHECK(CrsParse(m, d, 7, NULL) == 0);
    CHECK(AaMachineMemAccept(m, 1u << AA_MMIO_SDZ_GUARD, guard->base, guard->size) == -1);
    /* a wrong base or size, on a required or an optional range */
    d[6] = *amp; d[6].base += 0x4000u;
    CHECK(CrsParse(m, d, 7, NULL) == 0);
    d[6] = *guard; d[6].size = 0x4000u;
    CHECK(CrsParse(m, d, 7, NULL) == 0);
    d[6] = *guard; d[6].base += 0x1000u;
    CHECK(CrsParse(m, d, 7, NULL) == 0);
    d[2].base += 0x4000u;
    CHECK(CrsParse(m, d, AA_MMIO_COUNT, NULL) == 0);
    d[2] = m->mmio[2]; d[2].size *= 2u;
    CHECK(CrsParse(m, d, AA_MMIO_COUNT, NULL) == 0);
    /* a required range missing (5 of 6, or 5 + an optional) */
    d[2] = m->mmio[2];
    CHECK(CrsParse(m, d, AA_MMIO_COUNT - 1u, NULL) == 0);
    d[5] = *amp;
    CHECK(CrsParse(m, d, AA_MMIO_COUNT, NULL) == 0);
    CHECK(AaMachineMemAccept(NULL, 0, m->mmio[0].base, m->mmio[0].size) == -1);
    CHECK(AaMachineMemAccept(m, 0, 0, 0) == -1);
    CHECK(AaMachineMemSetOk(NULL, 0x3fu) == 0 && AaMachineMemSetOk(m, 0x1ffu) == 0);

    /* A machine without optional roles: exactly six; neither optional range is accepted. */
    no_opt = *m;
    no_opt.mmio[AA_MMIO_AMP_I2C].base = no_opt.mmio[AA_MMIO_AMP_I2C].size = 0;
    no_opt.mmio[AA_MMIO_SDZ_GUARD].base = no_opt.mmio[AA_MMIO_SDZ_GUARD].size = 0;
    for (i = 0; i < AA_MMIO_COUNT; i++)
        d[i] = m->mmio[i];
    CHECK(CrsParse(&no_opt, d, AA_MMIO_COUNT, NULL) == 1);
    d[6] = *amp;
    CHECK(CrsParse(&no_opt, d, 7, NULL) == 0);
    d[6] = *guard;
    CHECK(CrsParse(&no_opt, d, 7, NULL) == 0);
    CHECK(AaMachineMemSetOk(&no_opt, 0x7fu) == 0 && AaMachineMemSetOk(&no_opt, 0xbfu) == 0);

    /* Every machine's optional entries are absent, or aligned as the generator requires. */
    for (i = 0; i < g_aa_machine_count; i++) {
        const struct aa_mmio_desc *o = &g_aa_machines[i]->mmio[AA_MMIO_AMP_I2C];
        const struct aa_mmio_desc *g = &g_aa_machines[i]->mmio[AA_MMIO_SDZ_GUARD];
        CHECK((o->base == 0 && o->size == 0) || (o->base && o->size && !(o->base & 0x3fffu) && !(o->size & 0x3fffu)));
        CHECK((g->base == 0 && g->size == 0) || (g->base && g->size == 0x1000u && !(g->base & 0x3fffu)));
    }
}

static void TestNco(void)
{
    static const uint32_t rates[] = {2822400u, 3072000u, 5644800u, 6144000u, 12288000u, 24576000u};
    struct aa_nco_regs r;
    size_t i;

    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint32_t back;
        CHECK(AaNcoCompute(NCO_FIN, rates[i], &r) == 0);
        back = AaNcoRate(NCO_FIN, &r);
        /* Integer rate recovery is exact to within 1 Hz. */
        CHECK(back + 1u >= rates[i] && back <= rates[i] + 1u);
        CHECK(r.inc1 < 0x80000000u && r.inc2 >= 0x80000000u);
    }
    /* 3.072 MHz from 900 MHz: div = 585, inc1 = 2*900e6 - 585*3072000 = 2880000. */
    CHECK(AaNcoCompute(NCO_FIN, 3072000u, &r) == 0);
    CHECK((r.div & 3u) == (585u & 3u));
    CHECK(r.inc1 == 2880000u);
    CHECK(r.inc2 == (uint32_t)(2880000u - 3072000u));
    /* Out of range: too fast (coarse < 2) and too slow (coarse >= 2050). */
    CHECK(AaNcoCompute(NCO_FIN, 300000000u, &r) != 0);
    CHECK(AaNcoCompute(NCO_FIN, 100000u, &r) != 0);
    CHECK(AaNcoCompute(NCO_FIN, 0u, &r) != 0);
}

static void TestMcaPlans(void)
{
    struct aa_link_config l = HeadphoneLink(48000);
    struct aa_plan plan;
    const struct aa_op *op;

    CHECK(AaMcaLinkValid(&l));
    CHECK(AaMcaNcoRate(&l) == 3072000u);
    CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0);

    /* Backend port 2 carries frontend cluster 0 TXA data and clocks. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_DATA_SEL, 0);
    CHECK(op && op->kind == AA_OP_WRITE && op->value == 0x1u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_CLOCK_SEL, 0);
    CHECK(op && op->value == 0x100u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 2, AA_MCA_REG_PORT_ENABLES, 1);
    CHECK(op && op->mask == 0x6u && op->value == 0x6u);

    /* TX SERDES conf: 2 slots, 32-bit, sync 1, UNK1..3 = 0x17101. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, 1);
    CHECK(op && op->kind == AA_OP_MODIFY && op->value == 0x17101u && op->mask == 0x771ffu);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART, 0);
    CHECK(op && op->value == 1u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 4u, 0);
    CHECK(op && op->value == 0xfffffffcu);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0xcu, 0);
    CHECK(op && op->value == 0xfffffffcu);

    /* DMA adapter A of cluster 0: nchans 2, tx/rx nchans field 2, no padding. */
    op = Find(&plan, AA_BLOCK_MCA_SWITCH, 0, 0x0u, 0);
    CHECK(op && op->value == 0x204040u);

    /* Frame sync 64 BCLK, 50 % duty; MCLK divider 1. */
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_REG_SYNCGEN_HI_PERIOD, 0);
    CHECK(op && op->value == 31u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_REG_SYNCGEN_LO_PERIOD, 0);
    CHECK(op && op->value == 31u);
    op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_REG_MCLK_CONF, 0);
    CHECK(op && op->value == 0x100u);

    /* NCO 0 programmed disabled, accumulator neutral. */
    op = Find(&plan, AA_BLOCK_NCO, 0, AA_NCO_REG_CTRL, 0);
    CHECK(op && op->kind == AA_OP_MODIFY && op->value == 0u);
    op = Find(&plan, AA_BLOCK_NCO, 0, AA_NCO_REG_INC1, 0);
    CHECK(op && op->value == 2880000u);
    op = Find(&plan, AA_BLOCK_NCO, 0, AA_NCO_REG_ACCINIT, 0);
    CHECK(op && op->value == 0x80000000u);

    CHECK(AaMcaPlanClocksOn(&l, &plan) == 0);
    CHECK(plan.count == 4);
    CHECK(plan.ops[0].block == AA_BLOCK_NCO && plan.ops[0].value == AA_NCO_CTRL_ENABLE);
    CHECK(plan.ops[1].offset == AA_MCA_REG_SYNCGEN_MCLK_SEL && plan.ops[1].value == 1u);

    CHECK(AaMcaPlanTxArm(&l, &plan) == 0);
    CHECK(plan.count == 8);
    CHECK(plan.ops[1].value == (7u << 16));
    CHECK(plan.ops[2].mask == 3u && plan.ops[2].value == 2u);
    CHECK(plan.ops[3].kind == AA_OP_DELAY_US && plan.ops[3].value == 50u);
    CHECK(plan.ops[4].kind == AA_OP_EXPECT_CLEAR && plan.ops[4].mask == 2u);
    CHECK(plan.ops[6].value == (1u << 16));
    CHECK(plan.ops[7].kind == AA_OP_DELAY_US && plan.ops[7].value == 100u);

    CHECK(AaMcaPlanTxRun(&l, &plan) == 0 && plan.count == 1 && plan.ops[0].value == 1u);
    CHECK(AaMcaPlanTxStop(&l, &plan) == 0 && plan.ops[0].mask == 1u && plan.ops[0].value == 0u);
    CHECK(AaMcaPlanTxShutdown(&l, &plan) == 0 && plan.count == 7);

    /* Speakers are muted by construction: ports 0 and 1 are refused. */
    l.be_port = 0;
    CHECK(AaMcaPlanTxConfigure(&l, &plan) != 0 && plan.count == 0);
    CHECK(AaMcaPlanClocksOn(&l, &plan) != 0);
    CHECK(AaMcaPlanTxRun(&l, &plan) != 0);
    l.be_port = 1;
    CHECK(AaMcaPlanTxArm(&l, &plan) != 0);

    /* Invalid links. */
    l = HeadphoneLink(48000);
    l.bclk_ratio = 48;
    CHECK(!AaMcaLinkValid(&l));
    l = HeadphoneLink(768000);
    CHECK(!AaMcaLinkValid(&l));

    CHECK(AaGpioPinOffset(181) == 0x2d4u);
    CHECK(AaGpioOutputValue(0x76a03u, 0) == 0x76a02u);
    CHECK(AaGpioOutputValue(0x76a02u, 1) == 0x76a03u);
}

static void TestCs42l83(void)
{
    struct aa_plan plan;
    const struct cs42l83_pll_row *row = Cs42l83FindPllRow(3072000u, 48000u);
    const struct aa_op *op;

    CHECK(row && row->pll_div_int == 0x3e && row->pll_div_frac == 0x800000u && row->mclk_int_hz == 12000000u);
    CHECK(Cs42l83FindPllRow(2822400u, 44100u) != NULL);
    CHECK(Cs42l83FindPllRow(3072000u, 44100u) == NULL);
    CHECK(Cs42l83FindPllRow(1234567u, 48000u) == NULL);

    CHECK(Cs42l83PlanPlaybackConfigure(3072000u, 48000u, 2u, 4u, &plan) == 0);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_ASP_RX_DAI0_CH2_AP_RES, 0);
    CHECK(op && op->value == 0x43u);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_SP_RX_CH_SEL, 0);
    CHECK(op && op->value == 0x4u);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_MCLK_CTL, 0);
    CHECK(op && op->value == 0u); /* 12 MHz MCLKint -> INTERNAL_FS 0 */
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_PLL_DIV_FRAC2, 0);
    CHECK(op && op->value == 0x80u);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_FSYNC_P_LOWER, 0);
    CHECK(op && op->value == 63u);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_FSYNC_PW_LOWER, 0);
    CHECK(op && op->value == 31u);
    op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_IN_ASRC_CLK, 0);
    CHECK(op && op->value == 0u);
    /* Configure never unmutes the headphone output. */
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_HP_CTL, 0) == NULL);

    CHECK(Cs42l83PlanPlaybackConfigure(3072000u, 48000u, 3u, 4u, &plan) != 0);
    CHECK(Cs42l83PlanPlaybackConfigure(3000000u, 48000u, 2u, 4u, &plan) != 0);

    CHECK(Cs42l83PlanInit(&plan) == 0 && plan.count == 4);
    CHECK(plan.ops[0].offset == CS42L83_PWR_CTL1 && plan.ops[0].mask == 0xfdu && plan.ops[0].value == 0xfcu);
    CHECK(plan.ops[1].offset == CS42L83_ASP_CLK_CFG && plan.ops[1].value == 0x03u);
    CHECK(plan.ops[2].offset == CS42L83_ASP_FRM_CFG && plan.ops[2].value == 0x0au);

    CHECK(Cs42l83PlanPlaybackUnmute(row, &plan) == 0);
    CHECK(plan.ops[0].offset == CS42L83_ASP_CLK_CFG && plan.ops[0].value == 0x20u);
    CHECK(plan.ops[1].offset == CS42L83_PWR_CTL1 && plan.ops[1].mask == 0x68u && plan.ops[1].value == 0u);
    CHECK(plan.ops[2].kind == AA_OP_DELAY_US && plan.ops[2].value == 20000u);
    CHECK(plan.ops[3].offset == CS42L83_PLL_CTL1 && plan.ops[3].value == 1u);
    CHECK(plan.ops[4].kind == AA_OP_POLL_SET && plan.ops[4].offset == CS42L83_PLL_LOCK_STATUS);
    CHECK(plan.ops[plan.count - 1].offset == CS42L83_HP_CTL && plan.ops[plan.count - 1].value == 0u);

    CHECK(Cs42l83PlanPlaybackMute(&plan) == 0);
    CHECK(plan.ops[0].offset == CS42L83_HP_CTL && plan.ops[0].value == 0x0cu);
    CHECK(plan.ops[plan.count - 3].offset == CS42L83_PLL_CTL1 && plan.ops[plan.count - 3].value == 0u);
    CHECK(plan.ops[plan.count - 2].offset == CS42L83_PWR_CTL1 && plan.ops[plan.count - 2].value == 0x68u);
    CHECK(plan.ops[plan.count - 1].offset == CS42L83_ASP_CLK_CFG && plan.ops[plan.count - 1].value == 0u);

    CHECK(Cs42l83DeviceId(0x42, 0xa8, 0x30) == CS42L83_CHIP_ID);
    CHECK(Cs42l83MixerVolumeReg(0) == 0 && Cs42l83MixerVolumeReg(-20) == 20u &&
          Cs42l83MixerVolumeReg(-200) == 0x3fu && Cs42l83MixerVolumeReg(5) == 0);
}

static void TestDart(void)
{
    const struct aa_machine *m = M();
    struct aa_plan plan;

    CHECK(AaDartPte(0x830004000ull) == (0x830004000ull | 0x000fff0000000000ull | 0x3ull));
    CHECK(AaDartPte(0x830002000ull) == 0); /* not 16 KiB aligned */
    CHECK(AaDartPte(0x10000000000ull) == 0); /* above bit 39 */
    CHECK(AaDartL1Entry(0x830008000ull) == 0x830008001ull);
    CHECK(AaDartL1Index(0x100000ull) == 0 && AaDartL2Index(0x100000ull) == 0x40u);
    CHECK(AaDartL1Index(0x2000000ull) == 1 && AaDartL2Index(0x2004000ull) == 1);

    CHECK(AaDartPlanStreamEnable(2, 0x830000000ull, &plan) == 0);
    CHECK(plan.ops[0].offset == 0xfcu && plan.ops[0].kind == AA_OP_MODIFY && plan.ops[0].mask == 4u &&
          plan.ops[0].value == 4u);
    CHECK(plan.ops[1].offset == 0x220u && plan.ops[1].value == (0x80000000u | 0x830000u));
    CHECK(plan.ops[2].offset == 0x224u && plan.ops[4].offset == 0x22cu && plan.ops[4].value == 0);
    CHECK(plan.ops[5].offset == 0x108u && plan.ops[5].value == 0x80u);
    CHECK(plan.ops[6].offset == 0x34u && plan.ops[6].value == 4u);
    CHECK(plan.ops[7].offset == 0x20u && plan.ops[7].value == 0x100000u);
    CHECK(plan.ops[plan.count - 1].kind == AA_OP_EXPECT_CLEAR && plan.ops[plan.count - 1].mask == 4u);
    {
        uint32_t i;
        for (i = 0; i < plan.count; i++) /* never bypass, never another stream's TCR/TTBR */
            CHECK(!(plan.ops[i].offset == 0x108u && (plan.ops[i].value & AA_DART_TCR_BYPASS_MASK)) &&
                  !(plan.ops[i].offset >= 0x100u && plan.ops[i].offset < 0x140u && plan.ops[i].offset != 0x108u) &&
                  !(plan.ops[i].offset >= 0x200u && plan.ops[i].offset < 0x300u &&
                    (plan.ops[i].offset < 0x220u || plan.ops[i].offset > 0x22cu)));
    }
    CHECK(AaDartPlanStreamEnable(2, 0x830002000ull, &plan) != 0);
    CHECK(AaDartPlanStreamEnable(16, 0x830000000ull, &plan) != 0);
    CHECK(AaDartPlanStreamDisable(2, &plan) == 0 && plan.ops[0].offset == 0x108u && plan.ops[0].value == 0);
    CHECK(AaDartPlanInvalidate(2, &plan) == 0 && plan.count == 4);
    CHECK(AaDartLocked(0x8000u) && !AaDartLocked(0x7fffu));

    /* DMA range: identity RAM, outside the alias backing, 16 KiB aligned. */
    CHECK(m->soc->dart_type == AA_DART_GEN1 && m->dma.dart_stream == 2);
    CHECK(AaDmaRangeAllowed(0x830000000ull, 0x8000, m->dma.ram_identity_base, m->dma.ram_identity_end,
                            m->dma.alias_pa, m->dma.alias_size));
    CHECK(!AaDmaRangeAllowed(0x8a0100000ull, 0x4000, m->dma.ram_identity_base, m->dma.ram_identity_end,
                             m->dma.alias_pa, m->dma.alias_size));
    CHECK(!AaDmaRangeAllowed(0x100000ull, 0x4000, m->dma.ram_identity_base, m->dma.ram_identity_end,
                             m->dma.alias_pa, m->dma.alias_size));
    CHECK(!AaDmaRangeAllowed(0x830001000ull, 0x4000, m->dma.ram_identity_base, m->dma.ram_identity_end,
                             m->dma.alias_pa, m->dma.alias_size));
    CHECK(!AaDmaRangeAllowed(0x9fffff000ull, 0x4000, m->dma.ram_identity_base, m->dma.ram_identity_end,
                             m->dma.alias_pa, m->dma.alias_size));
}

static void TestAdmac(void)
{
    struct aa_plan plan;
    uint32_t d[4];

    /* Headphone TX: channel 0, 32-bit words, 2-word frames, first 2 KiB block. */
    CHECK(AaAdmacPlanChannelSetup(0, 4, 2, 0, 0x8000u, &plan) == 0 && plan.count == 5);
    CHECK(plan.ops[0].offset == 0x8000u && plan.ops[0].value == 1u);
    CHECK(plan.ops[2].offset == 0x8050u && plan.ops[2].value == 0x08000000u);
    CHECK(plan.ops[3].offset == 0x8040u && plan.ops[3].value == 0x12u);
    CHECK(plan.ops[4].offset == 0x8054u && plan.ops[4].value == 0x00c00060u);
    CHECK(AaAdmacPlanChannelSetup(0, 3, 2, 0, 0x8000u, &plan) != 0);
    CHECK(AaAdmacPlanChannelSetup(0, 4, 2, 4, 0x2000u, &plan) != 0);
    CHECK(AaAdmacPlanStart(0, 1, &plan) == 0 && plan.count == 3);
    CHECK(plan.ops[0].offset == 0x8014u && plan.ops[1].offset == 0x8024u);
    CHECK(plan.ops[2].offset == AA_ADMAC_REG_TX_START && plan.ops[2].value == 1u);
    CHECK(AaAdmacPlanStart(3, 1, &plan) == 0 && plan.ops[2].offset == AA_ADMAC_REG_RX_START &&
          plan.ops[2].value == 2u);
    CHECK(AaAdmacPlanStop(8, &plan) == 0 && plan.ops[0].value == 0x10u);
    CHECK(AA_ADMAC_REG_DESC_WRITE(0) == 0x10000u && AA_ADMAC_REG_DESC_WRITE(3) == 0x14004u);
    CHECK(AaAdmacDescriptor(0x123456780ull, 0x1000, d) == 0);
    CHECK(d[0] == 0x23456780u && d[1] == 1u && d[2] == 0x1000u && d[3] == 0x10000u);
    CHECK(AaAdmacDescriptor(0x1000, 6, d) != 0);
}


/* ---- Apple I2C controller model for the transfer sequence (apple_audio_i2c.c) ----
 * Register semantics from Linux i2c-pasemi-core.c: SMSTA W1C with MRNE = RX FIFO not empty and MTE = TX FIFO
 * empty, CTL MRR/MTR flush the FIFOs (self-clearing), a TX word with STOP runs the transfer. */
struct fake_i2c {
    uint32_t ctl, smsta, imask;
    uint32_t rx[16], rx_n, rx_head;
    uint8_t dev[4];      /* bytes the device returns for a read */
    uint32_t dev_n;
    uint32_t end_bits;   /* extra SMSTA bits at the end of every transfer (e.g. TOM, MTN) */
    int no_xen;          /* the transfer never ends */
    int stuck_xip;       /* XIP never clears */
    uint64_t t_us;
    uint32_t resets;     /* CTL writes */
};

static uint32_t FakeRd(void *c, uint32_t off)
{
    struct fake_i2c *f = c;
    if (off == AA_I2C_REG_SMSTA)
        return f->smsta | (f->rx_n > f->rx_head ? AA_I2C_SMSTA_MRNE : 0) | AA_I2C_SMSTA_MTE |
               (f->stuck_xip ? AA_I2C_SMSTA_XIP : 0);
    if (off == AA_I2C_REG_MRXFIFO)
        return f->rx_n > f->rx_head ? f->rx[f->rx_head++] : AA_I2C_RX_EMPTY;
    if (off == AA_I2C_REG_CTL)
        return f->ctl;
    return 0;
}

static void FakeWr(void *c, uint32_t off, uint32_t v)
{
    struct fake_i2c *f = c;
    uint32_t i;
    if (off == AA_I2C_REG_CTL) {
        if (v & AA_I2C_CTL_MRR)
            f->rx_n = f->rx_head = 0;
        f->ctl = v & ~(AA_I2C_CTL_MRR | AA_I2C_CTL_MTR);
        f->resets++;
    } else if (off == AA_I2C_REG_SMSTA) {
        f->smsta &= ~v;
    } else if (off == AA_I2C_REG_IMASK) {
        f->imask = v;
    } else if (off == AA_I2C_REG_MTXFIFO && (v & AA_I2C_TX_STOP) && !f->no_xen) {
        f->smsta |= AA_I2C_SMSTA_XEN | f->end_bits;
        if (v & AA_I2C_TX_READ)
            for (i = 0; i < (v & 0xffu) && i < f->dev_n && f->rx_n < 16; i++)
                f->rx[f->rx_n++] = f->dev[i];
    }
}

static void FakeStall(void *c, uint32_t us) { ((struct fake_i2c *)c)->t_us += us; }
static uint64_t FakeNow(void *c) { return ((struct fake_i2c *)c)->t_us; }

static struct aa_i2c_bus FakeBus(struct fake_i2c *f)
{
    struct aa_i2c_bus b;
    memset(f, 0, sizeof(*f));
    b.ctx = f;
    b.rd = FakeRd;
    b.wr = FakeWr;
    b.stall_us = FakeStall;
    b.now_us = FakeNow;
    b.ctl = AaI2cCtlValue(24000000u, 100000u, 6u);
    return b;
}

/* Linux pasemi error handling (architect decision after H1s-2): TOM after a transfer is an error, and a
 * stale RX byte left by an earlier transfer is flushed by the clear step, never returned as data. */
static void TestI2cErrorHandling(void)
{
    struct fake_i2c f;
    struct aa_i2c_bus b;
    struct aa_i2c_info info;
    const uint8_t page[2] = {0x00, 0x10};
    uint8_t v = 0;

    /* Clean idle bus: a write succeeds without a reset. */
    b = FakeBus(&f);
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_OK && info.reset == 0 && f.resets == 0);
    CHECK(info.smsta_after & AA_I2C_SMSTA_XEN);

    /* A write that ends XEN + TOM fails (the former mask JMD/JAM/MTO/MTA/MTN reported success). */
    b = FakeBus(&f);
    f.end_bits = AA_I2C_SMSTA_TOM;
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_ERROR);
    CHECK((info.smsta_after & AA_I2C_SMSTA_TOM) && f.resets == 1); /* failed transfer resets, as before */

    /* A stale RX byte (0xEE, MRNE set) left by an earlier transfer: the clear step resets the controller,
     * which flushes the FIFO, and the read returns the device's byte. */
    b = FakeBus(&f);
    f.rx[f.rx_n++] = 0xeeu;
    f.dev[0] = 0x42;
    f.dev_n = 1;
    CHECK(AaI2cXferRead(&b, 0x48, 0x01, &v, 1, &info) == AA_I2CR_OK);
    CHECK(v == 0x42 && info.reset == 1 && (info.smsta_clear & AA_I2C_SMSTA_MRNE));

    /* An error bit left set from before (MTN) also resets before the next transfer. */
    b = FakeBus(&f);
    f.smsta = AA_I2C_SMSTA_MTN;
    f.dev[0] = 0xa8;
    f.dev_n = 1;
    CHECK(AaI2cXferRead(&b, 0x48, 0x02, &v, 1, &info) == AA_I2CR_OK && v == 0xa8 && info.reset == 1);

    /* NACK at the end: error. No XEN: timeout after the 100 ms bound. XIP stuck: STUCK, no TX word sent. */
    b = FakeBus(&f);
    f.end_bits = AA_I2C_SMSTA_MTN;
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_ERROR);
    b = FakeBus(&f);
    f.no_xen = 1;
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_TIMEOUT && info.wait_us >= AA_I2C_WAIT_US);
    b = FakeBus(&f);
    f.stuck_xip = 1;
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_STUCK);

    /* Fewer bytes than asked: RX_EMPTY (unchanged). Unconfigured controller: BADARG. */
    b = FakeBus(&f);
    f.dev_n = 0;
    CHECK(AaI2cXferRead(&b, 0x48, 0x01, &v, 1, &info) == AA_I2CR_RX_EMPTY);
    b = FakeBus(&f);
    b.ctl = 0;
    CHECK(AaI2cXferWrite(&b, 0x48, page, 2, &info) == AA_I2CR_BADARG);
}


/* EXP2739: the engine asks for PacketCount 1 (timer-driven) or 2 (event-driven); both must be laid out. */
static void TestRtLayout(void)
{
    uint32_t n = 9, b = 9, off = 9;
    const uint32_t win = 0x100000u; /* J313 window: 256 KiB slots */

    /* count 2: unchanged, own buffers */
    CHECK(AaRtChunkBytes(2u, 3840u, 8u, win, &n) == 3840u && n == 2u);
    AaRtDescriptor(2u, 1u, 3840u, 3840u, &b, &off);
    CHECK(b == 1u && off == 0u);
    /* count 1, 10 ms at 48 kHz: one buffer, two halves of 240 frames */
    CHECK(AaRtChunkBytes(1u, 3840u, 8u, win, &n) == 1920u && n == 1u);
    AaRtDescriptor(1u, 0u, 3840u, 1920u, &b, &off);
    CHECK(b == 0u && off == 0u);
    AaRtDescriptor(1u, 1u, 3840u, 1920u, &b, &off);
    CHECK(b == 0u && off == 1920u);
    /* count 1, 10 ms at 44.1 kHz (441 frames, odd): whole buffer twice */
    CHECK(AaRtChunkBytes(1u, 3528u, 8u, win, &n) == 3528u && n == 1u);
    AaRtDescriptor(1u, 1u, 3528u, 3528u, &b, &off);
    CHECK(b == 0u && off == 0u);
    /* invalid counts and packets */
    CHECK(AaRtChunkBytes(0u, 3840u, 8u, win, &n) == 0u && n == 0u);
    CHECK(AaRtChunkBytes(3u, 3840u, 8u, win, &n) == 0u && n == 0u);
    CHECK(AaRtChunkBytes(1u, 3841u, 8u, win, &n) == 0u);
    CHECK(AaRtChunkBytes(1u, 0x40008u, 8u, win, &n) == 0u); /* above the 256 KiB slot */
}

static void TestI2c(void)
{
    uint32_t w[8];
    const uint8_t page[2] = {0x00, 0x20}; /* CS42L83 page select 0x20 */
    const uint8_t hp[2] = {0x01, 0x0c};   /* HP_CTL (0x2001) <- mute A/B */

    /* CTL by controller revision (Linux i2c-pasemi-core.c pasemi_reset: MTR | MRR | UJM | clk_div, and
     * CTL_EN = BIT(11) when hw_rev = REG_REV >= 6).  EXP2691: J313 I2C3 REV 6, CTL 0x70f without EN
     * never ran a transfer (no XEN, 104 ms). */
    CHECK(AaI2cCtlValue(24000000u, 100000u, 6u) == (0x800u | 0x700u | 15u));
    CHECK(AaI2cCtlValue(24000000u, 100000u, 7u) == (0x800u | 0x700u | 15u));
    CHECK(AaI2cCtlValue(24000000u, 100000u, 5u) == (0x700u | 15u));
    CHECK(AaI2cCtlValue(24000000u, 100000u, 0u) == (0x700u | 15u));
    CHECK(AaI2cCtlValue(24000000u, 400000u, 6u) == (0x800u | 0x700u | 4u));
    CHECK(AaI2cCtlValue(24000000u, 1000000u, 6u) == 0u);
    CHECK(AaI2cEncodeWrite(CS42L83_I2C_ADDR, page, 2, w, 8) == 3u);
    CHECK(w[0] == 0x190u && w[1] == 0x00u && w[2] == (0x200u | 0x20u));
    CHECK(AaI2cEncodeWrite(CS42L83_I2C_ADDR, hp, 2, w, 8) == 3u && w[2] == 0x20cu);
    CHECK(AaI2cEncodeWrite(0x80, hp, 2, w, 8) == 0u);
    CHECK(AaI2cEncodeRegRead(0x34u, TAS2770_REG_LAT_INT0, 2, w, 8) == 4u);
    CHECK(w[0] == 0x168u && w[1] == 0x24u && w[2] == 0x169u && w[3] == 0x602u);
}

static void TestTasCaps(void)
{
    CHECK(Tas2770AmpGainReg(20, 10) == 10u && Tas2770AmpGainReg(3, 10) == 3u && Tas2770AmpGainReg(30, 40) == 0x14u);
    CHECK(Tas2770DvcRegForCentiDb(0) == 0u);
    CHECK(Tas2770DvcRegForCentiDb(-50) == 1u);
    CHECK(Tas2770DvcRegForCentiDb(-51) == 2u);    /* rounds toward more attenuation */
    CHECK(Tas2770DvcRegForCentiDb(-1179) == 24u); /* -12.0 dB */
    CHECK(Tas2770DvcRegForCentiDb(-20000) == 0xc8u);
}

/* ------------------------------------------------------------ protection -- */

#define MS(x) ((uint64_t)(x) * 10000ull)
#define BLOCK 4096u

static int16_t g_frames[BLOCK * 4];

static void FillSense(int16_t v, int16_t i)
{
    uint32_t f;
    for (f = 0; f < BLOCK; f++) {
        g_frames[f * 4 + 0] = i; /* L I */
        g_frames[f * 4 + 1] = v; /* L V */
        g_frames[f * 4 + 2] = i; /* R I */
        g_frames[f * 4 + 3] = v; /* R V */
    }
}

static uint64_t RunSeconds(struct sp_ctx *ctx, uint64_t now, double seconds, int32_t *last_gain)
{
    /* BLOCK frames at 48 kHz = 85.33 ms */
    uint64_t pt = (uint64_t)BLOCK * 10000000ull / 48000u;
    uint64_t n = (uint64_t)(seconds * 48000.0 / BLOCK);
    uint64_t k;
    for (k = 0; k < n && ctx->state != SP_STATE_FAULT; k++) {
        now += pt;
        *last_gain = SpProcessBlock(ctx, g_frames, BLOCK, 48000u, now);
    }
    return now;
}

static void TestProtection(void)
{
    struct sp_ctx ctx;
    int32_t gain = 0;
    uint64_t now = MS(1000);
    struct sp_model_params bad;

    CHECK(SpParamsChecksum(M()->protection) != 0);

    /* Boot: locked until a sense block has been processed. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0xc8u);
    SpPlayback(&ctx, 1, now);
    CHECK(ctx.state == SP_STATE_LOCKED && SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0xc8u);
    SpSense(&ctx, 1, now);
    CHECK(ctx.state == SP_STATE_LOCKED);

    /* Silence: model live, nominal gain, user volume passes through. */
    FillSense(0, 0);
    now = RunSeconds(&ctx, now, 1.0, &gain);
    CHECK(ctx.state == SP_STATE_PROTECTED && gain == 0);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), -600) == 12u);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0u);

    /* Watchdog: no sense block for > lock_timeout (200 ms) while playing -> locked; with the
     * driver's 50 ms timer the lock comes no later than Asahi's 250 ms. */
    CHECK(M()->protection->lock_timeout_ms == 200u);
    SpTick(&ctx, now + MS(200));
    CHECK(ctx.state == SP_STATE_PROTECTED);
    SpTick(&ctx, now + MS(201));
    CHECK(ctx.state == SP_STATE_LOCKED && ctx.lock_reason == SP_LOCK_TIMEOUT);
    SpTick(&ctx, now + MS(300));
    CHECK(ctx.state == SP_STATE_LOCKED && ctx.lock_reason == SP_LOCK_TIMEOUT);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0xc8u);
    /* Recovery restarts the model at the worst-case temperature (t_limit). */
    now += MS(300);
    gain = SpProcessBlock(&ctx, g_frames, BLOCK, 48000u, now);
    CHECK(ctx.state == SP_STATE_PROTECTED);
    CHECK(gain < 0); /* at t_limit the full reduction applies */
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) >= 24u);

    /* Sense stream stops: locked again, regardless of playback. */
    SpSense(&ctx, 0, now);
    CHECK(ctx.state == SP_STATE_LOCKED && ctx.lock_reason == SP_LOCK_NO_SENSE);

    /* Moderate continuous power (~0.92 W, steady-state coil ~110 degC) heats
     * the coil into the reduction window: the limit falls monotonically and
     * stays bounded; no fault. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    SpSense(&ctx, 1, now);
    SpPlayback(&ctx, 1, now);
    FillSense(4340, 4340);
    {
        int32_t prev = 0;
        int k;
        for (k = 0; k < 60; k++) {
            now = RunSeconds(&ctx, now, 5.0, &gain);
            CHECK(gain <= prev);
            prev = gain;
        }
    }
    CHECK(ctx.state == SP_STATE_PROTECTED);
    CHECK(gain < -300 && gain > -1179);
    CHECK(ctx.s[0].t_coil_ndeg > 100ll * SP_NDEG_PER_DEG && ctx.s[0].t_coil_ndeg < 120ll * SP_NDEG_PER_DEG);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == Tas2770DvcRegForCentiDb(gain));

    /* Overload (3.28 W: 0.25 FS on both sense channels). */
    FillSense(8192, 8192);
    /* Sustained overload ends in a latched fault (amps must be shut down). */
    now = RunSeconds(&ctx, now, 600.0, &gain);
    CHECK(ctx.state == SP_STATE_FAULT);
    CHECK(ctx.fault == SP_FAULT_COIL_OVERTEMP || ctx.fault == SP_FAULT_MAGNET_OVERTEMP);
    CHECK(SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0xffffffffu);
    SpSense(&ctx, 1, now);
    SpTick(&ctx, now);
    CHECK(ctx.state == SP_STATE_FAULT); /* latched */

    /* Negative average power = bad sense data -> fault. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    SpSense(&ctx, 1, now);
    FillSense(8192, -8192);
    (void)SpProcessBlock(&ctx, g_frames, BLOCK, 48000u, now + MS(85));
    CHECK(ctx.state == SP_STATE_FAULT && ctx.fault == SP_FAULT_NEGATIVE_POWER);

    /* Bad rate and bad block. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    SpSense(&ctx, 1, now);
    FillSense(0, 0);
    (void)SpProcessBlock(&ctx, g_frames, BLOCK, 0u, now);
    CHECK(ctx.state == SP_STATE_FAULT && ctx.fault == SP_FAULT_BAD_RATE);
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    SpSense(&ctx, 1, now);
    (void)SpProcessBlock(&ctx, NULL, BLOCK, 48000u, now);
    CHECK(ctx.fault == SP_FAULT_BAD_BLOCK);

    /* Amp latched interrupt. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    SpAmpFault(&ctx);
    CHECK(ctx.state == SP_STATE_FAULT && SpAmpDvcReg(&ctx, AaAmpOps(M()->amps.kind), 0) == 0xffffffffu);

    /* Invalid parameters fail closed. */
    bad = *M()->protection;
    bad.spk[1].vs_chan = bad.spk[1].is_chan;
    CHECK(SpInit(&ctx, &bad, 1) == SP_STATE_FAULT && ctx.fault == SP_FAULT_BAD_PARAMS);
    bad = *M()->protection;
    bad.amp_gain_step = 20u;
    CHECK(SpInit(&ctx, &bad, 1) == SP_STATE_FAULT);
    CHECK(SpInit(&ctx, NULL, 1) == SP_STATE_FAULT);

    /* Warm start (driver restart in the same boot) is worst case. */
    CHECK(SpInit(&ctx, M()->protection, 0) == SP_STATE_LOCKED);
    CHECK(ctx.s[0].t_coil_ndeg == 120ll * SP_NDEG_PER_DEG);
    SpSense(&ctx, 1, now);
    FillSense(0, 0);
    gain = SpProcessBlock(&ctx, g_frames, BLOCK, 48000u, now + MS(85));
    CHECK(gain <= -1179);
    /* Cooling across an idle gap releases the reduction. */
    gain = SpProcessBlock(&ctx, g_frames, BLOCK, 48000u, now + MS(85) + MS(600000));
    CHECK(gain == 0);
    CHECK(ctx.s[0].t_coil_ndeg < 60ll * SP_NDEG_PER_DEG);

    /* Cold start: just below the reduction window, no reduction. */
    CHECK(SpInit(&ctx, M()->protection, 1) == SP_STATE_LOCKED);
    CHECK(ctx.s[0].t_coil_ndeg == 99ll * SP_NDEG_PER_DEG);
}

/* ---------------------------------------------- synthetic-parameter properties */

static uint32_t g_lcg = 12345u;
static uint32_t Rand(void)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return g_lcg >> 8;
}

/*
 * Stage 3 (deviation from speakersafetyd, conservative): a gap in the sense data while the
 * amps were playing is lost data, not idle time - no cooling is credited for it.  Without
 * playback the same gap cools (sense keeps running in this design, so idle gaps exist).
 */
static void TestSenseGapWhilePlaying(void)
{
    struct sp_ctx play, idle, ctl, mid;
    uint64_t now = MS(1000), pt = MS(10), t0; /* the glue's 480-frame (10 ms) blocks */
    int32_t gain = 0;

    FillSense(6000, 6000); /* heat the coil */
    CHECK(SpInit(&play, M()->protection, 1) == SP_STATE_LOCKED);
    SpSense(&play, 1, now);
    SpPlayback(&play, 1, now);
    t0 = RunSeconds(&play, now, 3.0, &gain);
    idle = play;
    SpPlayback(&idle, 0, t0);         /* idle: playback stopped before the gap */
    mid = idle;
    ctl = play;                       /* control: the same block with no gap */
    FillSense(0, 0);
    (void)SpProcessBlock(&ctl, g_frames, 480u, 48000u, t0 + pt);
    (void)SpProcessBlock(&play, g_frames, 480u, 48000u, t0 + MS(200) + pt); /* 200 ms < lock timeout */
    (void)SpProcessBlock(&idle, g_frames, 480u, 48000u, t0 + MS(200) + pt);
    CHECK(play.s[0].t_coil_ndeg == ctl.s[0].t_coil_ndeg && play.s[0].t_magnet_ndeg == ctl.s[0].t_magnet_ndeg);
    CHECK(idle.s[0].t_coil_ndeg < ctl.s[0].t_coil_ndeg);  /* an idle gap still cools */
    /* Playback inside an otherwise idle gap: credit only for the part after it stopped
     * (gap cooling runs in 100 ms steps: 400 ms idle vs 350 ms after the stop). */
    ctl = mid;
    SpPlayback(&mid, 1, t0 + MS(10));
    SpPlayback(&mid, 0, t0 + MS(50));
    (void)SpProcessBlock(&mid, g_frames, 480u, 48000u, t0 + MS(400) + pt);
    (void)SpProcessBlock(&ctl, g_frames, 480u, 48000u, t0 + MS(400) + pt);  /* idle the whole gap */
    CHECK(mid.s[0].t_coil_ndeg > ctl.s[0].t_coil_ndeg);
    idle = play; /* reuse: the no-gap block of the playing context */
    CHECK(mid.s[0].t_coil_ndeg < idle.s[0].t_coil_ndeg);
    /* Still playing at the block: no credit at all, however long the gap below the timeout. */
    CHECK(play.playback_active && play.state != SP_STATE_FAULT);
}

/*
 * Cross-review finding 2: Step() multiplied delta by alpha in int64; the 100 ms gap step of the
 * coil (alpha 0.04 ~ 1.7e8 in Q32) overflowed once coil - magnet exceeded ~53.7 degC.  Property:
 * over the whole sub-latch range (coil up to 134 degC, magnet from ambient), an idle gap followed
 * by one silent block matches an exact double replay of the same backward-Euler steps within
 * 0.05 degC and is never cooler than it (the integer cooling step rounds toward less cooling).
 */
static double OracleStep(double t, double target, double alpha)
{
    return t + (target - t) * alpha;
}

static void TestCoolHighGap(void)
{
    const struct sp_model_params *p = M()->protection;
    const struct sp_speaker_params *sp = &p->spk[0];
    double amb = p->t_ambient_mdeg / 1000.0;
    double ga_c = 100.0 / ((double)sp->tau_coil_ms + 100.0), ga_m = 100.0 / ((double)sp->tau_magnet_ms + 100.0);
    double sa_c = 1000.0 / (48000.0 * sp->tau_coil_ms + 1000.0), sa_m = 1000.0 / (48000.0 * sp->tau_magnet_ms + 1000.0);
    uint64_t t0 = MS(1000), gap = MS(1000) + MS(10);
    int coil, mag, worst_ok = 1;
    double worst = 0.0;

    FillSense(0, 0);
    for (coil = 51; coil <= 134; coil++) {
        for (mag = 50; mag <= coil; mag += 3) {
            struct sp_ctx ctx;
            double c = coil, m = mag, got, steps;
            uint32_t i, f;
            CHECK(SpInit(&ctx, p, 1) == SP_STATE_LOCKED);
            SpSense(&ctx, 1, t0);
            ctx.last_block_ticks = t0;
            for (i = 0; i < p->speaker_count; i++) {
                ctx.s[i].t_coil_ndeg = (int64_t)coil * SP_NDEG_PER_DEG;
                ctx.s[i].t_magnet_ndeg = (int64_t)mag * SP_NDEG_PER_DEG;
                ctx.s[i].t_coil_hyst_ndeg = ctx.s[i].t_coil_ndeg;
                ctx.s[i].t_magnet_hyst_ndeg = ctx.s[i].t_magnet_ndeg;
            }
            (void)SpProcessBlock(&ctx, g_frames, 480u, 48000u, t0 + gap);
            /* Oracle: (gap - one block) / 100 ms cooling steps, then 480 silent samples. */
            for (steps = 0; steps < 10.0; steps++) {
                double nc = OracleStep(c, m, ga_c), nm = OracleStep(m, amb, ga_m);
                c = nc;
                m = nm;
            }
            for (f = 0; f < 480u; f++) {
                c = OracleStep(c, m, sa_c);
                m = OracleStep(m, amb, sa_m);
            }
            got = (double)ctx.s[0].t_coil_ndeg / 1e9;
            if (got - c > worst)
                worst = got - c;
            if (!(got >= c - 1e-6 && got - c < 0.05))
                worst_ok = 0;
        }
    }
    CHECK(worst_ok);
}

/*
 * Re-review N2: the per-sample heating alpha was floored, under-heating by up to delta/2^32 per
 * sample (the less-attenuating direction).  Property: under sustained high power from a cold coil
 * the integer coil and magnet are never cooler than an exact double replay, at every block.
 */
static void TestHeatingNeverCooler(void)
{
    const struct sp_model_params *p = M()->protection;
    const struct sp_speaker_params *sp = &p->spk[0];
    double a_c = 1000.0 / (48000.0 * sp->tau_coil_ms + 1000.0), a_m = 1000.0 / (48000.0 * sp->tau_magnet_ms + 1000.0);
    double amb = p->t_ambient_mdeg / 1000.0, c, m, p_w;
    int64_t scale = (int64_t)sp->vs_scale_milli * (int64_t)sp->is_scale_milli;
    struct sp_ctx ctx;
    uint64_t now = MS(1000);
    uint32_t b, f, ok = 1;
    int16_t v = 8000, i = 8000; /* ~3.1 W: a ~90 degC coil step, rounding error >> 1 ndeg per sample */

    CHECK(SpInit(&ctx, p, 1) == SP_STATE_LOCKED);
    SpSense(&ctx, 1, now);
    SpPlayback(&ctx, 1, now);
    c = (double)ctx.s[0].t_coil_ndeg / 1e9;
    m = (double)ctx.s[0].t_magnet_ndeg / 1e9;
    /* Power exactly as the integer model computes it (uW, truncated), so only alpha rounding differs. */
    p_w = (double)((((int64_t)v * (int64_t)i * scale) >> 30)) / 1e6;
    for (f = 0; f < 480u; f++) {
        g_frames[f * 4 + 0] = i;
        g_frames[f * 4 + 1] = v;
        g_frames[f * 4 + 2] = i;
        g_frames[f * 4 + 3] = v;
    }
    for (b = 0; b < 1500u && ctx.state != SP_STATE_FAULT; b++) {
        now += MS(10);
        (void)SpProcessBlock(&ctx, g_frames, 480u, 48000u, now);
        for (f = 0; f < 480u; f++) {
            double coil_t = m + p_w * sp->tr_coil_mdeg_per_w / 1000.0;
            double mag_t = amb + p_w * sp->tr_magnet_mdeg_per_w / 1000.0;
            c = c + (coil_t - c) * a_c;
            m = m + (mag_t - m) * a_m;
        }
        if (ctx.state == SP_STATE_FAULT)
            break; /* the over-temperature latch stops mid-block: no full-block comparison */
        if ((double)ctx.s[0].t_coil_ndeg / 1e9 < c - 1e-9 || (double)ctx.s[0].t_magnet_ndeg / 1e9 < m - 1e-9) {
            if (ok)
                fprintf(stderr, "N2 block %u coil int %.9f oracle %.9f magnet int %.9f oracle %.9f\n", b,
                        (double)ctx.s[0].t_coil_ndeg / 1e9, c, (double)ctx.s[0].t_magnet_ndeg / 1e9, m);
            ok = 0;
        }
    }
    CHECK(c > 130.0 && b > 100u); /* the ramp heats through the whole reduction window */
    CHECK(ok);
}

static void TestProtectionSyntheticProperties(void)
{
    /* One speaker, fast time constants, low limits: not a real speaker. */
    static const struct sp_model_params syn = {
        1u, 1u, 2u, 48000u,
        30000, 2000, 10000, /* ambient 30, hyst 2, window 10 degC */
        5u, 8u, -900, 200u,
        {
            {40000, 20000, 500, 5000, 70000, 5000, 6000, 2000, 10000, 0u, 1u},
            {0, 0, 0, 0, 0, 0, 0, 0, 0, 0u, 0u},
        },
    };
    static int16_t fr[1024 * 2];
    struct sp_ctx ctx;
    const struct aa_amp_ops *amp = AaAmpOps(AA_AMP_TAS2770);
    uint64_t now = MS(1000), pt = 1024ull * 10000000ull / 48000u;
    int32_t prev_gain = 0;
    int64_t prev_temp = 0;
    int run, b, f, faults = 0, protected_blocks = 0;

    for (run = 0; run < 40; run++) {
        int16_t level = (int16_t)(Rand() % 12000u);
        int32_t user_cdb = -(int32_t)(Rand() % 6000u);
        CHECK(SpInit(&ctx, &syn, (int)(Rand() & 1u)) == SP_STATE_LOCKED);
        CHECK(SpAmpDvcReg(&ctx, amp, user_cdb) == amp->dvc_lock_floor); /* locked before sense */
        SpSense(&ctx, 1, now);
        SpPlayback(&ctx, 1, now);
        prev_gain = 0;
        prev_temp = 0;
        for (b = 0; b < 300 && ctx.state != SP_STATE_FAULT; b++) {
            int32_t g;
            for (f = 0; f < 1024; f++) {
                fr[f * 2 + 0] = level;
                fr[f * 2 + 1] = level;
            }
            now += pt;
            g = SpProcessBlock(&ctx, fr, 1024u, 48000u, now);
            if (ctx.state == SP_STATE_FAULT)
                break;
            /* P1: gain is never positive and never below the -100 dB floor. */
            CHECK(g <= 0 && g >= -10000);
            /* P2: the limit is a non-increasing function of the hysteresis
             * temperature: while that temperature does not fall, the limit
             * never relaxes (1 cdB rounding slack).  Cooling may relax it. */
            {
                int64_t t = ctx.s[0].t_coil_hyst_ndeg > ctx.s[0].t_magnet_hyst_ndeg ? ctx.s[0].t_coil_hyst_ndeg
                                                                                    : ctx.s[0].t_magnet_hyst_ndeg;
                if (b > 0 && t >= prev_temp)
                    CHECK(g <= prev_gain + 1);
                prev_temp = t;
            }
            prev_gain = g;
            /* P3: the register is never less attenuating than the user's request
             * nor than the model's limit. */
            if (ctx.state == SP_STATE_PROTECTED) {
                uint32_t reg = SpAmpDvcReg(&ctx, amp, user_cdb);
                protected_blocks++;
                CHECK(reg >= amp->dvc_reg_for_cdb(user_cdb) && reg >= amp->dvc_reg_for_cdb(g));
                CHECK(reg <= amp->dvc_lock_floor);
            }
            /* P4: below the reduction window the limit is exactly 0. */
            if (ctx.s[0].t_coil_hyst_ndeg < 60ll * SP_NDEG_PER_DEG && ctx.s[0].t_magnet_hyst_ndeg < 60ll * SP_NDEG_PER_DEG)
                CHECK(g == 0);
        }
        if (ctx.state == SP_STATE_FAULT) {
            faults++;
            /* P5: a fault is latched and maps to "amplifier off". */
            CHECK(SpAmpDvcReg(&ctx, amp, 0) == 0xffffffffu);
            SpSense(&ctx, 1, now);
            SpTick(&ctx, now);
            CHECK(ctx.state == SP_STATE_FAULT);
        }
        /* P6: watchdog - 201 ms without a block while playing locks the volume. */
        if (ctx.state == SP_STATE_PROTECTED) {
            SpTick(&ctx, now + MS(201));
            CHECK(ctx.state == SP_STATE_LOCKED && SpAmpDvcReg(&ctx, amp, 0) == amp->dvc_lock_floor);
        }
    }
    CHECK(faults > 0 && protected_blocks > 0); /* both regimes exercised */

    /* P7: the machine cap is enforced by the backend and by the params check. */
    CHECK(amp->amp_gain_reg(20u, syn.amp_gain_cap_step) == 8u);
    {
        struct sp_model_params bad = syn;
        bad.amp_gain_step = 9u;
        CHECK(SpInit(&ctx, &bad, 1) == SP_STATE_FAULT);
    }
}

/* ---------------------------------------------------------- speaker path */

static const struct aa_op *FindAmp(const struct aa_plan *p, uint8_t amp, uint32_t reg)
{
    uint32_t i;
    for (i = 0; i < p->count; i++)
        if (p->ops[i].block == AA_BLOCK_AMP && p->ops[i].unit == amp && p->ops[i].offset == reg)
            return &p->ops[i];
    return NULL;
}

static struct aa_spk_act Act(uint8_t kind, uint8_t arg)
{
    struct aa_spk_act a;
    a.kind = kind;
    a.arg = arg;
    return a;
}

/* A volume code bounded by the build's stage ceiling (D8). */
static uint32_t Cl(uint32_t v)
{
    return v < Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB) ? Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB) : v;
}

static void TestSpeakerPath(void)
{
    const struct aa_machine *m = M();
    struct aa_amp_cfg left = {0, 2, 0, 20, 10, 48000}, right = {1, 6, 4, 20, 10, 48000};
    struct aa_plan plan;
    struct ss_ctx ss;
    const struct aa_op *op;
    uint64_t now = MS(5000), pt = (uint64_t)BLOCK * 10000000ull / 48000u;
    uint32_t i;

    /* Amp bring-up: J313 left/right per the DT (imon 0/4, vmon 2/6), capped gain. */
    CHECK(Tas2770PlanInit(&left, 0, &plan) == 0);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG3)) && op->value == 0x00u);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG5)) && op->value == 0x42u);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG6)) && op->value == 0x40u);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_PLAY_CFG0)) && op->value == 10u);
    /* D8 / F4: full-byte WRITEs where the reset default is known (Linux tas2770 reg_defaults: PWR_CTRL 0x0e,
     * PLAY_CFG0 0x10, TDM_CFG1 0x02, TDM_CFG2 0x0a): no read-back byte is written unjudged */
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG1)) && op->value == 0x03u && op->mask == 0xffu && op->kind == AA_OP_WRITE);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG2)) && op->value == 0x1eu && op->mask == 0xffu && op->kind == AA_OP_WRITE);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_PLAY_CFG0)) && op->mask == 0xffu && op->kind == AA_OP_WRITE);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_PWR_CTRL)) && op->mask == 0xffu && op->kind == AA_OP_WRITE &&
          op->value == TAS2770_PWR_CTRL_SHUTDOWN); /* sense powered: bits 3:2 clear */
    /* F6: 2 ms after SDZ high before the first transfer (Linux tas2770: 1-2 ms) */
    CHECK(plan.count > 1 && plan.ops[0].kind == AA_OP_DELAY_US && plan.ops[0].value >= 2000u);
    CHECK((op = FindAmp(&plan, 0, TAS2770_REG_TDM_CFG0)) && op->value == 0x06u);
    /* DT dai-tdm-idle-mode = "zero" for both speaker codecs (macaudio.c -> SND_SOC_DAI_TDM_IDLE_ZERO):
     * Linux tas2770_set_dai_tdm_idle sets TDM_CFG4 TX_KEEPER and clears TX_FILL (idle SDOUT slots driven 0) */
    CHECK(TAS2770_TDM_CFG4_TX_KEEPER == 0x20u && TAS2770_TDM_CFG4_TX_FILL == 0x10u);
    for (i = 0; i < 2u; i++) {
        CHECK(Tas2770PlanInit(i ? &right : &left, (uint8_t)i, &plan) == 0);
        CHECK((op = FindAmp(&plan, (uint8_t)i, TAS2770_REG_TDM_CFG4)) &&
              op->mask == (TAS2770_TDM_CFG4_TX_KEEPER | TAS2770_TDM_CFG4_TX_FILL) &&
              op->value == TAS2770_TDM_CFG4_TX_KEEPER);
    }
    CHECK(Tas2770PlanInit(&left, 0, &plan) == 0);
    for (i = 0; i < plan.count; i++)
        if (plan.ops[i].offset == TAS2770_REG_PWR_CTRL)
            CHECK(plan.ops[i].value == TAS2770_PWR_CTRL_SHUTDOWN); /* init never leaves shutdown */
    /* Stage 3: SpAmpDvcReg is the only writer of the digital volume; init does not touch it. */
    CHECK(FindAmp(&plan, 0, TAS2770_REG_PLAY_CFG2) == NULL);
    CHECK(Tas2770PlanInit(&right, 1, &plan) == 0);
    CHECK((op = FindAmp(&plan, 1, TAS2770_REG_TDM_CFG3)) && op->value == 0x11u);
    CHECK((op = FindAmp(&plan, 1, TAS2770_REG_TDM_CFG5)) && op->value == 0x46u);
    CHECK((op = FindAmp(&plan, 1, TAS2770_REG_TDM_CFG6)) && op->value == 0x44u);
    right.sample_rate = 96000;
    CHECK(Tas2770PlanInit(&right, 1, &plan) != 0);
    CHECK(Tas2770LatchedFault(0x01, 0) && Tas2770LatchedFault(0, 0x02) && !Tas2770LatchedFault(0x80, 0x01));

    /* Executor: the machine table's amp links produce the same init plans. */
    memset(&ss, 0, sizeof(ss));
    CHECK(SsPrepare(&ss, m, 1, 1, now) == 0 && ss.model.enabled && !ss.model.fault && ss.amp_count == 2);
    CHECK(ss.cfg[0].rx_slot == 0 && ss.cfg[0].vsense_slot == 2 && ss.cfg[0].isense_slot == 0);
    CHECK(ss.cfg[1].rx_slot == 1 && ss.cfg[1].vsense_slot == 6 && ss.cfg[1].isense_slot == 4);
    CHECK(SsAmpInitPlan(&ss, 1, &plan) == 0 && (op = FindAmp(&plan, 1, TAS2770_REG_TDM_CFG3)) && op->value == 0x11u);
    CHECK(SsAmpInitPlan(&ss, 2, &plan) != 0);
    /* AMP_DVC: both amps, value from SpAmpDvcReg; the floor even when asked to open while LOCKED. */
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 0), &plan) == 0 && plan.count == 2);
    CHECK(plan.ops[0].offset == TAS2770_REG_PLAY_CFG2 && plan.ops[0].value == 0xc8u && plan.ops[1].unit == 1);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 1), &plan) == 0 && plan.ops[0].value == 0xc8u);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_ACTIVE, 0), &plan) == 0 && plan.count == 2 &&
          plan.ops[0].value == TAS2770_PWR_CTRL_ACTIVE && plan.ops[0].kind == AA_OP_WRITE && plan.ops[0].mask == 0xffu);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_SHUTDOWN, 0), &plan) == 0 && plan.ops[1].value == TAS2770_PWR_CTRL_SHUTDOWN);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_SDZ_LOW, 0), &plan) != 0); /* not an amp action */
    CHECK(SsLeaseMs(&ss, Act(AA_SA_SDZ_RENEW, 3), ss.time_base) == 150u &&
          SsLeaseMs(&ss, Act(AA_SA_SDZ_RELEASE, 0), ss.time_base) == 250u);
    CHECK(SsLeaseMs(&ss, Act(AA_SA_SDZ_RENEW, 3), ss.time_base + MS(20)) == 130u); /* to the period boundary */
    /* D10 (supersedes review audio-p2-guard 11's 1 ms minimum): the lease is the time left to the model's expiry,
     * rounded down; less than 1 ms left = 0 = the command is not sent (the page protocol never sends 0). */
    CHECK(SsLeaseMs(&ss, Act(AA_SA_SDZ_RENEW, 1), ss.time_base + MS(49) + 5000u) == 0u);
    CHECK(SsLeaseMs(&ss, Act(AA_SA_SDZ_RENEW, 1), ss.time_base + MS(49)) == 1u);
    /* Sense mirror: PROTECTED counts as fresh only for a block after the last AMP_ACTIVE, with its age. */
    SsActionDone(&ss, Act(AA_SA_FSM_PREPARE, 0), 1, now, 0);
    SsActionDone(&ss, Act(AA_SA_SENSE_START, 0), 1, now, 0);
    FillSense(0, 0);
    now += pt;
    CHECK(SsSenseBlock(&ss, g_frames, BLOCK, 48000u, now, 1, now - pt).kind == SS_NO_EVENT); /* amps not active */
    CHECK(ss.prot.state == SP_STATE_PROTECTED);
    ss.model.sdz = 1; /* glue-level preconditions for ACTIVE are the model's business (spk model test) */
    ss.model.lease = 1;
    SsActionDone(&ss, Act(AA_SA_AMP_ACTIVE, 0), 1, now, 1);
    now += pt;
    CHECK(SsSenseBlock(&ss, g_frames, BLOCK, 48000u, now, 1, now - pt).kind == SS_NO_EVENT); /* before ACTIVE */
    now += pt;
    CHECK(SsSenseBlock(&ss, g_frames, BLOCK, 48000u, now, 2, now - pt).kind == SS_NO_EVENT); /* may straddle it */
    now += pt;
    {
        struct aa_spk_ev e = SsSenseBlock(&ss, g_frames, BLOCK, 48000u, now, 3, now - MS(120));
        CHECK(e.kind == AA_SE_SENSE_FRESH && e.arg == 2u); /* captured 120 ms ago = 2 timer periods */
    }
    CHECK(SsSetUserVolume(&ss, -2000).kind == AA_SE_USER_VOLUME);
    /* D8: every value below is bounded by the build's stage ceiling (floor by default, S = 60) */
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 1), &plan) == 0 && plan.ops[0].value == Cl(40u)); /* -20 dB */
    /* Finding 1: the held value is tracked; a limit or level move while open is reported. */
    ss.model.dvc = AA_DVC_OPEN;
    SsActionDone(&ss, Act(AA_SA_AMP_DVC, 1), 1, now, 3);
    CHECK(ss.held_dvc == Cl(40u) && SsLimitEvent(&ss).kind == SS_NO_EVENT);
    ss.prot.group_gain_cdb = -600; /* the coil heated: the limit is now -6 dB, more than the user's -20? no */
    CHECK(SsLimitEvent(&ss).kind == SS_NO_EVENT);  /* max(user -20 dB, limit -6 dB) = -20 dB: unchanged */
    ss.prot.group_gain_cdb = -2500;
    /* limit -25 dB now attenuates more: reported unless the ceiling already holds the amps lower */
    CHECK(SsLimitEvent(&ss).kind == (Cl(50u) != Cl(40u) ? AA_SE_LIMIT_CHANGED : SS_NO_EVENT));
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 1), &plan) == 0 && plan.ops[0].value == Cl(50u));
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 0), &plan) == 0 && plan.ops[0].value == 0xc8u);
    CHECK(SsTick(&ss, now + MS(300)).kind == AA_SE_SENSE_LOCKED); /* watchdog */
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 1), &plan) == 0 && plan.ops[0].value == 0xc8u);
    /* Latched amp fault: FAULT; an open request is refused, the floor is always writable
     * (finding 4: the I2C fallback when an SDZ drop failed). */
    CHECK(SsAmpLatched(&ss, 1, 0x01, 0).kind == AA_SE_PROT_FAULT && ss.prot.state == SP_STATE_FAULT);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 1), &plan) != 0);
    CHECK(SsAmpPlan(&ss, Act(AA_SA_AMP_DVC, 0), &plan) == 0 && plan.ops[0].value == 0xc8u);
    CHECK(SsAmpLatched(&ss, 1, 0x80, 0).kind == SS_NO_EVENT);
    /* Elapse: whole timer periods become the model's TIME. */
    {
        uint64_t t0 = ss.time_base;
        CHECK(SsElapse(&ss, t0 + MS(149)) == 2u && SsElapse(&ss, t0 + MS(150)) == 1u && SsElapse(&ss, t0) == 0u);
    }

    /* Switch off: model disabled, no fault. */
    memset(&ss, 0, sizeof(ss));
    CHECK(SsPrepare(&ss, m, 0, 1, now) == 0 && !ss.model.enabled && !ss.model.fault);
    CHECK(SsSenseBlock(&ss, g_frames, BLOCK, 48000u, now, 9, now).kind == SS_NO_EVENT);
    /* Missing protection -> fault latched at PrepareHardware when enabled. */
    {
        struct aa_machine bad = *m;
        bad.protection = NULL;
        memset(&ss, 0, sizeof(ss));
        CHECK(SsPrepare(&ss, &bad, 1, 1, now) == 0 && ss.model.fault && ss.prot.state == SP_STATE_FAULT);
        bad = *m;
        bad.amps.count = 1; /* protection lists two speakers */
        memset(&ss, 0, sizeof(ss));
        CHECK(SsPrepare(&ss, &bad, 1, 1, now) == 0 && ss.model.fault);
    }
}

static void TestJackAndFormats(void)
{
    const struct aa_machine *m = M();
    const struct aa_hp_codec_ops *c = AaHpCodecOps(m->hp_codec.kind);
    static const uint32_t rates[] = {44100u, 48000u}; /* the endpoint's format list (circuit.c) */
    struct aa_plan plan;
    const struct aa_op *op;
    uint32_t i;

    /* Tip sense, J313 ts-inv = 1 -> TIPSENSE inversion bit 0. */
    CHECK(m->hp_codec.ts_inv == 1u);
    CHECK(c->plan_jack_init(m->hp_codec.ts_inv, &plan) == 0 && plan.count == 5);
    CHECK((op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_MISC_DET_CTL, 0)) && op->mask == 0x18u && op->value == 0);
    CHECK((op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_MIC_DET_CTL1, 0)) && op->mask == 0xc0u && op->value == 0x80u);
    CHECK((op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_HS_CLAMP_DISABLE, 0)) && op->value == 1u);
    CHECK((op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_TSENSE_CTL, 0)) && op->mask == 0x80u && op->value == 0x80u);
    CHECK((op = Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_TIPSENSE_CTL, 0)) && op->mask == 0xe3u && op->value == 0xc2u);
    CHECK(c->plan_jack_init(0, &plan) == 0 && Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_TIPSENSE_CTL, 0)->value == 0xe2u);
    /* Plug status is two bits: both set = plugged, none = unplugged, else transition. */
    CHECK(c->jack_state(0x0c) == 1 && c->jack_state(0x00) == 0);
    CHECK(c->jack_state(0x04) == -1 && c->jack_state(0x08) == -1);
    CHECK(c->jack_state(0xf3) == 0 && c->jack_state(0xff) == 1); /* other bits ignored */
    CHECK(c->jack_status_reg == CS42L83_TSRS_PLUG_STATUS);

    /* Format negotiation: every advertised rate has a valid MCA link, an NCO
     * setting within 1 Hz, a codec PLL row and a complete codec plan. */
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        struct aa_link_config l;
        struct aa_nco_regs n;
        uint32_t sclk;
        CHECK(AaMachineHeadphoneLink(m, rates[i], &l) == 0);
        sclk = (uint32_t)l.bclk_ratio * rates[i];
        CHECK(AaNcoCompute(l.nco_fin_hz, sclk, &n) == 0);
        CHECK(AaNcoRate(l.nco_fin_hz, &n) + 1u >= sclk && AaNcoRate(l.nco_fin_hz, &n) <= sclk + 1u);
        CHECK(Cs42l83FindPllRow(sclk, rates[i]) != NULL);
        CHECK(c->plan_configure(sclk, rates[i], 2, 4, &plan) == 0);
        CHECK(c->plan_unmute(sclk, rates[i], &plan) == 0);
        CHECK(AaMcaPlanTxConfigure(&l, &plan) == 0);
    }
    /* Rates the endpoint does not advertise are refused somewhere in the chain. */
    {
        struct aa_link_config l;
        CHECK(AaMachineHeadphoneLink(m, 32000u, &l) != 0 || Cs42l83FindPllRow(64u * 32000u, 32000u) == NULL);
    }
}

static void TestHeadsetCapturePlans(void)
{
    struct aa_link_config l = HeadphoneLink(48000);
    struct aa_plan plan;
    const struct aa_op *op;
    uint32_t i;

    /* MCA RX on FE 0 / port 2: conf 2 slots 32-bit sync 1 + UNK1|UNK2|NO_DATA_FEEDBACK. */
    CHECK(AaMcaPlanRxConfigure(&l, &plan) == 0);
    CHECK((op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF, 0)) &&
          op->value == 0x1b101u && op->mask == 0x7f1ffu);
    CHECK((op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_PORT, 0)) && op->value == 0x4u);
    CHECK((op = Find(&plan, AA_BLOCK_MCA_CLUSTER, 0, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 4u, 0)) &&
          op->value == 0xfffffffcu);
    CHECK((op = Find(&plan, AA_BLOCK_MCA_SWITCH, 0, 0x4000u, 0)) && op->value == 0x204040u);
    CHECK(AaMcaPlanRxArm(&l, &plan) == 0 && plan.ops[2].offset == 0x400u && plan.ops[4].kind == AA_OP_EXPECT_CLEAR);
    CHECK(AaMcaPlanRxRun(&l, &plan) == 0 && plan.ops[0].offset == 0x400u && plan.ops[0].value == 1u);
    CHECK(AaMcaPlanRxStop(&l, &plan) == 0 && plan.ops[0].mask == 1u && plan.ops[0].value == 0u);
    l.be_port = 1;
    CHECK(AaMcaPlanRxConfigure(&l, &plan) != 0); /* speaker port refused */

    /* Codec capture: ASP TX ch2 high phase, 32-bit -> 0x4f; clock part shared; no ASP RX ops. */
    CHECK(Cs42l83PlanCaptureConfigure(3072000u, 48000u, 4u, &plan) == 0);
    CHECK(plan.ops[0].offset == CS42L83_ASP_TX_CH_AP_RES && plan.ops[0].value == 0x4fu && plan.ops[0].mask == 0xcfu);
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_PLL_DIV_INT, 0) != NULL);
    for (i = 0; i < plan.count; i++)
        CHECK(plan.ops[i].offset != CS42L83_ASP_RX_DAI0_EN && plan.ops[i].offset != CS42L83_SP_RX_CH_SEL);
    CHECK(Cs42l83PlanCapturePowerUp(&plan) == 0 && plan.count == 5);
    CHECK(plan.ops[1].offset == CS42L83_PWR_CTL1 && plan.ops[1].mask == 0x84u && plan.ops[1].value == 0);
    CHECK(plan.ops[4].offset == CS42L83_ASP_TX_CH_EN && plan.ops[4].value == 3u);
    CHECK(Cs42l83PlanCapturePowerDown(&plan) == 0 && plan.ops[2].value == 0x84u);
}

static void TestHeadsetTypeDetect(void)
{
    struct aa_plan plan;
    uint32_t i, bias_on = 0, auto_on = 0, delay = 0, poll = 0;

    /* No unmeasured default: ramp and timeout must come from the machine table. */
    CHECK(Cs42l83PlanHsTypeDetectStart(0, 100000u, &plan) != 0);
    CHECK(Cs42l83PlanHsTypeDetectStart(90000u, 0, &plan) != 0);
    CHECK(Cs42l83PlanHsTypeDetectStart(90000u, 100000u, &plan) == 0);
    for (i = 0; i < plan.count; i++) {
        const struct aa_op *o = &plan.ops[i];
        if (o->offset == CS42L83_MISC_DET_CTL && o->value == 0x07u) bias_on = i;
        if (o->offset == CS42L83_HSDET_CTL2 && o->value == 0xe3u) auto_on = i;
        if (o->kind == AA_OP_DELAY_US) delay = i;
        if (o->kind == AA_OP_POLL_SET) poll = i;
        /* Polled design: the auto-done interrupt is never unmasked. */
        if (o->offset == CS42L83_CODEC_INT_MASK) CHECK(o->value == 0x03u);
    }
    /* Sequence: bias grounded + manual first, 2.7 V, ramp wait, automatic, poll sticky done. */
    CHECK(plan.ops[3].offset == CS42L83_MISC_DET_CTL && plan.ops[3].value == 0x03u);
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_HSDET_CTL2, 0)->value == 0x23u);
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_DAC_CTL2, 0)->value == 0x87u);
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_HSBIAS_SC_AUTOCTL, 0)->value == 0x03u);
    CHECK(Find(&plan, AA_BLOCK_CODEC, 0, CS42L83_HS_BIAS_CTL, 0)->value == CS42L83_HSBIAS_RAMP_SLOW);
    CHECK(bias_on && bias_on < delay && delay < auto_on && auto_on < poll && poll == plan.count - 1);
    CHECK(plan.ops[delay].value == 90000u);
    CHECK(plan.ops[poll].offset == CS42L83_CODEC_STATUS && plan.ops[poll].mask == CS42L83_HSDET_AUTO_DONE &&
          plan.ops[poll].value == 100000u);
    CHECK(Cs42l83PlanHsTypeDetectFinish(&plan) == 0 && plan.count == 1 && plan.ops[0].value == 0xa3u);
    CHECK(Cs42l83PlanHsBiasOff(&plan) == 0 && plan.ops[0].value == 0x03u && plan.ops[0].mask == 0x07u);
    /* Decode: only CTIA/OMTP carry a mic; the type field is bits 1:0. */
    CHECK(Cs42l83HsTypeDecode(0xc0u) == CS42L83_HS_CTIA && Cs42l83HsTypeHasMic(CS42L83_HS_CTIA));
    CHECK(Cs42l83HsTypeDecode(0x41u) == CS42L83_HS_OMTP && Cs42l83HsTypeHasMic(CS42L83_HS_OMTP));
    CHECK(!Cs42l83HsTypeHasMic(Cs42l83HsTypeDecode(0x02u)) && !Cs42l83HsTypeHasMic(Cs42l83HsTypeDecode(0x03u)));
}

static void TestRtRing(void)
{
    const uint32_t win = 0x100000u, fb = 8u;
    uint64_t off = 0;
    uint32_t last = 0xdeadu, d, p, q;

    /* 1 MiB window -> 4 slots of 256 KiB (16 KiB multiple); render 0..1, capture 2..3 (speaker 4..5 after it). */
    CHECK(AaRtSlotBytes(win) == 0x40000u);
    CHECK(AaRtSlotBytes(0x10000u) == 0x4000u && AaRtSlotBytes(0x8000u) == 0);
    for (d = 0; d < AA_RT_DIRS; d++)
        for (p = 0; p < AA_RT_RING_PACKETS; p++) {
            CHECK(AaRtIovaOffset((enum aa_rt_dir)d, p, win, &off) == 0);
            CHECK(off == (uint64_t)(d * 2u + p) * 0x40000u);
            /* Slots never overlap: next slot starts at or after this one ends. */
            for (q = d * 2u + p + 1u; q < 4u; q++)
                CHECK(off + 0x40000u <= (uint64_t)q * 0x40000u);
        }
    CHECK(AaRtIovaOffset(AA_RT_CAPTURE, 2u, win, &off) != 0);
    CHECK(AaRtIovaOffset((enum aa_rt_dir)AA_RT_DIRS, 0u, win, &off) != 0); /* speaker = 2: apple_audio_spk_stream_test.c */

    /* Packet size: 10 ms at 48 kHz stereo 32-bit = 3840 B (not a 16 KiB multiple). */
    CHECK(AaRtPacketValid(3840u, fb, win));
    CHECK(AaRtPacketValid(3528u, fb, win));          /* 10 ms at 44.1 kHz */
    CHECK(!AaRtPacketValid(0, fb, win));
    CHECK(!AaRtPacketValid(3844u, fb, win));         /* not whole frames */
    CHECK(!AaRtPacketValid(0x40008u, fb, win));      /* larger than one slot */
    CHECK(AaRtPacketValid(0x40000u, fb, win));

    /* Positions and ring indices. */
    CHECK(AaRtPacketIndex(0) == 0 && AaRtPacketIndex(1) == 1 && AaRtPacketIndex(7) == 1);
    CHECK(AaRtPositionFrames(0, 3840u, fb) == 0);
    CHECK(AaRtPositionFrames(100, 3840u, fb) == 48000u); /* 100 x 10 ms = 1 s */
    CHECK(AaRtPositionFrames(3, 3528u, fb) == 3u * 441u);
    CHECK(AaRtPositionFrames(5, 3840u, 0) == 0);

    /* Capture: nothing captured -> no packet; else the last completed number. */
    CHECK(AaRtLastCapturePacket(0, &last) != 0 && last == 0xdeadu);
    CHECK(AaRtLastCapturePacket(1, &last) == 0 && last == 0);
    CHECK(AaRtLastCapturePacket(42, &last) == 0 && last == 41u);

    /* Packet start = completion - duration (10 MHz QPC: 480 frames @48 k = 100000 ticks). */
    CHECK(AaRtPacketStartQpc(1000000u, 3840u, fb, 48000u, 10000000u) == 900000u);
    CHECK(AaRtPacketStartQpc(1000000u, 3528u, fb, 44100u, 10000000u) == 900000u);
    CHECK(AaRtPacketStartQpc(50u, 3840u, fb, 48000u, 10000000u) == 0);   /* no underflow */
    CHECK(AaRtPacketStartQpc(777u, 3840u, fb, 0, 10000000u) == 777u);
}

/* Residue-based RT position (EXP2743 browser stutter: 26.67 ms chunk steps). */
static void TestRtResiduePosition(void)
{
    const uint32_t ck = 10240u; /* 1280 frames, the shared-engine chunk */
    struct aa_rt_pos_state st;
    struct aa_rt_pos_regs r;
    uint32_t path = 99u, i;
    uint64_t p;

    /* Ring occupancy (Linux admac_ring_noccupied_slots): slots, wrap, FULL/EMPTY, undecodable. */
    CHECK(AaAdmacRingOccupied(AA_ADMAC_RING_EMPTY) == 0);
    CHECK(AaAdmacRingOccupied(AA_ADMAC_RING_FULL | 0x22u) == 4);
    CHECK(AaAdmacRingOccupied(0x02u) == 2);                 /* wr 2, rd 0 */
    CHECK(AaAdmacRingOccupied(0x30u) == 1);                 /* wr 0, rd 3: slot wrap */
    CHECK(AaAdmacRingOccupied(0x11u) == -1);                /* equal slots, no flag */
    CHECK(AaAdmacRingOccupied(0x300u) == -1);               /* equal slots, both flags */

    /* Within the current descriptor: nothing pending, residue counts down. */
    AaRtPosReset(&st);
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY;
    r.res1 = r.res2 = ck; /* just loaded */
    CHECK(AaRtPositionBytes(&st, 10, ck, 2, &r, &path) == 10ull * ck && path == AA_RT_POS_RESIDUE);
    r.res1 = r.res2 = 5120u;
    CHECK(AaRtPositionBytes(&st, 10, ck, 2, &r, &path) == 10ull * ck + 5120u && path == AA_RT_POS_RESIDUE);
    r.res1 = 8u; r.res2 = 8u;
    CHECK(AaRtPositionBytes(&st, 10, ck, 2, &r, &path) == 11ull * ck - 8u);

    /* A completion not yet drained by the DPC (one report pending): the next descriptor is current. */
    r.ring1 = r.ring2 = 0x01u; /* wr 1, rd 0 */
    r.res1 = r.res2 = 4000u;
    CHECK(AaRtPositionBytes(&st, 10, ck, 2, &r, &path) == 12ull * ck - 4000u && path == AA_RT_POS_RESIDUE);
    /* The DPC drains it: same position from completed 11 and an empty ring. */
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY;
    r.res1 = r.res2 = 3000u;
    CHECK(AaRtPositionBytes(&st, 11, ck, 2, &r, &path) == 12ull * ck - 3000u && path == AA_RT_POS_RESIDUE);

    /* Race rule: residue went up between the reads -> a descriptor loaded in between; ring1 + 1 pending. */
    AaRtPosReset(&st);
    r.ring1 = AA_ADMAC_RING_EMPTY; r.res1 = 16u;   /* end of descriptor 20 */
    r.ring2 = 0x01u; r.res2 = ck - 64u;            /* descriptor 21 started, its report pending */
    CHECK(AaRtPositionBytes(&st, 20, ck, 2, &r, &path) == 21ull * ck + 64u && path == AA_RT_POS_RESIDUE);
    /* ring2 still shows the report as not yet posted: the +1 from the residue rise keeps the position right. */
    AaRtPosReset(&st);
    r.ring1 = AA_ADMAC_RING_EMPTY; r.res1 = 16u; r.ring2 = AA_ADMAC_RING_EMPTY; r.res2 = ck - 32u;
    CHECK(AaRtPositionBytes(&st, 20, ck, 2, &r, &path) == 21ull * ck + 32u && path == AA_RT_POS_RESIDUE);

    /* Range: residue above the chunk; position beyond the pushed descriptors; undecodable ring. */
    AaRtPosReset(&st);
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY; r.res1 = r.res2 = ck + 4u;
    CHECK(AaRtPositionBytes(&st, 5, ck, 2, &r, &path) == 5ull * ck && path == AA_RT_POS_REJ_RANGE);
    r.ring1 = r.ring2 = 0x02u; r.res1 = r.res2 = 100u; /* 2 pending + current = 3 > in_flight 2 */
    CHECK(AaRtPositionBytes(&st, 5, ck, 2, &r, &path) == 5ull * ck && path == AA_RT_POS_REJ_RANGE);
    r.ring1 = r.ring2 = 0x11u; r.res1 = r.res2 = 100u;
    CHECK(AaRtPositionBytes(&st, 5, ck, 2, &r, &path) == 5ull * ck && path == AA_RT_POS_REJ_RANGE);
    CHECK(st.rejects == 3 && st.back == 0 && !st.disabled);

    /* A residue read that goes backwards (wrong semantics, e.g. counting up): rejected, clamped to the last. */
    AaRtPosReset(&st);
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY; r.res1 = r.res2 = 1000u;
    p = AaRtPositionBytes(&st, 7, ck, 2, &r, &path);
    CHECK(p == 8ull * ck - 1000u && path == AA_RT_POS_RESIDUE);
    r.res1 = r.res2 = 2000u;
    CHECK(AaRtPositionBytes(&st, 7, ck, 2, &r, &path) == p && path == AA_RT_POS_REJ_BACK && st.back == 1);

    /* Fallback: AA_RT_POS_REJECT_LIMIT rejects disable the residue path; chunk steps after, never below the last. */
    for (i = st.rejects; i < AA_RT_POS_REJECT_LIMIT; i++)
        (void)AaRtPositionBytes(&st, 7, ck, 2, &r, &path);
    CHECK(st.disabled && st.rejects == AA_RT_POS_REJECT_LIMIT);
    r.res1 = r.res2 = 10u; /* a good value is no longer used */
    CHECK(AaRtPositionBytes(&st, 7, ck, 2, &r, &path) == p && path == AA_RT_POS_CHUNK);
    CHECK(AaRtPositionBytes(&st, 9, ck, 2, &r, &path) == 9ull * ck && path == AA_RT_POS_CHUNK);
    AaRtPosReset(&st);
    CHECK(!st.disabled && st.last_bytes == 0 && st.rejects == 0);

    /* No registers (stopped): chunk step, still clamped to the last residue position. */
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY; r.res1 = r.res2 = 100u;
    p = AaRtPositionBytes(&st, 3, ck, 2, &r, &path);
    CHECK(AaRtPositionBytes(&st, 3, ck, 2, NULL, &path) == p && path == AA_RT_POS_CHUNK);
    CHECK(AaRtPositionBytes(&st, 5, ck, 2, NULL, &path) == 5ull * ck);

    /* Pause -> Run restarts the DMA at the chunk boundary: held (not rejected) until the residue passes. */
    AaRtPosReset(&st);
    r.res1 = r.res2 = 4000u;
    p = AaRtPositionBytes(&st, 3, ck, 2, &r, &path);          /* 4 ck - 4000 */
    AaRtPosRestart(&st);
    r.res1 = r.res2 = ck;                                     /* descriptor 3 reloaded from its start */
    CHECK(AaRtPositionBytes(&st, 3, ck, 2, &r, &path) == p && path == AA_RT_POS_HOLD && st.rejects == 0);
    r.res1 = r.res2 = 3000u;
    CHECK(AaRtPositionBytes(&st, 3, ck, 2, &r, &path) == 4ull * ck - 3000u && path == AA_RT_POS_RESIDUE);
    r.res1 = r.res2 = 3500u;                                  /* hold ended: backwards is a reject again */
    CHECK(AaRtPositionBytes(&st, 3, ck, 2, &r, &path) == 4ull * ck - 3000u && path == AA_RT_POS_REJ_BACK);

    /* Large linear counts: no overflow, monotonic across many chunks of a cyclic 2-chunk buffer. */
    AaRtPosReset(&st);
    r.ring1 = r.ring2 = AA_ADMAC_RING_EMPTY;
    for (i = 0; i < 64u; i++) {
        uint64_t c = (1ull << 40) + i;
        r.res1 = r.res2 = ck - (i * 97u) % ck;
        p = AaRtPositionBytes(&st, c, ck, 2, &r, &path);
        CHECK(path == AA_RT_POS_RESIDUE && p == (c + 1u) * ck - r.res2);
    }
    CHECK(AaRtPositionBytes(NULL, 4, ck, 2, &r, &path) == 4ull * ck && path == AA_RT_POS_CHUNK);
}

static void TestLinkSharingPlans(void)
{
    struct aa_plan plan;
    const struct aa_hp_codec_ops *c = AaHpCodecOps(AA_CODEC_CS42L83);
    uint32_t i;

    /* Capture format touches only ASP TX (no PLL/clock registers). */
    CHECK(c && c->plan_capture_format(4u, &plan) == 0 && plan.count == 1);
    CHECK(plan.ops[0].offset == CS42L83_ASP_TX_CH_AP_RES && plan.ops[0].value == 0x4fu);
    CHECK(c->plan_capture_format(1u, &plan) != 0);
    /* HP mute toggles only the HP mute bits. */
    CHECK(c->plan_hp_mute(1, &plan) == 0 && plan.count == 1 && plan.ops[0].offset == CS42L83_HP_CTL &&
          plan.ops[0].mask == CS42L83_HP_CTL_MUTE_AB && plan.ops[0].value == CS42L83_HP_CTL_MUTE_AB);
    CHECK(c->plan_hp_mute(0, &plan) == 0 && plan.ops[0].value == 0);
    /* Capture power plans never touch the playback power bits. */
    CHECK(c->plan_capture_power_up(&plan) == 0);
    for (i = 0; i < plan.count; i++)
        if (plan.ops[i].offset == CS42L83_PWR_CTL1)
            CHECK((plan.ops[i].mask & CS42L83_PWR_PLAYBACK) == 0);
    CHECK(c->plan_capture_power_down(&plan) == 0);
    for (i = 0; i < plan.count; i++)
        if (plan.ops[i].offset == CS42L83_PWR_CTL1)
            CHECK((plan.ops[i].mask & CS42L83_PWR_PLAYBACK) == 0);
    /* Headset ops wired; mic only for CTIA/OMTP. */
    CHECK(c->hs_det_status_reg == CS42L83_HS_DET_STATUS);
    CHECK(c->hs_has_mic(0) && c->hs_has_mic(1) && !c->hs_has_mic(2) && !c->hs_has_mic(3));
    CHECK(c->plan_hs_detect_start(250000u, 500000u, &plan) == 0);
    CHECK(c->plan_hs_detect_finish(&plan) == 0 && c->plan_hs_bias_off(&plan) == 0);
    /* Machine timing is set (no code default) and bounded. */
    CHECK(g_aa_machines[0]->hp_codec.hsbias_ramp_ms > 0 && g_aa_machines[0]->hp_codec.hsbias_ramp_ms <= 1000u);
    CHECK(g_aa_machines[0]->hp_codec.hsdet_timeout_ms > 0);
}

static void TestHearingSafety(void)
{
    const struct aa_hp_codec_ops *c = AaHpCodecOps(AA_CODEC_CS42L83);
    const struct aa_machine *m = g_aa_machines[0];
    struct aa_plan plan;
    uint32_t i, writes = 0, delays = 0;
    int32_t prev = CS42L83_MIXER_MUTE_DB, db;

    /* 0x3f is the mixer mute code; -63 dB and below map to it. */
    CHECK(c->mixer_reg(CS42L83_MIXER_MUTE_DB) == 0x3fu && c->mixer_reg(-1000) == 0x3fu);
    CHECK(c->mixer_reg(0) == 0 && c->mixer_reg(5) == 0 && c->mixer_reg(-20) == 20u);

    /* Ceiling: machine value set, <= 0; target never above it, rounds toward attenuation. */
    CHECK(m->hp_codec.hp_max_db <= 0 && m->hp_codec.hp_max_db >= -63);
    CHECK(AaHpTargetDb(-2000, -20) == -20);
    CHECK(AaHpTargetDb(0, -20) == -20);          /* user 0 dB still capped */
    CHECK(AaHpTargetDb(5000, -20) == -20);
    CHECK(AaHpTargetDb(-2001, -20) == -21);      /* toward attenuation */
    CHECK(AaHpTargetDb(-3000, -20) == -30);
    CHECK(AaHpTargetDb(-1000, 6) == -10);        /* positive ceiling treated as 0 dB */
    CHECK(AaHpTargetDb(100, 6) == 0);

    /* Ramp mute -> -20 dB: monotonic up, never above target, ends exactly at it,
     * both channels per step, a delay between steps, fits one plan. */
    CHECK(c->plan_mixer_ramp(CS42L83_MIXER_MUTE_DB, -20, 3u, 2000u, &plan) == 0);
    for (i = 0; i < plan.count; i++) {
        const struct aa_op *o = &plan.ops[i];
        if (o->kind == AA_OP_DELAY_US) { delays++; CHECK(o->value == 2000u); continue; }
        CHECK(o->kind == AA_OP_WRITE);
        CHECK(o->offset == CS42L83_MIXER_CHA_VOL || o->offset == CS42L83_MIXER_CHB_VOL);
        db = -(int32_t)o->value;
        if (o->offset == CS42L83_MIXER_CHA_VOL) {
            CHECK(db > prev && db - prev <= 3 && db <= -20);
            CHECK(plan.ops[i + 1].offset == CS42L83_MIXER_CHB_VOL && plan.ops[i + 1].value == o->value);
            prev = db;
        }
        writes++;
    }
    CHECK(prev == -20 && plan.ops[plan.count - 1].value == 20u && delays == writes / 2u - 1u);
    /* First step is above mute by at most one step. */
    CHECK(plan.ops[0].value == 60u);
    /* Ramp down to mute (pause) and degenerate cases. */
    CHECK(c->plan_mixer_ramp(-20, CS42L83_MIXER_MUTE_DB, 63u, 0u, &plan) == 0 && plan.count == 2 &&
          plan.ops[0].value == 0x3fu);
    CHECK(c->plan_mixer_ramp(-20, -20, 3u, 2000u, &plan) == 0 && plan.count == 2 && plan.ops[0].value == 20u);
    CHECK(c->plan_mixer_ramp(-63, 1, 3u, 2000u, &plan) != 0);   /* gain above 0 dB refused */
    CHECK(c->plan_mixer_ramp(-63, -20, 0u, 2000u, &plan) != 0);
    /* Capacity (review audio-0160 #5): every target in -63..0 from mute builds, ends exactly
     * there, rises monotonically in steps of at most max(3, ceil(span/16)) dB. */
    {
        int32_t target;
        for (target = CS42L83_MIXER_MUTE_DB; target <= 0; target++) {
            int32_t last = CS42L83_MIXER_MUTE_DB, span = target - CS42L83_MIXER_MUTE_DB;
            int32_t maxstep = span > 48 ? (span + 15) / 16 : 3;
            uint32_t k;
            CHECK(c->plan_mixer_ramp(CS42L83_MIXER_MUTE_DB, target, 3u, 2000u, &plan) == 0);
            for (k = 0; k < plan.count; k++) {
                if (plan.ops[k].offset != CS42L83_MIXER_CHA_VOL)
                    continue;
                db = plan.ops[k].value == 0x3fu ? CS42L83_MIXER_MUTE_DB : -(int32_t)plan.ops[k].value;
                CHECK(db >= last && db - last <= maxstep && db <= target);
                last = db;
            }
            CHECK(last == target && plan.count <= AA_PLAN_MAX_OPS);
        }
        CHECK(c->plan_mixer_ramp(-63, 0, 1u, 2000u, &plan) == 0); /* widened, not refused */
    }
}

static void TestStreamDerivations(void)
{
    struct aa_link_config l;
    struct aa_plan plan;
    const struct aa_op *op;

    /* One frame-format source: link, ADMAC, codec agree with AA_HP_FRAME_BYTES. */
    CHECK(AA_HP_FRAME_BYTES == 8u);
    CHECK(AaMachineHeadphoneLink(g_aa_machines[0], 48000u, &l) == 0);
    CHECK(l.channels * (l.sample_width / 8u) == AA_HP_FRAME_BYTES);
    CHECK(l.slot_width >= l.sample_width || l.sample_width == 32u);
    /* ADMAC bus width/frame for 4-byte words x 2 and the FIFO limit reported to ACX. */
    CHECK(AaAdmacPlanChannelSetup(1u, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, 0, 0x4000u, &plan) == 0);
    CHECK((op = Find(&plan, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_BUS_WIDTH(1u), 0)) && op->value == (0x2u | 0x10u));
    CHECK((op = Find(&plan, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_FIFOCTL(1u), 0)) &&
          (op->value >> 16) == AaAdmacFifoBytes(AA_HP_CONTAINER_BYTES) && AaAdmacFifoBytes(4u) == 192u);
    /* Codec ASP slot size from the container: 32-bit -> width code 3. */
    CHECK(Cs42l83PlanCaptureFormat(AA_HP_CONTAINER_BYTES, &plan) == 0 && (plan.ops[0].value & 3u) == 3u);
    /* Resume after pause continues the packet sequence (no reset to packet 0). */
    CHECK(AaRtPacketIndex(3u) == 1u && AaRtPacketIndex(4u) == 0u);
    /* ADMAC descriptor length = packet size exactly (3840 B, not 16 KiB). */
    {
        uint32_t w[4];
        CHECK(AaAdmacDescriptor(0x100000u, 3840u, w) == 0 && w[2] == 3840u && w[3] == AA_ADMAC_DESC_NOTIFY);
        CHECK(AaAdmacDescriptor(0x100000u, 3842u, w) != 0);
    }
}

/* ---------------------------------------------------------- stream FSM -- */
static unsigned FsmKey(const struct aa_stream_fsm *f)
{
    return (((((unsigned)f->acx * 3u + f->power) * 3u + f->hw) * 2u + f->faulted) * 2u) + f->owned;
}
#define FSM_KEYS (3u * 3u * 3u * 2u * 2u)

/* Settles with every action succeeding (fail_mask bit n: n-th action fails);
 * checks the per-action invariants; returns the number of actions. */
static unsigned FsmSettle(struct aa_stream_fsm *f, unsigned fail_mask, uint32_t *seq)
{
    unsigned n = 0;
    uint32_t a;

    while ((a = AaFsmNextAction(f)) != 0) {
        int ok = !((fail_mask >> n) & 1u);
        CHECK(n < 4u);
        if (n >= 4u)
            break;
        if (seq)
            seq[n] = a;
        /* Edge preconditions. */
        if (a == AA_ACT_PREPARE)
            CHECK(f->hw == AA_HW_OFF && f->acx != AA_ACX_STOP && f->power != AA_PWR_DX);
        if (a == AA_ACT_START)  /* N1: never streams before the DMA interrupt is enabled */
            CHECK(f->hw == AA_HW_PREPARED && f->acx == AA_ACX_RUN && f->power == AA_PWR_D0 && !f->faulted);
        if (a == AA_ACT_STOP)
            CHECK(f->hw == AA_HW_STREAMING);
        if (a == AA_ACT_UNPREPARE)
            CHECK(f->hw == AA_HW_PREPARED);
        AaFsmActionDone(f, a, ok);
        n++;
    }
    /* Settled invariants. */
    CHECK(f->hw == AaFsmDesired(f));
    if (f->hw != AA_HW_OFF)
        CHECK(f->power != AA_PWR_DX && f->acx != AA_ACX_STOP);
    if (f->hw == AA_HW_STREAMING)
        CHECK(f->power == AA_PWR_D0 && f->acx == AA_ACX_RUN && !f->faulted);
    if (AaFsmHsDetectAllowed(f))
        CHECK(f->hw == AA_HW_OFF);
    return n;
}

static void TestStreamFsm(void)
{
    static unsigned char seen[FSM_KEYS];
    struct aa_stream_fsm queue[FSM_KEYS], f, g;
    unsigned head = 0, tail = 0, ev, fm, visited = 0;
    uint32_t seq[4];

    /* Exhaustive: BFS over every settled state reachable from init, every event,
     * every action-failure pattern; invariants checked inside FsmSettle. */
    AaFsmInit(&f);
    seen[FsmKey(&f)] = 1;
    queue[tail++] = f;
    while (head < tail) {
        struct aa_stream_fsm cur = queue[head++];
        visited++;
        for (ev = 0; ev < AA_EV_COUNT; ev++) {
            for (fm = 0; fm < 4u; fm++) {
                g = cur;
                if (AaFsmEvent(&g, (enum aa_stream_event)ev)) {
                    CHECK(memcmp(&g, &cur, sizeof(g)) == 0); /* refused: unchanged */
                    continue;
                }
                (void)FsmSettle(&g, fm, NULL);
                /* Teardown always reaches OFF from anywhere, failures or not. */
                {
                    struct aa_stream_fsm h = g;
                    CHECK(AaFsmEvent(&h, AA_EV_RELEASE) == 0);
                    (void)FsmSettle(&h, 0xfu, NULL);
                    CHECK(h.hw == AA_HW_OFF);
                    h = g;
                    CHECK(AaFsmEvent(&h, AA_EV_D0_EXIT) == 0);
                    (void)FsmSettle(&h, 0xfu, NULL);
                    CHECK(h.hw == AA_HW_OFF);
                }
                if (!seen[FsmKey(&g)]) {
                    seen[FsmKey(&g)] = 1;
                    queue[tail++] = g;
                }
            }
        }
    }
    /* Reachable settled states, counted by hand: unowned => STOP (3 power states);
     * owned: STOP x3, PAUSE x3 + faulted in D0/D0_NOIRQ x2, RUN x3 + faulted x2 = 16. */
    CHECK(visited == 16u);

    /* Ownership. */
    AaFsmInit(&f);
    CHECK(AaFsmEvent(&f, AA_EV_PREPARE) != 0);              /* no owner */
    CHECK(AaFsmEvent(&f, AA_EV_CREATE) == 0 && AaFsmEvent(&f, AA_EV_CREATE) != 0);

    /* Normal life + N1 resume order. */
    CHECK(AaFsmEvent(&f, AA_EV_D0_ENTRY) == 0 && FsmSettle(&f, 0, NULL) == 0);
    CHECK(AaFsmEvent(&f, AA_EV_POST_IRQ_ENABLED) == 0 && FsmSettle(&f, 0, NULL) == 0);
    CHECK(AaFsmEvent(&f, AA_EV_PREPARE) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_PREPARE);
    CHECK(AaFsmEvent(&f, AA_EV_RUN) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_START);
    /* N2: Run of a running stream does nothing. */
    CHECK(AaFsmEvent(&f, AA_EV_RUN) == 0 && FsmSettle(&f, 0, NULL) == 0 && f.hw == AA_HW_STREAMING);
    /* Sleep: stop before interrupts go, unprepare at D0Exit. */
    CHECK(AaFsmEvent(&f, AA_EV_PRE_IRQ_DISABLE) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_STOP);
    CHECK(AaFsmEvent(&f, AA_EV_D0_EXIT) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_UNPREPARE);
    CHECK(f.acx == AA_ACX_RUN); /* logical state kept for the ACX restore */
    /* N1: D0Entry prepares only; the stream starts after the interrupt is enabled. */
    CHECK(AaFsmEvent(&f, AA_EV_D0_ENTRY) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_PREPARE);
    CHECK(f.hw == AA_HW_PREPARED);
    CHECK(AaFsmEvent(&f, AA_EV_POST_IRQ_ENABLED) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_START);
    /* ACX restore Run after our restart: no second start. */
    CHECK(AaFsmEvent(&f, AA_EV_RUN) == 0 && FsmSettle(&f, 0, NULL) == 0);

    /* Fault: stop muted, stay stopped through power events, Run restarts. */
    CHECK(AaFsmEvent(&f, AA_EV_ADMAC_ERROR) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_STOP);
    CHECK(AaFsmEvent(&f, AA_EV_POST_IRQ_ENABLED) == 0 && FsmSettle(&f, 0, NULL) == 0 && f.hw == AA_HW_PREPARED);
    CHECK(AaFsmEvent(&f, AA_EV_PAUSE) == 0 && FsmSettle(&f, 0, NULL) == 0);
    CHECK(AaFsmEvent(&f, AA_EV_RUN) == 0 && FsmSettle(&f, 0, seq) == 1 && seq[0] == AA_ACT_START);
    /* Error while not streaming is ignored. */
    g = f;
    CHECK(AaFsmEvent(&g, AA_EV_PAUSE) == 0 && FsmSettle(&g, 0, NULL) == 1);
    CHECK(AaFsmEvent(&g, AA_EV_ADMAC_ERROR) == 0 && !g.faulted);

    /* Failure handling: START failing faults (no retry loop), PREPARE failing refuses. */
    g = f;
    CHECK(AaFsmEvent(&g, AA_EV_PAUSE) == 0 && FsmSettle(&g, 0, NULL) == 1);
    CHECK(AaFsmEvent(&g, AA_EV_RUN) == 0 && FsmSettle(&g, 1u, NULL) == 1 && g.faulted && g.hw == AA_HW_PREPARED);
    CHECK(AaFsmEvent(&g, AA_EV_RELEASE) == 0 && FsmSettle(&g, 0, NULL) == 1 && g.hw == AA_HW_OFF);
    CHECK(AaFsmEvent(&g, AA_EV_PREPARE) == 0 && FsmSettle(&g, 1u, NULL) == 1 && g.acx == AA_ACX_STOP && g.hw == AA_HW_OFF);

    /* A failed ACX Run is followed by PAUSE (glue rule): a power cycle must not start it. */
    g = f;
    CHECK(AaFsmEvent(&g, AA_EV_PAUSE) == 0 && FsmSettle(&g, 0, NULL) == 1);
    CHECK(AaFsmEvent(&g, AA_EV_RUN) == 0 && FsmSettle(&g, 1u, NULL) == 1 && g.faulted);
    CHECK(AaFsmEvent(&g, AA_EV_PAUSE) == 0 && FsmSettle(&g, 0, NULL) == 0);
    CHECK(AaFsmEvent(&g, AA_EV_PRE_IRQ_DISABLE) == 0 && FsmSettle(&g, 0, NULL) == 0);
    CHECK(AaFsmEvent(&g, AA_EV_D0_EXIT) == 0 && FsmSettle(&g, 0, NULL) == 1);
    CHECK(AaFsmEvent(&g, AA_EV_D0_ENTRY) == 0 && FsmSettle(&g, 0, NULL) == 1);
    CHECK(AaFsmEvent(&g, AA_EV_POST_IRQ_ENABLED) == 0 && FsmSettle(&g, 0, NULL) == 0 && g.hw == AA_HW_PREPARED);

    /* N5: headset detection only while capture is fully released. */
    g = f;
    CHECK(!AaFsmHsDetectAllowed(&g));
    CHECK(AaFsmEvent(&g, AA_EV_PAUSE) == 0 && FsmSettle(&g, 0, NULL) == 1 && !AaFsmHsDetectAllowed(&g));
    CHECK(AaFsmEvent(&g, AA_EV_RELEASE) == 0 && FsmSettle(&g, 0, NULL) == 1 && AaFsmHsDetectAllowed(&g));
    /* Cleanup without Release still tears down and frees the slot. */
    g = f;
    CHECK(AaFsmEvent(&g, AA_EV_CLEANUP) == 0 && FsmSettle(&g, 0, NULL) == 2 && g.hw == AA_HW_OFF && !g.owned);
    CHECK(AaFsmEvent(&g, AA_EV_CREATE) == 0);
}

/* Candidate (b), EXP2770: TDM_CFG2 already is Linux's value for this link and this data layout - pinned with the
 * citations.  RX_SCFG (bits 5:4) = 01 "Left": macaudio.c macaudio_set_speaker() sets the "ASI1 Sel" enum (tas2770.c
 * tas2770_ASI1_src_enum on TDM_CFG_REG2 bit 4: "I2C offset", "Left", "Right", "LeftRightDiv2") to "Left" for a
 * stereo TAS5770 machine, and macaudio_j313_cfg has stereo = true.  RXW (bits 3:2) = 32: tas2770_set_bitwidth()
 * gives RXW 32 for S32_LE, and mca.c mca_fe_hw_params() pads 32 - params_width = 0 for S32_LE - the pair (pad 0,
 * RXW 32) is Linux's S32_LE path, which is our layout (24 valid bits MSB-aligned in 32, adapter pad 0); Linux's
 * S24_LE pair (pad 8, RXW 24) expects 24 bits LSB-aligned, which Windows does not deliver.  RXS = 32 (set_tdm_slot,
 * slot width 32). */
static void TestTdmCfg2IsLinux(void)
{
    struct aa_spk_model sm;
    struct aa_spk_ev e;
    struct aa_link_config l;
    struct aa_amp_cfg cfg = {0, 2, 0, 10, 10, 48000};
    struct aa_plan plan;
    static const uint8_t evs[][2] = {{AA_SE_PREPARE_HW, 3u}, {AA_SE_D0_ENTRY, 0}, {AA_SE_POST_IRQ, 0},
                                     {AA_SE_CREATE, 0}, {AA_SE_PREPARE, 0}};
    uint32_t i, n = 0;

    AaSpkInit(&sm);
    for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
        e.kind = evs[i][0];
        e.arg = evs[i][1];
        CHECK(AaSpkEvent(&sm, &e) == 0);
    }
    CHECK(AaMachineSpeakerLink(g_aa_machines[0], 48000u, &sm, AaSpkNext(&sm), &l) == 0);
    CHECK(l.sample_width == 32u && l.slot_width == 32u); /* adapter pad 32 - 32 = 0: Linux's S32_LE */
    CHECK(Tas2770PlanInit(&cfg, 0, &plan) == 0);
    for (i = 0; i < plan.count; i++) {
        const struct aa_op *op = &plan.ops[i];
        if (op->kind != AA_OP_DELAY_US && op->offset == TAS2770_REG_TDM_CFG2) {
            n++;
            CHECK(op->kind == AA_OP_WRITE && op->value == (0x10u /* RX_SCFG Left */ | 0x0cu /* RXW_32BITS */ |
                                                             0x02u /* RXS_32BITS */));
        }
    }
    CHECK(n == 1u);
}

int main(void)
{
    TestTdmCfg2IsLinux();
    TestMachineTable();
    TestOptionalMmio();
    TestNco();
    TestMcaPlans();
    TestCs42l83();
    TestDart();
    TestAdmac();
    TestI2c();
    TestRtLayout();
    TestI2cErrorHandling();
    TestTasCaps();
    TestProtection();
    TestSenseGapWhilePlaying();
    TestCoolHighGap();
    TestHeatingNeverCooler();
    TestProtectionSyntheticProperties();
    TestSpeakerPath();
    TestJackAndFormats();
    TestHeadsetCapturePlans();
    TestHeadsetTypeDetect();
    TestRtRing();
    TestRtResiduePosition();
    TestLinkSharingPlans();
    TestHearingSafety();
    TestStreamDerivations();
    TestStreamFsm();
    if (g_failures) {
        fprintf(stderr, "apple_audio_core_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_core_test: ok\n");
    return 0;
}
