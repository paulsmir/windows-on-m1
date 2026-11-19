/*
 * Prints every hardware plan the driver can execute, byte for byte, for the j313 machine: the headphone and
 * speaker MCA plans (TX/RX, both rates), the ADMAC channel plans of every direction, the DART plans, the
 * TAS2770 amp plans (init per amp, every mode, the volume codes) through the supervisor, and the CS42L83 plans.
 * tests/test_apple_audio_core.py builds it against this tree and against 36077e4c5 (the EXP2770 package source)
 * and requires identical output: the receipts package changes no plan and no order.
 */
#include <stdio.h>
#include <string.h>

#include "apple_audio_codecs.h"
#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_link.h"
#include "apple_audio_spk_model.h"
#include "apple_dart.h"
#include "speaker_supervisor.h"

static void Dump(const char *name, int r, const struct aa_plan *p)
{
    uint32_t i;

    printf("%s r=%d n=%u\n", name, r, r ? 0u : p->count);
    if (r)
        return;
    for (i = 0; i < p->count; i++) {
        const struct aa_op *o = &p->ops[i];
        printf("  %u %u %u %08x %08x %08x\n", o->kind, o->block, o->unit, o->offset, o->mask, o->value);
    }
}

static void Links(const char *tag, const struct aa_link_config *l)
{
    struct aa_plan p;
    char n[64];
#define D(f)                                                     \
    do {                                                         \
        snprintf(n, sizeof(n), "%s %s", tag, #f);                \
        memset(&p, 0, sizeof(p));                                \
        Dump(n, f(l, &p), &p);                                   \
    } while (0)
    D(AaMcaPlanTxConfigure);
    D(AaMcaPlanClocksOn);
    D(AaMcaPlanTxArm);
    D(AaMcaPlanTxRun);
    D(AaMcaPlanTxStop);
    D(AaMcaPlanTxShutdown);
    D(AaMcaPlanRxConfigure);
    D(AaMcaPlanRxArm);
    D(AaMcaPlanRxRun);
    D(AaMcaPlanRxStop);
#undef D
}

static int Ev(struct aa_spk_model *m, unsigned kind)
{
    struct aa_spk_ev e;
    e.kind = (uint8_t)kind;
    e.arg = 0;
    return AaSpkEvent(m, &e);
}

int main(void)
{
    const struct aa_machine *m = AaMachineFind("j313", 4);
    struct aa_link_config l;
    struct aa_plan p;
    struct aa_spk_model sm;
    struct ss_ctx *ss;
    static struct ss_ctx ssbuf;
    uint32_t rates[2] = {48000u, 44100u}, i, a, k;
    char n[96];

    if (!m)
        return 2;
    for (i = 0; i < 2; i++) {
        snprintf(n, sizeof(n), "hp%u", rates[i]);
        printf("%s link r=%d\n", n, AaMachineHeadphoneLink(m, rates[i], &l));
        Links(n, &l);
    }
    /* The speaker link for the model's FSM_PREPARE (the only way it is built). */
    AaSpkInit(&sm);
    {
        struct aa_spk_ev e = {AA_SE_PREPARE_HW, 3u};
        (void)AaSpkEvent(&sm, &e);
    }
    (void)Ev(&sm, AA_SE_D0_ENTRY);
    (void)Ev(&sm, AA_SE_POST_IRQ);
    (void)Ev(&sm, AA_SE_CREATE);
    (void)Ev(&sm, AA_SE_PREPARE);
    memset(&l, 0, sizeof(l));
    printf("spk link r=%d\n", AaMachineSpeakerLink(m, 48000u, &sm, AaSpkNext(&sm), &l));
    Links("spk48000", &l);
    {
        uint32_t ch = 0;
        printf("spk channel r=%d ch=%u\n", AaMachineSpeakerAdmacChannel(m, &ch), ch);
    }
    /* ADMAC: every direction's channel with its carve-out block, start and stop. */
    {
        uint32_t chans[3] = {m->headphone.admac_tx_channel, m->headphone.admac_rx_channel,
                             m->speakers.admac_tx_channel};
        for (i = 0; i < 3; i++) {
            snprintf(n, sizeof(n), "admac setup ch%u blk%u", chans[i], AaRtAdmacCarveoutBlock((enum aa_rt_dir)i));
            Dump(n, AaAdmacPlanChannelSetup(chans[i], AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS,
                                            AaRtAdmacCarveoutBlock((enum aa_rt_dir)i), 0x4000u, &p), &p);
            snprintf(n, sizeof(n), "admac start ch%u", chans[i]);
            Dump(n, AaAdmacPlanStart(chans[i], m->soc->admac_irq_index, &p), &p);
            snprintf(n, sizeof(n), "admac stop ch%u", chans[i]);
            Dump(n, AaAdmacPlanStop(chans[i], &p), &p);
        }
        for (i = 0; i < AA_RT_DIRS; i++)
            for (k = 0; k < AA_RT_RING_PACKETS; k++) {
                uint64_t off = 0;
                int r = AaRtIovaOffset((enum aa_rt_dir)i, k, m->dma_window_bytes, &off);
                printf("iova dir%u pk%u r=%d off=%llx\n", i, k, r, (unsigned long long)off);
            }
    }
    /* DART. */
    Dump("dart enable", AaDartPlanStreamEnable(m->dma.dart_stream, 0x818004000ull, &p), &p);
    Dump("dart invalidate", AaDartPlanInvalidate(m->dma.dart_stream, &p), &p);
    Dump("dart disable", AaDartPlanStreamDisable(m->dma.dart_stream, &p), &p);
    /* Amps through the supervisor (the init plan of each amp, every mode, the volume codes). */
    ss = &ssbuf;
    memset(ss, 0, sizeof(*ss));
    printf("ssprepare r=%d\n", SsPrepare(ss, m, 1, 0, 0));
    for (a = 0; a < ss->amp_count; a++) {
        snprintf(n, sizeof(n), "amp%u init", a);
        Dump(n, SsAmpInitPlan(ss, a, &p), &p);
        for (k = 0; k < AA_AMP_MODE_COUNT; k++) {
            snprintf(n, sizeof(n), "amp%u mode%u", a, k);
            Dump(n, ss->amp->plan_mode((uint8_t)a, ss->amp->mode[k], &p), &p);
        }
        for (k = 0; k <= 0xc9u; k += 0x0bu) {
            snprintf(n, sizeof(n), "amp%u dvc%02x", a, k);
            Dump(n, ss->amp->plan_dvc((uint8_t)a, k, &p), &p);
        }
    }
    /* Headphone codec. */
    Dump("cs init", Cs42l83PlanInit(&p), &p);
    for (i = 0; i < 2; i++) {
        snprintf(n, sizeof(n), "cs configure %u", rates[i]);
        Dump(n, Cs42l83PlanPlaybackConfigure(64u * rates[i], rates[i], 2u, 4u, &p), &p);
        snprintf(n, sizeof(n), "cs unmute %u", rates[i]);
        Dump(n, Cs42l83PlanPlaybackUnmuteForClock(64u * rates[i], rates[i], &p), &p);
    }
    Dump("cs mute", Cs42l83PlanPlaybackMute(&p), &p);
    Dump("cs jack", Cs42l83PlanJackDetectInit(1, &p), &p);
    Dump("cs ramp", Cs42l83PlanMixerRamp(-63, -20, 3u, 2000u, &p), &p);
    Dump("cs capfmt", Cs42l83PlanCaptureFormat(4u, &p), &p);
    Dump("cs capup", Cs42l83PlanCapturePowerUp(&p), &p);
    Dump("cs capdown", Cs42l83PlanCapturePowerDown(&p), &p);
    printf("plan_dump: done\n");
    return 0;
}
