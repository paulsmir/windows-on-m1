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
    uint32_t id, version, facts;
    uint32_t state, reason, last_revoke, last_result, lease, generation, revokes, refusals;
    uint32_t result_seq, denials, deny_count[32];
    uint32_t deny;          /* RELEASE answer: 0 = grant, else DENIED(deny) */
    uint32_t renew_revoke;  /* RENEW answer: 0 = renew, else REVOKED(renew_revoke) */
    int lose_ctrl;          /* CTRL writes are lost (RESULT keeps the previous command's) */
    int drop_bad;           /* round 5: 1 = a DROP answers BAD_OPCODE and goes LOW; 2 = BAD_OPCODE, state kept */
    int lose_ctrl_n;        /* > 0: the next n CTRL writes are lost (the guard's 1 ms lock timeout) */
    unsigned ctrl_writes;   /* CTRL writes that reached the fake (lost ones included) */
    int foreign;            /* > 0: after each of our next CTRL writes, another writer's lands */
    int pre_ctrl_denied;    /* once: the page goes DENIED(INHIBITED) right before our CTRL lands */
    int lose_reads;         /* every read returns all ones */
    int lose_after;         /* > 0: reads after this many more return all ones */
    int lose_nth;           /* > 0: exactly the n-th next read returns all ones (one transient loss) */
    uint64_t now, step;
    uint64_t ctrl_delay;    /* F-B1: a CTRL write lands this long after the guest read its clock (preemption) */
    int ctrl_delay_once;    /* the delay applies to the next CTRL write only */
    uint64_t lease_end;     /* m1n1's deadline of the current grant: landing + lease */
    struct acc log[LOG_N];
    unsigned n;
};

static uint32_t Nib(uint32_t c) { return c > 15u ? 15u : c; }

static uint32_t FStatus(const struct fake *f)
{
    return f->state | (Nib(f->reason) << 4) | (Nib(f->last_revoke) << 8) | (f->last_result << 12) |
           ((f->revokes > 255u ? 255u : f->revokes) << 16) | ((f->generation & 0xffu) << 24);
}

static uint32_t FResult(const struct fake *f)
{
    return (f->result_seq & 0xffffu) | (f->last_result << 16) | ((f->reason & 0x7fu) << 24);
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
    if (f->lose_nth > 0 && --f->lose_nth == 0)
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
    case SDZP_REG_RESULT: v = FResult(f); break;
    case SDZP_REG_FACTS: v = f->facts; break;
    case SDZP_REG_DENIALS: v = f->denials; break;
    case SDZP_REG_REASONS: v = f->reason | (f->last_revoke << 8) | (f->last_result << 16); break;
    default:
        v = 0;
        if (off >= SDZP_REG_DENY(0) && off < SDZP_REG_DENY(32))
            v = f->deny_count[(off - SDZP_REG_DENY(0)) / 4u];
        break;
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

static void FCommand(struct fake *f, uint32_t v)
{
    uint32_t op = v & 0xfu, lease = (v >> 4) & 0xffu;
    int lease_ok = lease >= 1u && lease <= 250u;

    f->result_seq = (v >> 12) & 0xffffu;
    if ((v & 0xf0000000u) || op > SDZP_CTRL_CLEAR_MAX) {
        f->refusals++;
        f->last_result = SDZP_RES_BAD_OPCODE;
        return;
    }
    switch (op) {
    case SDZP_CTRL_DROP:
        if (f->drop_bad == 2) {
            f->last_result = SDZP_RES_BAD_OPCODE;
            break;
        }
        f->state = SDZP_LOW;
        f->reason = 0;
        f->last_result = f->drop_bad ? SDZP_RES_BAD_OPCODE : SDZP_RES_OK;
        break;
    case SDZP_CTRL_RELEASE:
        f->lease = lease_ok ? lease : 0;
        if (f->state == SDZP_GRANTED) {
            f->last_result = SDZP_RES_REVOKED;
            FRevoke(f, SDZP_R_PROTOCOL);
        } else if (f->state != SDZP_LOW) {
            f->refusals++;
            f->last_result = SDZP_RES_REFUSED_STATE;
        } else if (f->deny || !lease_ok) {
            f->state = SDZP_DENIED;
            f->reason = f->deny ? f->deny : SDZP_R_LEASE;
            f->last_result = f->reason == SDZP_R_LEASE ? SDZP_RES_BAD_LEASE : SDZP_RES_DENIED;
            f->denials++;
            f->deny_count[f->reason & 31u]++;
        } else {
            f->state = SDZP_GRANTED;
            f->reason = 0;
            f->last_result = SDZP_RES_OK;
            f->generation++;
            f->lease_end = f->now + SDZP_MS(lease);
        }
        break;
    case SDZP_CTRL_RENEW:
        f->lease = lease_ok ? lease : 0;
        f->last_result = SDZP_RES_REVOKED;
        if (f->state == SDZP_GRANTED) {
            if (f->renew_revoke)
                FRevoke(f, f->renew_revoke);
            else if (!lease_ok) {
                f->last_result = SDZP_RES_BAD_LEASE;
                FRevoke(f, SDZP_R_LEASE);
            } else {
                f->last_result = SDZP_RES_OK;
                f->lease_end = f->now + SDZP_MS(lease);
            }
        } else if (f->state == SDZP_REVOKED) {
            f->refusals++;
        } else {
            FRevoke(f, SDZP_R_PROTOCOL);
        }
        break;
    default: /* CLEAR_MAX */
        f->last_result = SDZP_RES_OK;
        break;
    }
}

static void FWrite(void *ctx, uint32_t off, uint32_t v)
{
    struct fake *f = ctx;

    FLog(f, 1, off, v);
    if (off != SDZP_REG_CTRL) {
        f->refusals++; /* every other register is read-only */
        return;
    }
    f->ctrl_writes++;
    if (f->lose_ctrl)
        return;
    if (f->lose_ctrl_n > 0) {
        f->lose_ctrl_n--;
        return;
    }
    f->now += f->ctrl_delay; /* the write lands late: m1n1 starts the lease at the landing */
    if (f->ctrl_delay_once)
        f->ctrl_delay = 0;
    if (f->pre_ctrl_denied) {
        f->pre_ctrl_denied = 0;
        f->state = SDZP_DENIED;
        f->reason = SDZP_R_INHIBITED;
    }
    FCommand(f, v);
    if (f->foreign > 0) {
        f->foreign--;
        FCommand(f, SDZP_CTRL(SDZP_CTRL_CLEAR_MAX, 0, f->result_seq + 0x777u)); /* another writer */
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

/* Protocol v4: only CTRL is ever written, as one 32-bit word with the reserved bits clear and a
 * sequence one above the previous command's, and RESULT is the next access after it. */
static void CheckOrder(const struct fake *f)
{
    unsigned i;
    int have = 0;
    uint32_t last = 0;
    for (i = 0; i < f->n && i < LOG_N; i++) {
        const struct acc *a = &f->log[i];
        CHECK((a->off & 3u) == 0 && a->off < SDZP_PAGE_BYTES);
        if (!a->write)
            continue;
        CHECK(a->off == SDZP_REG_CTRL && !(a->val & 0xf0000000u));
        CHECK(i + 1 < f->n && !f->log[i + 1].write && f->log[i + 1].off == SDZP_REG_RESULT);
        if (have)
            CHECK(((a->val >> 12) & 0xffffu) == (last >= 0xffffu ? 1u : last + 1u)); /* 0 skipped */
        CHECK(((a->val >> 12) & 0xffffu) != 0u);
        last = (a->val >> 12) & 0xffffu;
        have = 1;
    }
}

/* For CTRL, `val` is the opcode. */
static int Wrote(const struct fake *f, unsigned from, uint32_t off, uint32_t val)
{
    unsigned i;
    for (i = from; i < f->n && i < LOG_N; i++)
        if (f->log[i].write && f->log[i].off == off &&
            (off == SDZP_REG_CTRL ? (f->log[i].val & 0xfu) : f->log[i].val) == val)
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
    /* STATUS (RELEASE only from LOW), ONE CTRL word (opcode, lease, sequence), RESULT, GENERATION */
    CHECK(f.n == 4 && !f.log[0].write && f.log[0].off == SDZP_REG_STATUS && f.log[1].write &&
          f.log[1].off == SDZP_REG_CTRL && f.log[1].val == SDZP_CTRL(SDZP_CTRL_RELEASE, 250u, p.seq) &&
          !f.log[2].write && f.log[2].off == SDZP_REG_RESULT && f.log[3].off == SDZP_REG_GENERATION);
    CHECK(SDZP_RESULT_SEQ(p.last_result) == p.seq && SDZP_RESULT_CODE(p.last_result) == SDZP_RES_OK);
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
    /* the sequence wraps at 16 bits and skips 0 (reserved by the guard, B6) */
    p.seq = 0xffffu;
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_RETRY); /* inside our 10 ms after the DROP of a grant */
    f.now += SDZP_MIN_LOW;
    SdzpRetryTaken(&p);
    p.retry_at = 0;
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && p.seq == 1u && f.result_seq == 1u);
}

/* F8: the sequence is seeded at attach from the RESULT an earlier driver instance left, so a lost
 * first command cannot be mistaken for answered by that stale RESULT. */
static void TestSequenceSeed(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;

    FInit(&f);
    f.result_seq = 0x1234u;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0 && p.seq == 0x1234u);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && f.result_seq == 0x1235u);
    /* an earlier instance's last command had sequence 1 and answered OK; our first CTRL is lost */
    FInit(&f);
    f.result_seq = 1u;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    f.lose_ctrl = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN);
    /* a RESULT left at 0xffff wraps to 1 */
    FInit(&f);
    f.result_seq = 0xffffu;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && f.result_seq == 1u);
    /* the seed read is lost: attach fails closed */
    FInit(&f);
    f.lose_nth = 3; /* ID, VERSION ok, RESULT lost */
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == -1 && p.hard && p.hard_reason == SDZP_L_LOST);
}

/* F9: short grants in a row are capped; a grant that lasted SDZP_SHORT_GRANT resets the run. */
static void TestCycleCap(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    unsigned k;

    PInit(&p, &f);
    for (k = 0; k < SDZP_CYCLE_CAP; k++) {
        if (p.retry_pending) {
            f.now = p.retry_at;
            SdzpRetryTaken(&p);
        }
        CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
        f.now += SDZP_MS(40);
        FRevoke(&f, SDZP_R_LINK_OFF);
        r = SdzpRenew(&p, 100u);
        if (k + 1u < SDZP_CYCLE_CAP)
            CHECK(r.cls == SDZP_REVOKE && !p.hard);
        else
            CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_CYCLE && p.hard && p.hard_reason == SDZP_L_CYCLE);
    }
    CHECK(p.short_grants == SDZP_CYCLE_CAP);
    /* the backoff never reset during the run of short grants */
    CHECK(p.backoff == SDZP_BACKOFF_MAX);
    /* a long grant (renewed after SDZP_SHORT_GRANT) resets the run and the backoff */
    PInit(&p, &f);
    for (k = 0; k + 1u < SDZP_CYCLE_CAP; k++) {
        if (p.retry_pending) {
            f.now = p.retry_at;
            SdzpRetryTaken(&p);
        }
        CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
        FRevoke(&f, SDZP_R_LINK_OFF);
        CHECK(SdzpRenew(&p, 100u).cls == SDZP_REVOKE);
    }
    f.now = p.retry_at;
    SdzpRetryTaken(&p);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    for (k = 0; k < 25u; k++) {
        f.now += SDZP_MS(50);
        CHECK(SdzpRenew(&p, 100u).cls == SDZP_OK);
    }
    CHECK(p.short_run == 0 && p.backoff == SDZP_BACKOFF_MIN);
    FRevoke(&f, SDZP_R_LINK_OFF);
    CHECK(SdzpRenew(&p, 100u).cls == SDZP_REVOKE && !p.hard);
}

