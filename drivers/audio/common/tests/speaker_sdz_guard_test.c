/*
 * The guest SDZ page protocol (speaker_sdz_page.c) against m1n1's own guard state machine:
 * hv_apple_audio_guard.c compiled with HV_APPLE_AUDIO_GUARD_HOST_TEST, its runtime layer
 * (hv_sdzg_rt_mmio: the lock, the 1 ms access wait, the dropped read) and its test fixture as
 * the "hardware" (fake pin, link, counter, getters).  Built by tests/test_apple_audio_core.py
 * twice when the m1n1 worktree is present: level RELEASE (-DHV_APPLE_AUDIO_SDZ_RAISE) and level
 * GUARD (every RELEASE DENIED(NOT_BUILT): the L7 probe).
 */
#include "hv_apple_audio_guard_fixture.h"
#include "speaker_sdz_page.h"

/* Layout constants of the two sides agree. */
_Static_assert(SDZP_ID_VALUE == HV_SDZG_ID_VALUE, "ID");
_Static_assert(SDZP_LAYOUT == HV_SDZG_LAYOUT_VERSION, "layout");
_Static_assert(SDZP_DROPPED == HV_SDZG_DROPPED_READ, "dropped read");
_Static_assert(SDZP_REG_CTRL == HV_SDZG_REG_CTRL && SDZP_REG_LEASE_MS == HV_SDZG_REG_LEASE_MS &&
                   SDZP_REG_STATUS == HV_SDZG_REG_STATUS && SDZP_REG_VERSION == HV_SDZG_REG_VERSION &&
                   SDZP_REG_GENERATION == HV_SDZG_REG_GENERATION && SDZP_REG_REVOKES == HV_SDZG_REG_REVOKES &&
                   SDZP_REG_REFUSALS == HV_SDZG_REG_REFUSALS && SDZP_REG_LAST_QUIESCE == HV_SDZG_REG_LAST_QUIESCE &&
                   SDZP_REG_TICK_GAP_MAX_US == HV_SDZG_REG_TICK_GAP_MAX_US &&
                   SDZP_REG_TICK_GAPS_LONG == HV_SDZG_REG_TICK_GAPS_LONG && SDZP_REG_REASONS == HV_SDZG_REG_REASONS &&
                   SDZP_REG_TICK_GAP_MAX_COVERED_US == HV_SDZG_REG_TICK_GAP_MAX_COVERED_US &&
                   SDZP_REG_TICK_GAPS_LONG_COVERED == HV_SDZG_REG_TICK_GAPS_LONG_COVERED &&
                   SDZP_REG_TICK_GAP_MAX_READ_US == HV_SDZG_REG_TICK_GAP_MAX_READ_US &&
                   SDZP_REG_TICK_SKIPS == HV_SDZG_REG_TICK_SKIPS &&
                   SDZP_REG_ACCESS_TIMEOUTS == HV_SDZG_REG_ACCESS_TIMEOUTS &&
                   SDZP_REG_GPIO_VIOLATIONS == HV_SDZG_REG_GPIO_VIOLATIONS &&
                   SDZP_REG_LINK_FAULTS == HV_SDZG_REG_LINK_FAULTS && SDZP_REG_LIVE == HV_SDZG_REG_LIVE &&
                   SDZP_REG_INHIBITS_CLEARED == HV_SDZG_REG_INHIBITS_CLEARED &&
                   SDZP_REG_POLL_GAP_MAX_US(3) == HV_SDZG_REG_POLL_GAP_MAX_US(3) &&
                   SDZP_REG_QUIESCE_REVOKES(9) == HV_SDZG_REG_QUIESCE_REVOKES(9) &&
                   SDZP_REG_QUIESCE_IDLE(12) == HV_SDZG_REG_QUIESCE_IDLE(12) &&
                   SDZP_QUIESCE_REASONS == HV_SDZG_QUIESCE_COUNT && SDZP_CPUS == HV_SDZG_MAX_CPUS,
               "registers");
