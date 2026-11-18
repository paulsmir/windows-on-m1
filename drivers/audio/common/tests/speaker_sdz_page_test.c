/*
 * Host test of the guest SDZ page protocol (speaker_sdz_page.c) and its supervisor wiring
 * (speaker_supervisor.c SsSdzRequest / SsActionDone / SsSdzRetryEvent) against a small fake of
 * m1n1's layout-3 guard page.  The same protocol also runs against m1n1's own guard state
 * machine in speaker_sdz_guard_test.c (when that worktree is present).
 *
 * Covered: the access order (32-bit only, LEASE_MS written and read back before CTRL), the
 * class of every reason code, RELEASE -> RENEW... -> DROP, each refusal with the page DROPped
 * after it, the hard latch (no further page access), retry pacing (10 ms after our DROP,
 * backoff), a revoke between renews, a generation change, all-ones reads, lease bounds, a stale
 * page state, identity, the L7 probe, the receipt, and the supervisor's reaction to each class.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "speaker_sdz_page.h"
#include "speaker_supervisor.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { if (g_fail++ < 40) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ------------------------------------------------------------------ fake page */
#define LOG_N 256u
struct acc { uint8_t write; uint32_t off, val; };

struct fake {
    uint32_t id, version;
    uint32_t state, reason, last_revoke, last_result, lease, generation, revokes, refusals;
    uint32_t deny;          /* RELEASE answer: 0 = grant, else DENIED(deny) */
    uint32_t renew_revoke;  /* RENEW answer: 0 = renew, else REVOKED(renew_revoke) */
    int ignore_lease;       /* LEASE_MS writes are lost */
    int lose_ctrl;          /* CTRL writes are lost */
    int lose_reads;         /* every read returns all ones */
    int lose_after;         /* > 0: reads after this many more return all ones */
    uint64_t now, step;
    struct acc log[LOG_N];
    unsigned n;
};

static uint32_t Nib(uint32_t c) { return c > 15u ? 15u : c; }

static uint32_t FStatus(const struct fake *f)
{
    return f->state | (Nib(f->reason) << 4) | (Nib(f->last_revoke) << 8) | (f->last_result << 12) |
           ((f->revokes > 255u ? 255u : f->revokes) << 16) | ((f->generation & 0xffu) << 24);
}

static void FLog(struct fake *f, int w, uint32_t off, uint32_t v)
{
    if (f->n < LOG_N) {
        f->log[f->n].write = (uint8_t)w;
        f->log[f->n].off = off;
        f->log[f->n].val = v;
    }
    f->n++;
}

static uint32_t FRead(void *ctx, uint32_t off)
{
    struct fake *f = ctx;
    uint32_t v;

    FLog(f, 0, off, 0);
    if (f->lose_reads)
        return SDZP_DROPPED;
    if (f->lose_after > 0 && --f->lose_after == 0)
        f->lose_reads = 1;
    switch (off) {
    case SDZP_REG_ID: v = f->id; break;
    case SDZP_REG_VERSION: v = f->version; break;
    case SDZP_REG_STATUS: v = FStatus(f); break;
    case SDZP_REG_LEASE_MS: v = f->lease; break;
    case SDZP_REG_GENERATION: v = f->generation; break;
    case SDZP_REG_REVOKES: v = f->revokes; break;
    case SDZP_REG_REFUSALS: v = f->refusals; break;
    case SDZP_REG_REASONS: v = f->reason | (f->last_revoke << 8) | (f->last_result << 16); break;
    default: v = 0; break;
    }
    return v;
}

static void FRevoke(struct fake *f, uint32_t why)
{
    f->state = SDZP_REVOKED;
    f->reason = why;
    f->last_revoke = why;
    f->revokes++;
}

