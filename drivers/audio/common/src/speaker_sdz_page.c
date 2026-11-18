/* Guest side of m1n1's SDZ guard page, layout 3 (see speaker_sdz_page.h). */
#include "speaker_sdz_page.h"

#define NO_STATE 0xffu

static void Inc(uint32_t *c)
{
    if (*c < 0xffffffffu)
        (*c)++;
}

uint8_t SdzpClassify(uint32_t reason)
{
    switch (reason) {
    case SDZP_R_INHIBITED:
    case SDZP_R_TICK_STALE:
    case SDZP_R_LOW_TIME:
        return SDZP_RETRY;
    case SDZP_R_EXPIRED:
    case SDZP_R_LATE_RENEW:
    case SDZP_R_LINK_OFF:
    case SDZP_R_QUIESCE:
        return SDZP_REVOKE;
    default:
        /* NOT_BUILT, PLATFORM, NOT_ARMED, RESET, LEASE, CADENCE, PROTOCOL, CPUS, FILTER, AMP_BUS,
         * NONE (a DENIED/REVOKED state with no reason) and every code this layout does not know. */
        return SDZP_HARD;
    }
}

static uint32_t Rd(const struct sdzp *p, uint32_t off)
{
    return p->io->read32(p->io->ctx, off);
}

static void Wr(struct sdzp *p, uint32_t off, uint32_t v)
{
    p->io->write32(p->io->ctx, off, v);
}

static uint64_t Now(const struct sdzp *p)
{
    return p->io->now(p->io->ctx);
}

static int Usable(const struct sdzp *p)
{
    return p->io && p->io->read32 && p->io->write32 && p->io->now;
}

static struct sdzp_res Res(uint8_t cls, uint8_t reason, uint8_t state, uint8_t low)
{
    struct sdzp_res r;
    r.cls = cls;
    r.reason = reason;
    r.state = state;
    r.low = low;
    return r;
}

static void Latch(struct sdzp *p, uint8_t reason)
{
    if (!p->hard) {
        p->hard = 1;
        p->hard_reason = reason;
    }
    p->retry_pending = 0;
    p->granted = 0;
}

static struct sdzp_res Finish(struct sdzp *p, uint8_t cmd, struct sdzp_res r)
{
    p->last_cls = r.cls;
    p->last_reason = r.reason;
    p->last_cmd = cmd;
    if (r.reason < SDZP_R_SLOTS)
        Inc(&p->by_reason[r.reason]);
    switch (r.cls) {
    case SDZP_RETRY: Inc(&p->retries); break;
    case SDZP_REVOKE: Inc(&p->revokes); break;
    case SDZP_FAULT: Inc(&p->faults); break;
    case SDZP_HARD: Inc(&p->hards); break;
    default: break;
    }
    return r;
}

/* An all-ones read: the page is lost for this device's lifetime. */
static int Lost(struct sdzp *p, uint32_t v)
{
    if (v != SDZP_DROPPED)
        return 0;
    Inc(&p->lost_reads);
    Latch(p, SDZP_L_LOST);
    return 1;
}

/* CTRL = DROP and read LOW back; records the time after the read for the 10 ms low time. */
static int DropVerified(struct sdzp *p)
{
    uint32_t st;

    Inc(&p->drops);
    p->granted = 0;
    Wr(p, SDZP_REG_CTRL, SDZP_CTRL_DROP);
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st) || (st & 0xfu) != SDZP_LOW) {
        Inc(&p->drops_failed);
        return 0;
    }
    p->low_at = Now(p);
    if (!p->low_at)
        p->low_at = 1u;
    return 1;
}

static void Schedule(struct sdzp *p)
{
    uint64_t now = Now(p), at = now + p->backoff;

    if (p->low_at && p->low_at + SDZP_MIN_LOW > at)
        at = p->low_at + SDZP_MIN_LOW;
    p->retry_at = at;
    p->retry_pending = 1;
    p->backoff = p->backoff * 2u > SDZP_BACKOFF_MAX ? SDZP_BACKOFF_MAX : p->backoff * 2u;
}