_Static_assert(SDZP_LEASE_MS_MAX == HV_SDZG_LEASE_MS_MAX && SDZP_LEASE_MS_MIN == HV_SDZG_LEASE_MS_MIN, "lease");
_Static_assert(SDZP_MIN_LOW == SDZP_MS(HV_SDZG_MIN_LOW_MS), "low time");
#define EQ(a, b) ((int)(a) == (int)(b))
_Static_assert(EQ(SDZP_R_NOT_BUILT, HV_SDZG_REASON_NOT_BUILT) && EQ(SDZP_R_PLATFORM, HV_SDZG_REASON_PLATFORM) &&
                   EQ(SDZP_R_NOT_ARMED, HV_SDZG_REASON_NOT_ARMED) && EQ(SDZP_R_RESET, HV_SDZG_REASON_RESET) &&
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
static unsigned g_wide;  /* accesses of any other width (the io offers none) */
static u64 g_ctrl_delay; /* the guest is preempted this long right before its next CTRL write */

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
    if (off == SDZP_REG_CTRL && g_ctrl_delay) {
        g_f.now += g_ctrl_delay;
        g_ctrl_delay = 0;
    }
    hv_sdzg_rt_mmio(&g_rt, 0, HV_SDZG_IPA + off, true, 2, &v);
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
    g_ctrl_delay = 0;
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
    CHECK(g_rt.g.refused[HV_SDZG_REFUSED_WIDTH] == 0 && g_rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 0 &&
          g_rt.g.refused[HV_SDZG_REFUSED_RO] == 0 && g_rt.g.refused[HV_SDZG_REFUSED_OPCODE] == 0);
    CHECK(g_wide == 0);
}

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
static struct hv_sdzg_facts Facts(bool platform, bool armed, bool cadence)
{
    struct hv_sdzg_facts f = {true, platform, armed, cadence};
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
    for (k = 0; k < 20; k++) {
        rt_run(&g_rt, &g_f, MS(40));
        r = SdzpRenew(&p, 60u);
        CHECK(r.cls == SDZP_OK && g_f.level == 1);
    }
    r = SdzpDrop(&p);
    CHECK(r.cls == SDZP_OK && g_f.level == 0 && g_rt.g.state == HV_SDZG_LOW);
    /* the next grant waits for our own 10 ms low time; then it is granted */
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

    fa = Facts(true, false, true);
    Setup(&p, &fa);
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_R_NOT_ARMED && p.hard);

    fa = Facts(true, true, false);
    Setup(&p, &fa);
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_R_CADENCE && p.hard);

    Setup(&p, &rt_facts_ok);
    g_f.amp_refused = true;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_AMP_BUS && g_rt.g.state == HV_SDZG_LOW); /* code 17 via REASONS */

    Setup(&p, &rt_facts_ok);
    g_f.filter = false;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_FILTER);

    Setup(&p, &rt_facts_ok);
    g_f.cpus = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_CPUS);

    Setup(&p, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_PSCI, 0);
    rt_run(&g_rt, &g_f, MS(20));
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_RESET);

    /* transient ones: the speaker stays muted and the page is LOW again */
    Setup(&p, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0); /* no tick since: inhibited */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_INHIBITED && g_rt.g.state == HV_SDZG_LOW && !p.hard);

    Setup(&p, &rt_facts_ok);
    g_f.now += MS(60); /* no tick, no poll within 40 ms */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_TICK_STALE);

    Setup(&p, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_PROXY, 0); /* drives SDZ low now */
    rt_run(&g_rt, &g_f, MS(2));                             /* a tick clears the inhibit; < 10 ms low */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_R_LOW_TIME); /* code 18 via REASONS */
    CHECK(g_f.highs == 0);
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

    /* LATE_RENEW: no tick or poll ran; LEASE_MS lands before the deadline, the guest is
     * preempted, and its CTRL lands after it (a LEASE_MS access past the deadline would already
     * see EXPIRED: every access checks the deadline first) */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 30u).cls == SDZP_OK);
    g_f.now += MS(30) - US(5);
    g_ctrl_delay = US(10);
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

    /* QUIESCE: an EL2 path stopped the tick while granted */
    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    hv_sdzg_rt_quiesce(&g_rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(g_f.level == 0);
    rt_run(&g_rt, &g_f, MS(5));
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_QUIESCE && r.low);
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
    hv_sdzg_rt_quiesce(&g_rt, 2, HV_SDZG_QUIESCE_WDT_BARK, 0); /* level: inhibited until a tick */
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_QUIESCE && g_rt.g.state == HV_SDZG_LOW && p.retry_pending);
    /* at once: deferred locally */
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_L_DEFERRED);
    /* the retry time passes, but no guard tick ran: m1n1 says INHIBITED, we DROP and back off */
    t = p.retry_at;
    g_f.now = t * 24ull / 10ull + 1u;
    hv_sdzg_rt_poll(&g_rt, 1); /* a poll keeps it "alive": the inhibit is the reason */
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

