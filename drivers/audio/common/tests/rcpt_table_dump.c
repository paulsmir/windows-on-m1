/*
 * Receipts package after EXP2770: the C side of the decoder's expected-value tables.
 *   (no argument)  prints, for the j313 speaker path as the driver executes it, every SpkLinkRcpt entry
 *                  "L <id> <addr> <written> <mask>" (layout + echo of the executed plans: link prepare, start,
 *                  ADMAC channel setup and start, DART enable) and every amp register the init / mode / volume
 *                  plans write "A <amp> <reg> <value>" plus the read list "R <reg>".
 *                  tests/test_apple_audio_windows_package.py pins the decoder's tables to these lines.
 *   --synth DIR    writes SpkLinkRcpt.bin, SpkAmpRcpt.bin, SpkPcmRcpt.bin: a synthetic passing floor-stage
 *                  receipt (reads equal to what was written, the amps as their plans leave them) for the
 *                  decoder's demonstration run on the builder.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "apple_audio_codecs.h"
#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"
#include "apple_audio_spk_rcpt.h"
#include "apple_dart.h"
#include "speaker_supervisor.h"

static const struct aa_machine *M(void)
{
    return AaMachineFind("j313", 4);
}

static int SpeakerLink(struct aa_link_config *l)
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
    return AaMachineSpeakerLink(M(), 48000u, &sm, AaSpkNext(&sm), l);
}

static struct aa_spk_link_rcpt g_r;
static struct aa_slr_src g_src[AA_SLR_N];

static int Echo(void)
{
    struct aa_link_config l;
    struct aa_plan p;
    uint32_t ch = 0;
    int r = 0;

    r |= AaMachineSpeakerAdmacChannel(M(), &ch);
    r |= AaSlrLayout(M(), ch, &g_r, g_src);
    r |= SpeakerLink(&l);
#define E(call)                         \
    do {                                \
        r |= (call);                    \
        AaSlrEcho(&g_r, g_src, &p);     \
    } while (0)
    E(AaDartPlanStreamEnable(M()->dma.dart_stream, 0x818004000ull, &p));
    E(AaMcaPlanTxConfigure(&l, &p));
    E(AaMcaPlanClocksOn(&l, &p));
    E(AaMcaPlanTxArm(&l, &p));
    E(AaAdmacPlanChannelSetup(ch, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS, AaRtAdmacCarveoutBlock(AA_RT_SPEAKER), 0x4000u, &p));
    E(AaAdmacPlanStart(ch, M()->soc->admac_irq_index, &p));
    E(AaMcaPlanTxRun(&l, &p));
#undef E
    return r;
}

/* The bytes each amp's plans leave in its registers: init, the floor, ACTIVE. */
static void AmpWrites(uint8_t val[2][256], uint8_t set[2][256])
{
    static struct ss_ctx ss;
    struct aa_plan p;
    uint32_t a, i;

    memset(&ss, 0, sizeof(ss));
    (void)SsPrepare(&ss, M(), 1, 0, 0);
    for (a = 0; a < ss.amp_count && a < 2u; a++) {
        struct aa_plan plans[3];
        uint32_t k;
        (void)SsAmpInitPlan(&ss, a, &plans[0]);
        (void)ss.amp->plan_dvc((uint8_t)a, ss.amp->dvc_lock_floor, &plans[1]);
        (void)ss.amp->plan_mode((uint8_t)a, ss.amp->mode[AA_AMP_MODE_ACTIVE], &plans[2]);
        for (k = 0; k < 3u; k++) {
            p = plans[k];
            for (i = 0; i < p.count; i++) {
                const struct aa_op *o = &p.ops[i];
                if (o->block != AA_BLOCK_AMP || o->offset > 255u)
                    continue;
                if (o->kind == AA_OP_WRITE) {
                    val[a][o->offset] = (uint8_t)o->value;
                } else if (o->kind == AA_OP_MODIFY) {
                    val[a][o->offset] = (uint8_t)((val[a][o->offset] & ~o->mask) | (o->value & o->mask));
                } else {
                    continue;
                }
                set[a][o->offset] = 1;
            }
        }
    }
}

