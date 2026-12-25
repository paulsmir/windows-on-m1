/*
 * Host tests for the receipts package after EXP2770 (FIRST_SOUND_EXP2770_ANALYSIS.md section 5): the SpkLinkRcpt
 * entry layout for j313 (addresses of section 5.1), the plan echo (the written columns equal what the executed
 * plans wrote: last WRITE wins, MODIFY masks merge), and the SpkPcmRcpt analysis of fetched words.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"
#include "apple_audio_spk_rcpt.h"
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

static void SpeakerLink(struct aa_link_config *l)
{
    struct aa_spk_model sm;
    struct aa_spk_ev e;
    static const uint8_t ev[] = {AA_SE_D0_ENTRY, AA_SE_POST_IRQ, AA_SE_CREATE, AA_SE_PREPARE};
    unsigned i;

    AaSpkInit(&sm);
    e.kind = AA_SE_PREPARE_HW;
    e.arg = 3u;
    (void)AaSpkEvent(&sm, &e);
    for (i = 0; i < sizeof(ev); i++) {
        e.kind = ev[i];
        e.arg = 0;
        (void)AaSpkEvent(&sm, &e);
    }
    memset(l, 0, sizeof(*l));
    CHECK(AaMachineSpeakerLink(M(), 48000u, &sm, AaSpkNext(&sm), l) == 0);
}

static void TestLayout(void)
{
    static struct aa_spk_link_rcpt r;
    struct aa_slr_src src[AA_SLR_N];
    uint32_t i;

    CHECK(AA_SLR_VERSION == 2u && AA_SLR_N == 61u && sizeof(struct aa_slr_entry) == 16u && sizeof(r) == 40u + 61u * 16u);
    CHECK(AaSlrLayout(M(), 4u, &r, src) == 0);
    CHECK(r.version == AA_SLR_VERSION && r.count == AA_SLR_N);
    CHECK(r.e[AA_SLR_FE_STATUS].addr == 0x38404000u && r.e[AA_SLR_FE_MCLK_CONF].addr == 0x38404004u);
    CHECK(r.e[AA_SLR_FE_SYNCGEN_STATUS].addr == 0x38404100u && r.e[AA_SLR_FE_SYNCGEN_MCLK_SEL].addr == 0x38404104u);
    CHECK(r.e[AA_SLR_FE_SYNCGEN_HI].addr == 0x38404108u && r.e[AA_SLR_FE_SYNCGEN_LO].addr == 0x3840410cu);
    CHECK(r.e[AA_SLR_FE_TX_STATUS].addr == 0x38404300u && r.e[AA_SLR_FE_TX_CONF].addr == 0x38404304u);
    CHECK(r.e[AA_SLR_FE_TX_BITSTART].addr == 0x38404308u && r.e[AA_SLR_FE_TX_MASK0].addr == 0x3840430cu);
    CHECK(r.e[AA_SLR_FE_TX_MASK3].addr == 0x38404318u && r.e[AA_SLR_FE_RX_CONF].addr == 0x38404408u);
    CHECK(r.e[AA_SLR_FE_RX_BITSTART].addr == 0x3840440cu && r.e[AA_SLR_FE_INTMASK].addr == 0x38404704u);
    CHECK(r.e[AA_SLR_P0_ENABLES].addr == 0x38400600u && r.e[AA_SLR_P0_DATA_SEL].addr == 0x38400608u);
    CHECK(r.e[AA_SLR_P1_ENABLES].addr == 0x38404600u && r.e[AA_SLR_HP_ENABLES].addr == 0x38408600u);
    CHECK(r.e[AA_SLR_SW_FE_A].addr == 0x38308000u && r.e[AA_SLR_SW_FE_B].addr == 0x3830c000u &&
          r.e[AA_SLR_SW_HP_A].addr == 0x38300000u);
    CHECK(r.e[AA_SLR_NCO_CTRL].addr == 0x3b048000u && r.e[AA_SLR_NCO_ACCINIT].addr == 0x3b048010u);
    CHECK(r.e[AA_SLR_AD_TX_SRAM].addr == 0x38200094u && r.e[AA_SLR_AD_RX_SRAM].addr == 0x38200098u);
    CHECK(r.e[AA_SLR_AD_CHAN_CTL].addr == 0x38208800u && r.e[AA_SLR_AD_INTSTATUS].addr == 0x38208814u);
    CHECK(r.e[AA_SLR_AD_INTMASK].addr == 0x38208824u && r.e[AA_SLR_AD_BUS_WIDTH].addr == 0x38208840u);
    CHECK(r.e[AA_SLR_AD_CARVEOUT].addr == 0x38208850u && r.e[AA_SLR_AD_FIFOCTL].addr == 0x38208854u);
    CHECK(r.e[AA_SLR_AD_RESIDUE].addr == 0x38208864u && r.e[AA_SLR_AD_REPORT_RING].addr == 0x38208874u);
    CHECK(r.e[AA_SLR_AD_GLOBAL_INTSTATE].addr == 0x38200054u);
    CHECK(r.e[AA_SLR_DART_ENABLED].addr == 0x350040fcu && r.e[AA_SLR_DART_TCR].addr == 0x35004108u);
    CHECK(r.e[AA_SLR_DART_TTBR0].addr == 0x35004220u && r.e[AA_SLR_DART_CONFIG].addr == 0x35004060u);
    CHECK(r.e[AA_SLR_PTE0_LO].addr == 0x200000u && r.e[AA_SLR_PTE0_HI].addr == 0x200000u &&
          r.e[AA_SLR_PTE1_LO].addr == 0x240000u);
    CHECK(src[AA_SLR_PTE1_HI].kind == AA_SLR_K_PTE_HI && src[AA_SLR_PTE1_HI].index == 1u);
    /* EXP2772: the second 16 KiB page of slot 4 (a one-packet buffer of 20480 B spans two pages) and NCO 0's
     * control word beside NCO 1's (bits 20-21) */
    CHECK(r.e[AA_SLR_PTE0B_LO].addr == 0x204000u && r.e[AA_SLR_PTE0B_HI].addr == 0x204000u);
    CHECK(src[AA_SLR_PTE0B_LO].kind == AA_SLR_K_PTE_LO && src[AA_SLR_PTE0B_HI].kind == AA_SLR_K_PTE_HI);
    CHECK(r.e[AA_SLR_NCO0_CTRL].addr == 0x3b044000u && src[AA_SLR_NCO0_CTRL].kind == AA_SLR_K_MMIO);
    CHECK(src[AA_SLR_DESC1_LEN].kind == AA_SLR_K_DESC && src[AA_SLR_DESC1_LEN].index == 3u);
    for (i = 0; i < AA_SLR_N; i++) {
        CHECK(r.e[i].written == 0 && r.e[i].mask == 0 && r.e[i].read == AA_SLR_NOT_READ);
        if (src[i].kind == AA_SLR_K_MMIO)
            CHECK(src[i].offset + 4u <= M()->mmio[src[i].role].size && (src[i].offset & 3u) == 0); /* inside the mapping */
    }
    CHECK(AaSlrLayout(NULL, 4u, &r, src) != 0);
}