static void TestEachRefusal(void)
{
    static const uint32_t codes[] = {SDZP_R_NOT_BUILT, SDZP_R_PLATFORM, SDZP_R_NOT_ARMED, SDZP_R_LATCHED, SDZP_R_LEASE,
                                     SDZP_R_CADENCE,   SDZP_R_INHIBITED, SDZP_R_PROTOCOL, SDZP_R_TICK_STALE,
                                     SDZP_R_CPUS,      SDZP_R_FILTER,   SDZP_R_AMP_BUS,  SDZP_R_LOW_TIME, 19u, 31u, 100u};
    unsigned i;

    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        struct sdzp p;
        struct fake f;
        struct sdzp_res r;
        unsigned mark, j;
        uint8_t want = codes[i] < SDZP_R_PAGE_CODES ? SdzpClassify(codes[i]) : SDZP_HARD;

        PInit(&p, &f);
        f.deny = codes[i];
        r = SdzpRelease(&p, 250u);
        CHECK(r.cls == want && r.state == SDZP_DENIED && r.low && !p.granted);
        CHECK(r.reason == (codes[i] < SDZP_R_PAGE_CODES ? codes[i] : SDZP_L_UNEXPECTED));
        /* the full code comes with RESULT: no REASONS read, whatever the code */
        for (j = 0; j < f.n; j++)
            CHECK(f.log[j].write || f.log[j].off != SDZP_REG_REASONS);
        CHECK(SDZP_RESULT_REASON(p.last_result) == (codes[i] & 0x7fu)); /* the answer as given */
        /* the page is DROPped at once; no high was ended, so no 10 ms low time of our own */
        CHECK(f.state == SDZP_LOW && Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_DROP) && p.low_at == 0);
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
            CHECK(p.retry_at >= f.now + SDZP_BACKOFF_MIN);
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
    /* LATCHED (a terminal quiesce) is HARD: only a device restart clears it */
    CHECK(SdzpClassify(SDZP_R_LATCHED) == SDZP_HARD && SDZP_R_RESET == SDZP_R_LATCHED);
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
    /* a grant renewed after it lasted SDZP_SHORT_GRANT resets the backoff (F9); a quick renewal does not */
    f.deny = 0;
    f.now = p.retry_at;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK);
    r = SdzpRenew(&p, 200u);
    CHECK(r.cls == SDZP_OK && p.backoff == SDZP_BACKOFF_MAX);
    f.now += SDZP_SHORT_GRANT;
    r = SdzpRenew(&p, 200u);
    CHECK(r.cls == SDZP_OK && p.backoff == SDZP_BACKOFF_MIN);
}

static void TestRevokeBetweenRenews(void)
{
    static const uint32_t why[] = {SDZP_R_EXPIRED, SDZP_R_LATE_RENEW, SDZP_R_LINK_OFF, SDZP_R_QUIESCE,
                                   SDZP_R_INHIBITED, SDZP_R_CPUS, SDZP_R_LATCHED};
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
        CHECK(!p.granted && f.state == SDZP_LOW && p.low_at != 0); /* DROPped right away; a grant ended */
        CHECK(p.retry_pending == (r.cls != SDZP_HARD) && p.hard == (r.cls == SDZP_HARD));
        if (r.cls == SDZP_REVOKE)
            CHECK(p.revokes == 1 && p.retry_at >= p.low_at + SDZP_MIN_LOW);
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
    FCommand(&f, SDZP_CTRL(SDZP_CTRL_DROP, 0, 0x4000u));
    FCommand(&f, SDZP_CTRL(SDZP_CTRL_RELEASE, 250u, 0x4001u));
    CHECK(f.state == SDZP_GRANTED && f.generation == 2u);
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_FAULT && r.reason == SDZP_L_GENERATION && !r.low && !p.granted && p.faults == 1);
}

/* Protocol v4: a lost CTRL (RESULT unchanged) and a foreign writer (another sequence) */
static void TestLostAndForeign(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    unsigned mark;

    /* lost RELEASE: RESULT still echoes the previous command -> HARD, DROP attempted */
    PInit(&p, &f);
    f.lose_ctrl = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && !r.low && p.hard && p.foreign >= 1);
    CHECK(Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_DROP) && f.state == SDZP_LOW);
    mark = f.n;
    CHECK(SdzpRelease(&p, 250u).reason == SDZP_L_LATCHED && f.n == mark);
    /* the DROP that follows a lost RENEW cannot be verified either: drop failed, model's I2C path */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.lose_ctrl = 1;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && !r.low && f.state == SDZP_GRANTED);
    CHECK(SdzpDrop(&p).cls != SDZP_OK && p.drops_failed == 1);
    f.lose_ctrl = 0;
    CHECK(SdzpDrop(&p).cls == SDZP_OK && f.state == SDZP_LOW); /* DROP never refused locally */
    /* foreign writer between our CTRL and our RESULT read */
    PInit(&p, &f);
    f.foreign = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.foreign == 1);
    CHECK(f.state == SDZP_LOW); /* our grant (if it landed) is dropped */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.foreign = 1;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.hard);
}

static void TestLostReads(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    unsigned k;

    /* F9: during RELEASE the RESULT after CTRL is lost -> RETRY (transient), SDZ dropped */
    PInit(&p, &f);
    f.lose_nth = 2; /* STATUS before ok, the RESULT after our RELEASE lost once */
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LOST && !r.low && !p.hard && p.lost_reads == 1);
    CHECK(Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_DROP) && p.retry_pending);
    /* it heals: the next RELEASE after the backoff is granted */
    f.now = p.retry_at;
    SdzpRetryTaken(&p);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    /* during RENEW: RETRY, state unknown (not low): the model drops next, which here also fails */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.lose_reads = 1;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LOST && !r.low && !p.hard);
    r = SdzpDrop(&p);
    CHECK(r.cls != SDZP_OK && p.drops_failed == 1);
    /* the cap: SDZP_LOST_CAP transient losses, then HARD for the device's lifetime */
    PInit(&p, &f);
    for (k = 0; k <= SDZP_LOST_CAP; k++) {
        f.lose_reads = 0;
        if (p.retry_pending) {
            f.now = p.retry_at;
            SdzpRetryTaken(&p);
        }
        f.lose_nth = 2;
        r = SdzpRelease(&p, 250u);
        if (k < SDZP_LOST_CAP)
            CHECK(r.cls == SDZP_RETRY && !p.hard);
        else
            CHECK(r.cls == SDZP_HARD && p.hard && p.hard_reason == SDZP_L_LOST);
    }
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
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LEASE && f.n == 0 && !p.hard);
    PInit(&p, &f);
    r = SdzpRelease(&p, 400u);
    CHECK(r.cls == SDZP_OK && f.lease == 250u && p.lease_clamped == 1);
    r = SdzpRenew(&p, 0u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LEASE && !Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_RENEW));
    /* BAD_LEASE answered by the page (a lease field the page refuses): HARD (a protocol defect) */
    PInit(&p, &f);
    f.deny = SDZP_R_LEASE;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_LEASE && SDZP_RESULT_CODE(p.last_result) == SDZP_RES_BAD_LEASE);
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.renew_revoke = SDZP_R_LEASE;
    r = SdzpRenew(&p, 100u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_R_LEASE && r.low && f.state == SDZP_LOW);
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
    CHECK(p.retry_pending && p.retry_at >= p.low_at + SDZP_MIN_LOW && p.low_at != 0);
    /* a stale DENIED page: DROPped, no high ended */
    PInit(&p, &f);
    f.state = SDZP_DENIED;
    f.reason = SDZP_R_INHIBITED;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_STALE && f.state == SDZP_LOW && p.low_at == 0);
    /* RENEW without a grant: refused locally, no CTRL */
    PInit(&p, &f);
    r = SdzpRenew(&p, 40u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_BELIEF && f.n == 0);
    /* REFUSED_STATE to a RELEASE that saw LOW: another writer moved the page: HARD */
    PInit(&p, &f);
    f.pre_ctrl_denied = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN &&
          SDZP_RESULT_CODE(p.last_result) == SDZP_RES_REFUSED_STATE && f.state == SDZP_LOW);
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
    f.version = 3u; /* layout 3: the v4 protocol does not speak it */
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

static void TestClearMax(void)
{
    struct sdzp p;
    struct fake f;

    PInit(&p, &f);
    CHECK(SdzpClearMax(&p) == 0 && Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_CLEAR_MAX) && p.clear_max_cmds == 1);
    CheckOrder(&f);
    f.foreign = 1;
    CHECK(SdzpClearMax(&p) == -1 && p.hard && p.foreign == 1);
    /* nothing else ever sends it: the receipt reads only */
    PInit(&p, &f);
    {
        struct sdzp_rcpt rc;
        SdzpReceipt(&p, NULL, &rc);
        CHECK(f.n > 50u && !Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_CLEAR_MAX));
        CHECK(rc.clear_max_cmds == 0);
    }
}

static void TestProbe(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_probe pr;
    struct sdzp_rcpt rc;

    /* GUARD level (FACTS bit 0 clear): DENIED(NOT_BUILT) */
    FInit(&f);
    f.deny = SDZP_R_NOT_BUILT;
    f.facts = SDZP_FACT_PLATFORM | SDZP_FACT_ARMED | (8u << 16);
    f.deny_count[3] = 2; /* earlier denials, other reason */
    f.denials = 2;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.flags == (SDZP_PROBE_RAN | SDZP_PROBE_ASKED) && pr.id == SDZP_ID_VALUE && pr.version == SDZP_LAYOUT &&
          pr.facts == f.facts);
    CHECK(pr.cls == SDZP_HARD && pr.reason == SDZP_R_NOT_BUILT && (pr.release_status & 0xfu) == SDZP_DENIED &&
          (pr.drop_status & 0xfu) == SDZP_LOW);
    CHECK(SDZP_RESULT_CODE(pr.release_result) == SDZP_RES_DENIED && SDZP_RESULT_REASON(pr.release_result) == SDZP_R_NOT_BUILT);
    CHECK(pr.denials_before == 2u && pr.denials_after == 3u);
    CHECK(f.state == SDZP_LOW && p.hard && p.by_reason[SDZP_R_NOT_BUILT] == 1);
    /* the lease asked for is the minimum */
    CHECK(f.lease == SDZP_LEASE_MS_MIN);
    SdzpReceipt(&p, &pr, &rc);
    CHECK(rc.version == SDZP_RCPT_VERSION && (rc.flags & 3u) == 3u && (rc.flags & 4u) && rc.hard_reason == SDZP_R_NOT_BUILT);
    CHECK(rc.probe_flags == (SDZP_PROBE_RAN | SDZP_PROBE_ASKED) && rc.probe_id == SDZP_ID_VALUE &&
          rc.probe_facts == f.facts && rc.probe_result == (SDZP_HARD | (SDZP_R_NOT_BUILT << 8)) &&
          rc.probe_release_result == pr.release_result);
    CHECK(rc.id == SDZP_ID_VALUE && rc.layout == SDZP_LAYOUT && rc.releases == 1 && rc.hards == 1 &&
          rc.by_reason[SDZP_R_NOT_BUILT] == 1 && rc.drops == 1 && rc.facts == f.facts && rc.denials == 3u &&
          rc.deny[SDZP_R_NOT_BUILT] == 1u && rc.deny[3] == 2u && rc.result == FResult(&f) && rc.seq == p.seq);
    /* a RELEASE level (FACTS bit 0): the inner check never asks; no CTRL at all */
    FInit(&f);
    f.facts = SDZP_FACT_RELEASE_LEVEL;
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    f.n = 0;
    SdzpProbe(&p, 1, &pr);
    CHECK(pr.flags == (SDZP_PROBE_RAN | SDZP_PROBE_NOT_ASKED_LEVEL) && !Wrote(&f, 0, SDZP_REG_CTRL, 1u) &&
          !Wrote(&f, 0, SDZP_REG_CTRL, 0u) && !p.hard && p.releases == 0);
    /* FACTS unreadable: never asks */
    FInit(&f);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    f.lose_reads = 1;
    f.n = 0;
    SdzpProbe(&p, 1, &pr);
    CHECK((pr.flags & SDZP_PROBE_NOT_ASKED_FACTS) && !(pr.flags & SDZP_PROBE_ASKED) && !Wrote(&f, 0, SDZP_REG_CTRL, 1u));
    /* not asked: identity and counters only, no CTRL */
    FInit(&f);
    memset(&p, 0, sizeof(p));
    CHECK(SdzpAttach(&p, &g_io) == 0);
    f.n = 0;
    SdzpProbe(&p, 0, &pr);
    CHECK(pr.flags == SDZP_PROBE_RAN && !Wrote(&f, 0, SDZP_REG_CTRL, 1u) && !Wrote(&f, 0, SDZP_REG_CTRL, 0u));
    /* no page: the receipt says so and reads nothing */
    memset(&p, 0, sizeof(p));
    SdzpReceipt(&p, NULL, &rc);
    CHECK(rc.flags == 0 && rc.id == 0 && rc.probe_flags == 0);
}

/* ------------------------------------------------------------------ supervisor wiring */
/* What the model holds after ACTIVE: the floor, or in the ceiling-only build (S, D11) the ceiling. */
#define HELD_AFTER_ACTIVE (AA_SPK_CEILING_ONLY ? AA_DVC_CEIL : AA_DVC_FLOOR)
#define CODE_AFTER_ACTIVE (AA_SPK_CEILING_ONLY ? Tas2770DvcRegForCentiDb(AA_SPK_STAGE_CEILING_CDB) : TAS2770_DVC_LOCK_FLOOR)
/* Fake amp I2C: the two amps answer only while the fake page has SDZ GRANTED (an unpowered amp
 * does not acknowledge); a write can be made to fail (NAK or no acknowledge within the timeout). */
struct bus {
    uint32_t reg[2][256];
    int nak_amp, nak_reg;   /* this amp/register NAKs (-1: any) while nak_count > 0 */
    unsigned nak_count;
    unsigned writes, naks;
    unsigned read_naks; /* C3: the next n reads fail */
    int read_nak_reg;   /* receipts package: reads of this register fail (-1 / 0: none) */
    unsigned reads_total;
};
static struct bus g_bus;

/* The amps lose their registers when SDZ goes low (reset_on_low): a new grant finds the defaults. */
static int g_reset_on_low;
static uint32_t g_bus_gen;