static int Synth(const char *dir)
{
    static struct ss_amp_rb rb;
    static struct ss_ctx ss;
    struct aa_spk_pcm_rcpt pcm;
    struct aa_spr_state st;
    uint8_t val[2][256], set[2][256];
    uint32_t i, a, k, w[1280 * 2], c, n;
    char path[512];
    FILE *f;

    memset(val, 0, sizeof(val));
    memset(set, 0, sizeof(set));
    AmpWrites(val, set);
    /* link: every MMIO entry reads back what was written; untouched ones a plausible idle value */
    for (i = 0; i < AA_SLR_N; i++) {
        struct aa_slr_entry *e = &g_r.e[i];
        e->read = e->mask ? e->written : 0u;
        if (g_src[i].kind != AA_SLR_K_DESC)
            g_r.read_ok[i / 32u] |= 1u << (i % 32u);
    }
    g_r.e[AA_SLR_FE_TX_CONF].read |= 0x01000000u; /* bit 24 is outside 0x771ff: shown as residue, not a fail */
    g_r.e[AA_SLR_AD_TX_SRAM].read = 0x4000u;
    g_r.e[AA_SLR_AD_RX_SRAM].read = 0x4000u;
    g_r.e[AA_SLR_AD_INTSTATUS].read = 0x1u;
    /* EXP2772's geometry: one 20480-byte packet in slot 4 (two 16 KiB pages), slot 5 unused */
    AaSlrEchoPte(&g_r, g_src, 0x500000u, AaDartPte(0x9df5f4000ull));
    AaSlrEchoPte(&g_r, g_src, 0x204000u, AaDartPte(0x9df5f8000ull));
    for (i = AA_SLR_PTE0_LO; i < AA_SLR_N; i++)
        if (g_src[i].kind == AA_SLR_K_PTE_LO || g_src[i].kind == AA_SLR_K_PTE_HI)
            g_r.e[i].read = g_r.e[i].written; /* unwritten: 0 */
    /* EXP2772's status bits */
    g_r.e[AA_SLR_SW_FE_A].read |= 0x40000000u;
    g_r.e[AA_SLR_SW_FE_B].read = 0x40400000u;
    g_r.e[AA_SLR_SW_HP_A].read = 0x40400000u;
    g_r.e[AA_SLR_AD_CHAN_CTL].read = 0x00050000u;
    g_r.e[AA_SLR_NCO_CTRL].read = 0x80300000u;
    g_r.e[AA_SLR_NCO0_CTRL].read = 0x00300000u;
    AaSlrEchoWord(&g_r, AA_SLR_DESC0_IOVA, 0x500000u);
    AaSlrEchoWord(&g_r, AA_SLR_DESC0_LEN, 10240u);
    AaSlrEchoWord(&g_r, AA_SLR_DESC1_IOVA, 0x202800u); /* the second half of the same packet */
    AaSlrEchoWord(&g_r, AA_SLR_DESC1_LEN, 10240u);
    g_r.point = AA_SLR_PERIODIC;
    g_r.seq = 12u;
    g_r.flags = AA_SLR_F_LINK | AA_SLR_F_GRANT | AA_SLR_F_RUNNING;
    /* amps: the v2 receipt as a floor-stage run leaves it */
    memset(&ss, 0, sizeof(ss));
    (void)SsPrepare(&ss, M(), 1, 0, 0);
    rb = ss.rb;
    rb.stage = AA_SPK_STAGE_ID;
    rb.reads = 9u;
    rb.last_why = SS_RB_PERIODIC;
    rb.model = SS_RB_M_SDZ | ((uint32_t)AA_AMP_ACTIVE << 8) | ((uint32_t)AA_DVC_FLOOR << 12) | (2u << 20) | (5u << 24) |
               (2u << 28);
    rb.held_dvc = TAS2770_DVC_LOCK_FLOOR;
    for (a = 0; a < 2u; a++) {
        rb.amp[a][SS_RB_DVC] = TAS2770_DVC_LOCK_FLOOR;
        rb.amp[a][SS_RB_GAIN] = val[a][TAS2770_REG_PLAY_CFG0];
        rb.amp[a][SS_RB_MODE] = TAS2770_PWR_CTRL_ACTIVE;
        for (k = 0; k < rb.regs_count; k++) {
            uint32_t reg = rb.regs[k];
            if (set[a][reg]) {
                rb.written[a][k] = val[a][reg];
                rb.written_mask[a] |= 1u << k;
            }
        }
        for (c = 0; c < SS_RB2_SLOTS; c++) {
            struct ss_amp_rb2_slot *s = &rb.slot[c];
            s->seq = c == SS_RB2_PERIODIC ? 8u : 1u;
            s->ok[a] = rb.regs_count >= 32u ? 0xffffffffu : (1u << rb.regs_count) - 1u;
            for (k = 0; k < rb.regs_count; k++) {
                uint32_t reg = rb.regs[k];
                s->val[a][k] = set[a][reg] ? val[a][reg] : (reg == 0x77u ? 0x48u : 0x00u);
                if (reg == TAS2770_REG_PWR_CTRL)
                    s->val[a][k] = c == SS_RB2_PRE_ACTIVE ? TAS2770_PWR_CTRL_SHUTDOWN : TAS2770_PWR_CTRL_ACTIVE;
            }
        }
        rb.diag_reads += 3u * rb.regs_count;
    }
    /* PCM: a 1 kHz sine at 0 dBFS through the engine (24 valid bits MSB-aligned) */
    AaSprReset(&pcm, &st);
    for (c = 0; c < 6; c++) {
        static uint32_t nx[1280 * 2];
        for (n = 0; n < 1280; n++) {
            double v = sin(2.0 * 3.14159265358979 * 1000.0 * (double)(c * 1280u + n) / 48000.0);
            double u = sin(2.0 * 3.14159265358979 * 1000.0 * (double)((c + 1u) * 1280u + n) / 48000.0);
            int32_t s24 = (int32_t)lrint(v * 8388607.0), t24 = (int32_t)lrint(u * 8388607.0);
            w[2 * n] = w[2 * n + 1] = (uint32_t)s24 << 8;
            nx[2 * n] = nx[2 * n + 1] = (uint32_t)t24 << 8;
        }
        AaSprBoundary(&pcm, &st, w, nx, 1280u, c);
    }
    /* the instance trailer the glue appends (AA_RCPT_TRAILER), and AaInstance */
    {
        static const uint32_t trailer[6] = {0x4e494141u, 1u, 0x89abcdefu, 0x01234567u, 0xd5a8c000u, 0x01dc5a3bu};
#define OUT(name, ptr, size)                                     \
    do {                                                         \
        snprintf(path, sizeof(path), "%s/%s", dir, name);        \
        if (!(f = fopen(path, "wb")) || fwrite(ptr, 1, size, f) != size || fwrite(trailer, 1, 24, f) != 24) \
            return 1;                                            \
        fclose(f);                                               \
    } while (0)
        snprintf(path, sizeof(path), "%s/AaInstance.bin", dir);
        if (!(f = fopen(path, "wb")) || fwrite(trailer, 1, 24, f) != 24)
            return 1;
        fclose(f);
    OUT("SpkLinkRcpt.bin", &g_r, sizeof(g_r));
    OUT("SpkAmpRcpt.bin", &rb, sizeof(rb));
    OUT("SpkPcmRcpt.bin", &pcm, sizeof(pcm));
#undef OUT
    }
    return 0;
}

