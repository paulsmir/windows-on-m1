/*
 * Host tests: V/I sense connected to the protection model (apple_audio_spk_feed.c + SsSenseFeed).  A simulated amp
 * pair, SDZ line with m1n1's lease, sense capture (50 ms chunks) and render DMA run the real feed, supervisor, model
 * and thermal model.  Rule under test: ANY DOUBT ENDS IN MUTE, NEVER IN MORE LEVEL.
 *   lost block, late block, full queue, capture stopped (clock stop), stuck channel, clipped sense, wrong V scale up and
 *   down, wrong I scale, both dead while playing, stream restart with old blocks queued, D-state change, driver hang.
 * Built evidence-only (AA_SPK_SENSE_EVIDENCE) at stage S and uncapped; without the switch the stage-S model is unchanged.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple_audio_spk_feed.h"
#include "speaker_supervisor.h"

static int g_failures;
static const char *g_case = "";
#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        if (!(cond)) {                                                                                \
            fprintf(stderr, "%s:%d: [%s] CHECK failed: %s\n", __FILE__, __LINE__, g_case, #cond);     \
            g_failures++;                                                                             \
        }                                                                                             \
    } while (0)

#define MS(x) ((uint64_t)(x) * 10000ull)
#define N AA_SENSE_CHUNK_FRAMES
#define FLOOR TAS2770_DVC_LOCK_FLOOR
#define TXN 1280u

enum bad { OK_ = 0, STUCK0, STUCK1, STUCK2, STUCK3, V_DOWN, V_UP, I_DOWN, I_UP, DEAD, CLIP };

struct sim {
    struct ss_ctx ss;
    struct aa_feed feed;
    uint64_t now, lease_end, next_tx, next_sense, next_tick;
    int sdz, sense_on, clock_on, worker_on, timer_on, noise;
    uint32_t dvc[2], mode[2];
    double amp;       /* tone amplitude sent, of full scale */
    enum bad bad;
    int lose;         /* lose this many captures */
    unsigned long doubts_seen;
};
static struct aa_feed_block g_slots[AA_FEED_SLOTS];
static struct sim g;
static int16_t g_frames[N * 4];
static int32_t g_pcm[TXN * 2];
static uint32_t g_lcg = 99u;
static uint64_t g_us;

static int Noise(int d)
{
    g_lcg = g_lcg * 1103515245u + 12345u;
    return d ? (int)((g_lcg >> 16) % (2u * (uint32_t)d + 1u)) - d : 0;
}
static void Dead(struct sim *s)
{
    s->sdz = 0;
    s->dvc[0] = s->dvc[1] = 0;
    s->mode[0] = s->mode[1] = TAS2770_PWR_CTRL_SHUTDOWN;
}
static int Playing(const struct sim *s)
{
    return s->sdz && s->clock_on && s->mode[0] == TAS2770_PWR_CTRL_ACTIVE;
}
static int Loud(const struct sim *s) { return Playing(s) && (s->dvc[0] != FLOOR || s->dvc[1] != FLOOR); }

static int Rd(void *c, uint32_t a, uint32_t r, uint32_t *v)
{
    struct sim *s = c;
    *v = r == TAS2770_REG_PWR_CTRL ? s->mode[a & 1u] : 0u;
    return s->sdz ? 0 : -1;
}
static int Wr(void *c, uint32_t a, uint32_t r, uint32_t v)
{
    struct sim *s = c;
    if (!s->sdz)
        return -1;
    if (r == TAS2770_REG_PLAY_CFG2)
        s->dvc[a & 1u] = v;
    if (r == TAS2770_REG_PWR_CTRL)
        s->mode[a & 1u] = v & TAS2770_PWR_CTRL_MASK;
    if (r == TAS2770_REG_SW_RST) {
        s->dvc[a & 1u] = 0;
        s->mode[a & 1u] = TAS2770_PWR_CTRL_SHUTDOWN;
    }
    return 0;
}
static void Dl(void *c, uint32_t us) { (void)c; g_us += us; }
static uint64_t Nw(void *c) { (void)c; return g_us; }