static void FWrite(void *ctx, uint32_t off, uint32_t v)
{
    struct fake *f = ctx;

    FLog(f, 1, off, v);
    if (off == SDZP_REG_LEASE_MS) {
        if (f->ignore_lease)
            return;
        if (v < 1u || v > 250u) {
            f->lease = 0;
            f->refusals++;
            f->last_result = 5;
        } else {
            f->lease = v;
            f->last_result = 0;
        }
        return;
    }
    if (off != SDZP_REG_CTRL) {
        f->refusals++;
        return;
    }
    if (f->lose_ctrl)
        return;
    switch (v) {
    case SDZP_CTRL_DROP:
        f->state = SDZP_LOW;
        f->reason = 0;
        f->last_result = 0;
        break;
    case SDZP_CTRL_RELEASE:
        if (f->state == SDZP_GRANTED) {
            f->last_result = 2;
            FRevoke(f, SDZP_R_PROTOCOL);
        } else if (f->state != SDZP_LOW) {
            f->refusals++;
            f->last_result = 3;
        } else if (f->deny || !f->lease) {
            f->state = SDZP_DENIED;
            f->reason = f->deny ? f->deny : SDZP_R_LEASE;
            f->last_result = 1;
        } else {
            f->state = SDZP_GRANTED;
            f->reason = 0;
            f->last_result = 0;
            f->generation++;
        }
        break;
    case SDZP_CTRL_RENEW:
        f->last_result = 2;
        if (f->state == SDZP_GRANTED) {
            if (f->renew_revoke)
                FRevoke(f, f->renew_revoke);
            else
                f->last_result = 0;
        } else if (f->state == SDZP_REVOKED) {
            f->refusals++;
        } else {
            FRevoke(f, SDZP_R_PROTOCOL);
        }
        break;
    default:
        f->refusals++;
        f->last_result = 4;
        break;
    }
}

static uint64_t FNow(void *ctx)
{
    struct fake *f = ctx;
    f->now += f->step;
    return f->now;
}

static struct sdzp_io g_io = {FRead, FWrite, FNow, NULL};

static void FInit(struct fake *f)
{
    memset(f, 0, sizeof(*f));
    f->id = SDZP_ID_VALUE;
    f->version = SDZP_LAYOUT;
    f->now = SDZP_MS(5000);
    g_io.ctx = f;
}

static void PInit(struct sdzp *p, struct fake *f)
{
    FInit(f);
    memset(p, 0, sizeof(*p));
    CHECK(SdzpAttach(p, &g_io) == 0 && p->attached && !p->hard);
    f->n = 0;
}

/* The protocol never issues CTRL without LEASE_MS written and read back right before it,
 * except DROP (no lease). */
static void CheckOrder(const struct fake *f)
{
    unsigned i;
    for (i = 0; i < f->n && i < LOG_N; i++) {
        const struct acc *a = &f->log[i];
        CHECK((a->off & 3u) == 0 && a->off < SDZP_PAGE_BYTES);
        if (a->write && a->off == SDZP_REG_CTRL && a->val != SDZP_CTRL_DROP) {
            CHECK(i >= 2 && f->log[i - 2].write && f->log[i - 2].off == SDZP_REG_LEASE_MS &&
                  !f->log[i - 1].write && f->log[i - 1].off == SDZP_REG_LEASE_MS);
        }
    }
}

