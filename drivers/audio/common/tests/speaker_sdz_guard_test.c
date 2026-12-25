/*
 * The guest SDZ page protocol v4 (speaker_sdz_page.c) against m1n1's own guard state machine,
 * layout 5 (m1n1 2cae8193): hv_apple_audio_guard.c compiled with HV_APPLE_AUDIO_GUARD_HOST_TEST, its runtime layer
 * (hv_sdzg_rt_mmio: the lock, the 1 ms access wait, the dropped access) and its test fixture as the
 * "hardware" (fake pin, link, counter, getters).  Built by tests/test_apple_audio_core.py twice
 * when the m1n1 worktree is present: level RELEASE (-DHV_APPLE_AUDIO_SDZ_RAISE) and level GUARD
 * (every RELEASE DENIED(NOT_BUILT): the L7 probe).
 */
#include "hv_apple_audio_guard_fixture.h"
#include "speaker_sdz_page.h"

#define EQ(a, b) ((int)(a) == (int)(b))

/* Layout constants of the two sides agree. */
_Static_assert(SDZP_ID_VALUE == HV_SDZG_ID_VALUE, "ID");
_Static_assert(SDZP_LAYOUT == HV_SDZG_LAYOUT_VERSION, "layout");
_Static_assert(SDZP_DROPPED == HV_SDZG_DROPPED_READ, "dropped read");
_Static_assert(SDZP_REG_CTRL == HV_SDZG_REG_CTRL && SDZP_REG_LEASE_MS == HV_SDZG_REG_LEASE_MS &&
                   SDZP_REG_STATUS == HV_SDZG_REG_STATUS && SDZP_REG_VERSION == HV_SDZG_REG_VERSION &&
                   SDZP_REG_GENERATION == HV_SDZG_REG_GENERATION && SDZP_REG_REVOKES == HV_SDZG_REG_REVOKES &&
                   SDZP_REG_REFUSALS == HV_SDZG_REG_REFUSALS && SDZP_REG_LAST_QUIESCE == HV_SDZG_REG_LAST_QUIESCE &&
                   SDZP_REG_TICK_GAP_MAX_US == HV_SDZG_REG_TICK_GAP_MAX_US &&
                   SDZP_REG_TICK_GAPS_LONG == HV_SDZG_REG_TICK_GAPS_LONG && SDZP_REG_RESULT == HV_SDZG_REG_RESULT &&
                   SDZP_REG_TICK_GAP_MAX_COVERED_US == HV_SDZG_REG_TICK_GAP_MAX_COVERED_US &&
                   SDZP_REG_TICK_GAPS_LONG_COVERED == HV_SDZG_REG_TICK_GAPS_LONG_COVERED &&
                   SDZP_REG_TICK_GAP_MAX_READ_US == HV_SDZG_REG_TICK_GAP_MAX_READ_US &&
                   SDZP_REG_TICK_SKIPS == HV_SDZG_REG_TICK_SKIPS &&
                   SDZP_REG_ACCESS_TIMEOUTS == HV_SDZG_REG_ACCESS_TIMEOUTS &&
                   SDZP_REG_GPIO_VIOLATIONS == HV_SDZG_REG_GPIO_VIOLATIONS &&
                   SDZP_REG_LINK_FAULTS == HV_SDZG_REG_LINK_FAULTS && SDZP_REG_FACTS == HV_SDZG_REG_FACTS &&
                   SDZP_REG_INHIBITS_CLEARED == HV_SDZG_REG_INHIBITS_CLEARED &&
                   SDZP_REG_DENIALS == HV_SDZG_REG_DENIALS && SDZP_REG_REASONS == HV_SDZG_REG_REASONS &&
                   SDZP_REG_LONG_GAPS_SEEN == HV_SDZG_REG_LONG_GAPS_SEEN &&
                   SDZP_REG_POLL_GAP_MAX_US(3) == HV_SDZG_REG_POLL_GAP_MAX_US(3) &&
                   SDZP_REG_POLL_GAP_MAX_READ_US(5) == HV_SDZG_REG_POLL_GAP_MAX_READ_US(5) &&
                   SDZP_REG_POLL_GAP_MAX_COVERED_US(15) == HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(15) &&
                   SDZP_REG_DENY(31) == HV_SDZG_REG_DENY(31) && SDZP_REG_LONG_GAP(7) == HV_SDZG_REG_LONG_GAP(7) &&
                   SDZP_REG_QUIESCE_REVOKES(13) == HV_SDZG_REG_QUIESCE_REVOKES(13) &&
                   SDZP_REG_QUIESCE_IDLE(12) == HV_SDZG_REG_QUIESCE_IDLE(12) &&
                   SDZP_QUIESCE_REASONS == HV_SDZG_QUIESCE_COUNT && SDZP_CPUS == HV_SDZG_MAX_CPUS &&
                   SDZP_DENY_SLOTS == HV_SDZG_DENY_SLOTS && SDZP_LONG_GAP_SLOTS == HV_SDZG_LONG_GAP_SLOTS &&
                   SDZP_LONG_GAP_WORDS == HV_SDZG_LONG_GAP_WORDS * HV_SDZG_LONG_GAP_SLOTS &&
                   SDZP_REG_LONG_GAP(1) - SDZP_REG_LONG_GAP(0) == 4u * HV_SDZG_LONG_GAP_WORDS &&
                   SDZP_REG_COVERED_GAP_MAX_US(14) == HV_SDZG_REG_COVERED_GAP_MAX_US(14) && SDZP_COVER_REASONS == HV_SDZG_QUIESCE_COUNT &&
                   SDZP_REG_QUIESCE_REVOKES(14) == HV_SDZG_REG_QUIESCE_REVOKES(14) &&
                   SDZP_REG_QUIESCE_IDLE(14) == HV_SDZG_REG_QUIESCE_IDLE(14) &&
                   SDZP_REG_REENTRY_LOWS == HV_SDZG_REG_REENTRY_LOWS && SDZP_QUIESCE_STAGE2 == HV_SDZG_QUIESCE_STAGE2,
               "registers");