static int BusPowered(void)
{
    const struct fake *f = g_io.ctx;
    if (!f || f->state != SDZP_GRANTED)
        return 0;
    if (g_reset_on_low && f->generation != g_bus_gen) {
        unsigned a;
        g_bus_gen = f->generation;
        for (a = 0; a < 2; a++) {
            memset(g_bus.reg[a], 0, sizeof(g_bus.reg[a]));
            g_bus.reg[a][TAS2770_REG_PWR_CTRL] = 0x0eu;
            g_bus.reg[a][TAS2770_REG_PLAY_CFG0] = 0x10u;
        }
    }
    return 1;
}

static int g_lat_cor;                 /* latched registers clear when read, as on the part */
static unsigned g_lat_reads;          /* reads of the two latched registers, both amps */
static unsigned g_lat_at, g_lat_amp;  /* after this many more reads amp g_lat_amp latches g_lat_bits */
static uint32_t g_lat_bits;
static int g_lat_revoke;              /* and m1n1 revokes the grant at the same moment */
/* a register that does not hold what was written: a write of g_bend_on to it (-1: any) leaves g_bend_to */
static int g_bend_reg = -1, g_bend_on = -1;
static uint32_t g_bend_amp, g_bend_to;
/* and one that changes by itself when its amp goes ACTIVE */
static int g_jump_reg = -1;
static uint32_t g_jump_amp, g_jump_to;
static unsigned g_active_writes; /* PWR_CTRL ACTIVE writes, both amps */
static unsigned g_bus_calls; /* every adapter call, powered or not (F-A2: none without a grant) */
static int BusRead(void *ctx, uint32_t amp, uint32_t reg, uint32_t *value)
{
    struct bus *b = ctx;
    g_bus_calls++;
    if (!BusPowered() || amp > 1u || reg > 255u)
        return -1;
    if (b->read_naks) {
        b->read_naks--;
        return -1;
    }
    if (b->read_nak_reg > 0 && (uint32_t)b->read_nak_reg == reg)
        return -1;
    b->reads_total++;
    *value = b->reg[amp][reg];
    if (reg == TAS2770_REG_LAT_INT0 || reg == TAS2770_REG_LAT_INT1) {
        g_lat_reads++;
        if (g_lat_cor)
            b->reg[amp][reg] = 0; /* the part: reading a latched-interrupt register clears it */
    }
    if (g_lat_at && !--g_lat_at) { /* a short fault right after this read */
        b->reg[g_lat_amp][TAS2770_REG_LAT_INT0] |= g_lat_bits;
        if (g_lat_revoke)
            FRevoke(g_io.ctx, SDZP_R_LINK_OFF);
    }
    return 0;
}

static int BusWrite(void *ctx, uint32_t amp, uint32_t reg, uint32_t value)
{
    struct bus *b = ctx;
    g_bus_calls++;
    if (!BusPowered() || amp > 1u || reg > 255u)
        return -1;
    if (b->nak_count && (b->nak_amp < 0 || (uint32_t)b->nak_amp == amp) && (b->nak_reg < 0 || (uint32_t)b->nak_reg == reg)) {
        b->nak_count--;
        b->naks++;
        return -1;
    }
    b->writes++;
    b->reg[amp][reg] = value;
    if ((int)reg == g_bend_reg && amp == g_bend_amp && (g_bend_on < 0 || (uint32_t)g_bend_on == value))
        b->reg[amp][reg] = g_bend_to;
    if (reg == TAS2770_REG_PWR_CTRL && value == TAS2770_PWR_CTRL_ACTIVE) {
        g_active_writes++;
        if (g_jump_reg >= 0 && amp == g_jump_amp)
            b->reg[amp][g_jump_reg] = g_jump_to;
    }
    if (reg == TAS2770_REG_SW_RST && (value & 1u)) {
        uint32_t lat0 = b->reg[amp][TAS2770_REG_LAT_INT0], lat1 = b->reg[amp][TAS2770_REG_LAT_INT1];
        memset(b->reg[amp], 0, sizeof(b->reg[amp])); /* defaults: 0 dB, software shutdown */
        b->reg[amp][TAS2770_REG_LAT_INT0] = lat0; /* the fake keeps latched bits over a reset (unknown on the */
        b->reg[amp][TAS2770_REG_LAT_INT1] = lat1; /* part: the baseline read before ACTIVE covers either) */
        b->reg[amp][TAS2770_REG_PWR_CTRL] = TAS2770_PWR_CTRL_SHUTDOWN;
    }
    return 0;
}

static uint64_t g_bus_clock_us; /* without a page fake: the bus's own clock */
static void BusDelay(void *ctx, uint32_t us)
{
    struct fake *f = g_io.ctx;
    (void)ctx;
    if (f)
        f->now += (uint64_t)us * 10u; /* the page clock moves with the wait (100 ns) */
    else
        g_bus_clock_us += us;
}

static uint64_t BusNow(void *ctx)
{
    struct fake *f = g_io.ctx;
    (void)ctx;
    return f ? f->now / 10u : g_bus_clock_us;
}

static const struct ss_amp_bus g_amp_bus = {BusRead, BusWrite, BusDelay, BusNow, &g_bus};

static void Exec(struct ss_ctx *ss, struct aa_spk_act a, uint64_t now, int *amp_writes)
{
    struct aa_plan plan;
    int ok = 1;
    uint32_t i;

    switch (a.kind) {
    case AA_SA_SDZ_RELEASE:
        ok = SsSdzRequest(ss, SDZP_CTRL_RELEASE, SsLeaseEnd(ss, a)) == 0;
        for (i = 0; ok && i < ss->amp_count; i++)
            ok = SsAmpInitPlan(ss, i, &plan) == 0 && SsAmpExecute(ss, &g_amp_bus, &plan) == SS_AMP_OK;
        if (!ok && ss->page.granted)
            (void)SsSdzRequest(ss, SDZP_CTRL_DROP, 0u); /* the glue: a failed bring-up drops SDZ */
        break;
    case AA_SA_SDZ_RENEW:
        ok = SsSdzRequest(ss, SDZP_CTRL_RENEW, SsLeaseEnd(ss, a)) == 0;
        break;
    case AA_SA_SDZ_LOW:
        ok = SsSdzRequest(ss, SDZP_CTRL_DROP, 0u) == 0;
        break;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        ok = SsAmpPlan(ss, a, &plan) == 0 && SsAmpExecute(ss, &g_amp_bus, &plan) == SS_AMP_OK;
        if (amp_writes)
            (*amp_writes)++;
        break;
    default:
        break;
    }
    SsActionDone(ss, a, ok, now, 0);
}

/* Run-order change (architect, after EXP2774): the PRE_ACTIVE slot's sequence when FSM_START executes. */
static uint32_t g_pre_seq_at_start = 0xffffffffu;

static unsigned Drain(struct ss_ctx *ss, uint64_t now, struct aa_spk_act *log, int *amp_writes)
{
    struct aa_spk_act a;
    unsigned n = 0;
    while ((a = AaSpkNext(&ss->model)).kind != AA_SA_NONE && n < 64u) {
        if (SsReadBackBefore(ss, &g_amp_bus, a, now))
            continue; /* the glue: a read-back that changed the model (fault, SDZ lost) re-plans */
        if (log)
            log[n] = a;
        n++;
        (void)SsReadBackInit(ss, &g_amp_bus, a, now); /* the 32-register snapshot before FSM_START executes */
        if (a.kind == AA_SA_FSM_START)
            g_pre_seq_at_start = ss->rb.slot[SS_RB2_PRE_ACTIVE].seq;
        Exec(ss, a, now, amp_writes);
        (void)SsReadBackAfter(ss, &g_amp_bus, a, now);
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
    memset(&g_bus, 0, sizeof(g_bus));
    g_bus.nak_amp = g_bus.nak_reg = -1;
    FInit(f);
    f->deny = deny;
    CHECK(SsPrepare(ss, g_aa_machines[0], 1, 0, f->now) == 0);
    (void)SsSetUserVolume(ss, AA_SPK_STAGE_CEILING_CDB); /* the loudest a user may ask for (the start is the floor) */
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
    CHECK(ss.model.sdz && f.state == SDZP_GRANTED && ss.page.granted && ss.model.dvc == HELD_AFTER_ACTIVE &&
          ss.model.amp == AA_AMP_ACTIVE);
    /* the amps hold the floor, or at S the ceiling code (D11: no evidence needed at or below S) */
    CHECK(g_bus.reg[0][TAS2770_REG_PLAY_CFG2] == CODE_AFTER_ACTIVE &&
          g_bus.reg[1][TAS2770_REG_PLAY_CFG2] == CODE_AFTER_ACTIVE);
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
    Submit(&ss, AA_SE_RUN, f.now); /* F2: the RELEASE is asked at Run */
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

/*
 * Architect 2026-11-19: "volume written" means the I2C transfer completed.  A failed or
 * unacknowledged write that lowers the level or mutes (PLAY_CFG2 toward the floor, PWR_CTRL to
 * SHUTDOWN) ends in DROP (SDZ low through the page) and the model's fault path; the gate never
 * counts an unacknowledged volume write as written.
 */
static void Open(struct ss_ctx *ss, struct fake *f)
{
    struct aa_spk_ev fresh = {AA_SE_SENSE_FRESH, 0};
    Up(ss, f, 0);
    CHECK(ss->model.amp == AA_AMP_ACTIVE && ss->model.dvc == HELD_AFTER_ACTIVE);
    ss->prot.state = SP_STATE_PROTECTED; /* the protection mirror, as a fresh block would leave it */
    ss->active_seq_valid = 1;
    CHECK(AaSpkEvent(&ss->model, &fresh) == 0);
    (void)Drain(ss, f->now, NULL, NULL);
    CHECK(ss->model.dvc == AA_DVC_OPEN && ss->gate.dvc_written[0] && ss->gate.dvc_written[1]);
}

static void TestVolumeWrittenOnTransfer(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct aa_spk_act log[64];
    struct aa_spk_ev ev;
    unsigned n;

    /* bring-up: amp 1 NAKs its floor write -> no "written" for it, fault, DROP; ACTIVE never sent */
    memset(&ss, 0, sizeof(ss));
    FInit(&f);
    CHECK(SsPrepare(&ss, g_aa_machines[0], 1, 0, f.now) == 0);
    CHECK(SdzpAttach(&ss.page, &g_io) == 0);
    memset(&g_bus, 0, sizeof(g_bus));
    g_bus.nak_amp = 1;
    g_bus.nak_reg = TAS2770_REG_PLAY_CFG2;
    g_bus.nak_count = 1;
    Submit(&ss, AA_SE_D0_ENTRY, f.now);
    Submit(&ss, AA_SE_POST_IRQ, f.now);
    Submit(&ss, AA_SE_CREATE, f.now);
    Submit(&ss, AA_SE_PREPARE, f.now);
    ev.kind = AA_SE_RUN; /* F2: SDZ and the bring-up at Run */
    ev.arg = 0;
    CHECK(AaSpkEvent(&ss.model, &ev) == 0);
    n = Drain(&ss, f.now, log, NULL);
    CHECK(g_bus.naks == 1 && !ss.gate.dvc_written[1] && ss.gate.io_failed >= 1);
    {
        unsigned i, dvc = 0, low = 0, active = 0;
        for (i = 0; i < n; i++) {
            if (log[i].kind == AA_SA_AMP_DVC && !dvc)
                dvc = i + 1;
            if (log[i].kind == AA_SA_SDZ_LOW && !low)
                low = i + 1;
            active |= log[i].kind == AA_SA_AMP_ACTIVE;
        }
        CHECK(dvc && low > dvc && !active);
    }
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
    Tick(&ss);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.amp != AA_AMP_ACTIVE && g_bus.reg[1][TAS2770_REG_PWR_CTRL] != TAS2770_PWR_CTRL_ACTIVE);

    /* open, then the user lowers the level: the lowering write is not acknowledged -> DROP */
    Open(&ss, &f);
    g_bus.nak_amp = 0;
    g_bus.nak_reg = TAS2770_REG_PLAY_CFG2;
    g_bus.nak_count = 100;
    {
        struct aa_spk_ev vol = SsSetUserVolume(&ss, -4000);
        CHECK(AaSpkEvent(&ss.model, &vol) == 0);
    }
    n = Drain(&ss, f.now, log, NULL);
    CHECK(n >= 2 && log[0].kind == AA_SA_AMP_DVC && log[0].arg == 1 && log[1].kind == AA_SA_SDZ_LOW);
    CHECK(!ss.gate.dvc_written[0] && ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
    CHECK(ss.held_dvc == 0xffffffffu); /* the model never believes the lower value is held */

    /* SHUTDOWN not acknowledged (amp 1): DROP */
    Open(&ss, &f);
    g_bus.nak_amp = 1;
    g_bus.nak_reg = TAS2770_REG_PWR_CTRL;
    g_bus.nak_count = 100;
    Submit(&ss, AA_SE_PAUSE, f.now);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);

    /* a refused plan never reaches the bus; no bus at all = transfer failed (no amp bus before P1) */
    {
        struct aa_plan plan;
        unsigned w;
        Open(&ss, &f);
        w = g_bus.writes;
        plan.count = 1;
        plan.ops[0].kind = AA_OP_WRITE;
        plan.ops[0].block = AA_BLOCK_AMP;
        plan.ops[0].unit = 0;
        plan.ops[0].reserved = 0;
        plan.ops[0].offset = 0x44u;
        plan.ops[0].mask = 0xffu;
        plan.ops[0].value = 0;
        CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_REFUSED && g_bus.writes == w);
        CHECK(Tas2770PlanDvc(0, TAS2770_DVC_LOCK_FLOOR, &plan) == 0);
        CHECK(SsAmpExecute(&ss, NULL, &plan) == SS_AMP_IO && !ss.gate.dvc_written[0]);
        CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_OK && ss.gate.dvc_written[0] &&
              g_bus.reg[0][TAS2770_REG_PLAY_CFG2] == TAS2770_DVC_LOCK_FLOOR);
        /* D8 / F4: the mode is a whole byte (sense powered); whatever the register held is replaced */
        g_bus.reg[0][TAS2770_REG_PWR_CTRL] = 0xfcu | TAS2770_PWR_CTRL_ACTIVE;
        CHECK(Tas2770PlanMode(0, TAS2770_PWR_CTRL_SHUTDOWN, &plan) == 0);
        CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_OK &&
              g_bus.reg[0][TAS2770_REG_PWR_CTRL] == TAS2770_PWR_CTRL_SHUTDOWN);
    }
}