static int Wrote(const struct fake *f, unsigned from, uint32_t off, uint32_t val)
{
    unsigned i;
    for (i = from; i < f->n && i < LOG_N; i++)
        if (f->log[i].write && f->log[i].off == off && f->log[i].val == val)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------ tests */
static void TestClassify(void)
{
    static const uint8_t retry[] = {SDZP_R_INHIBITED, SDZP_R_TICK_STALE, SDZP_R_LOW_TIME};
    static const uint8_t revoke[] = {SDZP_R_EXPIRED, SDZP_R_LATE_RENEW, SDZP_R_LINK_OFF, SDZP_R_QUIESCE};
    uint32_t c, i;

    for (c = 0; c < 300u; c++) {
        uint8_t want = SDZP_HARD;
        for (i = 0; i < sizeof(retry); i++)
            if (c == retry[i])
                want = SDZP_RETRY;
        for (i = 0; i < sizeof(revoke); i++)
            if (c == revoke[i])
                want = SDZP_REVOKE;
        CHECK(SdzpClassify(c) == want);
    }
    /* named hard codes */
    CHECK(SdzpClassify(SDZP_R_CPUS) == SDZP_HARD && SdzpClassify(SDZP_R_FILTER) == SDZP_HARD &&
          SdzpClassify(SDZP_R_AMP_BUS) == SDZP_HARD && SdzpClassify(SDZP_R_NOT_BUILT) == SDZP_HARD &&
          SdzpClassify(SDZP_R_PLATFORM) == SDZP_HARD && SdzpClassify(SDZP_R_NOT_ARMED) == SDZP_HARD &&
          SdzpClassify(SDZP_R_NONE) == SDZP_HARD && SdzpClassify(15u) == SDZP_HARD);
}

static void TestCycle(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    int k;

    PInit(&p, &f);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && r.state == SDZP_GRANTED && !r.low && p.granted && p.generation == 1u);
    /* STATUS (RELEASE only from LOW), LEASE_MS written and read back, CTRL, STATUS, GENERATION */
    CHECK(f.n == 6 && !f.log[0].write && f.log[0].off == SDZP_REG_STATUS && f.log[1].write &&
          f.log[1].off == SDZP_REG_LEASE_MS && f.log[1].val == 250u && !f.log[2].write &&
          f.log[2].off == SDZP_REG_LEASE_MS && f.log[3].write && f.log[3].off == SDZP_REG_CTRL &&
          f.log[3].val == SDZP_CTRL_RELEASE && f.log[4].off == SDZP_REG_STATUS && f.log[5].off == SDZP_REG_GENERATION);
    for (k = 0; k < 5; k++) {
        f.now += SDZP_MS(50);
        r = SdzpRenew(&p, 40u + (uint32_t)k);
        CHECK(r.cls == SDZP_OK && f.lease == 40u + (uint32_t)k && p.granted);
    }
    r = SdzpDrop(&p);
    CHECK(r.cls == SDZP_OK && r.low && f.state == SDZP_LOW && !p.granted && p.low_at == f.now);
    CHECK(p.releases == 1 && p.grants == 1 && p.renews == 5 && p.renewed == 5 && p.drops == 1 && !p.drops_failed);
    CheckOrder(&f);
    CHECK(!SdzpRetryDue(&p));
}