_Static_assert(SDZP_CTRL(2, 250, 0xbeef) == HV_SDZG_CTRL(2, 250, 0xbeef) &&
                   SDZP_CTRL(SDZP_CTRL_CLEAR_MAX, 0, 1) == HV_SDZG_CTRL(HV_SDZG_CTRL_CLEAR_MAX, 0, 1) &&
                   SDZP_RESULT_SEQ(0x12345678u) == HV_SDZG_RESULT_SEQ(0x12345678u) &&
                   SDZP_RESULT_CODE(0x12345678u) == HV_SDZG_RESULT_CODE(0x12345678u) &&
                   SDZP_RESULT_REASON(0x12345678u) == HV_SDZG_RESULT_REASON(0x12345678u),
               "ctrl/result");
_Static_assert(SDZP_FACT_RELEASE_LEVEL == HV_SDZG_FACT_RELEASE_LEVEL && SDZP_FACT_PLATFORM == HV_SDZG_FACT_PLATFORM &&
                   SDZP_FACT_ARMED == HV_SDZG_FACT_ARMED && SDZP_FACT_CADENCE == HV_SDZG_FACT_CADENCE &&
                   SDZP_FACT_AMP_BUS_OK == HV_SDZG_FACT_AMP_BUS_OK && SDZP_FACT_FILTER_DENY == HV_SDZG_FACT_FILTER_DENY &&
                   SDZP_FACT_LATCHED == HV_SDZG_FACT_LATCHED && SDZP_FACT_INHIBITED == HV_SDZG_FACT_INHIBITED &&
                   SDZP_FACT_ALIVE == HV_SDZG_FACT_ALIVE && SDZP_FACT_LOW_OK == HV_SDZG_FACT_LOW_OK &&
                   SDZP_FACT_CPUS_OK == HV_SDZG_FACT_CPUS_OK,
               "facts");
_Static_assert(EQ(SDZP_RES_OK, HV_SDZG_RESULT_OK) && EQ(SDZP_RES_DENIED, HV_SDZG_RESULT_DENIED) &&
                   EQ(SDZP_RES_REVOKED, HV_SDZG_RESULT_REVOKED) &&
                   EQ(SDZP_RES_REFUSED_STATE, HV_SDZG_RESULT_REFUSED_STATE) &&
                   EQ(SDZP_RES_BAD_OPCODE, HV_SDZG_RESULT_BAD_OPCODE) && EQ(SDZP_RES_BAD_LEASE, HV_SDZG_RESULT_BAD_LEASE),
               "results");
_Static_assert(SDZP_LEASE_MS_MAX == HV_SDZG_LEASE_MS_MAX && SDZP_LEASE_MS_MIN == HV_SDZG_LEASE_MS_MIN, "lease");
_Static_assert(SDZP_MIN_LOW == SDZP_MS(HV_SDZG_MIN_LOW_MS), "low time");
_Static_assert(EQ(SDZP_R_NOT_BUILT, HV_SDZG_REASON_NOT_BUILT) && EQ(SDZP_R_PLATFORM, HV_SDZG_REASON_PLATFORM) &&
                   EQ(SDZP_R_NOT_ARMED, HV_SDZG_REASON_NOT_ARMED) && EQ(SDZP_R_LATCHED, HV_SDZG_REASON_LATCHED) &&
                   EQ(SDZP_R_LEASE, HV_SDZG_REASON_LEASE) && EQ(SDZP_R_CADENCE, HV_SDZG_REASON_CADENCE) &&
                   EQ(SDZP_R_INHIBITED, HV_SDZG_REASON_INHIBITED) && EQ(SDZP_R_EXPIRED, HV_SDZG_REASON_EXPIRED) &&
                   EQ(SDZP_R_LATE_RENEW, HV_SDZG_REASON_LATE_RENEW) && EQ(SDZP_R_LINK_OFF, HV_SDZG_REASON_LINK_OFF) &&
                   EQ(SDZP_R_PROTOCOL, HV_SDZG_REASON_PROTOCOL) && EQ(SDZP_R_QUIESCE, HV_SDZG_REASON_QUIESCE) &&
                   EQ(SDZP_R_TICK_STALE, HV_SDZG_REASON_TICK_STALE) && EQ(SDZP_R_CPUS, HV_SDZG_REASON_CPUS) &&
                   EQ(SDZP_R_FILTER, HV_SDZG_REASON_FILTER) && EQ(SDZP_R_AMP_BUS, HV_SDZG_REASON_AMP_BUS) &&
                   EQ(SDZP_R_LOW_TIME, HV_SDZG_REASON_LOW_TIME),
               "reasons");