static void TestEcho(void)
{
    static struct aa_spk_link_rcpt r;
    struct aa_slr_src src[AA_SLR_N];
    struct aa_link_config l, hp;
    struct aa_plan p;

    SpeakerLink(&l);
    CHECK(AaSlrLayout(M(), 4u, &r, src) == 0);
    CHECK(AaMcaPlanTxConfigure(&l, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaMcaPlanClocksOn(&l, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaMcaPlanTxArm(&l, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaAdmacPlanChannelSetup(4u, 4u, 2u, 1u, 0x4000u, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaAdmacPlanStart(4u, 1u, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaMcaPlanTxRun(&l, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(AaDartPlanStreamEnable(2u, 0x818004000ull, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(r.echoes == 7u);
    /* the speaker FE, as section 5.1 lists it */
    CHECK(r.e[AA_SLR_FE_TX_CONF].written == 0x27107u && r.e[AA_SLR_FE_TX_CONF].mask == 0x775ffu);
    CHECK(r.e[AA_SLR_FE_TX_STATUS].written == 0x1u && r.e[AA_SLR_FE_TX_STATUS].mask == 0x3u);
    CHECK(r.e[AA_SLR_FE_TX_BITSTART].written == 1u && r.e[AA_SLR_FE_TX_BITSTART].mask == 0xffffffffu);
    CHECK(r.e[AA_SLR_FE_TX_MASK0].written == 0xffffffffu && r.e[AA_SLR_FE_TX_MASK1].written == 0xfffffffcu);
    CHECK(r.e[AA_SLR_FE_TX_MASK2].written == 0xffffffffu && r.e[AA_SLR_FE_TX_MASK3].written == 0xffffff00u);
    CHECK(r.e[AA_SLR_FE_RX_CONF].written == 0u && r.e[AA_SLR_FE_RX_CONF].mask == AA_MCA_CONF_BCLK_POL);
    CHECK(r.e[AA_SLR_FE_RX_BITSTART].written == 1u);
    CHECK(r.e[AA_SLR_FE_SYNCGEN_HI].written == 127u && r.e[AA_SLR_FE_SYNCGEN_LO].written == 127u);
    CHECK(r.e[AA_SLR_FE_MCLK_CONF].written == 0x100u && r.e[AA_SLR_FE_SYNCGEN_MCLK_SEL].written == 2u);
    CHECK(r.e[AA_SLR_FE_SYNCGEN_STATUS].written == 1u && r.e[AA_SLR_FE_SYNCGEN_STATUS].mask == 1u);
    CHECK(r.e[AA_SLR_FE_STATUS].written == 1u && r.e[AA_SLR_FE_STATUS].mask == 1u);
    CHECK(r.e[AA_SLR_FE_INTSTATE].mask == 0 && r.e[AA_SLR_FE_INTMASK].mask == 0);
    /* both speaker ports, not the headphone port */
    CHECK(r.e[AA_SLR_P0_ENABLES].written == 0xeu && r.e[AA_SLR_P0_ENABLES].mask == 0xeu);
    CHECK(r.e[AA_SLR_P0_CLOCK_SEL].written == 0x200u && r.e[AA_SLR_P0_DATA_SEL].written == 0x4u);
    CHECK(r.e[AA_SLR_P1_ENABLES].written == 0xeu && r.e[AA_SLR_P1_CLOCK_SEL].written == 0x200u &&
          r.e[AA_SLR_P1_DATA_SEL].written == 0x4u);
    CHECK(r.e[AA_SLR_HP_ENABLES].mask == 0 && r.e[AA_SLR_HP_DATA_SEL].mask == 0);
    CHECK(r.e[AA_SLR_SW_FE_A].written == 0x204040u && r.e[AA_SLR_SW_FE_B].mask == 0 && r.e[AA_SLR_SW_HP_A].mask == 0);
    /* NCO 1 at 12.288 MHz, enabled by ClocksOn */
    CHECK(r.e[AA_SLR_NCO_CTRL].written == 0x80000000u && r.e[AA_SLR_NCO_CTRL].mask == 0x80000000u);
    CHECK(r.e[AA_SLR_NCO_DIV].written == 0x45eu && r.e[AA_SLR_NCO_INC1].written == 0x005ad200u &&
          r.e[AA_SLR_NCO_INC2].written == 0xff9f5200u && r.e[AA_SLR_NCO_ACCINIT].written == 0x80000000u);
    /* ADMAC channel 4, TX SRAM block 1 */
    CHECK(r.e[AA_SLR_AD_CHAN_CTL].written == 0u && r.e[AA_SLR_AD_CHAN_CTL].mask == 0xffffffffu);
    CHECK(r.e[AA_SLR_AD_CARVEOUT].written == 0x08000800u && r.e[AA_SLR_AD_FIFOCTL].written == 0x00c00060u);
    CHECK(r.e[AA_SLR_AD_BUS_WIDTH].written == 0x12u && r.e[AA_SLR_AD_BUS_WIDTH].mask == 0xffu);
    CHECK(r.e[AA_SLR_AD_INTSTATUS].written == 0x41u && r.e[AA_SLR_AD_INTMASK].written == 0x41u);
    CHECK(r.e[AA_SLR_AD_TX_SRAM].mask == 0 && r.e[AA_SLR_AD_RESIDUE].mask == 0);
    /* DART stream 2 */
    CHECK(r.e[AA_SLR_DART_ENABLED].written == 0x4u && r.e[AA_SLR_DART_ENABLED].mask == 0x4u);
    CHECK(r.e[AA_SLR_DART_TCR].written == 0x80u && r.e[AA_SLR_DART_TTBR0].written == (0x80000000u | (0x818004000ull >> 12)));
    /* a later DART disable overwrites (last write wins) */
    CHECK(AaDartPlanStreamDisable(2u, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(r.e[AA_SLR_DART_TCR].written == 0u && r.e[AA_SLR_DART_TTBR0].written == 0u);
    /* a headphone plan lands in the contrast entries only */
    CHECK(AaMachineHeadphoneLink(M(), 48000u, &hp) == 0 && AaMcaPlanTxConfigure(&hp, &p) == 0);
    AaSlrEcho(&r, src, &p);
    CHECK(r.e[AA_SLR_HP_DATA_SEL].written == 0x1u && r.e[AA_SLR_HP_CLOCK_SEL].written == 0x100u &&
          r.e[AA_SLR_SW_HP_A].written == 0x204040u);
    CHECK(r.e[AA_SLR_P0_DATA_SEL].written == 0x4u && r.e[AA_SLR_FE_TX_CONF].written == 0x27107u);
    /* words outside a plan */
    AaSlrEchoWord(&r, AA_SLR_DESC0_IOVA, 0x200000u);
    AaSlrEchoWord(&r, AA_SLR_DESC0_LEN, 10240u);
    CHECK(r.e[AA_SLR_DESC0_IOVA].written == 0x200000u && r.e[AA_SLR_DESC0_LEN].mask == 0xffffffffu);
    AaSlrEchoWord(&r, AA_SLR_N, 1u); /* out of range: ignored */
    /* page entries by IOVA: each 16 KiB page of the speaker slots that has an entry */
    AaSlrEchoPte(&r, src, 0x200000u, 0x000fff0918004003ull);
    AaSlrEchoPte(&r, src, 0x204000u, 0x000fff0918008003ull);
    AaSlrEchoPte(&r, src, 0x208000u, 0x000fff091800c003ull); /* no entry for the third page: ignored */
    CHECK(r.e[AA_SLR_PTE0_LO].written == 0x18004003u && r.e[AA_SLR_PTE0_HI].written == 0x000fff09u);
    CHECK(r.e[AA_SLR_PTE0B_LO].written == 0x18008003u && r.e[AA_SLR_PTE0B_HI].mask == 0xffffffffu);
    CHECK(r.e[AA_SLR_PTE1_LO].mask == 0u);
    AaSlrEcho(&r, src, NULL);
}

/* A 2-chunk ring of a 1 kHz sine at 0.99 FS as a timer-driven engine leaves it when chunk k completes: the
 * engine has written `lead` frames past the DMA position (k+1)*C.  done = slot k, next = slot k+1. */
#define PCM_C 1280u
static uint32_t PcmWord(int64_t t, uint32_t ch)
{
    double v = 0.99 * sin(2.0 * 3.14159265358979 * 1000.0 * (double)t / 48000.0);
    int32_t s24 = (int32_t)lrint(v * 8388607.0);
    return (uint32_t)(ch ? -s24 : s24) << 8;
}
static void PcmRing(uint32_t *done, uint32_t *next, uint32_t k, uint32_t lead)
{
    int64_t pos = (int64_t)(k + 1u) * PCM_C, j;
    for (j = 0; j < (int64_t)PCM_C; j++) {
        int64_t t = (int64_t)k * PCM_C + j, u = pos + j;
        if (j < (int64_t)lead - (int64_t)PCM_C)
            t += 2 * (int64_t)PCM_C; /* already rewritten for the next lap */
        if (j >= (int64_t)lead)
            u -= 2 * (int64_t)PCM_C; /* not yet written this lap */
        done[2 * j] = PcmWord(t, 0);
        done[2 * j + 1] = PcmWord(t, 1);
        next[2 * j] = PcmWord(u, 0);
        next[2 * j + 1] = PcmWord(u, 1);
    }
}

static void TestPcm(void)
{
    struct aa_spk_pcm_rcpt r;
    struct aa_spr_state s;
    static uint32_t d[PCM_C * 2], x[PCM_C * 2];
    uint32_t k, n;

    CHECK(sizeof(r) == 288u && sizeof(struct aa_spr_event) == 16u);
    AaSprReset(&r, &s);
    CHECK(r.version == AA_SPR_VERSION && r.window == AA_SPR_WINDOW && r.chunks == 0 && r.max[0] == INT32_MIN &&
          r.and_words[0] == 0xffffffffu);
    /* EXP2774: lead 1776 frames (37 ms) > one chunk.  The completed chunk's start is the next lap: v1 counted jumps
     * and stale probes there; v2 measures the lead from that boundary and judges only the window: clean. */
    for (k = 0; k < 6; k++) {
        PcmRing(d, x, k, 1776u);
        AaSprBoundary(&r, &s, d, x, PCM_C, 100u + k);
    }
    CHECK(r.chunks == 6u && r.windows == 6u && r.last_completion == 105u);
    CHECK(r.lead_seen == 6u && r.lead_none == 0 && r.lead_last == 1776u && r.lead_min == 1776u && r.lead_max == 1776u);
    CHECK(r.jumps[0] == 0 && r.jumps[1] == 0 && r.events == 0);
    CHECK(r.max_step[0] > 0x0f000000u && r.max_step[0] < 0x11000000u); /* 2 pi 1000/48000 x 0.99 x 2^31 */
    CHECK((r.or_words[0] & 0xffu) == 0 && r.first_at == 103u && r.first[0] == PcmWord((int64_t)3 * PCM_C + PCM_C - AA_SPR_WINDOW, 0));
    /* lead below one chunk (EXP2772): no rewrite boundary, the window still clean */
    AaSprReset(&r, &s);
    for (k = 0; k < 3; k++) {
        PcmRing(d, x, k, 900u);
        AaSprBoundary(&r, &s, d, x, PCM_C, k);
    }
    CHECK(r.lead_seen == 0 && r.lead_none == 3u && r.lead_last == 0 && r.events == 0 && r.jumps[0] == 0);
    /* a real glitch inside the window, in the next chunk at +40 and in the completed tail at -10: both recorded with their offsets; the lead stays measured */
    AaSprReset(&r, &s);
    PcmRing(d, x, 2, 1776u);
    for (n = 40; n < PCM_C; n++) { /* a sign inversion (polarity glitch) from +40 on: |step| = |s(39) + s(40)| */
        x[2 * n] = (uint32_t)(-(int32_t)x[2 * n]);
        x[2 * n + 1] = (uint32_t)(-(int32_t)x[2 * n + 1]);
    }
    AaSprBoundary(&r, &s, d, x, PCM_C, 7u);
    CHECK(r.lead_last == 1776u && r.events >= 1u && r.ev[0].offset == 40 && r.ev[0].completion == 7u);
    PcmRing(d, x, 3, 1776u);
    for (n = PCM_C - 10u; n < PCM_C; n++) { /* and from -10 in the completed tail */
        d[2 * n] = (uint32_t)(-(int32_t)d[2 * n]);
        d[2 * n + 1] = (uint32_t)(-(int32_t)d[2 * n + 1]);
    }
    AaSprBoundary(&r, &s, d, x, PCM_C, 8u);
    {
        uint32_t i, found = 0;
        for (i = 0; i < r.events && i < AA_SPR_EVENTS; i++)
            if (r.ev[i].completion == 8u && r.ev[i].offset == -10)
                found = 1;
        CHECK(found);
    }
    /* the sine doubled and wrapped (one bit late): jumps inside the window */
    AaSprReset(&r, &s);
    for (n = 0; n < PCM_C; n++) {
        d[2 * n] = PcmWord(n, 0) << 1;
        d[2 * n + 1] = 0;
        x[2 * n] = PcmWord(PCM_C + n, 0) << 1;
        x[2 * n + 1] = 0;
    }
    AaSprBoundary(&r, &s, d, x, PCM_C, 1u);
    CHECK(r.jumps[0] > 5u && r.jumps[1] == 0);
    /* no next chunk: the completed tail only; no input: nothing */
    AaSprReset(&r, &s);
    PcmRing(d, x, 0, 900u);
    AaSprBoundary(&r, &s, d, NULL, PCM_C, 1u);
    CHECK(r.chunks == 1u && r.windows == 0 && r.events == 0);
    AaSprBoundary(&r, &s, NULL, NULL, 0u, 3u);
    CHECK(r.chunks == 1u);
}

/* SpkDmaRcpt (0.1.12.27): the page the DMA reaches, walked from the DART's own registers and tables. */
static void TestDmaWalk(void)
{
    static uint64_t l1[AA_DART_TABLE_ENTRIES], l2[AA_DART_TABLE_ENTRIES];
    const uint64_t l1_pa = 0x9df3d0000ull, l2_pa = 0x9df3d4000ull;
    uint32_t ttbr = AA_DART_TTBR_VALID | (uint32_t)(l1_pa >> 12);
    struct aa_sdr_page p;
    struct aa_spk_dma_rcpt r;
    struct aa_spk_dart_rcpt e;

    CHECK(ttbr == 0x809df3d0u); /* EXP3308's TTBR2_0 */
    l1[0] = AaDartL1Entry(l2_pa);
    l2[AaDartL2Index(0x200000u)] = AaDartPte(0x9df3f4000ull);
    l2[AaDartL2Index(0x204000u)] = AaDartPte(0x9df3f8000ull);
    memset(&p, 0x5a, sizeof(p));
    CHECK(AaDartWalk(ttbr, l1, l1_pa, l2, l2_pa, 0x201000u, &p) == 0);
    CHECK(p.iova == 0x201000u && p.dma_pa == 0x9df3f5000ull && p.l1e == l1[0] && p.l2e == 0x000fff09df3f4003ull);
    CHECK(AaDartWalk(ttbr, l1, l1_pa, l2, l2_pa, 0x204000u, &p) == 0 && p.dma_pa == 0x9df3f8000ull);
    /* what cannot be walked is never reported as an address */
    CHECK(AaDartWalk(ttbr, l1, l1_pa, l2, l2_pa, 0x208000u, &p) != 0 && p.dma_pa == 0u && p.l2e == 0u);
    CHECK(AaDartWalk(ttbr & 0x7fffffffu, l1, l1_pa, l2, l2_pa, 0x200000u, &p) != 0 && p.dma_pa == 0u);
    CHECK(AaDartWalk(ttbr + 4u, l1, l1_pa, l2, l2_pa, 0x200000u, &p) != 0 && p.dma_pa == 0u); /* another table */
    CHECK(AaDartWalk(ttbr, l1, l1_pa, l2, l2_pa + 0x4000u, 0x200000u, &p) != 0 && p.dma_pa == 0u);
    CHECK(AaDartWalk(ttbr, l1, l1_pa, l2, l2_pa, 0x2200000u, &p) != 0 && p.dma_pa == 0u); /* no L1 entry */
    CHECK(AaDartWalk(ttbr, NULL, l1_pa, l2, l2_pa, 0x200000u, &p) != 0 && p.dma_pa == 0u);

    CHECK(sizeof(struct aa_sdr_page) == 48u && sizeof(r) == AA_SDR_BYTES && AA_SDR_BYTES == 512u);
    CHECK((size_t)((const char *)&r.dart_pa - (const char *)&r) == 16u);
    CHECK((size_t)((const char *)&r.l1_pa_dart - (const char *)&r) == 48u);
    CHECK((size_t)((const char *)&r.admac_ch - (const char *)&r) == 72u);
    CHECK((size_t)((const char *)&r.desc[0][0] - (const char *)&r) == 96u);
    CHECK((size_t)((const char *)&r.page[0] - (const char *)&r) == 128u);
    /* SpkDartRcpt: the fault register and its address at three points of a stream (m1n1 dart.c, T8020 layout) */
    CHECK(AA_DART_REG_ERROR == 0x40u && AA_DART_REG_ERROR_ADDR_LO == 0x50u && AA_DART_REG_ERROR_ADDR_HI == 0x54u);
    CHECK(sizeof(struct aa_spk_dart_rcpt) == 64u && AA_SDE_BYTES == 64u);
    CHECK((size_t)((const char *)&e.sample[0][0] - (const char *)&e) == 16u);
    CHECK((size_t)((const char *)&e.points - (const char *)&e) == 52u);
    CHECK(AA_SDE_START == 0u && AA_SDE_BEFORE_STOP == 1u && AA_SDE_AFTER_STOP == 2u);
    {   /* SpkDartTestRcpt: what the test switches did, and the state of all 16 streams before they did it */
        struct aa_spk_dart_test_rcpt t;
        CHECK(sizeof(t) == 352u && AA_SDT_BYTES == 352u);
        CHECK((size_t)((const char *)&t.tcr[0] - (const char *)&t) == 32u);
        CHECK((size_t)((const char *)&t.ttbr[0][0] - (const char *)&t) == 96u);
    }
    /* the 4 KiB pages of the ring: all of them, or the first ones and the last */
    CHECK(AaSdrPageCount(20480u) == 5u && AaSdrPageOffset(20480u, 4u) == 0x4000u);
    CHECK(AaSdrPageCount(4096u) == 1u && AaSdrPageOffset(4096u, 0u) == 0u);
    CHECK(AaSdrPageCount(0x10000u) == 8u && AaSdrPageOffset(0x10000u, 1u) == 0x1000u &&
          AaSdrPageOffset(0x10000u, 7u) == 0xf000u);
    CHECK(AaSdrPageCount(0u) == 0u);
}

int main(void)
{
    TestLayout();
    TestEcho();
    TestPcm();
    TestDmaWalk();
    if (g_failures) {
        fprintf(stderr, "apple_audio_spk_rcpt_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_spk_rcpt_test: ok\n");
    return 0;
}