static int Apply(struct sim *s, const struct aa_plan *p)
{
    struct ss_amp_bus b = {Rd, Wr, Dl, Nw, NULL};
    b.ctx = s;
    s->ss.page.attached = 1;
    s->ss.page.granted = (uint8_t)(s->sdz ? 1 : 0);
    return SsAmpExecute(&s->ss, &b, p) == SS_AMP_OK;
}
static int Exec(struct sim *s, struct aa_spk_act a)
{
    struct aa_plan p;
    uint32_t i;
    switch (a.kind) {
    case AA_SA_SENSE_START: AaFeedStart(&s->feed); s->sense_on = 1; s->next_sense = s->now + MS(50); return 1;
    case AA_SA_SENSE_STOP: AaFeedStop(&s->feed); s->sense_on = 0; return 1;
    case AA_SA_SDZ_RELEASE:
        s->sdz = 1;
        s->lease_end = s->now + MS(SsLeaseMs(&s->ss, a, s->now));
        for (i = 0; i < 2u; i++)
            if (SsAmpInitPlan(&s->ss, i, &p) || !Apply(s, &p)) {
                Dead(s);
                return 0;
            }
        return 1;
    case AA_SA_SDZ_RENEW:
        if (!s->sdz)
            return 0;
        s->lease_end = s->now + MS(SsLeaseMs(&s->ss, a, s->now));
        return 1;
    case AA_SA_SDZ_LOW: Dead(s); return 1;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN: return SsAmpPlan(&s->ss, a, &p) ? 0 : Apply(s, &p);
    default: return 1;
    }
}
static void Drain(struct sim *s)
{
    struct aa_spk_act a;
    unsigned n = 0;
    while ((a = AaSpkNext(&s->ss.model)).kind != AA_SA_NONE && n++ < 64u)
        SsActionDone(&s->ss, a, Exec(s, a), s->now, s->feed.seq);
    CHECK(n < 64u);
}
static void Submit(struct sim *s, struct aa_spk_ev e)
{
    (void)SsElapse(&s->ss, s->now);
    if (e.kind != SS_NO_EVENT)
        (void)AaSpkEvent(&s->ss.model, &e);
    Drain(s);
    e = SsLimitEvent(&s->ss);
    if (e.kind != SS_NO_EVENT && !AaSpkEvent(&s->ss.model, &e))
        Drain(s);
}
static void Kind(struct sim *s, uint8_t k)
{
    struct aa_spk_ev e;
    e.kind = k;
    e.arg = 0;
    Submit(s, e);
}
/* the driver's worker: every queued block, judged and fed, one event each */
static void Worker(struct sim *s)
{
    const struct aa_feed_block *b;
    while ((b = AaFeedPeek(&s->feed)) != NULL) {
        (void)SsElapse(&s->ss, s->now);
        Submit(s, SsSenseFeed(&s->ss, b, s->now));
        AaFeedPop(&s->feed);
    }
}
static void Capture(struct sim *s)
{
    uint32_t n, c;
    double v = Playing(s) ? 6.3096 * sqrt(2.0) * s->amp * pow(10.0, -(double)s->dvc[0] * 0.5 / 20.0) : 0.0, i = v / 4.9;
    double vs = s->bad == V_DOWN ? 0.3 : s->bad == V_UP ? 3.3 : s->bad == DEAD ? 0.0 : 1.0;
    double is = s->bad == I_DOWN ? 0.2 : s->bad == I_UP ? 3.0 : s->bad == DEAD ? 0.0 : 1.0;
    int noise = Playing(s) || s->noise ? 15 : 0;
    if (s->bad == V_DOWN) is = 0.3; /* a common scale error: the V/I ratio looks right */
    if (s->bad == V_UP) is = 3.3;
    for (n = 0; n < N; n++) {
        double t = sin(2.0 * 3.14159265358979 * (double)n / 48.0);
        for (c = 0; c < 4u; c++) {
            double x = (c & 1u) ? v * vs * t * 32768.0 / 14.0 : i * is * t * 32768.0 / 3.75;
            long w = lround(x) + Noise(noise);
            if (s->bad == CLIP)
                w = t > 0 ? 32767 : -32768;
            if (s->bad >= STUCK0 && s->bad <= STUCK3 && c == (uint32_t)(s->bad - STUCK0))
                w = 0;
            g_frames[4u * n + c] = (int16_t)(w > 32767 ? 32767 : w < -32768 ? -32768 : w);
        }
    }
    if (s->lose) {
        s->lose--;
        return; /* the completion never happened: the next one comes a chunk later */
    }
    (void)AaFeedPut(&s->feed, g_frames, N, s->now);
}
static void Tx(struct sim *s)
{
    uint32_t n;
    for (n = 0; n < TXN; n++)
        g_pcm[2u * n] = g_pcm[2u * n + 1u] =
            (int32_t)(s->amp * 2147483000.0 * sin(2.0 * 3.14159265358979 * (double)n / 48.0));
    AaFeedTx(&s->feed, g_pcm, TXN, s->now);
}
/* real time in 1 ms steps; the hardware goes on whatever the driver does */
static void Go(struct sim *s, unsigned ms)
{
    while (ms--) {
        s->now += MS(1);
        if (s->sdz && s->now >= s->lease_end)
            Dead(s);
        if (!s->clock_on)
            s->mode[0] = s->mode[1] = TAS2770_PWR_CTRL_SHUTDOWN; /* BCLK gone: the amp's own shutdown */
        if (s->clock_on && s->now >= s->next_tx) {
            s->next_tx += 266667ull;
            Tx(s);
        }
        if (s->clock_on && s->sense_on && s->now >= s->next_sense) {
            s->next_sense += MS(50);
            Capture(s);
        }
        if (s->worker_on)
            Worker(s);
        if (s->timer_on && s->now >= s->next_tick) {
            struct aa_spk_ev t = {AA_SE_TICK, 0};
            s->next_tick = s->now + MS(50);
            Submit(s, SsTick(&s->ss, s->now));
            Submit(s, SsSdzRetryEvent(&s->ss));
            Submit(s, t);
        }
        CHECK(!Loud(s) || s->dvc[0] >= Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB));
    }
}
static void Up(struct sim *s, double amp)
{
    memset(s, 0, sizeof(*s));
    s->clock_on = s->worker_on = s->timer_on = 1;
    s->amp = amp;
    s->now = MS(1000);
    s->next_tx = s->next_tick = s->now;
    Dead(s);
    AaSpkInit(&s->ss.model);
    AaFeedInit(&s->feed, g_slots, AA_FEED_SLOTS);
    CHECK(SsPrepare(&s->ss, g_aa_machines[0], 1, 0, s->now) == 0);
    Submit(s, SsSetUserVolume(&s->ss, -3000));
    Kind(s, AA_SE_D0_ENTRY);
    Kind(s, AA_SE_POST_IRQ);
    Kind(s, AA_SE_CREATE);
    Kind(s, AA_SE_PREPARE);
    Kind(s, AA_SE_RUN);
    CHECK(s->sdz && !Loud(s)); /* ACTIVE at the floor, nothing proven yet */
}
/* plays, protected: open at -30 dB, or a little lower while the worst-case start cools */
static void Playable(struct sim *s, double amp)
{
    Up(s, amp);
    Go(s, 400);
    CHECK(Loud(s) && s->ss.prot.state == SP_STATE_PROTECTED && s->ss.sense_doubts == 0u);
}
/* the milliseconds until the amps are at the floor, shut or off; `max` when they never are */
static unsigned UntilMute(struct sim *s, unsigned max)
{
    unsigned t = 0;
    while (Loud(s) && t < max) {
        Go(s, 1);
        t++;
    }
    return t;
}