static struct hv_sdzg_rt g_rt;
static struct fake g_f;
static int g_malform_next_drop; /* the next DROP carries a reserved bit (round 5: honoured, BAD_OPCODE) */
static int g_lose_next_ctrl; /* the next CTRL write is dropped (guard lock held past the 1 ms wait) */
static int g_foreign_next;   /* another writer's CTRL lands right after our next one */

static uint32_t GRead(void *ctx, uint32_t off)
{
    u64 v = 0;
    (void)ctx;
    hv_sdzg_rt_mmio(&g_rt, 0, HV_SDZG_IPA + off, false, 2, &v);
    return (uint32_t)v;
}

static void GWrite(void *ctx, uint32_t off, uint32_t value)
{
    u64 v = value;
    (void)ctx;
    if (off == SDZP_REG_CTRL && g_malform_next_drop && HV_SDZG_CTRL_OP(v) == HV_SDZG_CTRL_DROP) {
        g_malform_next_drop = 0;
        v |= 0x10000000u; /* CTRL [31:28] must be 0 */
    }
    if (off == SDZP_REG_CTRL && g_lose_next_ctrl) {
        u64 step = g_f.auto_step;
        g_lose_next_ctrl--;
        g_rt.owner = 6; /* CPU 5 holds the guard lock */
        g_f.auto_step = US(100);
        hv_sdzg_rt_mmio(&g_rt, 0, HV_SDZG_IPA + off, true, 2, &v);
        g_rt.owner = 0;
        g_f.auto_step = step;
        return;
    }
    hv_sdzg_rt_mmio(&g_rt, 0, HV_SDZG_IPA + off, true, 2, &v);
    if (off == SDZP_REG_CTRL && g_foreign_next) {
        u64 w = HV_SDZG_CTRL(HV_SDZG_CTRL_CLEAR_MAX, 0, 0x7777u);
        g_foreign_next = 0;
        hv_sdzg_rt_mmio(&g_rt, 3, HV_SDZG_IPA + HV_SDZG_REG_CTRL, true, 2, &w);
    }
}

/* 24 MHz counter -> 100 ns */
static uint64_t GNow(void *ctx)
{
    (void)ctx;
    return g_f.now * 10ull / 24ull;
}

static const struct sdzp_io g_io = {GRead, GWrite, GNow, NULL};

static void Setup(struct sdzp *p, const struct hv_sdzg_facts *facts)
{
    rt_setup(&g_rt, &g_f, facts);
    g_lose_next_ctrl = g_foreign_next = g_malform_next_drop = 0;
    CHECK(rt_rd(&g_rt, 0, HV_SDZG_REG_ID) == HV_SDZG_ID_VALUE);
    memset(p, 0, sizeof(*p));
    CHECK(SdzpAttach(p, &g_io) == 0);
}

/* Let the guest clock reach t (100 ns) with the guard tick running. */
static void RunTo(uint64_t t100)
{
    u64 target = t100 * 24ull / 10ull + 1u;
    if (target > g_f.now)
        rt_run(&g_rt, &g_f, target - g_f.now);
}

static void After(void)
{
    if (g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] || g_rt.g.refused[HV_SDZG_REFUSED_RO])
        printf("refused opcode %u ro %u offset %u width %u\n", g_rt.g.refused[HV_SDZG_REFUSED_OPCODE],
               g_rt.g.refused[HV_SDZG_REFUSED_RO], g_rt.g.refused[HV_SDZG_REFUSED_OFFSET], g_rt.g.refused[HV_SDZG_REFUSED_WIDTH]);
    CHECK(g_rt.g.refused[HV_SDZG_REFUSED_WIDTH] == 0 && g_rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 0 &&
          g_rt.g.refused[HV_SDZG_REFUSED_RO] == 0 && g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] == 0);
}

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
static struct hv_sdzg_facts Facts(bool platform, bool armed, bool cadence)
{
    struct hv_sdzg_facts f = {true, platform, armed, cadence, 8};
    return f;
}