int main(int argc, char **argv)
{
    uint8_t val[2][256], set[2][256];
    static struct ss_ctx ss;
    uint32_t i, a;

    if (!M() || Echo())
        return 2;
    if (argc == 3 && !strcmp(argv[1], "--synth"))
        return Synth(argv[2]);
    for (i = 0; i < AA_SLR_N; i++)
        printf("L %u %08x %08x %08x\n", i, g_r.e[i].addr, g_r.e[i].written, g_r.e[i].mask);
    memset(val, 0, sizeof(val));
    memset(set, 0, sizeof(set));
    AmpWrites(val, set);
    for (a = 0; a < 2u; a++)
        for (i = 0; i < 256u; i++)
            if (set[a][i])
                printf("A %u %02x %02x\n", a, i, val[a][i]);
    memset(&ss, 0, sizeof(ss));
    (void)SsPrepare(&ss, M(), 1, 0, 0);
    for (i = 0; i < ss.rb.regs_count; i++)
        printf("R %02x\n", ss.rb.regs[i]);
    printf("S %u %u %u\n", (unsigned)sizeof(struct aa_spk_link_rcpt), (unsigned)sizeof(struct ss_amp_rb),
           (unsigned)sizeof(struct aa_spk_pcm_rcpt));
    return 0;
}