static void TestEachRefusal(void)
{
    static const uint32_t codes[] = {SDZP_R_NOT_BUILT, SDZP_R_PLATFORM, SDZP_R_NOT_ARMED, SDZP_R_RESET, SDZP_R_LEASE,
                                     SDZP_R_CADENCE,   SDZP_R_INHIBITED, SDZP_R_PROTOCOL, SDZP_R_TICK_STALE,
                                     SDZP_R_CPUS,      SDZP_R_FILTER,   SDZP_R_AMP_BUS,  SDZP_R_LOW_TIME, 19u, 31u, 200u};
    unsigned i;

    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        struct sdzp p;
        struct fake f;
        struct sdzp_res r;
        unsigned mark;
        uint8_t want = SdzpClassify(codes[i]);

        PInit(&p, &f);
        f.deny = codes[i];
        r = SdzpRelease(&p, 250u);
        CHECK(r.cls == want && r.state == SDZP_DENIED && r.low && !p.granted);
        CHECK(r.reason == (codes[i] < SDZP_R_PAGE_CODES ? codes[i] : SDZP_L_UNEXPECTED) || codes[i] < 256u);
        if (codes[i] < SDZP_R_PAGE_CODES)
            CHECK(r.reason == codes[i]);
        /* codes above 14 read as 15 in STATUS: the full code comes from REASONS */
        if (codes[i] >= 15u) {
            unsigned j, seen = 0;
            for (j = 0; j < f.n; j++)
                seen |= !f.log[j].write && f.log[j].off == SDZP_REG_REASONS;
            CHECK(seen);
        }
        /* the page is DROPped at once: LOW, our 10 ms low time starts */
        CHECK(f.state == SDZP_LOW && Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_DROP) && p.low_at != 0);
        CheckOrder(&f);
        CHECK(p.by_reason[r.reason] == 1);
        if (want == SDZP_HARD) {
            CHECK(p.hard && p.hard_reason == r.reason && !p.retry_pending && p.hards == 1);
            /* latched: a later RELEASE never reaches the page; DROP still does */
            f.deny = 0;
            f.now += SDZP_MS(5000);
            mark = f.n;
            r = SdzpRelease(&p, 250u);
            CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_LATCHED && f.n == mark && f.state == SDZP_LOW);
            r = SdzpRenew(&p, 40u);
            CHECK(r.cls == SDZP_HARD && f.n == mark);
            r = SdzpDrop(&p);
            CHECK(r.cls == SDZP_OK && f.n > mark);
            CHECK(!SdzpRetryDue(&p));
        } else {
            CHECK(want == SDZP_RETRY && !p.hard && p.retry_pending && p.retries == 1);
            CHECK(p.retry_at >= p.low_at + SDZP_MIN_LOW && p.retry_at >= p.low_at + SDZP_BACKOFF_MIN);
            CHECK(!SdzpRetryDue(&p));
            /* before the retry time: deferred locally, no page access */
            mark = f.n;
            f.now = p.retry_at - 1u;
            r = SdzpRelease(&p, 250u);
            CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_DEFERRED && f.n == mark);
            f.now = p.retry_at;
            CHECK(SdzpRetryDue(&p));
            SdzpRetryTaken(&p);
            CHECK(!SdzpRetryDue(&p));
            f.deny = 0;
            r = SdzpRelease(&p, 250u);
            CHECK(r.cls == SDZP_OK && p.granted);
        }
    }
}

static void TestBackoff(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    uint64_t prev = 0, gap;
    int k;

    PInit(&p, &f);
    f.deny = SDZP_R_TICK_STALE;
    for (k = 0; k < 8; k++) {
        if (k)
            f.now = p.retry_at;
        r = SdzpRelease(&p, 250u);
        CHECK(r.cls == SDZP_RETRY);
        gap = p.retry_at - f.now;
        CHECK(gap >= prev && gap <= SDZP_BACKOFF_MAX + SDZP_MIN_LOW);
        prev = gap;
    }
    CHECK(prev >= SDZP_BACKOFF_MAX);
    /* a grant that renewed once resets the backoff */
    f.deny = 0;
    f.now = p.retry_at;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK);
    r = SdzpRenew(&p, 200u);
    CHECK(r.cls == SDZP_OK && p.backoff == SDZP_BACKOFF_MIN);
}

static void TestRevokeBetweenRenews(void)
{
    static const uint32_t why[] = {SDZP_R_EXPIRED, SDZP_R_LATE_RENEW, SDZP_R_LINK_OFF, SDZP_R_QUIESCE,
                                   SDZP_R_INHIBITED, SDZP_R_CPUS};
    unsigned i;

    for (i = 0; i < sizeof(why) / sizeof(why[0]); i++) {
        struct sdzp p;
        struct fake f;
        struct sdzp_res r;

        PInit(&p, &f);
        CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
        CHECK(SdzpRenew(&p, 100u).cls == SDZP_OK);
        /* m1n1 revokes on its own (tick/poll/quiesce); the driver learns it at the next RENEW */
        FRevoke(&f, why[i]);
        r = SdzpRenew(&p, 100u);
        CHECK(r.cls == SdzpClassify(why[i]) && r.reason == why[i] && r.state == SDZP_REVOKED && r.low);
        CHECK(!p.granted && f.state == SDZP_LOW && p.low_at != 0); /* DROPped right away */
        CHECK(p.retry_pending == (r.cls != SDZP_HARD) && p.hard == (r.cls == SDZP_HARD));
        if (r.cls == SDZP_REVOKE)
            CHECK(p.revokes == 1);
    }
    /* also when m1n1 refuses the RENEW itself (renew judged at the command) */
    {
        struct sdzp p;
        struct fake f;
        struct sdzp_res r;
        PInit(&p, &f);
        CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
        f.renew_revoke = SDZP_R_LATE_RENEW;
        r = SdzpRenew(&p, 50u);
        CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_R_LATE_RENEW && r.low && f.state == SDZP_LOW);
    }
}