/* The full reason of a DENIED/REVOKED STATUS: codes above 14 read as 15 there (REASONS has them). */
static int Reason(struct sdzp *p, uint32_t st, uint8_t *reason)
{
    uint32_t code = (st >> 4) & 0xfu, rs;

    if (code == 15u) {
        rs = Rd(p, SDZP_REG_REASONS);
        if (Lost(p, rs))
            return -1;
        code = rs & 0xffu;
    }
    *reason = (uint8_t)(code < SDZP_R_PAGE_CODES ? code : SDZP_L_UNEXPECTED);
    return 0;
}

/* After a refused command: DROP the page back to LOW, then retry later or latch. */
static struct sdzp_res Refused(struct sdzp *p, uint8_t cmd, uint8_t state, uint8_t reason)
{
    uint8_t cls = (uint8_t)(reason == SDZP_L_UNEXPECTED ? SDZP_HARD : SdzpClassify(reason));
    uint32_t rs = Rd(p, SDZP_REG_REASONS); /* the answer as given, for the receipt (before the DROP) */

    p->last_reasons = rs;
    p->granted = 0;
    if (Lost(p, rs)) {
        (void)DropVerified(p);
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, state, 1));
    }
    (void)DropVerified(p);
    if (p->hard) /* the DROP's read was lost */
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, state, 1));
    if (cls == SDZP_HARD)
        Latch(p, reason);
    else
        Schedule(p);
    return Finish(p, cmd, Res(cls, reason, state, 1));
}

static void Reset(struct sdzp *p)
{
    if (!p->backoff)
        p->backoff = SDZP_BACKOFF_MIN;
}

int SdzpAttach(struct sdzp *p, const struct sdzp_io *io)
{
    uint32_t id, ver;

    if (!p)
        return -1;
    Reset(p);
    p->io = io;
    p->attached = 0;
    if (!Usable(p)) {
        p->io = 0;
        Latch(p, SDZP_L_NO_PAGE);
        return -1;
    }
    id = Rd(p, SDZP_REG_ID);
    if (Lost(p, id))
        return -1;
    ver = Rd(p, SDZP_REG_VERSION);
    if (Lost(p, ver))
        return -1;
    if (id != SDZP_ID_VALUE || ver != SDZP_LAYOUT) {
        Latch(p, SDZP_L_IDENTITY);
        return -1;
    }
    p->attached = 1;
    return p->hard ? -1 : 0;
}

void SdzpDetach(struct sdzp *p)
{
    if (!p)
        return;
    p->io = 0;
    p->attached = 0;
    p->granted = 0;
}

/* Write LEASE_MS and read it back; 0 = CTRL may follow. */
static int Lease(struct sdzp *p, uint32_t ms, int *lost)
{
    uint32_t back;

    *lost = 0;
    Wr(p, SDZP_REG_LEASE_MS, ms);
    back = Rd(p, SDZP_REG_LEASE_MS);
    if (Lost(p, back)) {
        *lost = 1;
        return -1;
    }
    return back == ms ? 0 : -1;
}

static uint32_t Bound(struct sdzp *p, uint32_t ms)
{
    if (ms > SDZP_LEASE_MS_MAX) {
        Inc(&p->lease_clamped);
        return SDZP_LEASE_MS_MAX; /* shorter: the safe direction */
    }
    return ms;
}

struct sdzp_res SdzpRelease(struct sdzp *p, uint32_t lease_ms)
{
    const uint8_t cmd = SDZP_CTRL_RELEASE;
    uint32_t st, gen;
    uint64_t now;
    int lost;

