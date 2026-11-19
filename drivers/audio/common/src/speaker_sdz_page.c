/* Guest side of m1n1's SDZ guard page, layout 5 / protocol v4 (see speaker_sdz_page.h). */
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
        /* NOT_BUILT, PLATFORM, NOT_ARMED, LATCHED, LEASE, CADENCE, PROTOCOL, CPUS, FILTER, AMP_BUS,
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

/* An all-ones read: the access was dropped (guard lock busy 1 ms).  Transient (F9): latched only
 * after SDZP_LOST_CAP of them in the device's lifetime. */
static int Lost(struct sdzp *p, uint32_t v)
{
    if (v != SDZP_DROPPED)
        return 0;
    Inc(&p->lost_reads);
    if (p->lost_reads > SDZP_LOST_CAP)
        Latch(p, SDZP_L_LOST);
    return 1;
}

static uint16_t NextSeq(uint16_t seq)
{
    return (uint16_t)(seq >= 0xffffu ? 1u : seq + 1u); /* 1..0xffff: 0 is reserved (B6) */
}

static uint32_t Bound(struct sdzp *p, uint32_t ms)
{
    if (ms > SDZP_LEASE_MS_MAX) {
        Inc(&p->lease_clamped);
        return SDZP_LEASE_MS_MAX; /* shorter: the safe direction */
    }
    return ms;
}

/* One command: one CTRL write (opcode, lease, the next sequence), then RESULT, which must echo the
 * sequence.  F-C2: when RESULT still echoes our previous sequence, this write was dropped (the guard's
 * 1 ms lock timeout): the same command with the same sequence is written again, at most
 * SDZP_CTRL_RESENDS times.  A lease command (end != NULL) recomputes its lease field from *end with the
 * clock read right before each write (F-B1; a fixed length sets *end at the first read): *t0 = that read,
 * *used = the field.  0 = answered (*res = RESULT); 1 = nothing left of *end before a write (nothing
 * landed); -1 = an all-ones read (page lost) or another sequence (another writer, or a command still
 * lost after the resends): HARD latched, *why says which. */
static int Send(struct sdzp *p, uint32_t op, uint32_t fixed_ms, uint64_t *end, uint64_t *t0, uint32_t *used,
                uint32_t *res, uint8_t *why)
{
    uint32_t r, k, lease = 0;
    uint16_t prev = p->seq;

    p->seq = NextSeq(p->seq);
    for (k = 0;; k++) {
        if (end) {
            uint64_t now = Now(p), ms;
            if (!*end)
                *end = now + SDZP_MS(fixed_ms);
            ms = *end > now ? (*end - now) / SDZP_MS(1) : 0;
            if (!ms) {
                p->seq = prev; /* nothing of ours landed: the page still holds `prev` */
                return 1;
            }
            lease = Bound(p, ms > 0xffffffffu ? 0xffffffffu : (uint32_t)ms); /* shorter: the safe direction */
            *t0 = now;
            *used = lease;
        }
        Wr(p, SDZP_REG_CTRL, SDZP_CTRL(op, lease, p->seq));
        r = Rd(p, SDZP_REG_RESULT);
        if (Lost(p, r)) {
            *why = SDZP_L_LOST;
            return -1;
        }
        if (SDZP_RESULT_SEQ(r) != prev || k >= SDZP_CTRL_RESENDS)
            break;
        Inc(&p->ctrl_resends);
    }
    if (SDZP_RESULT_SEQ(r) != p->seq) {
        Inc(&p->foreign);
        Latch(p, SDZP_L_FOREIGN);
        *why = SDZP_L_FOREIGN;
        return -1;
    }
    if (op == SDZP_CTRL_RELEASE || op == SDZP_CTRL_RENEW)
        p->last_result = r; /* the answer as given (a DROP may follow) */
    *res = r;
    return 0;
}

static int Cmd(struct sdzp *p, uint32_t op, uint32_t *res, uint8_t *why)
{
    return Send(p, op, 0, 0, 0, 0, res, why);
}

/* CTRL = DROP, answered OK with our sequence.  ended_high: SDZ may have been high until now (a
 * grant this driver held, or one m1n1 revoked): m1n1 then grants again only 10 ms after its
 * high-to-low edge, so the low time restarts at the clock after this DROP (never earlier than the
 * edge).  A DROP from DENIED ends no high and leaves the low time alone. */