static void TestNormal(void)
{
    uint32_t start;
    g_case = "normal";
    Playable(&g, 0.7);
    start = g.dvc[0];
    CHECK(start >= 60u); /* -30 dB or lower */
    Go(&g, 60000);
    CHECK(Loud(&g) && g.dvc[0] == 60u); /* cooled: the user level, 60 s without one false doubt */
    CHECK(g.ss.sense_doubts == 0u && g.ss.sense_implausible == 0u && g.feed.dropped == 0u);
    g.amp = 0.0; /* silence between songs is no doubt */
    Go(&g, 5000);
    g.amp = 0.9;
    Go(&g, 5000);
    CHECK(Loud(&g) && g.ss.sense_doubts == 0u);
    for (start = 0; start < 100u; start++) { /* music: the level jumps, never in step with the chunks */
        g.amp = (start % 7u) / 7.0;
        Go(&g, 37u + start % 90u);
    }
    CHECK(Loud(&g) && g.ss.sense_doubts == 0u);
}

static void TestLost(void)
{
    unsigned t;
    g_case = "lost block";
    Playable(&g, 0.7);
    g.lose = 1;
    t = UntilMute(&g, 1000);
    CHECK(t <= 120u && g.ss.sense_doubts >= 1u); /* seen when the next block arrives */
    Go(&g, 900);
    CHECK(!Loud(&g)); /* a full second of clean blocks before it opens again */
    Go(&g, 600);
    CHECK(Loud(&g) && !g.ss.model.fault);

    g_case = "late worker, full queue";
    Playable(&g, 0.7);
    g.worker_on = 0;
    t = UntilMute(&g, 1000);
    CHECK(t <= 250u);
    Go(&g, 600);
    CHECK(g.feed.dropped > 0u);
    g.worker_on = 1; /* a pile of old blocks arrives at once: none of them opens anything */
    Go(&g, 1);
    CHECK(!Loud(&g));
    Go(&g, 60); /* the first block stored after the hole shows it */
    CHECK(!Loud(&g) && g.ss.sense_doubts >= 1u);
    Go(&g, 700);
    CHECK(!Loud(&g));
}