/* A page access that cannot get the guard lock within 1 ms is dropped: all ones. */
static void TestDroppedRead(void)
{
    struct sdzp p;
    struct sdzp_res r;

    Setup(&p, &rt_facts_ok);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    g_rt.owner = 6;          /* CPU 5 holds the guard lock and never returns */
    g_f.auto_step = US(100); /* the access wait loop sees the clock move */
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_LOST && p.hard && g_rt.g.access_timeouts >= 1);
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_L_LATCHED);
    g_rt.owner = 0;
    g_f.auto_step = 0;
    /* the lease the driver asked for was never applied: m1n1 keeps the old deadline and ends it */
    rt_run(&g_rt, &g_f, MS(260));
    CHECK(g_f.level == 0);
    CHECK(SdzpDrop(&p).cls == SDZP_OK); /* DROP is never refused locally */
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

/* L7: the driver asks and counts, at either level, without any amp access. */
static void TestProbe(void)
{
    struct sdzp p;
    struct sdzp_probe pr;
    struct sdzp_rcpt rc;
    struct hv_sdzg_facts fa = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000);

    Setup(&p, &fa);
    rt_run(&g_rt, &g_f, MS(5));
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.asked && pr.id == HV_SDZG_ID_VALUE && pr.version == HV_SDZG_LAYOUT_VERSION);
    CHECK(g_rt.g.state == HV_SDZG_LOW && g_f.level == 0);
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    CHECK(pr.granted && pr.cls == SDZP_OK && g_f.highs == 1); /* RELEASE level: granted, DROPped at once */
#else
    CHECK(!pr.granted && pr.cls == SDZP_HARD && pr.reason == SDZP_R_NOT_BUILT && g_f.highs == 0 && p.hard);
    CHECK(HV_SDZG_STATUS_STATE(pr.release_status) == HV_SDZG_DENIED &&
          HV_SDZG_STATUS_REASON(pr.release_status) == HV_SDZG_REASON_NOT_BUILT);
    CHECK((pr.release_reasons & 0xffu) == HV_SDZG_REASON_NOT_BUILT &&
          ((pr.release_reasons >> 16) & 0xffu) == HV_SDZG_RESULT_DENIED);
    /* A DENIED RELEASE is not a page "refusal" (REFUSALS counts refused accesses only): the
     * per-reason counts are the driver's own. */
    CHECK(pr.refusals_after == pr.refusals_before && p.by_reason[SDZP_R_NOT_BUILT] == 1);
#endif
    hv_sdzg_rt_quiesce(&g_rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    rt_run(&g_rt, &g_f, MS(100));
    hv_sdzg_rt_poll(&g_rt, 2);
    g_f.now += MS(9);
    hv_sdzg_rt_poll(&g_rt, 2);
    SdzpReceipt(&p, &pr, &rc);
    CHECK(rc.id == HV_SDZG_ID_VALUE && rc.layout == HV_SDZG_LAYOUT_VERSION);
    CHECK(rc.generation == g_rt.g.generation && rc.revokes_page == g_rt.g.revokes);
    CHECK(rc.quiesce_idle[HV_SDZG_QUIESCE_PROXY] == 1 && (rc.last_quiesce & 0xffu) == HV_SDZG_QUIESCE_PROXY);
    CHECK(rc.inhibits_cleared == g_rt.g.inhibits_cleared && rc.inhibits_cleared >= 1);
    CHECK(rc.poll_gap_max_us[2] == 9000u);
    CHECK(rc.live & HV_SDZG_LIVE_ALIVE);
    CHECK(rc.access_timeouts == 0 && rc.gpio_violations == 0 && rc.link_faults == 0);
    CHECK(rc.probe_flags & 1u);
    After();
}

int main(void)
{
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    TestCycle();
    TestRefusals();
    TestRevokes();
    TestInhibitThenReacquire();
    TestGenerationChange();
    TestDroppedRead();
    TestMinimumLease();
    printf("level RELEASE\n");
#else
    (void)RunTo; /* helpers of the RELEASE-level tests */
    (void)rt_wr;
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