static int DropVerified(struct sdzp *p, int ended_high)
{
    uint32_t r;
    uint8_t why;

    Inc(&p->drops);
    p->granted = 0;
    if (Cmd(p, SDZP_CTRL_DROP, &r, &why)) {
        Inc(&p->drops_failed);
        return 0;
    }
    if (SDZP_RESULT_CODE(r) == SDZP_RES_BAD_OPCODE) {
        /* guard round 5: a DROP is honoured even when malformed and answered BAD_OPCODE (our sequence was
         * echoed above); verified only when the page now reads LOW */
        uint32_t st = Rd(p, SDZP_REG_STATUS);
        if (Lost(p, st) || (st & 0xfu) != SDZP_LOW) {
            Inc(&p->drops_failed);
            return 0;
        }
        Inc(&p->drops_bad_opcode);
    } else if (SDZP_RESULT_CODE(r) != SDZP_RES_OK) {
        Inc(&p->drops_failed);
        return 0;
    }
    if (ended_high) {
        p->low_at = Now(p);
        if (!p->low_at)
            p->low_at = 1u;
    }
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

static uint8_t PageReason(uint32_t result)
{
    uint32_t code = SDZP_RESULT_REASON(result);
    return (uint8_t)(code < SDZP_R_PAGE_CODES ? code : SDZP_L_UNEXPECTED);
}

/* A grant this driver held ended by m1n1's decision (revoke, refusal, fault).  F9: a short one
 * (< SDZP_SHORT_GRANT) extends the run of short grants; SDZP_CYCLE_CAP in a row latch HARD.
 * Returns 1 when the cap latched. */
static int GrantEnded(struct sdzp *p)
{
    uint64_t now;

    if (!p->granted_at)
        return 0;
    now = Now(p);
    if (now - p->granted_at < SDZP_SHORT_GRANT) {
        Inc(&p->short_grants);
        p->short_run++;
    } else {
        p->short_run = 0;
    }
    p->granted_at = 0;
    if (p->short_run >= SDZP_CYCLE_CAP) {
        Latch(p, SDZP_L_CYCLE);
        return 1;
    }
    return 0;
}

/* A transient condition (an all-ones read below the cap) or a latch: drop SDZ if asked, then RETRY
 * with the backoff, or HARD when latched. */
static struct sdzp_res Broken(struct sdzp *p, uint8_t cmd, uint8_t why, int drop)
{
    if (drop)
        (void)DropVerified(p, 1);
    p->granted = 0;
    if (why == SDZP_L_LOST && !p->hard) {
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_LOST, NO_STATE, 0));
    }
    Latch(p, why);
    return Finish(p, cmd, Res(SDZP_HARD, p->hard_reason ? p->hard_reason : why, NO_STATE, 0));
}

/* After a refused command: keep STATUS as answered, DROP the page back to LOW, then retry later or
 * latch.  state: the page state the answer implies (DENIED or REVOKED). */
static struct sdzp_res Refused(struct sdzp *p, uint8_t cmd, uint8_t state, uint8_t reason)
{
    uint8_t cls = (uint8_t)(reason == SDZP_L_UNEXPECTED ? SDZP_HARD : SdzpClassify(reason));
    int ended_high = p->granted || state == SDZP_REVOKED;
    int capped = p->granted ? GrantEnded(p) : 0;
    uint32_t st = Rd(p, SDZP_REG_STATUS); /* the answer as given, for the receipt (before the DROP) */