static void TestStop(void)
{
    unsigned t;
    g_case = "capture stops, playback goes on";
    Playable(&g, 0.7);
    g.lose = 1000000;
    t = UntilMute(&g, 2000);
    CHECK(t <= 250u);
    Go(&g, 3000);
    CHECK(!Loud(&g));

    g_case = "clock stops";
    Playable(&g, 0.7);
    g.clock_on = 0;
    Go(&g, 2);
    CHECK(!Playing(&g));
    Go(&g, 400);
    CHECK(g.dvc[0] == FLOOR || !g.sdz); /* and the register is down before the clock can come back */
    g.clock_on = 1;
    g.mode[0] = g.mode[1] = TAS2770_PWR_CTRL_ACTIVE; /* worst case: the amp comes back by itself */
    CHECK(!Loud(&g));

    g_case = "driver hangs";
    Playable(&g, 0.7);
    g.worker_on = g.timer_on = 0;
    t = UntilMute(&g, 2000);
    CHECK(t <= 250u && !g.sdz); /* m1n1's lease alone */
}

static void TestImplausible(void)
{
    static const struct { enum bad b; const char *n; unsigned ms; enum ss_feed_why why; } c[] = {
        {STUCK0, "stuck L I", 110u, SS_FEED_STUCK}, {STUCK1, "stuck L V", 110u, SS_FEED_STUCK}, {STUCK2, "stuck R I", 110u, SS_FEED_STUCK}, {STUCK3, "stuck R V", 110u, SS_FEED_STUCK},
        {CLIP, "sense at the rails", 110u, SS_FEED_RAIL}, {I_DOWN, "current scale too small", 110u, SS_FEED_RATIO}, {I_UP, "current scale too large", 110u, SS_FEED_RATIO},
        {V_DOWN, "both scales too small", 160u, SS_FEED_LOW}, {V_UP, "both scales too large", 160u, SS_FEED_HIGH}, {DEAD, "sense dead while playing", 160u, SS_FEED_LOW}};
    unsigned k, t;
    for (k = 0; k < sizeof(c) / sizeof(c[0]); k++) {
        g_case = c[k].n;
        Playable(&g, 0.7);
        g.bad = c[k].b;
        t = UntilMute(&g, 2000);
        CHECK(t <= c[k].ms && g.ss.sense_implausible >= 1u && g.ss.sense_last_why == (uint32_t)c[k].why);
        Go(&g, 30000); /* it stays wrong: a few short tries at most, then a latched fault and SDZ low */
        CHECK(!Loud(&g) && !g.sdz && g.ss.model.fault && g.ss.prot.fault == SP_FAULT_IMPLAUSIBLE);
        g.bad = OK_;
        Kind(&g, AA_SE_CLEANUP);
        Kind(&g, AA_SE_CREATE);
        Kind(&g, AA_SE_PREPARE);
        Kind(&g, AA_SE_RUN);
        Go(&g, 3000);
        CHECK(!Loud(&g) && !g.sdz); /* a new stream does not clear it */
    }
    g_case = "one wrong block is a mute, not a fault";
    Playable(&g, 0.7);
    g.bad = STUCK1;
    Go(&g, 60);
    g.bad = OK_;
    CHECK(!Loud(&g) && !g.ss.model.fault);
    Go(&g, 2000);
    CHECK(Loud(&g) && !g.ss.model.fault);
}