static void TestCycle(void)
{
    struct sdzp p;
    struct sdzp_res r;
    int k;

    Setup(&p, &rt_facts_ok);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && g_f.level == 1 && g_rt.g.state == HV_SDZG_GRANTED && p.generation == 1u);
    CHECK(rt_rd(&g_rt, 0, HV_SDZG_REG_LEASE_MS) == 250u);
    for (k = 0; k < 20; k++) {
        rt_run(&g_rt, &g_f, MS(40));
        r = SdzpRenew(&p, 60u);
        CHECK(r.cls == SDZP_OK && g_f.level == 1);
    }
    r = SdzpDrop(&p);
    CHECK(r.cls == SDZP_OK && g_f.level == 0 && g_rt.g.state == HV_SDZG_LOW);
    /* low time from the last high: our grant ended; the next grant waits 10 ms, then is granted */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_DEFERRED && g_f.level == 0);
    RunTo(p.low_at + SDZP_MIN_LOW);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && g_f.level == 1 && p.generation == 2u);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
    After();
}

/* Every refusal the guard can produce at RELEASE, through its real conditions. */
static void TestRefusals(void)
{
    struct sdzp p;
    struct sdzp_res r;
    struct hv_sdzg_facts fa;

    fa = Facts(false, true, true);
    Setup(&p, &fa);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_PLATFORM && g_rt.g.state == HV_SDZG_LOW && p.hard);
    CHECK(rt_rd(&g_rt, 0, HV_SDZG_REG_DENY(SDZP_R_PLATFORM)) == 1u && rt_rd(&g_rt, 0, HV_SDZG_REG_DENIALS) == 1u);

    fa = Facts(true, false, true);
    Setup(&p, &fa);
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_R_NOT_ARMED && p.hard);

    fa = Facts(true, true, false);
    Setup(&p, &fa);
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_R_CADENCE && p.hard);

    Setup(&p, &rt_facts_ok);
    g_f.amp_refused = true;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_AMP_BUS && g_rt.g.state == HV_SDZG_LOW); /* code 17 in RESULT */

    Setup(&p, &rt_facts_ok);
    g_f.filter = false;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_FILTER);

    Setup(&p, &rt_facts_ok);
    g_f.cpus = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_CPUS);

    /* LATCHED: a terminal quiesce (PSCI) */
    Setup(&p, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_PSCI, 0);
    rt_run(&g_rt, &g_f, MS(20));
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_LATCHED);

    /* transient ones: the speaker stays muted and the page is LOW again */
    Setup(&p, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0); /* no tick since: inhibited */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_INHIBITED && g_rt.g.state == HV_SDZG_LOW && !p.hard);
    CHECK(p.low_at == 0); /* the DROP from DENIED ended no high */

    Setup(&p, &rt_facts_ok);
    g_f.now += MS(60);           /* no executed tick within 40 ms ... */
    hv_sdzg_rt_poll(&g_rt, 1);   /* ... and a poll does not count (layout 4) */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_TICK_STALE);

    /* LOW_TIME: SDZ was high (someone's grant) less than 10 ms ago */
    Setup(&p, &rt_facts_ok);
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_LEASE_MS, 250) && rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(g_f.level == 1);
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&g_rt, &g_f, MS(2));
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_LOW_TIME && SDZP_RESULT_REASON(p.last_result) == SDZP_R_LOW_TIME);
    /* the DROP from DENIED does not restart the low time: 10 ms after the high, a grant */
    rt_run(&g_rt, &g_f, MS(9));
    CHECK(rt_rd(&g_rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_LOW_OK);
    CHECK(g_f.highs == 1);
    After();
}

static void TestRevokes(void)
{
    struct sdzp p;
    struct sdzp_res r;

    /* EXPIRED: the lease ran out under the guard tick before the RENEW */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 50u).cls == SDZP_OK);
    rt_run(&g_rt, &g_f, MS(60));
    CHECK(g_f.level == 0);
    r = SdzpRenew(&p, 50u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_EXPIRED && r.low && g_rt.g.state == HV_SDZG_LOW && p.revokes == 1);

    /* LATE_RENEW: no tick ran, the RENEW lands at the deadline (one CTRL write: no access before it) */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 30u).cls == SDZP_OK);
    g_f.now += MS(30);
    r = SdzpRenew(&p, 30u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_LATE_RENEW && g_f.level == 0);

    /* LINK_OFF: the speaker TX SERDES ran during the grant, then stopped */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    g_f.link = HV_SDZG_SERDES_STATUS_EN;
    rt_run(&g_rt, &g_f, MS(20));
    g_f.link = 0;
    rt_run(&g_rt, &g_f, MS(20));
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_LINK_OFF && g_f.level == 0);

    /* QUIESCE: a non-terminal stop (proxy, CPU_OFF) while granted */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    hv_sdzg_rt_quiesce(&g_rt, 1, HV_SDZG_QUIESCE_CPU_OFF, 0);
    CHECK(g_f.level == 0);
    rt_run(&g_rt, &g_f, MS(5));
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_QUIESCE && r.low);
    After();
}