    if (Lost(p, st)) {
        struct sdzp_res r = Broken(p, cmd, SDZP_L_LOST, 1);
        r.state = state;
        r.low = 1;
        return r;
    }
    p->last_status = st;
    p->granted = 0;
    (void)DropVerified(p, ended_high);
    if (p->hard && cls != SDZP_HARD) /* the DROP's answer was foreign, the cap was reached, or lost past the cap */
        return Finish(p, cmd, Res(SDZP_HARD, p->hard_reason, state, 1));
    if (cls == SDZP_HARD)
        Latch(p, reason);
    else if (!capped)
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
    uint32_t id, ver, res;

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
    ver = Rd(p, SDZP_REG_VERSION);
    if (id == SDZP_DROPPED || ver == SDZP_DROPPED) {
        Inc(&p->lost_reads);
        Latch(p, SDZP_L_LOST); /* attach is once per PrepareHardware: fail closed */
        return -1;
    }
    if (id != SDZP_ID_VALUE || ver != SDZP_LAYOUT) {
        Latch(p, SDZP_L_IDENTITY);
        return -1;
    }
    /* F8: continue after the sequence an earlier instance left in RESULT */
    res = Rd(p, SDZP_REG_RESULT);
    if (res == SDZP_DROPPED) {
        Inc(&p->lost_reads);
        Latch(p, SDZP_L_LOST);
        return -1;
    }
    p->seq = (uint16_t)SDZP_RESULT_SEQ(res);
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


/* F-B1: a lease command against the deadline `end` (fixed_ms != 0: end = t0 + fixed_ms).  1 = nothing
 * left at t0 (not sent); 0 = answered (*late: m1n1's lease could outlive `end` by more than the slack);
 * -1 = Cmd failed (*why). */
static int LeaseCmd(struct sdzp *p, uint32_t op, uint64_t end, uint32_t fixed_ms, uint32_t *res, uint8_t *why,
                    int *late)
{
    uint64_t t0 = 0, t1;
    uint32_t ms = 0, res2;
    uint8_t why2;
    int c;

    *late = 0;
    if (fixed_ms)
        end = 0; /* set from the first clock read */
    else if (!end)
        return 1;
    c = Send(p, op, fixed_ms, &end, &t0, &ms, res, why);
    if (c)
        return c;
    t1 = Now(p); /* m1n1 started the lease when the write landed: no later than now */
    *late = t1 < t0 || t1 + SDZP_MS(ms) > end + SDZP_LEASE_SLACK;
    if (*late && SDZP_RESULT_CODE(*res) == SDZP_RES_OK) {
        /* F9: one corrective RENEW (the grant is ours), its lease recomputed from `end` at that write: m1n1's
         * deadline becomes that landing + the shorter lease.  Late again, or nothing left: given back. */
        uint64_t e = end;
        c = Send(p, SDZP_CTRL_RENEW, 0, &e, &t0, &ms, &res2, &why2);
        if (c < 0) {
            *why = why2;
            return -1;
        }
        if (c == 0 && SDZP_RESULT_CODE(res2) == SDZP_RES_OK) {
            t1 = Now(p);
            *late = t1 < t0 || t1 + SDZP_MS(ms) > end + SDZP_LEASE_SLACK;
            if (!*late)
                Inc(&p->late_fixed);
        }
    }
    return 0;
}

/* F-B1: a grant m1n1 gave for longer than the model believes: given back at once, retried later. */
static struct sdzp_res Late(struct sdzp *p, uint8_t cmd)
{
    p->granted_at = 0; /* our decision, not m1n1's: no short-grant count */
    if (!DropVerified(p, 1))
        return Broken(p, cmd, p->hard ? p->hard_reason : SDZP_L_LOST, 0);
    Schedule(p);
    return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_LATE, SDZP_LOW, 1));
}

static struct sdzp_res Release(struct sdzp *p, uint64_t end, uint32_t lease_ms)
{
    const uint8_t cmd = SDZP_CTRL_RELEASE;
    uint32_t st, gen, res;
    uint64_t now;
    uint8_t why;
    int late, c;