    if (!p)
        return Res(SDZP_HARD, SDZP_L_NO_PAGE, NO_STATE, 0);
    Reset(p);
    if (p->hard || !p->io || !p->attached) {
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_HARD, (uint8_t)(p->hard ? SDZP_L_LATCHED : SDZP_L_NO_PAGE), NO_STATE, 0));
    }
    if (!lease_ms) {
        Inc(&p->local_refusals);
        Latch(p, SDZP_L_LEASE); /* the supervisor never asks for 0 ms: a defect, fail closed */
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LEASE, NO_STATE, 0));
    }
    now = Now(p);
    if ((p->retry_pending && now < p->retry_at) || (p->low_at && now < p->low_at + SDZP_MIN_LOW)) {
        /* our own DROP was less than 10 ms ago, or a backoff runs: no page access */
        Inc(&p->local_refusals);
        if (!p->retry_pending || p->retry_at < p->low_at + SDZP_MIN_LOW) {
            p->retry_pending = 1;
            if (p->retry_at < p->low_at + SDZP_MIN_LOW)
                p->retry_at = p->low_at + SDZP_MIN_LOW;
        }
        p->last_cls = SDZP_RETRY;
        p->last_reason = SDZP_L_DEFERRED;
        p->last_cmd = cmd;
        Inc(&p->by_reason[SDZP_L_DEFERRED]);
        return Res(SDZP_RETRY, SDZP_L_DEFERRED, NO_STATE, 1);
    }
    lease_ms = Bound(p, lease_ms);
    Inc(&p->releases);
    p->last_reasons = 0;
    p->retry_pending = 0;
    p->granted = 0;
    /* RELEASE only from LOW: a page left DENIED/REVOKED/GRANTED (an earlier life of the driver,
     * a lease the model already counted out) is DROPped first, then the low time runs. */
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st)) {
        (void)DropVerified(p);
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
    }
    if ((st & 0xfu) != SDZP_LOW) {
        if (!DropVerified(p))
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_STALE, (uint8_t)(st & 0xfu), 1));
    }
    if (Lease(p, lease_ms, &lost)) {
        if (lost) {
            (void)DropVerified(p);
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        }
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_LEASE, SDZP_LOW, 1));
    }
    Wr(p, SDZP_REG_CTRL, SDZP_CTRL_RELEASE);
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st)) {
        (void)DropVerified(p); /* whatever happened, SDZ low */
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
    }
    p->last_status = st;
    switch (st & 0xfu) {
    case SDZP_GRANTED:
        gen = Rd(p, SDZP_REG_GENERATION);
        if (Lost(p, gen)) {
            (void)DropVerified(p);
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        }
        p->generation = gen;
        p->granted = 1;
        Inc(&p->grants);
        return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_GRANTED, 0));
    case SDZP_LOW:
        /* the CTRL write did not land (a dropped access): nothing granted */
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_NOT_APPLIED, SDZP_LOW, 1));
    case SDZP_DENIED:
    case SDZP_REVOKED: {
        uint8_t reason;
        if (Reason(p, st, &reason)) {
            (void)DropVerified(p);
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        }
        return Refused(p, cmd, (uint8_t)(st & 0xfu), reason);
    }
    default:
        return Refused(p, cmd, (uint8_t)(st & 0xfu), SDZP_L_UNEXPECTED);
    }
}

struct sdzp_res SdzpRenew(struct sdzp *p, uint32_t lease_ms)
{
    const uint8_t cmd = SDZP_CTRL_RENEW;
    uint32_t st, gen;
    int lost;