static void TestGeneration(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;

    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && p.generation == 1u);
    /* someone else: DROP + RELEASE in between -> GRANTED again, generation 2 */
    f.state = SDZP_LOW;
    FWrite(&f, SDZP_REG_CTRL, SDZP_CTRL_RELEASE);
    CHECK(f.state == SDZP_GRANTED && f.generation == 2u);
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_FAULT && r.reason == SDZP_L_GENERATION && !r.low && !p.granted && p.faults == 1);
}

static void TestLostReads(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    unsigned mark;

    /* during RELEASE: the STATUS after CTRL is lost -> hard, DROP attempted */
    PInit(&p, &f);
    f.lose_after = 2; /* LEASE readback ok, STATUS before ok... then lost */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_LOST && !r.low && p.hard && p.lost_reads >= 1);
    CHECK(Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_DROP));
    mark = f.n;
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_HARD && f.n == mark);
    /* during RENEW */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.lose_reads = 1;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_LOST && !r.low && p.hard);
    /* the DROP that follows fails closed: it cannot read LOW back */
    r = SdzpDrop(&p);
    CHECK(r.cls != SDZP_OK && p.drops_failed == 1);
    /* attach on a lost page */
    FInit(&f);
    f.lose_reads = 1;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == -1 && p.hard && p.hard_reason == SDZP_L_LOST);
}

static void TestLease(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;

    PInit(&p, &f);
    r = SdzpRelease(&p, 0u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_LEASE && !Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_RELEASE));
    PInit(&p, &f);
    r = SdzpRelease(&p, 400u);
    CHECK(r.cls == SDZP_OK && f.lease == 250u && p.lease_clamped == 1);
    r = SdzpRenew(&p, 0u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LEASE && !Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_RENEW));
    /* a LEASE_MS write that did not land: no CTRL (the old lease would apply) */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.ignore_lease = 1;
    f.n = 0;
    r = SdzpRenew(&p, 40u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LEASE && !Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_RENEW));
    CHECK(f.lease == 250u);
}

static void TestStaleAndBelief(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;

    PInit(&p, &f);
    FRevoke(&f, SDZP_R_EXPIRED); /* left REVOKED by an earlier life of the driver */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_STALE && f.state == SDZP_LOW && !Wrote(&f, 0, SDZP_REG_CTRL, 1u));
    CHECK(p.retry_pending && p.retry_at >= p.low_at + SDZP_MIN_LOW);
    /* RENEW without a grant: refused locally, no CTRL */
    PInit(&p, &f);
    r = SdzpRenew(&p, 40u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_BELIEF && f.n == 0);
    /* RELEASE that did not land (page still LOW): retry */
    PInit(&p, &f);
    f.lose_ctrl = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_NOT_APPLIED && r.low && !p.granted && p.retry_pending);
}

static void TestIdentity(void)
{
    struct sdzp p;
    struct fake f;

    FInit(&f);
    f.id = 0x12345678u;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == -1 && p.hard && p.hard_reason == SDZP_L_IDENTITY);
    FInit(&f);
    f.version = 2u;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == -1 && p.hard && p.hard_reason == SDZP_L_IDENTITY);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, NULL) == -1 && p.hard && p.hard_reason == SDZP_L_NO_PAGE);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_HARD);
    CHECK(SdzpDrop(&p).cls != SDZP_OK);
    /* detach: no access afterwards; counters and latch survive a re-attach */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    SdzpDetach(&p);
    f.n = 0;
    CHECK(SdzpRenew(&p, 40u).cls != SDZP_OK && f.n == 0);
    CHECK(SdzpAttach(&p, &g_io) == 0 && p.releases == 1);
}