    if (!p)
        return Res(SDZP_HARD, SDZP_L_NO_PAGE, NO_STATE, 0);
    Reset(p);
    if (p->hard || !p->io || !p->attached) {
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_HARD, (uint8_t)(p->hard ? SDZP_L_LATCHED : SDZP_L_NO_PAGE), NO_STATE, 0));
    }
    now = Now(p);
    if (lease_ms ? 0 : end <= now) {
        /* D10: nothing left of the model's belief (time passed inside the drain): not sent */
        Inc(&p->local_refusals);
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_LEASE, NO_STATE, 1));
    }
    if ((p->retry_pending && now < p->retry_at) || (p->low_at && now < p->low_at + SDZP_MIN_LOW)) {
        /* a grant ended less than 10 ms ago, or a backoff runs: no page access */
        Inc(&p->local_refusals);
        if (!p->retry_pending || (p->low_at && p->retry_at < p->low_at + SDZP_MIN_LOW)) {
            p->retry_pending = 1;
            if (p->low_at && p->retry_at < p->low_at + SDZP_MIN_LOW)
                p->retry_at = p->low_at + SDZP_MIN_LOW;
        }
        p->last_cls = SDZP_RETRY;
        p->last_reason = SDZP_L_DEFERRED;
        p->last_cmd = cmd;
        Inc(&p->by_reason[SDZP_L_DEFERRED]);
        return Res(SDZP_RETRY, SDZP_L_DEFERRED, NO_STATE, 1);
    }
    Inc(&p->releases);
    p->retry_pending = 0;
    p->granted = 0;
    /* RELEASE only from LOW: a page left DENIED/REVOKED/GRANTED (an earlier life of the driver,
     * a lease the model already counted out) is DROPped first. */
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st))
        return Broken(p, cmd, SDZP_L_LOST, 1);
    if ((st & 0xfu) != SDZP_LOW) {
        if (!DropVerified(p, (st & 0xfu) != SDZP_DENIED))
            return Broken(p, cmd, p->hard ? p->hard_reason : SDZP_L_LOST, 0);
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_STALE, (uint8_t)(st & 0xfu), 1));
    }
    c = LeaseCmd(p, SDZP_CTRL_RELEASE, end, lease_ms, &res, &why, &late);
    if (c > 0) {
        Inc(&p->local_refusals); /* nothing left by the time of the write: not sent */
        Schedule(p);
        return Finish(p, cmd, Res(SDZP_RETRY, SDZP_L_LEASE, SDZP_LOW, 1));
    }
    if (c < 0)
        return Broken(p, cmd, why, 1); /* whatever happened, SDZ low */
    switch (SDZP_RESULT_CODE(res)) {
    case SDZP_RES_OK:
        gen = Rd(p, SDZP_REG_GENERATION);
        if (Lost(p, gen))
            return Broken(p, cmd, SDZP_L_LOST, 1);
        p->generation = gen;
        p->granted = 1;
        p->granted_at = Now(p);
        if (!p->granted_at)
            p->granted_at = 1u;
        Inc(&p->grants);
        if (late)
            return Late(p, cmd);
        return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_GRANTED, 0));
    case SDZP_RES_DENIED:
    case SDZP_RES_BAD_LEASE:
        return Refused(p, cmd, SDZP_DENIED, PageReason(res));
    case SDZP_RES_REVOKED:
        return Refused(p, cmd, SDZP_REVOKED, PageReason(res));
    case SDZP_RES_REFUSED_STATE:
        /* the page left LOW between our STATUS read and our command: another writer */
        Inc(&p->foreign);
        return Broken(p, cmd, SDZP_L_FOREIGN, 1);
    default:
        return Broken(p, cmd, SDZP_L_UNEXPECTED, 1);
    }
}

static struct sdzp_res Renew(struct sdzp *p, uint64_t end, uint32_t lease_ms)
{
    const uint8_t cmd = SDZP_CTRL_RENEW;
    uint32_t gen, res;
    uint8_t why;
    int late, c;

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
    if (lease_ms ? 0 : end <= Now(p)) {
        Inc(&p->local_refusals);
        return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_LEASE, NO_STATE, 0));
    }
    Inc(&p->renews);
    c = LeaseCmd(p, SDZP_CTRL_RENEW, end, lease_ms, &res, &why, &late);
    if (c > 0) {
        Inc(&p->local_refusals); /* nothing left by the time of the write: the lease runs out */
        return Finish(p, cmd, Res(SDZP_REVOKE, SDZP_L_LEASE, NO_STATE, 0));
    }
    if (c < 0)
        return Broken(p, cmd, why, 0); /* state unknown: the model drops SDZ next (SDZ_LOW) */
    switch (SDZP_RESULT_CODE(res)) {
    case SDZP_RES_OK:
        gen = Rd(p, SDZP_REG_GENERATION);
        if (Lost(p, gen))
            return Broken(p, cmd, SDZP_L_LOST, 0);
        if (gen != p->generation) {
            /* a revoke and a grant this driver did not make happened in between */
            (void)GrantEnded(p);
            p->granted = 0;
            return Finish(p, cmd, Res(SDZP_FAULT, SDZP_L_GENERATION, SDZP_GRANTED, 0));
        }
        Inc(&p->renewed);
        if (late)
            return Late(p, cmd);
        if (p->granted_at && Now(p) - p->granted_at >= SDZP_SHORT_GRANT) {
            p->backoff = SDZP_BACKOFF_MIN; /* a grant that lasted: the cycle is healthy */
            p->short_run = 0;
        }
        return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_GRANTED, 0));
    case SDZP_RES_REVOKED:
    case SDZP_RES_BAD_LEASE:
        /* m1n1 holds SDZ low: the model loses SDZ, the page goes back to LOW at once */
        return Refused(p, cmd, SDZP_REVOKED, PageReason(res));
    default:
        return Broken(p, cmd, SDZP_L_UNEXPECTED, 0);
    }
}