    if (!p)
        return Res(SDZP_HARD, SDZP_L_NO_PAGE, NO_STATE, 0);
    Reset(p);
    if (p->hard || !p->io || !p->attached) {
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_HARD, (uint8_t)(p->hard ? SDZP_L_LATCHED : SDZP_L_NO_PAGE), NO_STATE, 0));
    }
    if (!p->granted) {
        /* the model believes in a lease this driver does not hold: refuse, the model drops */
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_BELIEF, NO_STATE, 0));
    }
    if (!lease_ms) {
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_LEASE, NO_STATE, 0));
    }
    lease_ms = Bound(p, lease_ms);
    Inc(&p->renews);
    if (Lease(p, lease_ms, &lost)) {
        /* no RENEW with a lease other than the one asked for: the current deadline runs out */
        if (lost)
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_LEASE, NO_STATE, 0));
    }
    Wr(p, SDZP_REG_CTRL, SDZP_CTRL_RENEW);
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st))
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
    p->last_status = st;
    if ((st & 0xfu) == SDZP_GRANTED && ((st >> 12) & 0xfu) == 0u) {
        gen = Rd(p, SDZP_REG_GENERATION);
        if (Lost(p, gen))
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        if (gen != p->generation) {
            /* a revoke and a grant this driver did not make happened in between */
            p->granted = 0;
            return Finish(p, cmd, Res(SDZP_FAULT, SDZP_L_GENERATION, SDZP_GRANTED, 0));
        }
        Inc(&p->renewed);
        p->backoff = SDZP_BACKOFF_MIN; /* a grant that lasted into a renewal */
        return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_GRANTED, 0));
    }
    if ((st & 0xfu) == SDZP_DENIED || (st & 0xfu) == SDZP_REVOKED || (st & 0xfu) == SDZP_LOW) {
        uint8_t reason = SDZP_L_UNEXPECTED;
        if ((st & 0xfu) != SDZP_LOW && Reason(p, st, &reason))
            return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
        /* m1n1 holds SDZ low: the model loses SDZ, the page goes back to LOW at once */
        return Refused(p, cmd, (uint8_t)(st & 0xfu), reason);
    }
    /* GRANTED with a failed result cannot happen in layout 3: keep SDZ believed high, drop next */
    p->granted = 0;
    return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_UNEXPECTED, (uint8_t)(st & 0xfu), 0));
}

struct sdzp_res SdzpDrop(struct sdzp *p)
{
    const uint8_t cmd = SDZP_CTRL_DROP;

    if (!p)
        return Res(SDZP_HARD, SDZP_L_NO_PAGE, NO_STATE, 0);
    Reset(p);
    if (!p->io) {
        Inc(&p->drops);
        Inc(&p->drops_failed);
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_NO_PAGE, NO_STATE, 0));
    }
    if (!DropVerified(p))
        return Finish(p, cmd, Res(SDZP_HARD, SDZP_L_LOST, NO_STATE, 0));
    return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_LOW, 1));
}

int SdzpRetryDue(const struct sdzp *p)
{
    return p && p->retry_pending && !p->hard && p->io && Now(p) >= p->retry_at;
}

void SdzpRetryTaken(struct sdzp *p)
{
    if (p)
        p->retry_pending = 0;
}

void SdzpProbe(struct sdzp *p, int ask, struct sdzp_probe *out)
{
    struct sdzp_res r;
    uint32_t i;

    if (!out)
        return;
    for (i = 0; i < sizeof(*out); i++)
        ((unsigned char *)out)[i] = 0;
    if (!p || !p->io || !Usable(p))
        return;
    out->id = Rd(p, SDZP_REG_ID);
    out->version = Rd(p, SDZP_REG_VERSION);
    out->refusals_before = Rd(p, SDZP_REG_REFUSALS);
    if (ask && p->attached && !p->hard) {
        out->asked = 1;
        r = SdzpRelease(p, SDZP_LEASE_MS_MIN);
        out->release_status = p->last_status;
        out->release_reasons = r.cls == SDZP_OK ? Rd(p, SDZP_REG_REASONS) : p->last_reasons;
        if (r.cls == SDZP_OK) {
            out->granted = 1;
            (void)SdzpDrop(p); /* a level that grants: SDZ high for at most the 1 ms lease */
        }
        out->cls = r.cls;
        out->reason = r.reason;
        out->drop_status = Rd(p, SDZP_REG_STATUS);
    }
    out->refusals_after = Rd(p, SDZP_REG_REFUSALS);
}