/* F7: SDZ is treated as low only one m1n1 drop bound (50 ms) after the model's lease belief ran out on
 * its own, and no link bring-up runs while FAULT is latched. */
static void TestLinkAllowed(void)
{
    static struct ss_ctx ss;
    struct fake f;
    uint64_t t;

    Up(&ss, &f, 0);
    CHECK(ss.model.sdz && SsLinkAllowed(&ss, f.now));
    /* no renewal: the model's lease (5 units) runs out at a period boundary */
    t = ss.time_base;
    while (ss.model.sdz) {
        t += SS_TICK_TICKS;
        (void)SsElapse(&ss, t);
    }
    CHECK(!SsLinkAllowed(&ss, t) && !SsLinkAllowed(&ss, t + SDZP_MS(SS_SDZ_DROP_BOUND_MS) - 1u));
    CHECK(SsLinkAllowed(&ss, t + SDZP_MS(SS_SDZ_DROP_BOUND_MS)));
    /* an SDZ_LOW the page confirmed needs no grace; a latched FAULT blocks link bring-up */
    Up(&ss, &f, 0);
    {
        struct aa_spk_ev fault = {AA_SE_PROT_FAULT, 0};
        CHECK(AaSpkEvent(&ss.model, &fault) == 0);
    }
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(!ss.model.sdz && ss.model.fault && !SsLinkAllowed(&ss, f.now + SDZP_MS(10000)));
}

/* B3 "prepare without run" (flag build, registry switch, model off): RELEASE -> amp init to the floor
 * with whole-byte writes -> read back PAGE / PLAY_CFG2 / PWR_CTRL -> SHUTDOWN -> DROP, and the SDZ-pulse
 * sub-step: one harmless listed write (PLAY_CFG2 = mute), a DROP, a re-grant, the read-back. */
static void B3Setup(struct ss_ctx *ss, struct fake *f, uint32_t deny)
{
    memset(ss, 0, sizeof(*ss));
    FInit(f);
    f->deny = deny;
    memset(&g_bus, 0, sizeof(g_bus));
    g_bus.nak_amp = g_bus.nak_reg = -1;
    g_bus_gen = 0;
    CHECK(SsPrepare(ss, g_aa_machines[0], 0, 0, f->now) == 0 && !ss->model.enabled);
    CHECK(SdzpAttach(&ss->page, &g_io) == 0);
}

static void TestB3Prepare(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct ss_b3_rcpt r;
    unsigned a, i, writes;

    /* the registers survive a short SDZ pulse (or not): both answers are recorded */
    for (g_reset_on_low = 0; g_reset_on_low < 2; g_reset_on_low++) {
        B3Setup(&ss, &f, 0);
        CHECK(SsB3Prepare(&ss, &g_amp_bus, 1, &r) == 0);
        CHECK(r.version == SS_B3_RCPT_VERSION && r.result == SS_B3_OK && r.step == SS_B3_STEP_DONE);
        CHECK(r.stage == AA_SPK_STAGE_ID && r.release == SDZP_OK && r.regrant == SDZP_OK);
        for (a = 0; a < 2; a++) {
            CHECK(r.readback[a][0] == 0x00u);                      /* PAGE */
            CHECK(r.readback[a][1] == TAS2770_DVC_LOCK_FLOOR);     /* PLAY_CFG2: the floor */
            CHECK(r.readback[a][2] == TAS2770_PWR_CTRL_SHUTDOWN);  /* PWR_CTRL: shutdown, sense powered */
            CHECK(r.pulse_readback[a] == (g_reset_on_low ? 0x00u : TAS2770_DVC_MAX_ATTEN));
            CHECK(g_bus.reg[a][TAS2770_REG_PWR_CTRL] == TAS2770_PWR_CTRL_SHUTDOWN ||
                  g_bus.reg[a][TAS2770_REG_PWR_CTRL] == 0x0eu);
            CHECK(g_bus.reg[a][TAS2770_REG_PLAY_CFG2] >= TAS2770_DVC_LOCK_FLOOR || g_reset_on_low);
        }
        CHECK(r.pulse_written == TAS2770_DVC_MAX_ATTEN && r.grants == 2u && r.drops == 2u);
        CHECK(f.state == SDZP_LOW && !ss.page.granted && ss.gate.refused_plans == 0);
        /* nothing ever ACTIVE */
        CHECK(g_bus.reg[0][TAS2770_REG_PWR_CTRL] != TAS2770_PWR_CTRL_ACTIVE);
    }
    g_reset_on_low = 0;
    /* without the pulse: one grant */
    B3Setup(&ss, &f, 0);
    CHECK(SsB3Prepare(&ss, &g_amp_bus, 0, &r) == 0 && r.result == SS_B3_OK && r.grants == 1u && r.drops == 1u);
    /* GUARD level: DENIED(NOT_BUILT), no amp access at all */
    B3Setup(&ss, &f, SDZP_R_NOT_BUILT);
    writes = g_bus.writes;
    CHECK(SsB3Prepare(&ss, &g_amp_bus, 1, &r) == -1 && r.result == SS_B3_REFUSED && r.step == SS_B3_STEP_RELEASE &&
          r.release == SDZP_HARD && r.release_reason == SDZP_R_NOT_BUILT && g_bus.writes == writes && r.grants == 0);
    /* a NAK during the init: SDZ is dropped all the same, the receipt names the step */
    B3Setup(&ss, &f, 0);
    g_bus.nak_amp = 1;
    g_bus.nak_reg = TAS2770_REG_TDM_CFG2;
    g_bus.nak_count = 1;
    CHECK(SsB3Prepare(&ss, &g_amp_bus, 1, &r) == -1 && r.result == SS_B3_IO && r.step == SS_B3_STEP_INIT &&
          r.drops == 1u && f.state == SDZP_LOW);
    /* never with the speaker model enabled, never without a bus */
    memset(&ss, 0, sizeof(ss));
    FInit(&f);
    CHECK(SsPrepare(&ss, g_aa_machines[0], 1, 0, f.now) == 0 && SdzpAttach(&ss.page, &g_io) == 0);
    i = f.n;
    CHECK(SsB3Prepare(&ss, &g_amp_bus, 1, &r) == -1 && r.result == SS_B3_NOT_ALLOWED && f.n == i);
    B3Setup(&ss, &f, 0);
    CHECK(SsB3Prepare(&ss, NULL, 1, &r) == -1 && r.result == SS_B3_NOT_ALLOWED && f.state == SDZP_LOW);
}

#ifdef AA_SPK_GUARD_TEST
/* Guard checkpoints 2 and 3 (SPEAKER_GUARD_DEEP_IDLE.md section 6): test package only, stage silent. */
static uint8_t g_gt_expire = SDZP_R_EXPIRED; /* why the page ends the lease at its deadline, as m1n1's poll does; 0 = never */
static int g_gt_lose;             /* 1: the first look at the page is lost, 2: all of them */
static unsigned g_gt_page_n;      /* page accesses seen so far */
static uint32_t g_gt_quiet, g_gt_quiet_max; /* waited since the last page access; the longest such stretch */
static void GtDelay(void *ctx, uint32_t us)
{
    struct fake *f = g_io.ctx;
    if (f->n != g_gt_page_n)
        g_gt_quiet = 0;
    g_gt_page_n = f->n;
    BusDelay(ctx, us);
    if (us > 100000u && g_gt_lose)
        f->lose_nth = 1; /* the first look after the silence is dropped (guard lock busy) */
    if (us > 100000u && g_gt_lose > 1)
        f->lose_reads = 1; /* and every later one */
    g_gt_quiet += us;
    if (g_gt_quiet > g_gt_quiet_max)
        g_gt_quiet_max = g_gt_quiet;
    if (g_gt_expire && f->state == SDZP_GRANTED && f->now >= f->lease_end)
        FRevoke(f, g_gt_expire);
}
static const struct ss_amp_bus g_gt_bus = {BusRead, BusWrite, GtDelay, BusNow, &g_bus};

static void TestLeaseTest(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct ss_gt_rcpt r;
    unsigned i, silent;

    B3Setup(&ss, &f, 0);
    g_gt_page_n = f.n;
    g_gt_quiet = g_gt_quiet_max = 0;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == 0);
    CHECK(g_gt_quiet_max >= SS_GT_SILENT_US); /* one unbroken stretch: a page read would itself end the lease */
    CHECK(r.version == SS_GT_RCPT_VERSION && r.which == SS_GT_LEASE && r.stage == AA_SPK_STAGE_ID);
    CHECK(r.result == SS_GT_OK && r.release == SDZP_OK);
    CHECK(r.dvc[0] == TAS2770_DVC_LOCK_FLOOR && r.dvc[1] == TAS2770_DVC_LOCK_FLOOR); /* never above the floor */
    CHECK(r.silent_us >= SS_GT_SILENT_US && r.end_low == 1u && r.end_reason == SDZP_R_EXPIRED);
    CHECK(f.state == SDZP_LOW && !ss.page.granted && f.generation == 1u);
    CHECK(g_bus.reg[0][TAS2770_REG_PWR_CTRL] != TAS2770_PWR_CTRL_ACTIVE &&
          g_bus.reg[1][TAS2770_REG_PWR_CTRL] != TAS2770_PWR_CTRL_ACTIVE);
    /* one RELEASE, no RENEW, and nothing between the last amp access and the end of the wait */
    for (i = 0, silent = 0; i < f.n && i < LOG_N; i++)
        if (f.log[i].write && f.log[i].off == SDZP_REG_CTRL) {
            CHECK((f.log[i].val & 0xfu) != SDZP_CTRL_RENEW);
            silent += (f.log[i].val & 0xfu) == SDZP_CTRL_RELEASE;
        }
    CHECK(silent == 1u);
    /* a guard that does NOT end the lease: reported, and the driver drops at once */
    B3Setup(&ss, &f, 0);
    g_gt_expire = 0;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_NOT_EXPIRED && r.end_low == 0u);
    CHECK(f.state == SDZP_LOW && !ss.page.granted);
    /* a dropped read is no answer: counted, asked again */
    B3Setup(&ss, &f, 0);
    g_gt_expire = SDZP_R_EXPIRED;
    g_gt_lose = 1;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == 0 && r.result == SS_GT_OK && r.lost_looks == 1u && r.end_reason == SDZP_R_EXPIRED);
    /* no look got through: not "the lease did not end" */
    B3Setup(&ss, &f, 0);
    g_gt_lose = 2;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_LOOK_LOST && r.lost_looks == SS_GT_LOOKS);
    g_gt_lose = 0;
    /* low, but for another reason: not a pass */
    B3Setup(&ss, &f, 0);
    g_gt_expire = SDZP_R_LINK_OFF;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_OTHER_REASON && r.end_low == 1u &&
          r.end_reason == SDZP_R_LINK_OFF && f.state == SDZP_LOW && !ss.page.granted);
    g_gt_expire = SDZP_R_EXPIRED;
    /* no bus: nothing granted */
    B3Setup(&ss, &f, 0);
    CHECK(SsLeaseTest(&ss, NULL, &r) == -1 && r.result == SS_GT_NOT_ALLOWED && f.state == SDZP_LOW && f.generation == 0u);
    /* refused grant: no amp access */
    B3Setup(&ss, &f, SDZP_R_AMP_BUS);
    i = g_bus.writes;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_REFUSED && r.release_reason == SDZP_R_AMP_BUS &&
          g_bus.writes == i);
    /* a NAK in the init: dropped, no silent wait */
    B3Setup(&ss, &f, 0);
    g_bus.nak_amp = 1;
    g_bus.nak_reg = TAS2770_REG_TDM_CFG2;
    g_bus.nak_count = 1;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_IO && f.state == SDZP_LOW && r.silent_us == 0u);
    /* never with the speaker model on */
    Up(&ss, &f, 0);
    i = f.n;
    CHECK(SsLeaseTest(&ss, &g_gt_bus, &r) == -1 && r.result == SS_GT_NOT_ALLOWED && f.n == i);
}