static void TestRestart(void)
{
    uint32_t held;
    g_case = "stream restart with old blocks queued";
    Playable(&g, 0.7);
    g.worker_on = 0;
    Go(&g, 100); /* two good blocks of the old stream wait in the queue */
    Kind(&g, AA_SE_PAUSE);
    Kind(&g, AA_SE_RELEASE);
    CHECK(!g.sdz && !g.sense_on);
    Kind(&g, AA_SE_PREPARE);
    Kind(&g, AA_SE_RUN);
    g.worker_on = 1;
    Go(&g, 1);
    CHECK(!Loud(&g)); /* proven again from the start */
    Go(&g, 48);
    CHECK(!Loud(&g));
    Go(&g, 500);
    CHECK(Loud(&g));

    g_case = "pause and run";
    Kind(&g, AA_SE_PAUSE);
    CHECK(!g.sdz);
    Go(&g, 300);
    Kind(&g, AA_SE_RUN);
    CHECK(!Loud(&g));
    Go(&g, 500);
    CHECK(Loud(&g) && g.ss.sense_implausible == 0u);

    g_case = "D-state change";
    Playable(&g, 0.7);
    g.worker_on = 0;
    Go(&g, 60);
    Kind(&g, AA_SE_PRE_IRQ);
    CHECK(!Loud(&g));
    Kind(&g, AA_SE_D0_EXIT);
    CHECK(!g.sdz && !g.sense_on);
    g.worker_on = 1; /* the worker runs after the exit: nothing moves, nothing touches the amps */
    held = g.ss.gate.plans;
    Go(&g, 200);
    CHECK(!g.sdz && g.ss.gate.plans == held);
    Kind(&g, AA_SE_D0_ENTRY);
    Kind(&g, AA_SE_POST_IRQ);
    CHECK(!Loud(&g));
    Go(&g, 600);
    CHECK(Loud(&g)); /* the stream ACX still holds comes back, proven again */
}

/* Random faults for a long time: whenever something is wrong the amps are quiet within the bound, and a doubt never
 * makes the held level louder. */