void SdzpReceipt(const struct sdzp *p, const struct sdzp_probe *probe, struct sdzp_rcpt *r)
{
    const struct sdzp *q = p; /* reads only: the page's counters */
    uint32_t i;

    if (!r)
        return;
    for (i = 0; i < sizeof(*r); i++)
        ((unsigned char *)r)[i] = 0;
    r->version = SDZP_RCPT_VERSION;
    if (!p)
        return;
    r->flags = (p->io ? 1u : 0u) | (p->attached ? 2u : 0u) | (p->hard ? 4u : 0u) | (p->granted ? 8u : 0u) |
               (p->retry_pending ? 16u : 0u);
    r->hard_reason = p->hard_reason;
    r->last = (uint32_t)p->last_cls | ((uint32_t)p->last_reason << 8) | ((uint32_t)p->last_cmd << 16);
    r->releases = p->releases;
    r->grants = p->grants;
    r->renews = p->renews;
    r->renewed = p->renewed;
    r->drops = p->drops;
    r->drops_failed = p->drops_failed;
    r->retries = p->retries;
    r->revokes = p->revokes;
    r->faults = p->faults;
    r->hards = p->hards;
    r->local_refusals = p->local_refusals;
    r->lost_reads = p->lost_reads;
    r->lease_clamped = p->lease_clamped;
    for (i = 0; i < SDZP_R_SLOTS; i++)
        r->by_reason[i] = p->by_reason[i];
    if (probe && (probe->id || probe->version || probe->asked)) {
        r->probe_flags = 1u | (probe->asked ? 2u : 0u) | (probe->granted ? 4u : 0u);
        r->probe_id = probe->id;
        r->probe_version = probe->version;
        r->probe_refusals_before = probe->refusals_before;
        r->probe_refusals_after = probe->refusals_after;
        r->probe_release_status = probe->release_status;
        r->probe_release_reasons = probe->release_reasons;
        r->probe_drop_status = probe->drop_status;
        r->probe_result = (uint32_t)probe->cls | ((uint32_t)probe->reason << 8);
    }
    if (!p->io || !p->attached || !Usable(p))
        return;
    r->id = Rd(q, SDZP_REG_ID);
    r->layout = Rd(q, SDZP_REG_VERSION);
    r->status = Rd(q, SDZP_REG_STATUS);
    r->generation = Rd(q, SDZP_REG_GENERATION);
    r->revokes_page = Rd(q, SDZP_REG_REVOKES);
    r->refusals = Rd(q, SDZP_REG_REFUSALS);
    r->last_quiesce = Rd(q, SDZP_REG_LAST_QUIESCE);
    r->tick_gap_max_us = Rd(q, SDZP_REG_TICK_GAP_MAX_US);
    r->tick_gaps_long = Rd(q, SDZP_REG_TICK_GAPS_LONG);
    r->reasons = Rd(q, SDZP_REG_REASONS);
    r->tick_gap_max_covered_us = Rd(q, SDZP_REG_TICK_GAP_MAX_COVERED_US);
    r->tick_gaps_long_covered = Rd(q, SDZP_REG_TICK_GAPS_LONG_COVERED);
    r->tick_gap_max_read_us = Rd(q, SDZP_REG_TICK_GAP_MAX_READ_US);
    r->tick_skips = Rd(q, SDZP_REG_TICK_SKIPS);
    for (i = 0; i < SDZP_QUIESCE_REASONS; i++) {
        r->quiesce_revokes[i] = Rd(q, SDZP_REG_QUIESCE_REVOKES(i));
        r->quiesce_idle[i] = Rd(q, SDZP_REG_QUIESCE_IDLE(i));
    }
    r->access_timeouts = Rd(q, SDZP_REG_ACCESS_TIMEOUTS);
    r->gpio_violations = Rd(q, SDZP_REG_GPIO_VIOLATIONS);
    r->link_faults = Rd(q, SDZP_REG_LINK_FAULTS);
    r->live = Rd(q, SDZP_REG_LIVE);
    r->inhibits_cleared = Rd(q, SDZP_REG_INHIBITS_CLEARED);
    for (i = 0; i < SDZP_CPUS; i++)
        r->poll_gap_max_us[i] = Rd(q, SDZP_REG_POLL_GAP_MAX_US(i));
}