struct gt_clk { int on, offs, ons, fail_off, fail_on, revoke; uint32_t oce; };
static int GtClock(void *ctx, int on)
{
    struct gt_clk *c = ctx;
    unsigned a;
    if (on ? c->fail_on : c->fail_off)
        return -1;
    c->on = on;
    on ? c->ons++ : c->offs++;
    for (a = 0; a < 2; a++)
        g_bus.reg[a][TAS2770_REG_LAT_INT0] = on ? 0u : 4u; /* TDM clock error while the clock stands */
    if (!on)
        g_bus.reg[1][TAS2770_REG_LAT_INT0] |= c->oce;
    if (!on && c->revoke)
        FRevoke(g_io.ctx, SDZP_R_LINK_OFF);
    return 0;
}

static void MuteAndDrain(struct ss_ctx *ss, struct fake *f)
{
    struct aa_spk_ev e = SsSetUserVolume(ss, SS_LOCK_CDB);
    CHECK(AaSpkEvent(&ss->model, &e) == 0);
    (void)Drain(ss, f->now, NULL, NULL);
}

static void TestClockTest(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct ss_gt_rcpt r;
    struct gt_clk c = {1, 0, 0, 0, 0, 0, 0};
    unsigned a;

    Up(&ss, &f, 0);
    if (AA_SPK_CEILING_ONLY) { /* the endpoint is not muted: the clock is not touched */
        CHECK(!SsClockTestReady(&ss));
        CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_NOT_ALLOWED && c.offs == 0);
    }
    MuteAndDrain(&ss, &f);
    CHECK(ss.held_dvc >= TAS2770_DVC_LOCK_FLOOR && ss.model.amp == AA_AMP_ACTIVE && SsClockTestReady(&ss));
    CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == 0);
    CHECK(r.which == SS_GT_CLOCK && r.result == SS_GT_OK && c.offs == 1 && c.ons == 1 && c.on == 1);
    CHECK(r.stopped_us >= SS_GT_STOP_US && r.stopped_us < 100000u && r.restored == 1u);
    for (a = 0; a < 2; a++) {
        CHECK(r.dvc[a] == TAS2770_DVC_LOCK_FLOOR);
        CHECK(r.sample[SS_GT_BEFORE][a][0] == 0u && r.sample[SS_GT_STOPPED][a][0] == 4u && r.sample[SS_GT_SETTLED][a][0] == 0u);
        CHECK(r.sample[SS_GT_SETTLED][a][2] == TAS2770_PWR_CTRL_ACTIVE);
    }
    /* a named amplifier fault in any sample: protection fault, and the clock comes back first */
    g_lat_cor = 1;
    c.oce = 2u;
    CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_AMP_FAULT && c.on == 1 && r.restored == 1u);
    CHECK((r.sample[SS_GT_STOPPED][1][0] & 2u) && ss.model.fault && ss.prot.state == SP_STATE_FAULT);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(!ss.model.sdz && f.state == SDZP_LOW);
    g_lat_cor = 0;
    c.oce = 0;
    Up(&ss, &f, 0);
    MuteAndDrain(&ss, &f);
    /* m1n1 mutes on the stopped link: the clock comes back all the same */
    c.revoke = 1;
    CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_IO && c.on == 1 && r.restored == 1u);
    /* a clock that cannot be switched: reported; the restart is tried whatever happened */
    Up(&ss, &f, 0);
    MuteAndDrain(&ss, &f);
    memset(&c, 0, sizeof(c));
    c.on = 1;
    c.fail_off = 1;
    CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_IO && c.ons == 1 && r.restored == 1u);
    memset(&c, 0, sizeof(c));
    c.fail_on = 1;
    CHECK(SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_IO && r.restored == 0u);
    /* a latched fault, no stream, no callback: not allowed */
    ss.model.fault = 1;
    CHECK(!SsClockTestReady(&ss));
    B3Setup(&ss, &f, 0);
    CHECK(!SsClockTestReady(&ss) && SsClockTest(&ss, &g_amp_bus, GtClock, &c, &r) == -1 && r.result == SS_GT_NOT_ALLOWED);
    CHECK(SsClockTest(&ss, &g_amp_bus, NULL, NULL, &r) == -1);
}
#endif /* AA_SPK_GUARD_TEST */

/* F-A2 (review track A item 2): the amp buses are touched only while m1n1 holds a grant for this
 * driver.  m1n1 grants a RELEASE only after its amp-bus plan action (I2C1 power) ran cleanly (D6), so a
 * grant is the fact that the left amp's controller is powered; the right amp follows the same rule.
 * Before a grant, after a DROP and on a detached page the executor and the listed read call no adapter
 * function at all (the glue brings I2C1 up lazily inside the adapter). */
static void TestAmpBusNeedsGrant(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct aa_plan plan;
    uint32_t v;
    unsigned calls;

    B3Setup(&ss, &f, 0); /* attached, nothing granted */
    CHECK(!SsAmpBusPowered(&ss) && !SsAmpBusPowered(NULL));
    g_bus_calls = 0;
    CHECK(SsAmpInitPlan(&ss, 0, &plan) == 0 && SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_IO);
    CHECK(SsAmpRead(&ss, &g_amp_bus, 0, TAS2770_REG_PAGE, &v) == SS_AMP_IO && g_bus_calls == 0);
    CHECK(SdzpRelease(&ss.page, 250u).cls == SDZP_OK && SsAmpBusPowered(&ss));
    AgPowerLost(&ss.gate);
    CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_OK && g_bus_calls > 0);
    CHECK(SsAmpRead(&ss, &g_amp_bus, 0, TAS2770_REG_PAGE, &v) == SS_AMP_OK);
    CHECK(SdzpDrop(&ss.page).cls == SDZP_OK && !SsAmpBusPowered(&ss));
    calls = g_bus_calls;
    CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_IO && SsAmpRead(&ss, &g_amp_bus, 1, TAS2770_REG_PAGE, &v) ==
          SS_AMP_IO && g_bus_calls == calls);
    /* GUARD level (DENIED NOT_BUILT): never a grant, never a bus call */
    B3Setup(&ss, &f, SDZP_R_NOT_BUILT);
    CHECK(SdzpRelease(&ss.page, 250u).cls == SDZP_HARD && !SsAmpBusPowered(&ss));
    calls = g_bus_calls;
    CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_IO && g_bus_calls == calls);
}

/* SdzGuardRcpt v2: gate counters by kind and the clock sample. */
static void TestReceiptGateAndClock(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct sdzp_rcpt rc;
    struct sdzp_clock clk;
    struct aa_plan plan;
    uint32_t k;

    Up(&ss, &f, 0);
    plan.count = 1;
    plan.ops[0].kind = AA_OP_WRITE;
    plan.ops[0].block = AA_BLOCK_AMP;
    plan.ops[0].unit = 0;
    plan.ops[0].reserved = 0;
    plan.ops[0].offset = 0x44u;
    plan.ops[0].mask = 0xffu;
    plan.ops[0].value = 0;
    CHECK(SsAmpExecute(&ss, &g_amp_bus, &plan) == SS_AMP_REFUSED);
    memset(&clk, 0, sizeof(clk));
    clk.sampled = 1;
    clk.it0 = 1000u;
    clk.it1 = 1000u + 1000000u;            /* 100 ms of interrupt time */
    clk.cnt0 = 5u;
    clk.cnt1 = 5u + 2400000u + 0x100000000ull; /* > 32 bits */
    clk.cntfrq = 24000000u;
    SsReceipt(&ss, NULL, &clk, &rc);
    CHECK(rc.version == SDZP_RCPT_VERSION && SDZP_RCPT_VERSION == 7u);
    CHECK(SDZP_GATE_KINDS == AG_R_COUNT);
    for (k = 0; k < AG_R_COUNT; k++)
        CHECK(rc.gate_refused[k] == ss.gate.refused[k]);
    CHECK(rc.gate_refused[AG_R_NOT_LISTED] == 1u && rc.gate_refused_plans == ss.gate.refused_plans &&
          rc.gate_plans == ss.gate.plans && rc.gate_ops == ss.gate.ops && rc.gate_clamped == ss.gate.clamped &&
          rc.gate_io_failed == ss.gate.io_failed && rc.gate_last_refused == ss.gate.last_refused);
    CHECK(rc.clk_flags == 1u && rc.clk_it_delta_lo == 1000000u && rc.clk_it_delta_hi == 0 &&
          rc.clk_cnt_delta_lo == 2400000u && rc.clk_cnt_delta_hi == 1u && rc.clk_cntfrq == 24000000u);
    /* the page part is the same as SdzpReceipt's */
    CHECK(rc.id == SDZP_ID_VALUE && rc.releases == ss.page.releases);
    SsReceipt(&ss, NULL, NULL, &rc);
    CHECK(rc.clk_flags == 0 && rc.clk_cntfrq == 0);
}

/* finding 11: SsLeaseMs never asks for 0 ms, at any point of the period */
/* D10 / F2: the lease is the time left to the model's own expiry, measured from the period base the
 * model counts from, never a modulo: time spent inside a drain (slow I2C, preemption) shortens it,
 * whole periods included; nothing left = 0 = refused.  (Finding 11's 1 ms minimum is gone: a lease
 * that would outlive the model's belief is not sent.) */
static void TestLeaseFromElapsedTime(void)
{
    static struct ss_ctx ss;
    struct aa_spk_act a;
    uint64_t into;
    uint32_t units;

    memset(&ss, 0, sizeof(ss));
    ss.time_base = SDZP_MS(1000);
    for (units = 1; units <= AA_SPK_LEASE_UNITS; units++) {
        for (into = 0; into <= SDZP_MS(300); into += 1000u) {
            uint64_t left = (uint64_t)units * SDZP_MS(SS_TICK_MS) > into ? (uint64_t)units * SDZP_MS(SS_TICK_MS) - into : 0;
            uint32_t ms;
            a.kind = AA_SA_SDZ_RENEW;
            a.arg = (uint8_t)units;
            ms = SsLeaseMs(&ss, a, ss.time_base + into);
            CHECK(ms == (uint32_t)(left / 10000u));                       /* floor: never past the belief */
            CHECK(!ms || ss.time_base + into + SDZP_MS(ms) <= ss.time_base + (uint64_t)units * SDZP_MS(SS_TICK_MS));
        }
    }
    /* the review's probe: RENEW 2 units 75 ms into the drain -> 25 ms (the modulo gave 75) */
    a.kind = AA_SA_SDZ_RENEW;
    a.arg = 2;
    CHECK(SsLeaseMs(&ss, a, ss.time_base + SDZP_MS(75)) == 25u);
    CHECK(SsLeaseMs(&ss, a, ss.time_base + SDZP_MS(175)) == 0u);
    a.kind = AA_SA_SDZ_RELEASE;
    a.arg = 0;
    CHECK(SsLeaseMs(&ss, a, ss.time_base + SDZP_MS(151)) == 99u);
    CHECK(SsLeaseMs(&ss, a, ss.time_base + SDZP_MS(49) + 1u) == 200u);
    /* a 1 ms lease is a valid page request */
    {
        struct sdzp p;
        struct fake f;
        PInit(&p, &f);
        CHECK(SdzpRelease(&p, 1u).cls == SDZP_OK && f.lease == 1u);
    }
    /* a RELEASE with nothing left is not sent and is not a defect: RETRY, no page access */
    {
        struct sdzp p;
        struct fake f;
        struct sdzp_res r;
        PInit(&p, &f);
        r = SdzpRelease(&p, 0u);
        CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LEASE && f.n == 0 && !p.hard && p.retry_pending);
    }
}

/* F-B1 (review track A item 3): a preemption between the guest's clock read and the CTRL write.  The
 * page layer computes the lease from the model's own deadline (SsLeaseEnd) with the clock read right
 * before the write, and reads the clock again after RESULT: m1n1 started the lease no later than that.
 * When m1n1's lease could outlive the model's belief by more than SDZP_LEASE_SLACK, the grant is given
 * back at once (DROP, REVOKE with SDZP_L_LATE); within the slack it stands. */