static void TestProbe(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_probe pr;
    struct sdzp_rcpt rc;

    /* GUARD level: DENIED(NOT_BUILT) */
    FInit(&f);
    f.deny = SDZP_R_NOT_BUILT;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.asked && !pr.granted && pr.id == SDZP_ID_VALUE && pr.version == SDZP_LAYOUT);
    CHECK(pr.cls == SDZP_HARD && pr.reason == SDZP_R_NOT_BUILT && (pr.release_status & 0xfu) == SDZP_DENIED &&
          ((pr.release_status >> 4) & 0xfu) == SDZP_R_NOT_BUILT && (pr.drop_status & 0xfu) == SDZP_LOW);
    CHECK(f.state == SDZP_LOW && p.hard && p.by_reason[SDZP_R_NOT_BUILT] == 1);
    /* the lease asked for is the minimum */
    CHECK(f.lease == SDZP_LEASE_MS_MIN);
    SdzpReceipt(&p, &pr, &rc);
    CHECK(rc.version == SDZP_RCPT_VERSION && (rc.flags & 3u) == 3u && (rc.flags & 4u) && rc.hard_reason == SDZP_R_NOT_BUILT);
    CHECK(rc.probe_flags == 3u && rc.probe_id == SDZP_ID_VALUE && rc.probe_result == (SDZP_HARD | (SDZP_R_NOT_BUILT << 8)));
    CHECK(rc.id == SDZP_ID_VALUE && rc.layout == SDZP_LAYOUT && rc.releases == 1 && rc.hards == 1 &&
          rc.by_reason[SDZP_R_NOT_BUILT] == 1 && rc.drops == 1);
    /* a level that grants: the probe DROPs at once and says so */
    FInit(&f);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.asked && pr.granted && pr.cls == SDZP_OK && f.state == SDZP_LOW && !p.granted);
    /* not asked: identity and counters only, no CTRL */
    FInit(&f);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    f.n = 0;
    SdzpProbe(&p, 0, &pr);
    CHECK(!pr.asked && !Wrote(&f, 0, SDZP_REG_CTRL, 1u) && !Wrote(&f, 0, SDZP_REG_CTRL, 0u));
    /* no page: the receipt says so and reads nothing */
    memset(&p, 0, sizeof(p));
    SdzpReceipt(&p, NULL, &rc);
    CHECK(rc.flags == 0 && rc.id == 0 && rc.probe_flags == 0);
}

/* ------------------------------------------------------------------ supervisor wiring */
static void Exec(struct ss_ctx *ss, struct aa_spk_act a, uint64_t now, int *amp_writes)
{
    struct aa_plan plan;
    int ok = 1;
    uint32_t i;

    switch (a.kind) {
    case AA_SA_SDZ_RELEASE:
        ok = SsSdzRequest(ss, SDZP_CTRL_RELEASE, SsLeaseMs(ss, a, now)) == 0;
        for (i = 0; ok && i < ss->amp_count; i++)
            ok = SsAmpInitPlan(ss, i, &plan) == 0;
        break;
    case AA_SA_SDZ_RENEW:
        ok = SsSdzRequest(ss, SDZP_CTRL_RENEW, SsLeaseMs(ss, a, now)) == 0;
        break;
    case AA_SA_SDZ_LOW:
        ok = SsSdzRequest(ss, SDZP_CTRL_DROP, 0u) == 0;
        break;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        ok = SsAmpPlan(ss, a, &plan) == 0;
        if (amp_writes)
            (*amp_writes)++;
        break;
    default:
        break;
    }
    SsActionDone(ss, a, ok, now, 0);
}

static unsigned Drain(struct ss_ctx *ss, uint64_t now, struct aa_spk_act *log, int *amp_writes)
{
    struct aa_spk_act a;
    unsigned n = 0;
    while ((a = AaSpkNext(&ss->model)).kind != AA_SA_NONE && n < 64u) {
        if (log)
            log[n] = a;
        n++;
        Exec(ss, a, now, amp_writes);
    }
    return n;
}