/* A terminal quiesce latches: revoked with LATCHED, HARD, and no grant ever again (until re-init). */
static void TestLatched(void)
{
    struct sdzp p, q;
    struct sdzp_res r;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && g_f.highs == 1);
    hv_sdzg_rt_quiesce(&g_rt, 2, HV_SDZG_QUIESCE_WDT_BARK, 0);
    CHECK(g_f.level == 0);
    rt_run(&g_rt, &g_f, MS(100)); /* ticks run again: the inhibit clears, the latch does not */
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_LATCHED && r.low && p.hard && g_rt.g.state == HV_SDZG_LOW);
    CHECK(rt_rd(&g_rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_LATCHED);
    /* even a fresh driver instance (device restart) is denied while m1n1 stays latched */
    memset(&q, 0, sizeof(q));
    CHECK(SdzpAttach(&q, &g_io) == 0);
    RunTo(GNow(NULL) + SDZP_MS(20));
    r = SdzpRelease(&q, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_LATCHED && g_f.highs == 1);
    After();
}

/* Inhibit after a quiesce: no grant until a guard tick has run and our 10 ms low time passed. */
static void TestInhibitThenReacquire(void)
{
    struct sdzp p;
    struct sdzp_res r;
    uint64_t t;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    hv_sdzg_rt_quiesce(&g_rt, 2, HV_SDZG_QUIESCE_PROXY, 0); /* level: inhibited until a tick */
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_QUIESCE && g_rt.g.state == HV_SDZG_LOW && p.retry_pending);
    /* at once: deferred locally */
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_L_DEFERRED);
    /* the retry time passes, but no guard tick ran: m1n1 says INHIBITED, we DROP and back off */
    t = p.retry_at;
    g_f.now = t * 24ull / 10ull + 1u;
    CHECK(SdzpRetryDue(&p));
    SdzpRetryTaken(&p);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_INHIBITED && g_f.highs == 1 && g_f.level == 0);
    /* ticks run again; after the retry time a RELEASE is granted */
    RunTo(p.retry_at);
    CHECK(SdzpRetryDue(&p));
    SdzpRetryTaken(&p);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && g_f.level == 1 && g_f.highs == 2 && p.generation == 2u);
    After();
}

/* A revoke and someone else's grant between two of our renews: the generation tells. */
static void TestGenerationChange(void)
{
    struct sdzp p;
    struct sdzp_res r;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && p.generation == 1u);
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&g_rt, &g_f, MS(12));
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_LEASE_MS, 250) && rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(g_rt.g.state == HV_SDZG_GRANTED && g_rt.g.generation == 2u);
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_FAULT && r.reason == SDZP_L_GENERATION && !p.granted);
    CHECK(SdzpDrop(&p).cls == SDZP_OK && g_f.level == 0);
}

/* A lost CTRL (RESULT unchanged) and a foreign writer (another sequence). */
static void TestLostAndForeign(void)
{
    struct sdzp p;
    struct sdzp_res r;

    /* a dropped RELEASE write (RESULT echoes the previous command) is written again with the same
     * sequence: m1n1 grants it (item 5, F-C2), with the lease recomputed at the resend */
    Setup(&p, &rt_facts_ok);
    g_lose_next_ctrl = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && p.ctrl_resends == 1u && g_rt.g.state == HV_SDZG_GRANTED && g_rt.g.access_timeouts == 1);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
    /* still dropped after the resends: nothing granted, HARD, DROP attempted */
    Setup(&p, &rt_facts_ok);
    g_lose_next_ctrl = (int)SDZP_CTRL_RESENDS + 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.hard && p.foreign == 1);
    CHECK(g_f.highs == 0 && g_rt.g.state == HV_SDZG_LOW && g_rt.g.access_timeouts == SDZP_CTRL_RESENDS + 1u);
    /* lost RENEW: the old deadline runs out on its own; the unverified DROP fails, the next one works */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 100u).cls == SDZP_OK);
    rt_run(&g_rt, &g_f, MS(50));
    g_lose_next_ctrl = (int)SDZP_CTRL_RESENDS + 1;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && !r.low && g_f.level == 1);
    rt_run(&g_rt, &g_f, MS(60));
    CHECK(g_f.level == 0 && g_rt.g.reason == HV_SDZG_REASON_EXPIRED);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
    /* foreign writer right after our RELEASE: our grant is not trusted and is dropped */
    Setup(&p, &rt_facts_ok);
    g_foreign_next = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.foreign == 1);
    CHECK(g_f.level == 0 && g_rt.g.state == HV_SDZG_LOW);
    After();
}

/* A page access that cannot get the guard lock within 1 ms is dropped: all ones.  F9: a transient
 * RETRY (not a lifetime latch), at most SDZP_LOST_CAP times. */