static void TestRandom(void)
{
    unsigned k, wrong = 0, opened = 0, faults = 0;
    g_case = "random";
    srand(5);
    Playable(&g, 0.7);
    for (k = 0; k < 4000u; k++) {
        uint32_t before = g.dvc[0], doubts = g.ss.sense_doubts;
        int r = rand() % 100, was = Loud(&g);
        if (g.ss.model.fault) {
            faults++;
            Playable(&g, 0.7);
            continue;
        }
        if (r < 3) g.bad = (enum bad)(1 + rand() % 10);
        else if (r < 40) g.bad = OK_;
        if (r == 41) g.lose = 1 + rand() % 6;
        if (r == 42) { Kind(&g, AA_SE_PAUSE); Go(&g, (unsigned)(rand() % 200)); Kind(&g, AA_SE_RUN); }
        g.worker_on = r != 43;
        if (r > 43 && r < 60) g.amp = (rand() % 10) / 10.0;
        Go(&g, 10u + (unsigned)(rand() % 60));
        if (g.ss.sense_doubts != doubts && was && Loud(&g))
            CHECK(g.dvc[0] >= before);
        wrong = (g.bad != OK_ && g.amp > 0.3) ? wrong + 1u : 0u;
        if (wrong > 12u)
            CHECK(!Loud(&g));
        opened += Loud(&g) ? 1u : 0u;
    }
    printf("random: open in %u of 4000 steps, %u restarts after a latched fault\n", opened, faults);
    CHECK(opened > 200u && faults > 5u); /* the run does cover both sides */
}

/* each defence on its own: the closed loop has two for some of these */
static void TestUnits(void)
{
    const struct aa_feed_block *b;
    struct aa_spk_ev ev;
    uint32_t dvc;
    g_case = "units";
    Playable(&g, 0.7);
    g.worker_on = 0;
    Go(&g, 60);
    CHECK(AaFeedPeek(&g.feed) != NULL);
    AaFeedStart(&g.feed);
    CHECK(AaFeedPeek(&g.feed) == NULL && g.feed.tail == g.feed.head); /* stale blocks are never handed out */
    CHECK(AaFeedPut(&g.feed, g_frames, N, g.now) && AaFeedPut(&g.feed, g_frames, N, g.now + MS(70)));
    AaFeedPop(&g.feed);
    b = AaFeedPeek(&g.feed);
    CHECK(b && !b->gap && b->capture_start == g.now); /* 70 ms after the last one: as old as it may be */
    CHECK(AaFeedPut(&g.feed, g_frames, N, g.now + MS(146)) && AaFeedPut(&g.feed, g_frames, N, g.now + MS(147)));
    CHECK(g.feed.gaps == 2u); /* too late, too early */
    AaFeedStop(&g.feed);
    CHECK(AaFeedPeek(&g.feed) == NULL);

    Playable(&g, 0.7);
    g.worker_on = 0;
    dvc = g.dvc[0];
    CHECK(AaFeedPut(&g.feed, NULL, 0, g.now)); /* the capture's DMA error */
    b = AaFeedPeek(&g.feed);
    CHECK(b && b->bad);
    ev = SsSenseFeed(&g.ss, b, g.now);
    CHECK(ev.kind == AA_SE_SENSE_LOCKED && g.ss.prot.state == SP_STATE_LOCKED && g.ss.prot.model_stale);
    CHECK(SpAmpDvcReg(&g.ss.prot, g.ss.amp, 0) == FLOOR && dvc != FLOOR);
    Submit(&g, ev);
    CHECK(!Loud(&g) && g.ss.sense_last_why == SS_FEED_BAD);
    {
        struct ss_feed_rcpt r;
        SsFeedReceipt(&g.ss, &g.feed, &r);
        CHECK(sizeof(r) == 96u && r.bytes == 96u && r.version == 1u && r.doubts == 1u && r.why[SS_FEED_BAD] == 1u &&
              r.prot_state == (uint32_t)SP_STATE_LOCKED && r.held_dvc == FLOOR);
    }
    CHECK(AaFeedSqrt(0) == 0u && AaFeedSqrt(99) == 9u && AaFeedSqrt(~0ull) == 0xffffffffu);
}

int main(void)
{
#if AA_SPK_CEILING_ONLY
    fprintf(stderr, "this test needs the evidence-only model\n");
    return 1;
#else
    TestUnits();
    TestNormal();
    TestLost();
    TestStop();
    TestImplausible();
    TestRestart();
    TestRandom();
    if (g_failures) {
        fprintf(stderr, "apple_audio_spk_feed_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_spk_feed_test: ok\n");
    return 0;
#endif
}