static void Submit(struct ss_ctx *ss, uint8_t kind, uint64_t now)
{
    struct aa_spk_ev e;
    e.kind = kind;
    e.arg = 0;
    CHECK(AaSpkEvent(&ss->model, &e) == 0);
    (void)Drain(ss, now, NULL, NULL);
}

static void Up(struct ss_ctx *ss, struct fake *f, uint32_t deny)
{
    memset(ss, 0, sizeof(*ss));
    FInit(f);
    f->deny = deny;
    CHECK(SsPrepare(ss, g_aa_machines[0], 1, 0, f->now) == 0);
    CHECK(SdzpAttach(&ss->page, &g_io) == 0);
    Submit(ss, AA_SE_D0_ENTRY, f->now);
    Submit(ss, AA_SE_POST_IRQ, f->now);
    Submit(ss, AA_SE_CREATE, f->now);
    Submit(ss, AA_SE_PREPARE, f->now);
    Submit(ss, AA_SE_RUN, f->now);
}

static void Reprepare(struct ss_ctx *ss, uint64_t now)
{
    Submit(ss, AA_SE_PAUSE, now);
    Submit(ss, AA_SE_RELEASE, now);
    Submit(ss, AA_SE_PREPARE, now);
}

static void Tick(struct ss_ctx *ss)
{
    struct aa_spk_ev tick = {AA_SE_TICK, 0};
    CHECK(AaSpkEvent(&ss->model, &tick) == 0);
}

static void TestSupervisor(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct aa_spk_ev ev;
    struct aa_spk_act log[64];
    unsigned n, mark;
    int amp_writes = 0;

    /* normal: the model's RELEASE is granted, the lease is m1n1's */
    Up(&ss, &f, 0);
    CHECK(ss.model.sdz && f.state == SDZP_GRANTED && ss.page.granted && ss.model.dvc == AA_DVC_FLOOR &&
          ss.model.amp == AA_AMP_ACTIVE);
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT);

    /* RETRY class at RELEASE: muted, the page DROPped, the model asks again only after the retry time */
    Up(&ss, &f, SDZP_R_INHIBITED);
    CHECK(!ss.model.sdz && ss.model.sdz_denied && ss.page.retry_pending && f.state == SDZP_LOW);
    CHECK(ss.sdz_release.cls == SDZP_RETRY && ss.sdz_release.reason == SDZP_R_INHIBITED);
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT);
    f.now = ss.page.retry_at - 1u;
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT);
    f.now = ss.page.retry_at;
    f.deny = 0;
    ev = SsSdzRetryEvent(&ss);
    CHECK(ev.kind == AA_SE_SDZ_RETRY);
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT); /* taken once */
    CHECK(AaSpkEvent(&ss.model, &ev) == 0 && !ss.model.sdz_denied);
    n = Drain(&ss, f.now, log, NULL);
    CHECK(n >= 2 && log[0].kind == AA_SA_SDZ_RELEASE && log[1].kind == AA_SA_AMP_DVC && log[1].arg == 0);
    CHECK(ss.model.sdz && f.state == SDZP_GRANTED);
    /* the retry event is refused by a model that is not waiting for it */
    CHECK(AaSpkEvent(&ss.model, &ev) == -1);

    /* HARD class: no retry event, and a later RELEASE never reaches the page */
    Up(&ss, &f, SDZP_R_AMP_BUS);
    CHECK(ss.page.hard && ss.sdz_release.cls == SDZP_HARD && !ss.model.sdz && f.state == SDZP_LOW);
    f.now += SDZP_MS(5000);
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT);
    mark = f.n;
    Reprepare(&ss, f.now);
    CHECK(f.n == mark && !ss.model.sdz && ss.sdz_release.reason == SDZP_L_LATCHED);

    /* REVOKE class between renews: the model loses SDZ at once (no amp write to unpowered amps),
     * the page is LOW, and the normal ramp (floor first) runs again after the retry time */
    Up(&ss, &f, 0);
    FRevoke(&f, SDZP_R_LINK_OFF);
    f.now += SDZP_MS(50);
    Tick(&ss);
    amp_writes = 0;
    n = Drain(&ss, f.now, log, &amp_writes);
    CHECK(n >= 1 && log[0].kind == AA_SA_SDZ_RENEW && ss.page.last_cls == SDZP_REVOKE);
    CHECK(!ss.model.sdz && ss.model.amp == AA_AMP_OFF && ss.model.dvc == AA_DVC_UNKNOWN && amp_writes == 0);
    CHECK(f.state == SDZP_LOW && ss.page.retry_pending && ss.page.revokes == 1);
    f.now = ss.page.retry_at;
    ev = SsSdzRetryEvent(&ss);
    CHECK(ev.kind == AA_SE_SDZ_RETRY && AaSpkEvent(&ss.model, &ev) == 0);
    n = Drain(&ss, f.now, log, NULL);
    CHECK(n >= 2 && log[0].kind == AA_SA_SDZ_RELEASE && log[1].kind == AA_SA_AMP_DVC && log[1].arg == 0 &&
          ss.model.sdz && f.generation == 2u);

    /* FAULT class: generation changed under the lease -> protection fault, SDZ dropped first */
    Up(&ss, &f, 0);
    f.generation = 7u;
    Tick(&ss);
    n = Drain(&ss, f.now, log, NULL);
    CHECK(n >= 2 && log[0].kind == AA_SA_SDZ_RENEW && log[1].kind == AA_SA_SDZ_LOW);
    CHECK(ss.model.fault && ss.prot.state == SP_STATE_FAULT && !ss.model.sdz && f.state == SDZP_LOW);
    CHECK(SsSdzRetryEvent(&ss).kind == SS_NO_EVENT);

    /* the page object survives SsPrepare (counts, hard latch) */
    Up(&ss, &f, SDZP_R_FILTER);
    mark = ss.page.releases;
    (void)SsPrepare(&ss, g_aa_machines[0], 1, 0, f.now);
    CHECK(ss.page.releases == mark && ss.page.hard);
}