static void TestDroppedRead(void)
{
    struct sdzp p;
    struct sdzp_res r;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    g_rt.owner = 6;          /* CPU 5 holds the guard lock */
    g_f.auto_step = US(100); /* the access wait loop sees the clock move */
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LOST && !p.hard && g_rt.g.access_timeouts >= 1);
    g_rt.owner = 0;
    g_f.auto_step = 0;
    /* the lease the driver asked for was never applied: m1n1 keeps the old deadline and ends it */
    rt_run(&g_rt, &g_f, MS(260));
    CHECK(g_f.level == 0);
    CHECK(SdzpDrop(&p).cls == SDZP_OK); /* DROP is never refused locally */
    /* the lock is free again: after the retry time a new grant */
    RunTo(p.retry_at > p.low_at + SDZP_MIN_LOW ? p.retry_at : p.low_at + SDZP_MIN_LOW);
    SdzpRetryTaken(&p);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && g_f.level == 1);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
}

/* B6 / F8: sequence 0 is never sent; a fresh instance continues after the RESULT it finds. */
static void TestSequence(void)
{
    struct sdzp p, q;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && HV_SDZG_RESULT_SEQ(rt_rd(&g_rt, 0, HV_SDZG_REG_RESULT)) == p.seq);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
    memset(&q, 0, sizeof(q));
    CHECK(SdzpAttach(&q, &g_io) == 0 && q.seq == p.seq);
    p.seq = 0xffffu; /* wrap: the next command carries 1, the guard accepts it */
    RunTo(p.low_at + SDZP_MIN_LOW);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && p.seq == 1u);
    CHECK(g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] == 0);
    CHECK(SdzpDrop(&p).cls == SDZP_OK);
}

/* BAD_LEASE: the guard's answer to a lease field out of range (the protocol never sends one:
 * 0 is refused locally, above 250 is clamped). */
static void TestBadLease(void)
{
    struct sdzp p;
    u32 res;

    Setup(&p, &rt_facts_ok);
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_LEASE_MS, 0) && rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    res = rt_rd(&g_rt, 0, HV_SDZG_REG_RESULT);
    CHECK(HV_SDZG_RESULT_CODE(res) == HV_SDZG_RESULT_BAD_LEASE && HV_SDZG_RESULT_REASON(res) == HV_SDZG_REASON_LEASE);
    CHECK(SdzpClassify(HV_SDZG_RESULT_REASON(res)) == SDZP_HARD);
    CHECK(rt_wr(&g_rt, 3, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    CHECK(SdzpRelease(&p, 0u).reason == SDZP_L_LEASE && g_rt.g.state == HV_SDZG_LOW);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    CHECK(SdzpRelease(&p, 251u).cls == SDZP_OK && rt_rd(&g_rt, 0, HV_SDZG_REG_LEASE_MS) == 250u);
}

/* Finding 11: the smallest lease is 1 ms and m1n1 accepts it. */
static void TestMinimumLease(void)
{
    struct sdzp p;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 1u).cls == SDZP_OK && g_f.level == 1 && g_rt.g.lease_ms == 1u);
    rt_run(&g_rt, &g_f, MS(2));
    CHECK(g_f.level == 0 && g_rt.g.reason == HV_SDZG_REASON_EXPIRED);
    CHECK(SdzpRenew(&p, 1u).cls == SDZP_REVOKE);
}
#endif

/* L7: the driver asks and counts, at the GUARD level only, without any amp access. */
static void TestProbe(void)
{
    struct sdzp p;
    struct sdzp_probe pr;
    struct sdzp_rcpt rc;
#ifdef GUARD_SECONDARY_TICK /* m1n1 since the cadence fix also takes the secondaries' tick */
    struct hv_sdzg_facts fa = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 5000, 8);
#else
    struct hv_sdzg_facts fa = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 8);
#endif

    Setup(&p, &fa);
    rt_run(&g_rt, &g_f, MS(5));
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.id == HV_SDZG_ID_VALUE && pr.version == HV_SDZG_LAYOUT_VERSION && (pr.flags & SDZP_PROBE_RAN));
    CHECK(g_rt.g.state == HV_SDZG_LOW && g_f.level == 0 && g_f.highs == 0);
    CHECK(HV_SDZG_FACT_CPU_COUNT(pr.facts) == 8u && HV_SDZG_FACT_CPUS_ONLINE(pr.facts) == 8u);
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    /* RELEASE level: the inner FACTS check refuses to ask */
    CHECK((pr.facts & HV_SDZG_FACT_RELEASE_LEVEL) &&
          pr.flags == (SDZP_PROBE_RAN | SDZP_PROBE_NOT_ASKED_LEVEL) && p.releases == 0 && !p.hard);