struct sdzp_res SdzpCheck(struct sdzp *p)
{
    const uint8_t cmd = SDZP_CTRL_RENEW; /* a lease question, like a renewal */
    uint32_t st, rs, gen;

    if (!p || !p->io || !p->attached || p->hard || !p->granted)
        return Res(SDZP_OK, SDZP_R_NONE, NO_STATE, 0); /* nothing held here: the caller's verdict stands */
    st = Rd(p, SDZP_REG_STATUS);
    if (Lost(p, st))
        return Res(SDZP_OK, SDZP_R_NONE, NO_STATE, 0); /* unknown: not evidence of a revoke */
    if ((st & 0xfu) == SDZP_GRANTED) {
        gen = Rd(p, SDZP_REG_GENERATION);
        if (!Lost(p, gen) && gen == p->generation)
            return Res(SDZP_OK, SDZP_R_NONE, SDZP_GRANTED, 0);
        return Res(SDZP_OK, SDZP_R_NONE, NO_STATE, 0);
    }
    rs = Rd(p, SDZP_REG_REASONS);
    /* m1n1 holds SDZ low (REVOKED, or LOW after its own drop): as a revoked renewal - DROP, pace, retry */
    return Refused(p, cmd, (uint8_t)(st & 0xfu), Lost(p, rs) ? (uint8_t)((st >> 4) & 0xfu) : PageReason(rs << 24));
}

struct sdzp_res SdzpReleaseBy(struct sdzp *p, uint64_t end)
{
    return Release(p, end, 0);
}

struct sdzp_res SdzpRenewBy(struct sdzp *p, uint64_t end)
{
    return Renew(p, end, 0);
}

struct sdzp_res SdzpRelease(struct sdzp *p, uint32_t lease_ms)
{
    if (!lease_ms)
        return Release(p, 0, 0); /* end 0: nothing left (D10) */
    return Release(p, 0, lease_ms);
}

struct sdzp_res SdzpRenew(struct sdzp *p, uint32_t lease_ms)
{
    if (!lease_ms)
        return Renew(p, 0, 0);
    return Renew(p, 0, lease_ms);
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
    /* the model drops only what it believes high; its own end of a grant is not a short grant */
    p->granted_at = 0;
    if (!DropVerified(p, 1))
        return Finish(p, cmd, Res(SDZP_HARD, p->hard ? p->hard_reason : SDZP_L_LOST, NO_STATE, 0));
    return Finish(p, cmd, Res(SDZP_OK, SDZP_R_NONE, SDZP_LOW, 1));
}

int SdzpClearMax(struct sdzp *p)
{
    uint32_t res;
    uint8_t why;

    if (!p || !p->io || !p->attached)
        return -1;
    if (Cmd(p, SDZP_CTRL_CLEAR_MAX, &res, &why) || SDZP_RESULT_CODE(res) != SDZP_RES_OK)
        return -1;
    Inc(&p->clear_max_cmds);
    return 0;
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
    out->flags = SDZP_PROBE_RAN;
    out->id = Rd(p, SDZP_REG_ID);
    out->version = Rd(p, SDZP_REG_VERSION);
    out->facts = Rd(p, SDZP_REG_FACTS);
    out->refusals_before = Rd(p, SDZP_REG_REFUSALS);
    out->denials_before = Rd(p, SDZP_REG_DENIALS);
    if (ask && p->attached && !p->hard) {
        if (out->facts == SDZP_DROPPED) {
            out->flags |= SDZP_PROBE_NOT_ASKED_FACTS;
        } else if (out->facts & SDZP_FACT_RELEASE_LEVEL) {
            /* a level that can grant: the L7 probe never raises SDZ */
            out->flags |= SDZP_PROBE_NOT_ASKED_LEVEL;
        } else {
            out->flags |= SDZP_PROBE_ASKED;
            r = SdzpRelease(p, SDZP_LEASE_MS_MIN);
            out->release_status = p->last_status;
            out->release_result = p->last_result;
            if (r.cls == SDZP_OK) {
                out->flags |= SDZP_PROBE_GRANTED; /* FACTS said GUARD: cannot happen; dropped at once */
                (void)SdzpDrop(p);
            }
            out->cls = r.cls;
            out->reason = r.reason;
            out->drop_status = Rd(p, SDZP_REG_STATUS);
        }
    }
    out->refusals_after = Rd(p, SDZP_REG_REFUSALS);
    out->denials_after = Rd(p, SDZP_REG_DENIALS);
}