/* finding 11: SsLeaseMs never asks for 0 ms, at any point of the period */
static void TestMinimumLease(void)
{
    static struct ss_ctx ss;
    struct aa_spk_act a;
    uint64_t into;
    uint32_t units;

    memset(&ss, 0, sizeof(ss));
    ss.time_base = SDZP_MS(1000);
    for (units = 1; units <= AA_SPK_LEASE_UNITS; units++) {
        for (into = 0; into <= SDZP_MS(SS_TICK_MS); into += 1000u) {
            uint32_t ms;
            a.kind = AA_SA_SDZ_RENEW;
            a.arg = (uint8_t)units;
            ms = SsLeaseMs(&ss, a, ss.time_base + into);
            CHECK(ms >= SDZP_LEASE_MS_MIN && ms <= SDZP_LEASE_MS_MAX && ms <= units * SS_TICK_MS);
        }
    }
    a.kind = AA_SA_SDZ_RELEASE;
    a.arg = 0;
    CHECK(SsLeaseMs(&ss, a, ss.time_base + SDZP_MS(49) + 1u) >= 1u);
    /* a 1 ms lease is a valid page request */
    {
        struct sdzp p;
        struct fake f;
        PInit(&p, &f);
        CHECK(SdzpRelease(&p, 1u).cls == SDZP_OK && f.lease == 1u);
    }
}

int main(void)
{
    TestClassify();
    TestCycle();
    TestEachRefusal();
    TestBackoff();
    TestRevokeBetweenRenews();
    TestGeneration();
    TestLostReads();
    TestLease();
    TestStaleAndBelief();
    TestIdentity();
    TestProbe();
    TestSupervisor();
    TestMinimumLease();
    if (g_fail) {
        fprintf(stderr, "speaker_sdz_page_test: %d failures\n", g_fail);
        return 1;
    }
    printf("speaker_sdz_page_test: ok\n");
    return 0;
}