#else
    CHECK(!(pr.facts & HV_SDZG_FACT_RELEASE_LEVEL) && pr.flags == (SDZP_PROBE_RAN | SDZP_PROBE_ASKED));
    CHECK(pr.cls == SDZP_HARD && pr.reason == SDZP_R_NOT_BUILT && p.hard);
    CHECK(HV_SDZG_STATUS_STATE(pr.release_status) == HV_SDZG_DENIED &&
          HV_SDZG_RESULT_CODE(pr.release_result) == HV_SDZG_RESULT_DENIED &&
          HV_SDZG_RESULT_REASON(pr.release_result) == HV_SDZG_REASON_NOT_BUILT &&
          HV_SDZG_RESULT_SEQ(pr.release_result) == p.seq - 1u); /* the DROP came after it */
    /* layout 4 counts the denial on the page: the L7 pass line reads it, the driver cross-checks */
    CHECK(pr.denials_after == pr.denials_before + 1u && p.by_reason[SDZP_R_NOT_BUILT] == 1);
#endif
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_STAGE2, 0); /* round 5: reason 14, non-terminal */
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    rt_run(&g_rt, &g_f, MS(100));
    g_f.now += MS(45); /* a long uncovered gap */
    rt_run(&g_rt, &g_f, MS(1));
    hv_sdzg_rt_poll(&g_rt, 2);
    g_f.now += MS(9);
    hv_sdzg_rt_poll(&g_rt, 2);
    SdzpReceipt(&p, &pr, &rc);
    CHECK(rc.id == HV_SDZG_ID_VALUE && rc.layout == HV_SDZG_LAYOUT_VERSION);
    CHECK(rc.generation == g_rt.g.generation && rc.revokes_page == g_rt.g.revokes);
    CHECK(rc.quiesce_idle[HV_SDZG_QUIESCE_PROXY] == 1 && (rc.last_quiesce & 0xffu) == HV_SDZG_QUIESCE_PROXY);
    CHECK(rc.inhibits_cleared >= 1 && rc.facts == rt_rd(&g_rt, 0, HV_SDZG_REG_FACTS) && (rc.facts & HV_SDZG_FACT_ALIVE));
    CHECK(rc.poll_gap_max_us[2] == 9000u && rc.poll_gap_max_read_us[2] == 9000u);
    CHECK(rc.long_gaps_seen == 1u && rc.long_gap[0] >= 45000u && rc.tick_gaps_long == 1u);
    CHECK(rc.long_gap[3] == rc.long_gap[0] && rc.long_gap[4] == HV_SDZG_NO_COVER_REASON); /* uncovered, no cover */
    CHECK(rc.covered_gap_max_us[HV_SDZG_QUIESCE_PROXY] == rt_rd(&g_rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(HV_SDZG_QUIESCE_PROXY)) &&
          rc.covered_gap_max_us[HV_SDZG_QUIESCE_PROXY] > 0u);
    CHECK(rc.result == rt_rd(&g_rt, 0, HV_SDZG_REG_RESULT) && rc.denials == rt_rd(&g_rt, 0, HV_SDZG_REG_DENIALS));
    /* round 5: reason 14 has its per-reason slots, COVERED_GAP_MAX_US[14] (STAGE2 never covers), REENTRY_LOWS */
    CHECK(rc.quiesce_idle[HV_SDZG_QUIESCE_STAGE2] == 1u &&
          rc.quiesce_idle[HV_SDZG_QUIESCE_STAGE2] == rt_rd(&g_rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_STAGE2)));
    CHECK(rc.covered_gap_max_us[HV_SDZG_QUIESCE_STAGE2] == rt_rd(&g_rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(HV_SDZG_QUIESCE_STAGE2)) &&
          rc.covered_gap_max_us[HV_SDZG_QUIESCE_STAGE2] == 0u);
    CHECK(rc.reentry_lows == rt_rd(&g_rt, 0, HV_SDZG_REG_REENTRY_LOWS));
    CHECK(rc.deny[SDZP_R_NOT_BUILT] == rt_rd(&g_rt, 0, HV_SDZG_REG_DENY(SDZP_R_NOT_BUILT)));
    CHECK(rc.access_timeouts == 0 && rc.gpio_violations == 0 && rc.link_faults == 0);
    CHECK(rc.probe_flags == pr.flags && rc.probe_facts == pr.facts);
    /* reads have no side effect: a second receipt reads the same maxima */
    {
        struct sdzp_rcpt rc2;
        SdzpReceipt(&p, &pr, &rc2);
        CHECK(rc2.tick_gap_max_read_us == rc.tick_gap_max_read_us && rc2.poll_gap_max_read_us[2] == 9000u);
    }
    /* CLEAR_MAX is an explicit command */
    CHECK(SdzpClearMax(&p) == 0 && rt_rd(&g_rt, 0, HV_SDZG_REG_POLL_GAP_MAX_READ_US(2)) == 0u &&
          rt_rd(&g_rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(2)) == 9000u);
    After();
}

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
/* Round 5: DROP is honoured even when malformed and answered BAD_OPCODE.  The guest never sends one, but
 * a DROP whose RESULT reads BAD_OPCODE (our sequence) with the page LOW is a verified drop, not a failed
 * one: SDZ is low. */