static void TestLeaseAfterPreemption(void)
{
    static struct ss_ctx ss;
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    struct aa_spk_act a;
    uint64_t end;

    /* preempted before the call (the drain's clock is stale by 30 ms): the lease is what is left */
    PInit(&p, &f);
    end = f.now + SDZP_MS(250);
    f.now += SDZP_MS(30);
    r = SdzpReleaseBy(&p, end);
    CHECK(r.cls == SDZP_OK && f.lease == 220u && f.lease_end <= end);
    /* preempted between the clock read and the write, 1 ms: within the slack, the grant stands */
    PInit(&p, &f);
    end = f.now + SDZP_MS(250);
    f.ctrl_delay = SDZP_MS(1);
    r = SdzpReleaseBy(&p, end);
    CHECK(r.cls == SDZP_OK && p.granted && f.lease_end <= end + SDZP_LEASE_SLACK);
    /* 5 ms: m1n1 would hold SDZ 5 ms past the belief: dropped at once, REVOKE L_LATE, low time restarts */
    PInit(&p, &f);
    end = f.now + SDZP_MS(250);
    f.ctrl_delay = SDZP_MS(5);
    r = SdzpReleaseBy(&p, end);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LATE && r.low && f.state == SDZP_LOW && !p.granted);
    CHECK(p.retry_pending && p.low_at && p.by_reason[SDZP_L_LATE] == 1u && !p.hard);
    /* RENEW alike: the model loses SDZ */
    PInit(&p, &f);
    CHECK(SdzpReleaseBy(&p, f.now + SDZP_MS(250)).cls == SDZP_OK);
    f.ctrl_delay = SDZP_MS(5);
    r = SdzpRenewBy(&p, f.now + SDZP_MS(200));
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LATE && f.state == SDZP_LOW && !p.granted);
    /* nothing left when the call starts: not sent */
    PInit(&p, &f);
    end = f.now + SDZP_MS(250);
    f.now += SDZP_MS(251);
    r = SdzpReleaseBy(&p, end);
    CHECK(r.cls == SDZP_RETRY && r.reason == SDZP_L_LEASE && f.n == 0);
    /* the fixed-length form (B3, the probe) has the same check, from its own clock read */
    PInit(&p, &f);
    f.ctrl_delay = SDZP_MS(5);
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LATE && f.state == SDZP_LOW);
    /* the supervisor hands the model's end, not a millisecond count taken earlier */
    memset(&ss, 0, sizeof(ss));
    ss.time_base = SDZP_MS(1000);
    a.kind = AA_SA_SDZ_RELEASE;
    a.arg = 0;
    CHECK(SsLeaseEnd(&ss, a) == ss.time_base + AA_SPK_LEASE_UNITS * SS_TICK_TICKS);
    a.kind = AA_SA_SDZ_RENEW;
    a.arg = 2;
    CHECK(SsLeaseEnd(&ss, a) == ss.time_base + 2u * SS_TICK_TICKS);
    a.kind = AA_SA_SDZ_LOW;
    CHECK(SsLeaseEnd(&ss, a) == 0u);
    /* through SsSdzRequest: 30 ms after the period base the page is asked for what is left, and a late
     * landing is given back (the outcome the model reads) */
    B3Setup(&ss, &f, 0);
    a.kind = AA_SA_SDZ_RELEASE;
    a.arg = 0;
    f.now += SDZP_MS(30);
    CHECK(SsSdzRequest(&ss, SDZP_CTRL_RELEASE, SsLeaseEnd(&ss, a)) == 0 && f.lease == 220u &&
          f.lease_end <= SsLeaseEnd(&ss, a));
    CHECK(SsSdzRequest(&ss, SDZP_CTRL_DROP, 0u) == 0);
    f.now += SDZP_MS(20);
    f.ctrl_delay = SDZP_MS(5);
    CHECK(SsSdzRequest(&ss, SDZP_CTRL_RELEASE, SsLeaseEnd(&ss, a)) != 0 && ss.sdz_release.cls == SDZP_REVOKE &&
          ss.sdz_release.reason == SDZP_L_LATE && f.state == SDZP_LOW && !SsAmpBusPowered(&ss));
}

/* Review track A item 5 (F-C2): a dropped CTRL write (RESULT still echoes our previous sequence) is
 * written again with the SAME sequence, up to SDZP_CTRL_RESENDS times, before it latches HARD; another
 * sequence in RESULT is still FOREIGN at once.  (F-C7 / F7(i)): a DROP that cannot be verified after a
 * grant keeps link bring-up off until m1n1's own deadline plus its drop bound. */
static void TestCtrlResendAndLostDrop(void)
{
    static struct ss_ctx ss;
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    struct aa_spk_act a;
    uint16_t seq;
    uint64_t end;

    PInit(&p, &f);
    seq = p.seq;
    f.lose_ctrl_n = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_OK && f.ctrl_writes == 2u && f.result_seq == (uint16_t)(seq + 1u) && p.ctrl_resends == 1u);
    PInit(&p, &f);
    f.lose_ctrl_n = SDZP_CTRL_RESENDS;
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK && f.ctrl_writes == SDZP_CTRL_RESENDS + 1u);
    PInit(&p, &f);
    f.lose_ctrl_n = SDZP_CTRL_RESENDS + 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.hard);
    /* a dropped RENEW and a dropped DROP are resent alike */
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.lose_ctrl_n = 2;
    CHECK(SdzpRenew(&p, 100u).cls == SDZP_OK);
    f.lose_ctrl_n = 1;
    CHECK(SdzpDrop(&p).cls == SDZP_OK && f.state == SDZP_LOW);
    /* another writer's sequence: no resend, FOREIGN at once */
    PInit(&p, &f);
    f.foreign = 1;
    r = SdzpRelease(&p, 250u);
    CHECK(r.cls == SDZP_HARD && r.reason == SDZP_L_FOREIGN && p.ctrl_resends == 0u);
    /* F7(i): granted, then the DROP is lost for good: no link bring-up until m1n1's deadline + bound */
    B3Setup(&ss, &f, 0);
    a.kind = AA_SA_SDZ_RELEASE;
    a.arg = 0;
    end = SsLeaseEnd(&ss, a);
    CHECK(SsSdzRequest(&ss, SDZP_CTRL_RELEASE, end) == 0 && SsLinkAllowed(&ss, f.now));
    f.lose_ctrl = 1;
    CHECK(SsSdzRequest(&ss, SDZP_CTRL_DROP, 0u) != 0);
    CHECK(!SsLinkAllowed(&ss, f.now) && !SsLinkAllowed(&ss, end + SDZP_MS(SS_SDZ_DROP_BOUND_MS) - 1u));
    CHECK(SsLinkAllowed(&ss, end + SDZP_MS(SS_SDZ_DROP_BOUND_MS) + SDZP_LEASE_SLACK));
}

/* F2 (first-sound review): pause/run cycles end the grant with our own DROP before the link stops, so m1n1's
 * LINK_OFF rule never revokes and the short-grant cap never trips; a Run inside the 10 ms low time is
 * deferred and retried, never latched; an amp write NAKed because m1n1 revoked the grant meanwhile is
 * "ask again" (SDZ_LOST, retry), not a fault; a NAK with the grant intact stays a fault. */
static void Step(struct ss_ctx *ss, struct fake *f, uint64_t ms, uint8_t kind)
{
    f->now += SDZP_MS(ms);
    (void)SsElapse(ss, f->now);
    Submit(ss, kind, f->now);
}

static void TestPauseRunCycles(void)
{
    static struct ss_ctx ss;
    struct fake f;
    struct aa_spk_ev ev;
    unsigned c;

    Up(&ss, &f, 0);
    CHECK(ss.model.sdz && ss.model.amp == AA_AMP_ACTIVE);
    for (c = 0; c < 2u * SDZP_CYCLE_CAP; c++) {
        Step(&ss, &f, 150, AA_SE_PAUSE); /* within the lease: no timer in this test */
        CHECK(!ss.model.sdz && f.state == SDZP_LOW && !ss.model.fault && ss.model.fsm.hw == AA_HW_PREPARED);
        Step(&ss, &f, 20, AA_SE_RUN);
        CHECK(ss.model.sdz && f.state == SDZP_GRANTED && ss.model.amp == AA_AMP_ACTIVE && !ss.model.fault);
    }
    CHECK(!ss.page.hard && ss.page.short_grants == 0u && ss.page.revokes == 0u &&
          ss.page.grants == 2u * SDZP_CYCLE_CAP + 1u);
    /* Run inside the low time: deferred, then the retry */
    Step(&ss, &f, 150, AA_SE_PAUSE);
    Step(&ss, &f, 2, AA_SE_RUN);
    CHECK(!ss.model.sdz && ss.model.sdz_denied && !ss.page.hard && ss.page.retry_pending);
    f.now = ss.page.retry_at;
    ev = SsSdzRetryEvent(&ss);
    CHECK(ev.kind == AA_SE_SDZ_RETRY);
    (void)SsElapse(&ss, f.now);
    Submit(&ss, ev.kind, f.now);
    CHECK(ss.model.sdz && ss.model.amp == AA_AMP_ACTIVE && !ss.page.hard);
    /* m1n1 revoked the grant (e.g. QUIESCE) and the next amp write NAKs: ask again, no fault */
    FRevoke(&f, SDZP_R_QUIESCE);
    Step(&ss, &f, 10, AA_SE_PAUSE);
    CHECK(!ss.model.fault && ss.prot.state != SP_STATE_FAULT && !ss.model.sdz && ss.model.sdz_denied &&
          f.state == SDZP_LOW && ss.page.retry_pending && !ss.page.hard);
    Step(&ss, &f, 0, AA_SE_RUN);
    f.now = ss.page.retry_at;
    ev = SsSdzRetryEvent(&ss);
    CHECK(ev.kind == AA_SE_SDZ_RETRY);
    (void)SsElapse(&ss, f.now);
    Submit(&ss, ev.kind, f.now);
    CHECK(ss.model.sdz && ss.model.amp == AA_AMP_ACTIVE && !ss.model.fault);
    /* a NAK with the grant intact: the amp is not controlled, a fault */
    g_bus.nak_amp = -1;
    g_bus.nak_reg = -1;
    g_bus.nak_count = 1;
    Step(&ss, &f, 10, AA_SE_PAUSE);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
}

/* First-sound review F8 (F-C6, defence in depth): the gate's view resets on every power edge the supervisor
 * learns of - a lease the model counted out (SsElapse) and a granted RELEASE - not only through the init
 * plan's software reset. */
static void TestGateResetOnPowerEdges(void)
{
    static struct ss_ctx ss;
    struct fake f;
    unsigned t;

    Up(&ss, &f, 0);
    CHECK(ss.model.sdz && !ss.gate.powerup_due && ss.gate.dvc_written[0] && ss.gate.gain_written[1]);
    for (t = 0; t <= AA_SPK_LEASE_UNITS && ss.model.sdz; t++) {
        f.now += SS_TICK_TICKS;
        (void)SsElapse(&ss, f.now); /* no timer: the model counts its lease out */
    }
    CHECK(!ss.model.sdz && ss.gate.powerup_due && !ss.gate.dvc_written[0] && !ss.gate.gain_written[1]);
    /* a granted RELEASE: fresh power, the view at defaults before the init plan runs */
    B3Setup(&ss, &f, 0);
    ss.gate.powerup_due = 0;
    ss.gate.dvc_written[0] = 1;
    {
        struct aa_spk_act a = {AA_SA_SDZ_RELEASE, 0};
        CHECK(SsSdzRequest(&ss, SDZP_CTRL_RELEASE, SsLeaseEnd(&ss, a)) == 0);
    }
    CHECK(ss.gate.powerup_due && !ss.gate.dvc_written[0]);
}

/* First-sound review F9: a late landing (> SDZP_LEASE_SLACK) mid-stream no longer drops SDZ at once: one
 * corrective RENEW, its lease recomputed from the model's end at that write, brings m1n1's deadline back
 * within the slack; only a second late landing gives the grant back (REVOKE L_LATE). */
static void TestLateLandingCorrected(void)
{
    struct sdzp p;
    struct fake f;
    struct sdzp_res r;
    uint64_t end;

    PInit(&p, &f);
    end = f.now + SDZP_MS(250);
    f.ctrl_delay = SDZP_MS(5);
    f.ctrl_delay_once = 1;
    r = SdzpReleaseBy(&p, end);
    CHECK(r.cls == SDZP_OK && p.granted && f.state == SDZP_GRANTED && p.late_fixed == 1u);
    CHECK(f.lease_end <= end + SDZP_LEASE_SLACK && Wrote(&f, 0, SDZP_REG_CTRL, SDZP_CTRL_RENEW));
    end = f.now + SDZP_MS(200);
    f.ctrl_delay = SDZP_MS(5);
    f.ctrl_delay_once = 1;
    r = SdzpRenewBy(&p, end);
    CHECK(r.cls == SDZP_OK && p.granted && p.late_fixed == 2u && f.lease_end <= end + SDZP_LEASE_SLACK);
    /* both writes late: given back */
    f.ctrl_delay = SDZP_MS(5);
    f.ctrl_delay_once = 0;
    r = SdzpRenewBy(&p, f.now + SDZP_MS(200));
    CHECK(r.cls == SDZP_REVOKE && r.reason == SDZP_L_LATE && f.state == SDZP_LOW && !p.granted);
}

/* C3 / F1 (first-sound review): the amps are read back in the stream path - the latched-interrupt
 * baseline before ACTIVE, every listed register after ACTIVE, at most once a second while ACTIVE (the
 * protection timer), and before the shutdown at a stop - and the model state goes with it into the
 * receipt.  A latched fault the reference names (OCE, OTE, VBAT OV/UV, brownout), or any latched bit that
 * was not there before ACTIVE (the reference names no clock-error bit, so a new unnamed bit fails closed),
 * is a protection fault: SDZ low first.  A read NAK with the grant intact is a fault; after an m1n1 revoke
 * it is SDZ lost and ask again. */