void SdzpReceipt(const struct sdzp *p, const struct sdzp_probe *probe, struct sdzp_rcpt *r)
{
    const struct sdzp *q = p; /* reads only: no read of layout 5 changes a receipt */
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
    r->seq = p->seq;
    r->last_result = p->last_result;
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
    r->foreign = p->foreign;
    r->clear_max_cmds = p->clear_max_cmds;
    r->short_grants = p->short_grants;
    r->ctrl_resends = p->ctrl_resends;
    r->drops_bad_opcode = p->drops_bad_opcode;
    r->late_fixed = p->late_fixed;
    for (i = 0; i < SDZP_R_SLOTS; i++)
        r->by_reason[i] = p->by_reason[i];
    if (probe && probe->flags) {
        r->probe_flags = probe->flags;
        r->probe_id = probe->id;
        r->probe_version = probe->version;
        r->probe_facts = probe->facts;
        r->probe_refusals_before = probe->refusals_before;
        r->probe_refusals_after = probe->refusals_after;
        r->probe_denials_before = probe->denials_before;
        r->probe_denials_after = probe->denials_after;
        r->probe_release_status = probe->release_status;
        r->probe_release_result = probe->release_result;
        r->probe_drop_status = probe->drop_status;
        r->probe_result = (uint32_t)probe->cls | ((uint32_t)probe->reason << 8);
    }
    if (!p->io || !p->attached || !Usable(p))
        return;
    r->id = Rd(q, SDZP_REG_ID);
    r->layout = Rd(q, SDZP_REG_VERSION);
    r->status = Rd(q, SDZP_REG_STATUS);
    r->result = Rd(q, SDZP_REG_RESULT);
    r->lease_ms = Rd(q, SDZP_REG_LEASE_MS);
    r->generation = Rd(q, SDZP_REG_GENERATION);
    r->revokes_page = Rd(q, SDZP_REG_REVOKES);
    r->refusals = Rd(q, SDZP_REG_REFUSALS);
    r->last_quiesce = Rd(q, SDZP_REG_LAST_QUIESCE);
    r->tick_gap_max_us = Rd(q, SDZP_REG_TICK_GAP_MAX_US);
    r->tick_gaps_long = Rd(q, SDZP_REG_TICK_GAPS_LONG);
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
    r->facts = Rd(q, SDZP_REG_FACTS);
    r->inhibits_cleared = Rd(q, SDZP_REG_INHIBITS_CLEARED);
    r->denials = Rd(q, SDZP_REG_DENIALS);
    r->reasons = Rd(q, SDZP_REG_REASONS);
    r->long_gaps_seen = Rd(q, SDZP_REG_LONG_GAPS_SEEN);
    r->reentry_lows = Rd(q, SDZP_REG_REENTRY_LOWS);
    for (i = 0; i < SDZP_CPUS; i++) {
        r->poll_gap_max_us[i] = Rd(q, SDZP_REG_POLL_GAP_MAX_US(i));
        r->poll_gap_max_read_us[i] = Rd(q, SDZP_REG_POLL_GAP_MAX_READ_US(i));
        r->poll_gap_max_covered_us[i] = Rd(q, SDZP_REG_POLL_GAP_MAX_COVERED_US(i));
    }
    for (i = 0; i < SDZP_DENY_SLOTS; i++)
        r->deny[i] = Rd(q, SDZP_REG_DENY(i));
    for (i = 0; i < SDZP_LONG_GAP_WORDS; i++)
        r->long_gap[i] = Rd(q, SDZP_REG_LONG_GAP(i / 5u) + 4u * (i % 5u));
    for (i = 0; i < SDZP_COVER_REASONS; i++)
        r->covered_gap_max_us[i] = Rd(q, SDZP_REG_COVERED_GAP_MAX_US(i));
}