static void TestMalformedDrop(void)
{
    struct sdzp p;
    struct sdzp_res r;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && g_f.level == 1);
    g_malform_next_drop = 1;
    r = SdzpDrop(&p);
    CHECK(r.cls == SDZP_OK && !p.hard && p.drops_failed == 0u && p.drops_bad_opcode == 1u);
    CHECK(g_rt.g.state == HV_SDZG_LOW && g_f.level == 0);
    CHECK(HV_SDZG_RESULT_CODE(rt_rd(&g_rt, 0, HV_SDZG_REG_RESULT)) == HV_SDZG_RESULT_BAD_OPCODE &&
          HV_SDZG_RESULT_SEQ(rt_rd(&g_rt, 0, HV_SDZG_REG_RESULT)) == p.seq);
    /* the next grant works (the low time counted from the honoured DROP) */
    rt_run(&g_rt, &g_f, MS(12));
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && SdzpDrop(&p).cls == SDZP_OK && p.drops_bad_opcode == 1u);
    /* the guard counted exactly the one malformed write as an opcode refusal; nothing else was refused */
    CHECK(g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] == 1u);
    g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] = 0;
    After();
}
#endif

#if defined(AA_SPK_GUARD_TEST) && defined(HV_APPLE_AUDIO_SDZ_RAISE)
#include "speaker_supervisor.h"
extern const struct aa_machine *const g_aa_machines[];
/* Checkpoint 2 against m1n1's own guard: the driver goes silent, m1n1 alone ends the grant. */
static uint32_t g_lt_reg[2][256];
static uint64_t g_lt_high, g_lt_low;
static int LtRead(void *c, uint32_t a, uint32_t r, uint32_t *v) { (void)c; *v = g_lt_reg[a & 1u][r & 0xffu]; return 0; }
static int LtWrite(void *c, uint32_t a, uint32_t r, uint32_t v) { (void)c; g_lt_reg[a & 1u][r & 0xffu] = v; return 0; }
static uint64_t LtNow(void *c) { return GNow(c) / 10u; }
static void LtDelay(void *c, uint32_t us)
{
    uint64_t end = GNow(c) + (uint64_t)us * 10u, t;
    if (!g_lt_high && g_rt.g.state == HV_SDZG_GRANTED)
        g_lt_high = GNow(c);
    for (t = GNow(c); t < end; t += 10000u) { /* 1 ms steps: when the pin really goes low */
        RunTo(t + 10000u);
        if (g_lt_high && !g_lt_low && g_rt.g.state != HV_SDZG_GRANTED)
            g_lt_low = GNow(c);
    }
}
static const struct ss_amp_bus g_lt_bus = {LtRead, LtWrite, LtDelay, LtNow, NULL};

static void TestLeaseEndsWithoutTheDriver(void)
{
    static struct ss_ctx ss;
    struct hv_sdzg_facts facts = Facts(true, true, true);
    struct ss_gt_rcpt r;
    struct sdzp p;

    Setup(&p, &facts);
    memset(&ss, 0, sizeof(ss));
    CHECK(SsPrepare(&ss, g_aa_machines[0], 0, 0, GNow(NULL)) == 0 && SdzpAttach(&ss.page, &g_io) == 0);
    RunTo(GNow(NULL) + SDZP_MS(20));
    CHECK(SsLeaseTest(&ss, &g_lt_bus, &r) == 0);
    CHECK(r.result == SS_GT_OK && r.end_reason == SDZP_R_EXPIRED && r.end_low == 1u);
    CHECK(g_lt_high && g_lt_low && g_lt_low - g_lt_high <= SDZP_MS(260));
    CHECK(g_rt.g.state == HV_SDZG_LOW && g_rt.g.revokes == 1u);
    After();
}
#endif

int main(void)
{
#if defined(AA_SPK_GUARD_TEST) && defined(HV_APPLE_AUDIO_SDZ_RAISE)
    TestLeaseEndsWithoutTheDriver();
#endif
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    TestCycle();
    TestMalformedDrop();
    TestRefusals();
    TestRevokes();
    TestLatched();
    TestInhibitThenReacquire();
    TestGenerationChange();
    TestLostAndForeign();
    TestDroppedRead();
    TestSequence();
    TestBadLease();
    TestMinimumLease();
    printf("level RELEASE\n");
#else
    (void)RunTo; /* helpers of the RELEASE-level tests */
    printf("level GUARD\n");
#endif
    TestProbe();
    if (failures) {
        printf("speaker_sdz_guard_test: %d failures\n", failures);
        return 1;
    }
    printf("speaker_sdz_guard_test: ok\n");
    return 0;
}