static void UpLat(struct ss_ctx *ss, struct fake *f, uint32_t lat1_before)
{
    memset(ss, 0, sizeof(*ss));
    memset(&g_bus, 0, sizeof(g_bus));
    g_bus.nak_amp = g_bus.nak_reg = -1;
    FInit(f);
    CHECK(SsPrepare(ss, g_aa_machines[0], 1, 0, f->now) == 0);
    (void)SsSetUserVolume(ss, AA_SPK_STAGE_CEILING_CDB); /* the loudest a user may ask for (the start is the floor) */
    CHECK(SdzpAttach(&ss->page, &g_io) == 0);
    Submit(ss, AA_SE_D0_ENTRY, f->now);
    Submit(ss, AA_SE_POST_IRQ, f->now);
    Submit(ss, AA_SE_CREATE, f->now);
    Submit(ss, AA_SE_PREPARE, f->now);
    g_bus.reg[0][TAS2770_REG_LAT_INT1] = lat1_before;
    Submit(ss, AA_SE_RUN, f->now);
}

static void TestAmpReadBack(void)
{
    static struct ss_ctx ss;
    struct fake f;
    unsigned a;

    UpLat(&ss, &f, 0);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && ss.rb.version == SS_RB_VERSION && ss.rb.reads == 2u);
    CHECK(ss.rb.last_why == SS_RB_ACTIVE && ss.rb.last_result == SS_RB_OK && ss.rb.read_fail == 0u);
    for (a = 0; a < 2u; a++) {
        CHECK(ss.rb.amp[a][SS_RB_DVC] == TAS2770_DVC_LOCK_FLOOR);       /* ACTIVE at the floor */
        CHECK(ss.rb.amp[a][SS_RB_GAIN] == 10u && ss.rb.amp[a][SS_RB_MODE] == TAS2770_PWR_CTRL_ACTIVE);
        CHECK(ss.rb.amp[a][SS_RB_LAT0] == 0u && ss.rb.amp[a][SS_RB_LAT1] == 0u && ss.rb.base_lat[a][1] == 0u);
    }
    /* read right after ACTIVE: the model holds the floor (the ceiling comes next, at S) */
    CHECK((ss.rb.model & SS_RB_M_SDZ) && SS_RB_M_AMP(ss.rb.model) == AA_AMP_ACTIVE &&
          SS_RB_M_DVC(ss.rb.model) == AA_DVC_FLOOR && ss.rb.held_dvc == TAS2770_DVC_LOCK_FLOOR);
    /* periodic: not within the second, then the held volume */
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && ss.rb.reads == 2u);
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && ss.rb.reads == 3u && ss.rb.last_why == SS_RB_PERIODIC);
    CHECK(ss.rb.amp[0][SS_RB_DVC] == CODE_AFTER_ACTIVE && ss.rb.amp[1][SS_RB_DVC] == CODE_AFTER_ACTIVE);
    /* a latched over-current on amp 1: protection fault, SDZ low first */
    g_bus.reg[1][TAS2770_REG_LAT_INT0] = 0x02u;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW && ss.rb.faults == 1u && ss.rb.amp[1][SS_RB_LAT0] == 0x02u);
    CHECK(ss.prot.state == SP_STATE_FAULT);
    /* an unnamed bit latching after ACTIVE: fault (fail closed) */
    UpLat(&ss, &f, 0);
    g_bus.reg[0][TAS2770_REG_LAT_INT1] = 0x80u;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.unnamed_new == 1u);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz);
    /* the same bit already latched before ACTIVE: the read clears it and the receipt keeps it, no fault ... */
    g_lat_cor = 1;
    UpLat(&ss, &f, 0x80u);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && ss.rb.base_lat[0][1] == 0x80u && !ss.model.fault);
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && !ss.model.fault && ss.rb.unnamed_new == 0u);
    /* ... but it is not masked for the stream: latched again, it is a fault (review of c77f8d439, D1) */
    g_bus.reg[0][TAS2770_REG_LAT_INT1] = 0x80u;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.unnamed_new == 1u);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
    /* a bit the read does not clear is no baseline either: down right after ACTIVE */
    g_lat_cor = 0;
    UpLat(&ss, &f, 0x80u);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW && ss.rb.base_lat[0][1] == 0x80u);
    /* stop: read before the shutdown */
    UpLat(&ss, &f, 0);
    f.now += SDZP_MS(10);
    (void)SsElapse(&ss, f.now);
    Submit(&ss, AA_SE_PAUSE, f.now);
    CHECK(ss.rb.last_why == SS_RB_STOP && ss.rb.amp[0][SS_RB_MODE] == TAS2770_PWR_CTRL_ACTIVE && !ss.model.sdz);
    /* a read NAK with the grant intact: fault */
    UpLat(&ss, &f, 0);
    g_bus.read_naks = 1;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.read_fail == 1u && ss.rb.last_result == SS_RB_IO);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz);
    /* m1n1 revoked meanwhile: the read fails, SDZ lost, ask again - no fault */
    UpLat(&ss, &f, 0);
    FRevoke(&f, SDZP_R_LINK_OFF);
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == SS_RB_REVOKED);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(!ss.model.fault && !ss.model.sdz && ss.model.sdz_denied && f.state == SDZP_LOW);
    /* nothing is read without a grant */
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now + SDZP_MS(5000)) == 0 && ss.rb.last_result == SS_RB_REVOKED);
}

/* Review of c77f8d439 (architect, 2026-12-25): the one way to harm is a volume that does not attenuate, so what the
 * amps hold is compared, on both: louder than held, or a gain that is not the programmed one, is a protection fault. */
static void TestLevelCompared(void)
{
    static struct ss_ctx ss;
    struct fake f;
    static const uint32_t gains[] = {9u, 11u, 0x14u, 0x2au, 0u, 0xffu};
    uint32_t a, k;

    for (a = 0; a < 2u; a++) {
        /* during ACTIVE: one step louder, 0 dB, and a code outside the part's range */
        const uint32_t vols[] = {CODE_AFTER_ACTIVE - 1u, 0u, TAS2770_DVC_MAX_ATTEN + 1u, 0xffu};
        for (k = 0; k < 4u; k++) {
            UpLat(&ss, &f, 0);
            g_bus.reg[a][TAS2770_REG_PLAY_CFG2] = vols[k];
            f.now += SDZP_MS(1000);
            CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == 6u && ss.rb.faults == 1u);
            CHECK(ss.rb.amp[a][SS_RB_DVC] == vols[k] && ss.rb.held_dvc == CODE_AFTER_ACTIVE);
            (void)Drain(&ss, f.now, NULL, NULL);
            CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW && ss.prot.state == SP_STATE_FAULT);
        }
        for (k = 0; k < sizeof(gains) / sizeof(gains[0]); k++) {
            UpLat(&ss, &f, 0);
            g_bus.reg[a][TAS2770_REG_PLAY_CFG0] = gains[k];
            f.now += SDZP_MS(1000);
            CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == 6u);
            (void)Drain(&ss, f.now, NULL, NULL);
            CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
        }
        /* quieter than held harms nothing */
        UpLat(&ss, &f, 0);
        g_bus.reg[a][TAS2770_REG_PLAY_CFG2] = TAS2770_DVC_MAX_ATTEN;
        f.now += SDZP_MS(1000);
        CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && !ss.model.fault && ss.rb.last_result == SS_RB_OK);
        /* the raise to the ceiling did not land: the amp is louder than asked */
        g_bend_amp = a;
        g_bend_reg = TAS2770_REG_PLAY_CFG2;
        g_bend_on = CODE_AFTER_ACTIVE;
        g_bend_to = CODE_AFTER_ACTIVE - 2u;
        UpLat(&ss, &f, 0);
        f.now += SDZP_MS(1000);
        (void)SsReadBackTick(&ss, &g_amp_bus, f.now);
        (void)Drain(&ss, f.now, NULL, NULL);
        CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
        /* right before ACTIVE: the floor write did not take - no ACTIVE write at all, on either amp */
        g_bend_on = -1;
        g_bend_to = 0;
        g_active_writes = 0;
        UpLat(&ss, &f, 0);
        CHECK(g_active_writes == 0u && ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
        CHECK(ss.rb.last_why == SS_RB_PRE_ACTIVE && ss.rb.last_result == 6u);
        /* the same for the gain */
        g_bend_reg = TAS2770_REG_PLAY_CFG0;
        g_bend_to = 0x14u;
        g_active_writes = 0;
        UpLat(&ss, &f, 0);
        CHECK(g_active_writes == 0u && ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
        g_bend_reg = -1;
        /* right after ACTIVE */
        g_jump_amp = a;
        g_jump_reg = TAS2770_REG_PLAY_CFG0;
        g_jump_to = 0x10u;
        UpLat(&ss, &f, 0);
        CHECK(ss.model.fault && !ss.model.sdz && ss.rb.last_why == SS_RB_ACTIVE && ss.rb.last_result == 6u);
        g_jump_reg = -1;
        /* at the stop: the register holds 0 dB and does not take the floor either */
        UpLat(&ss, &f, 0);
        g_bus.reg[a][TAS2770_REG_PLAY_CFG2] = 0;
        g_bend_reg = TAS2770_REG_PLAY_CFG2;
        g_bend_to = 0;
        f.now += SDZP_MS(10);
        (void)SsElapse(&ss, f.now);
        Submit(&ss, AA_SE_PAUSE, f.now);
        CHECK(ss.model.fault && !ss.model.sdz && ss.rb.last_why == SS_RB_STOP && ss.rb.last_result == 6u);
        g_bend_reg = -1;
    }
    /* untouched: comes up */
    UpLat(&ss, &f, 0);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && !ss.model.fault && ss.rb.faults == 0u);
}

static int RegIdx(const struct ss_ctx *ss, uint32_t reg)
{
    uint32_t i;
    for (i = 0; i < ss->rb.regs_count; i++)
        if (ss->rb.regs[i] == reg)
            return (int)i;
    return -1;
}

/* Review of 0.1.12.24 (2026-12-25): the latched-interrupt registers clear when they are read, so every read of them
 * must be judged.  The 32-register receipt read must not take them a second time behind the check. */
static void TestLatchNeverLost(void)
{
    static struct ss_ctx ss;
    struct fake f;
    unsigned a;
    const uint32_t both = (1u << 19) | (1u << 20);

    g_lat_cor = 1;
    /* one read of each register per amp and poll; the receipt slot carries the judged values */
    UpLat(&ss, &f, 0);
    CHECK(ss.rb.slot[SS_RB2_PRE_ACTIVE].ok[0] == 0xffffffffu && ss.rb.slot[SS_RB2_PRE_ACTIVE].ok[1] == 0xffffffffu);
    CHECK(RegIdx(&ss, TAS2770_REG_LAT_INT0) == 19 && RegIdx(&ss, TAS2770_REG_LAT_INT1) == 20);
    g_lat_reads = 0;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && g_lat_reads == 4u);
    for (a = 0; a < 2u; a++)
        CHECK((ss.rb.slot[SS_RB2_PERIODIC].ok[a] & both) == both && ss.rb.slot[SS_RB2_PERIODIC].val[a][19] == 0u &&
              ss.rb.slot[SS_RB2_PERIODIC].val[a][20] == 0u);
    /* a short over-current between the check and the receipt read: caught by the next poll */
    g_lat_amp = 0;
    g_lat_bits = 0x02u;
    g_lat_at = 10u; /* after the last of the five protective reads of both amps */
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && g_lat_at == 0u);
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == SS_RB_FAULT && ss.rb.amp[0][SS_RB_LAT0] == 0x02u);
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW && ss.prot.state == SP_STATE_FAULT);
    /* a fault latched before the start survives the snapshot before the start: never ACTIVE */
    UpLat(&ss, &f, 0x02u);
    CHECK(ss.model.fault && ss.model.amp != AA_AMP_ACTIVE && !ss.model.sdz && ss.prot.state == SP_STATE_FAULT);
    /* amp 0 reports a fault, then m1n1 revokes and amp 1 no longer answers: the fault is not dropped */
    UpLat(&ss, &f, 0);
    f.now += SDZP_MS(1000);
    g_bus.reg[0][TAS2770_REG_LAT_INT0] = 0x01u;
    g_lat_bits = 0;
    g_lat_revoke = 1;
    g_lat_at = 5u;
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == SS_RB_FAULT && ss.rb.faults == 1u);
    g_lat_revoke = 0;
    (void)Drain(&ss, f.now, NULL, NULL);
    CHECK(ss.model.fault && !ss.model.sdz && ss.prot.state == SP_STATE_FAULT);
    /* the start reads each register once before and once after ACTIVE, the snapshot not at all */
    g_lat_reads = 0;
    UpLat(&ss, &f, 0);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && g_lat_reads == 8u);
    g_lat_cor = 0;
}

/* Architect's order for 0.1.12.25: every read of the two registers, whoever makes it, is judged and kept.  Each named
 * bit (over-temperature, over-current; brownout, supply low, supply high), on each amp, seen only by a reader that
 * throws the value away: the amps still go down, and stay down until the device restarts. */
static void TestLatchAnyReader(void)
{
    static struct ss_ctx ss;
    struct fake f;
    static const struct { uint32_t reg, bit; } bits[] = {{TAS2770_REG_LAT_INT0, 0x01u}, {TAS2770_REG_LAT_INT0, 0x02u},
        {TAS2770_REG_LAT_INT1, 0x02u}, {TAS2770_REG_LAT_INT1, 0x04u}, {TAS2770_REG_LAT_INT1, 0x08u}};
    unsigned a, b, gen;
    uint32_t v;

    g_lat_cor = 1;
    for (a = 0; a < 2u; a++)
        for (b = 0; b < sizeof(bits) / sizeof(bits[0]); b++) {
            UpLat(&ss, &f, 0);
            g_bus.reg[a][bits[b].reg] = bits[b].bit;
            CHECK(SsAmpRead(&ss, &g_amp_bus, a, bits[b].reg, &v) == SS_AMP_OK && v == bits[b].bit);
            CHECK(g_bus.reg[a][bits[b].reg] == 0u); /* gone from the part */
            CHECK(ss.prot.state == SP_STATE_FAULT);
            f.now += SDZP_MS(1000);
            CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && ss.rb.last_result == SS_RB_FAULT);
            (void)Drain(&ss, f.now, NULL, NULL);
            CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW);
        }
    /* a bit the reference does not name is no such fault */
    UpLat(&ss, &f, 0);
    g_bus.reg[0][TAS2770_REG_LAT_INT0] = 0x04u;
    CHECK(SsAmpRead(&ss, &g_amp_bus, 0, TAS2770_REG_LAT_INT0, &v) == SS_AMP_OK && ss.prot.state != SP_STATE_FAULT);
    /* the read before a stop counts too */
    UpLat(&ss, &f, 0);
    f.now += SDZP_MS(10);
    (void)SsElapse(&ss, f.now);
    g_bus.reg[1][TAS2770_REG_LAT_INT0] = 0x02u;
    Submit(&ss, AA_SE_PAUSE, f.now);
    CHECK(ss.model.fault && !ss.model.sdz && ss.prot.state == SP_STATE_FAULT);
    /* still down: play again, a new stream, standby and back */
    gen = f.generation;
    f.now += SDZP_MS(2000);
    Submit(&ss, AA_SE_RUN, f.now);
    CHECK(ss.model.fault && !ss.model.sdz && f.generation == gen);
    Submit(&ss, AA_SE_PAUSE, f.now);
    Submit(&ss, AA_SE_RELEASE, f.now);
    Submit(&ss, AA_SE_CLEANUP, f.now);
    Submit(&ss, AA_SE_PRE_IRQ, f.now);
    Submit(&ss, AA_SE_D0_EXIT, f.now);
    Submit(&ss, AA_SE_D0_ENTRY, f.now);
    Submit(&ss, AA_SE_POST_IRQ, f.now);
    Submit(&ss, AA_SE_CREATE, f.now);
    Submit(&ss, AA_SE_PREPARE, f.now);
    Submit(&ss, AA_SE_RUN, f.now);
    CHECK(ss.model.fault && !ss.model.sdz && f.state == SDZP_LOW && f.generation == gen && ss.prot.state == SP_STATE_FAULT);
    /* the device restart (PrepareHardware) starts clean */
    UpLat(&ss, &f, 0);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && !ss.model.fault && ss.prot.state != SP_STATE_FAULT);
    g_lat_cor = 0;
}

/* Receipts package after EXP2770 (analysis 5.2): SpkAmpRcpt v2 - every listed amp register read back into its
 * own slot (before ACTIVE, the latest periodic read, at a stop), the bytes the executed plans wrote, and a
 * failed extra read is counted, never a fault.  The v1 fields and their decisions are unchanged. */
static void TestAmpReadBackV2(void)
{
    static struct ss_ctx ss;
    struct fake f;
    static const uint8_t want[] = {0x00, 0x02, 0x03, 0x04, 0x05, 0x07, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
                                   0x11, 0x1b, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x28, 0x29, 0x2a, 0x30,
                                   0x31, 0x32, 0x3c, 0x77, 0x7d, 0x7f};
    const struct ss_amp_rb2_slot *pre;
    unsigned a, i;
    int k;

    CHECK(SS_RB_VERSION == 2u && sizeof(ss.rb) == 108u + 4u + 32u + 64u + 8u + 8u + SS_RB2_SLOTS * 84u);
    g_pre_seq_at_start = 0xffffffffu;
    UpLat(&ss, &f, 0);
    /* Run order (architect, after EXP2774): the 32-register snapshot is taken after the amp init and the model's
     * floor write that follows the release, immediately before FSM_START executes (no ~31 ms of I2C reads between
     * the DMA start and ACTIVE), and not again at ACTIVE; the 5-register protective read before ACTIVE stays
     * (rb.reads: PRE_ACTIVE + ACTIVE).  The slot's values are therefore those EXP2774 recorded (DVC at the floor). */
    CHECK(g_pre_seq_at_start == 1u);
    CHECK(ss.rb.reads == 2u && ss.rb.slot[SS_RB2_PRE_ACTIVE].seq == 1u);
    CHECK(ss.model.amp == AA_AMP_ACTIVE && ss.rb.version == SS_RB_VERSION && ss.rb.regs_count == sizeof(want));
    for (i = 0; i < sizeof(want); i++)
        CHECK(RegIdx(&ss, want[i]) >= 0); /* the read list = the receipt's register list */
    /* before ACTIVE: its own slot, the amp still in software shutdown, the TDM block as the init plan wrote it */
    pre = &ss.rb.slot[SS_RB2_PRE_ACTIVE];
    CHECK(pre->seq == 1u && ss.rb.diag_fail == 0u);
    for (a = 0; a < 2u; a++) {
        CHECK(pre->ok[a] == (sizeof(want) >= 32u ? 0xffffffffu : (1u << (sizeof(want) & 31u)) - 1u));
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_PWR_CTRL)] == TAS2770_PWR_CTRL_SHUTDOWN);
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_PLAY_CFG2)] == TAS2770_DVC_LOCK_FLOOR);
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_PLAY_CFG0)] == 10u);
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_TDM_CFG1)] == 0x03u && pre->val[a][RegIdx(&ss, TAS2770_REG_TDM_CFG2)] == 0x1eu);
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_TDM_CFG3)] == (a ? 0x11u : 0x00u));
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_TDM_CFG5)] == (a ? 0x46u : 0x42u));
        CHECK(pre->val[a][RegIdx(&ss, TAS2770_REG_TDM_CFG6)] == (a ? 0x44u : 0x40u));
        /* written: the bytes the executed plans sent (PWR_CTRL last = ACTIVE) */
        k = RegIdx(&ss, TAS2770_REG_TDM_CFG2);
        CHECK((ss.rb.written_mask[a] >> k) & 1u && ss.rb.written[a][k] == 0x1eu);
        k = RegIdx(&ss, TAS2770_REG_PWR_CTRL);
        CHECK((ss.rb.written_mask[a] >> k) & 1u && ss.rb.written[a][k] == TAS2770_PWR_CTRL_ACTIVE);
        k = RegIdx(&ss, TAS2770_REG_TDM_CFG0);
        CHECK((ss.rb.written_mask[a] >> k) & 1u && (ss.rb.written[a][k] & 0x2fu) == 0x06u);
        k = RegIdx(&ss, 0x77u);
        CHECK(!((ss.rb.written_mask[a] >> k) & 1u));
    }
    /* the periodic slot fills at the next tick; the pre-ACTIVE slot is kept */
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && ss.rb.slot[SS_RB2_PERIODIC].seq == 1u);
    CHECK(ss.rb.slot[SS_RB2_PERIODIC].val[0][RegIdx(&ss, TAS2770_REG_PWR_CTRL)] == TAS2770_PWR_CTRL_ACTIVE);
    CHECK(pre->seq == 1u && pre->val[0][RegIdx(&ss, TAS2770_REG_PWR_CTRL)] == TAS2770_PWR_CTRL_SHUTDOWN);
    /* an extra register that does not answer: counted, the bit stays clear, no fault, SDZ kept */
    g_bus.read_nak_reg = 0x77;
    f.now += SDZP_MS(1000);
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 0 && !ss.model.fault && ss.model.sdz);
    CHECK(ss.rb.diag_fail >= 1u && !((ss.rb.slot[SS_RB2_PERIODIC].ok[0] >> RegIdx(&ss, 0x77u)) & 1u));
    CHECK(ss.rb.slot[SS_RB2_PERIODIC].seq == 2u && ss.rb.last_result == SS_RB_OK);
    g_bus.read_nak_reg = -1;
    /* stop: its own slot, read before the shutdown (a fresh stream: the lease above ran down without ticks) */
    UpLat(&ss, &f, 0);
    f.now += SDZP_MS(10);
    (void)SsElapse(&ss, f.now);
    Submit(&ss, AA_SE_PAUSE, f.now);
    CHECK(ss.rb.slot[SS_RB2_STOP].seq == 1u &&
          ss.rb.slot[SS_RB2_STOP].val[1][RegIdx(&ss, TAS2770_REG_PWR_CTRL)] == TAS2770_PWR_CTRL_ACTIVE);
    /* a fault exit reads nothing extra (the fault reaction is not delayed) */
    UpLat(&ss, &f, 0);
    g_bus.reg[1][TAS2770_REG_LAT_INT0] = 0x02u;
    f.now += SDZP_MS(1000);
    i = g_bus.reads_total;
    CHECK(SsReadBackTick(&ss, &g_amp_bus, f.now) == 1 && g_bus.reads_total - i == 10u);
}

/* Guard round 5: DROP is honoured even when malformed (BAD_OPCODE).  A DROP answered BAD_OPCODE with our
 * sequence and the page LOW is verified (counted apart); BAD_OPCODE with the page not LOW is a failed drop. */
static void TestDropBadOpcode(void)
{
    struct sdzp p;
    struct fake f;

    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.drop_bad = 1;
    CHECK(SdzpDrop(&p).cls == SDZP_OK && f.state == SDZP_LOW && p.drops_bad_opcode == 1u && p.drops_failed == 0u &&
          p.low_at != 0);
    PInit(&p, &f);
    CHECK(SdzpRelease(&p, 250u).cls == SDZP_OK);
    f.drop_bad = 2;
    CHECK(SdzpDrop(&p).cls != SDZP_OK && f.state == SDZP_GRANTED && p.drops_failed == 1u && p.drops_bad_opcode == 0u);
    f.drop_bad = 0;
    CHECK(SdzpDrop(&p).cls == SDZP_OK && f.state == SDZP_LOW);
}

/* F10: a sense block whose capture starts in the future is refused (it would read as age 0 and
 * buy the longest lease). */
static void TestSenseFromTheFuture(void)
{
    static struct ss_ctx ss;
    struct fake f;
    static int16_t frames[480 * 4];
    struct aa_spk_ev ev;
    uint32_t refused;

    Up(&ss, &f, 0);
    ss.active_seq_valid = 1;
    ss.active_seq = 0;
    refused = ss.sense_refused;
    ev = SsSenseBlock(&ss, frames, 480, 48000u, f.now, 5, f.now + SDZP_MS(1));
    CHECK(ev.kind == SS_NO_EVENT && ss.sense_refused == refused + 1u);
    ev = SsSenseBlock(&ss, frames, 480, 48000u, f.now, 6, f.now - SDZP_MS(10));
    CHECK(ss.sense_refused == refused + 1u);
}

int main(void)
{
    TestClassify();
    TestCycle();
    TestSequenceSeed();
    TestCycleCap();
    TestEachRefusal();
    TestBackoff();
    TestRevokeBetweenRenews();
    TestGeneration();
    TestLostAndForeign();
    TestLostReads();
    TestLease();
    TestStaleAndBelief();
    TestIdentity();
    TestClearMax();
    TestProbe();
    TestSupervisor();
    TestVolumeWrittenOnTransfer();
    TestB3Prepare();
#ifdef AA_SPK_GUARD_TEST
    TestLeaseTest();
    TestClockTest();
#endif
    TestAmpBusNeedsGrant();
    TestLinkAllowed();
    TestReceiptGateAndClock();
    TestLeaseFromElapsedTime();
    TestLeaseAfterPreemption();
    TestCtrlResendAndLostDrop();
    TestDropBadOpcode();
    TestPauseRunCycles();
    TestAmpReadBack();
    TestAmpReadBackV2();
    TestLatchNeverLost();
    TestLevelCompared();
    TestLatchAnyReader();
    TestLateLandingCorrected();
    TestGateResetOnPowerEdges();
    TestSenseFromTheFuture();
    if (g_fail) {
        fprintf(stderr, "speaker_sdz_page_test: %d failures\n", g_fail);
        return 1;
    }
    printf("speaker_sdz_page_test: ok\n");
    return 0;
}
