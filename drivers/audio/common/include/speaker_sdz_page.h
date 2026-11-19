/*
 * Guest side of m1n1's speaker SDZ guard page (P2, docs/drivers/audio/SPEAKER_STAGE3.md section 4,
 * page layout 5 / protocol v4 of m1n1 hv_apple_audio_guard.h, 2cae8193).  Pure: the page is reached through
 * injected 32-bit accessors and a clock, so the protocol is host-tested against a fake page and
 * against m1n1's own guard state machine.
 *
 * Access rules (layout 5):
 *   - aligned 32-bit accesses only; ONE CTRL write per command carries opcode, lease and a 16-bit
 *     sequence (SDZP_CTRL); RESULT is read right after it and must echo that sequence.  A RESULT
 *     with another sequence means the command was lost or another writer acted in between: the
 *     page is no longer this driver's alone ("lost command / foreign writer", HARD, counted).
 *     The sequence is 1..0xffff (0 is reserved: the guard refuses it), skips 0 on wrap, and is
 *     seeded at attach from the RESULT an earlier driver instance left (finding F8), so a stale
 *     answer cannot pass for this instance's first command;
 *   - a dropped page access reads 0xffffffff and no register can hold it: an all-ones read is a
 *     transient "access dropped" (the guard lock was busy 1 ms): RETRY with SDZ dropped, at most
 *     SDZP_LOST_CAP times in the device's lifetime, then HARD (finding F9);
 *   - RESULT carries the full reason (no saturation, no second read);
 *   - RELEASE only from LOW; DENIED and REVOKED are left only by DROP.  m1n1 grants only after SDZ
 *     has been low 10 ms since it was last HIGH; this driver therefore waits 10 ms after a DROP that
 *     ended a grant (its own, or one m1n1 revoked), not after a DROP from DENIED.  After a quiesce a
 *     guard tick must run first (INHIBITED); liveness is an executed guard tick.  The guest cannot
 *     see either: INHIBITED / TICK_STALE / LOW_TIME are "retry later";
 *   - GENERATION is recorded at a grant; a different value at RENEW = a grant this driver did not
 *     make (a revoke and a re-grant in between): a protection fault;
 *   - no read changes a receipt; CLEAR_MAX (the since-clear maxima) is a command, never automatic;
 *   - revoke cycles are capped (F9): a grant revoked or refused within SDZP_SHORT_GRANT of being
 *     granted is "short"; SDZP_CYCLE_CAP short grants in a row latch HARD (L_CYCLE), and the
 *     backoff resets only after a grant that lasted SDZP_SHORT_GRANT.
 *
 * What the supervisor does with each outcome (SdzpClassify, speaker_supervisor.c SsActionDone):
 *   OK       the command took effect;
 *   RETRY    INHIBITED, TICK_STALE, LOW_TIME, or a local deferral: speaker stays muted, the
 *            page is DROPped at once, a new RELEASE after the backoff (and 10 ms after a high);
 *   REVOKE   EXPIRED, LATE_RENEW, LINK_OFF, QUIESCE: m1n1 has SDZ low; the model loses SDZ
 *            (SDZ_LOST: amps unpowered, evidence gone = locked), the page is DROPped, and the
 *            normal ramp (RELEASE, floor first, ACTIVE, fresh sense, open) runs again after
 *            the backoff;
 *   FAULT    generation changed under a live lease: protection FAULT (latched until the next
 *            PrepareHardware), the model drops SDZ;
 *   HARD     NOT_BUILT, PLATFORM, NOT_ARMED, LATCHED (a terminal quiesce: only a re-init clears
 *            it), LEASE, CADENCE, PROTOCOL, CPUS, FILTER, AMP_BUS, any unknown code or result, a
 *            page that is absent, has the wrong ID/layout, was lost, or answered with a foreign
 *            sequence: no further RELEASE for the device's lifetime (refused locally, counted in
 *            the receipt).  DROP is never refused locally.
 */
#pragma once

#include "apple_audio_hw.h" /* integer types for kernel and host builds */

#ifdef __cplusplus
extern "C" {
#endif

/* Page layout 5 (m1n1 hv_apple_audio_guard.h 2cae8193; checked against it by the host test). */
#define SDZP_ID_VALUE 0x475a4453u /* 'S' 'D' 'Z' 'G' */
#define SDZP_LAYOUT 5u
#define SDZP_DROPPED 0xffffffffu
#define SDZP_REG_ID 0x00u
#define SDZP_REG_CTRL 0x04u
#define SDZP_REG_LEASE_MS 0x08u /* RO: lease of the last RELEASE / RENEW */
#define SDZP_REG_STATUS 0x0cu
#define SDZP_REG_VERSION 0x10u
#define SDZP_REG_GENERATION 0x14u
#define SDZP_REG_REVOKES 0x18u
#define SDZP_REG_REFUSALS 0x1cu
#define SDZP_REG_LAST_QUIESCE 0x20u
#define SDZP_REG_TICK_GAP_MAX_US 0x24u
#define SDZP_REG_TICK_GAPS_LONG 0x28u
#define SDZP_REG_RESULT 0x2cu
#define SDZP_REG_TICK_GAP_MAX_COVERED_US 0x30u
#define SDZP_REG_TICK_GAPS_LONG_COVERED 0x34u
#define SDZP_REG_TICK_GAP_MAX_READ_US 0x38u /* since the last CLEAR_MAX */
#define SDZP_REG_TICK_SKIPS 0x3cu
#define SDZP_REG_QUIESCE_REVOKES(r) ((r) < 8u ? 0x40u + 4u * (r) : 0x80u + 4u * ((r) - 8u))
#define SDZP_REG_QUIESCE_IDLE(r) ((r) < 8u ? 0x60u + 4u * (r) : 0xa0u + 4u * ((r) - 8u))
#define SDZP_REG_ACCESS_TIMEOUTS 0xc0u
#define SDZP_REG_GPIO_VIOLATIONS 0xc4u
#define SDZP_REG_LINK_FAULTS 0xc8u
#define SDZP_REG_FACTS 0xccu
#define SDZP_REG_INHIBITS_CLEARED 0xd0u
#define SDZP_REG_DENIALS 0xd4u
#define SDZP_REG_REASONS 0xd8u
#define SDZP_REG_LONG_GAPS_SEEN 0xdcu
#define SDZP_REG_REENTRY_LOWS 0xe0u /* round 5: lows driven for a quiesce re-entry by another CPU */
#define SDZP_REG_POLL_GAP_MAX_US(c) (0x100u + 4u * (c))
#define SDZP_REG_POLL_GAP_MAX_READ_US(c) (0x140u + 4u * (c))
#define SDZP_REG_POLL_GAP_MAX_COVERED_US(c) (0x180u + 4u * (c))
#define SDZP_REG_DENY(r) (0x1c0u + 4u * (r))
#define SDZP_REG_LONG_GAP(i) (0x240u + 20u * (i)) /* +0 duration, +4 reasons/quiesces, +8 first offset, +12 uncovered, +16 cover reason */
#define SDZP_REG_COVERED_GAP_MAX_US(r) (0x300u + 4u * (r))
#define SDZP_PAGE_BYTES 0x1000u

#define SDZP_CTRL_DROP 0u
#define SDZP_CTRL_RELEASE 1u
#define SDZP_CTRL_RENEW 2u
#define SDZP_CTRL_CLEAR_MAX 3u
/* [3:0] opcode, [11:4] lease ms, [27:12] sequence, [31:28] zero */
#define SDZP_CTRL(op, lease, seq) \
    (((uint32_t)(op) & 0xfu) | (((uint32_t)(lease) & 0xffu) << 4) | (((uint32_t)(seq) & 0xffffu) << 12))
#define SDZP_RESULT_SEQ(r) ((uint32_t)(r) & 0xffffu)
#define SDZP_RESULT_CODE(r) (((uint32_t)(r) >> 16) & 0xffu)
#define SDZP_RESULT_REASON(r) (((uint32_t)(r) >> 24) & 0xffu)

enum sdzp_result {
    SDZP_RES_OK = 0,
    SDZP_RES_DENIED = 1,
    SDZP_RES_REVOKED = 2,
    SDZP_RES_REFUSED_STATE = 3,
    SDZP_RES_BAD_OPCODE = 4,
    SDZP_RES_BAD_LEASE = 5
};

/* FACTS (0xcc) */
#define SDZP_FACT_RELEASE_LEVEL 0x1u /* 0 = level GUARD: every RELEASE is DENIED(NOT_BUILT) */
#define SDZP_FACT_PLATFORM 0x2u
#define SDZP_FACT_ARMED 0x4u
#define SDZP_FACT_CADENCE 0x8u
#define SDZP_FACT_AMP_BUS_OK 0x10u
#define SDZP_FACT_FILTER_DENY 0x20u
#define SDZP_FACT_LATCHED 0x40u
#define SDZP_FACT_INHIBITED 0x80u
#define SDZP_FACT_ALIVE 0x100u
#define SDZP_FACT_LOW_OK 0x200u
#define SDZP_FACT_CPUS_OK 0x400u

#define SDZP_LEASE_MS_MIN 1u
#define SDZP_LEASE_MS_MAX 250u
#define SDZP_QUIESCE_REASONS 15u /* guard round 5: STAGE2 = 14 */
#define SDZP_QUIESCE_STAGE2 14u  /* an EL2 stage-2 edit over the AP GPIO block (non-terminal, never covers) */
#define SDZP_CPUS 16u
#define SDZP_DENY_SLOTS 32u
#define SDZP_LONG_GAP_SLOTS 8u
#define SDZP_COVER_REASONS 15u /* = the quiesce reasons (the guard serves 0x300 + 4r for r 0..14) */

enum sdzp_state { SDZP_LOW = 0, SDZP_GRANTED = 1, SDZP_DENIED = 2, SDZP_REVOKED = 3 };

/* m1n1's reason codes (RESULT [31:24] full code). */
enum sdzp_reason {
    SDZP_R_NONE = 0,
    SDZP_R_NOT_BUILT = 1,
    SDZP_R_PLATFORM = 2,
    SDZP_R_NOT_ARMED = 3,
    SDZP_R_LATCHED = 4,     /* layout 3: RESET */
    SDZP_R_LEASE = 5,
    SDZP_R_CADENCE = 6,
    SDZP_R_INHIBITED = 7,
    SDZP_R_EXPIRED = 8,
    SDZP_R_LATE_RENEW = 9,
    SDZP_R_LINK_OFF = 10,
    SDZP_R_PROTOCOL = 11,
    SDZP_R_QUIESCE = 12,
    SDZP_R_TICK_STALE = 13,
    SDZP_R_CPUS = 14,
    SDZP_R_FILTER = 16,
    SDZP_R_AMP_BUS = 17,
    SDZP_R_LOW_TIME = 18,
    SDZP_R_PAGE_CODES = 32, /* page codes 0..31 are counted individually; above: local outcomes */
    /* Local outcomes (no page code): */
    SDZP_L_DEFERRED = 32,   /* RELEASE before the retry time: no page access */
    SDZP_L_LATCHED = 33,    /* RELEASE/RENEW after a hard refusal: no page access */
    SDZP_L_NO_PAGE = 34,    /* the range is absent or unmapped */
    SDZP_L_LOST = 35,       /* an all-ones read */
    SDZP_L_IDENTITY = 36,   /* ID or VERSION other than layout 4 */
    SDZP_L_LEASE = 37,      /* lease 0 asked for: no command sent */
    SDZP_L_STALE = 38,      /* page not LOW before a RELEASE: DROPped first */
    SDZP_L_GENERATION = 39, /* GENERATION changed under a live lease */
    SDZP_L_BELIEF = 40,     /* RENEW without a grant this driver holds */
    SDZP_L_FOREIGN = 41,    /* RESULT echoed another sequence: command lost or another writer */
    SDZP_L_UNEXPECTED = 42, /* any other state/result combination */
    SDZP_L_CYCLE = 43,      /* SDZP_CYCLE_CAP short grants in a row */
    SDZP_L_LATE = 44,       /* F-B1: the command landed late: m1n1's lease could outlive the model's belief */
    SDZP_R_SLOTS = 45
};
#define SDZP_R_RESET SDZP_R_LATCHED

enum sdzp_class { SDZP_OK = 0, SDZP_RETRY = 1, SDZP_REVOKE = 2, SDZP_FAULT = 3, SDZP_HARD = 4 };

/* Retry pacing, in the clock's 100 ns units (KeQueryInterruptTime). */
#define SDZP_MS(x) ((uint64_t)(x) * 10000ull)
#define SDZP_MIN_LOW SDZP_MS(10)       /* m1n1 HV_SDZG_MIN_LOW_MS, measured from after our DROP */
#define SDZP_CTRL_RESENDS 3u          /* item 5 (F-C2): a dropped CTRL write, written again with the same sequence */
#define SDZP_LEASE_SLACK SDZP_MS(2)    /* F-B1: how far m1n1's lease may outlive the model's belief */
#define SDZP_BACKOFF_MIN SDZP_MS(50)   /* one supervisor tick */
#define SDZP_BACKOFF_MAX SDZP_MS(1600)
#define SDZP_LOST_CAP 3u               /* transient all-ones answers per device lifetime, then HARD */
#define SDZP_SHORT_GRANT SDZP_MS(1000) /* a grant that ended sooner is a "short" one */
#define SDZP_CYCLE_CAP 8u              /* short grants in a row, then HARD */

struct sdzp_io {
    uint32_t (*read32)(void *ctx, uint32_t offset);   /* aligned 32-bit read; SDZP_DROPPED if lost */
    void (*write32)(void *ctx, uint32_t offset, uint32_t value); /* aligned 32-bit write */
    uint64_t (*now)(void *ctx);                       /* 100 ns, monotonic */
    void *ctx;
};

/* Outcome of one command. */
struct sdzp_res {
    uint8_t cls;    /* enum sdzp_class */
    uint8_t reason; /* enum sdzp_reason (page code or local outcome) */
    uint8_t state;  /* page state after the command (0xff: not known) */
    uint8_t low;    /* the page answered with a non-GRANTED state: m1n1 holds SDZ low */
};

struct sdzp {
    const struct sdzp_io *io; /* NULL: no page */
    uint8_t attached;         /* ID and layout verified */
    uint8_t hard;             /* latched: no RELEASE/RENEW reaches the page */
    uint8_t hard_reason;
    uint8_t granted;          /* this driver holds a grant (generation recorded) */
    uint8_t retry_pending;
    uint8_t last_cls, last_reason, last_cmd;
    uint16_t seq;             /* sequence of the last CTRL write (1..0xffff once used; seeded at attach) */
    uint32_t generation;
    uint32_t last_status;     /* last STATUS read (not all-ones) */
    uint32_t last_result;     /* RESULT of the last command (the answer as given, before any DROP) */
    uint64_t low_at;          /* clock after the last DROP that ended a (possible) high, 0 none */
    uint64_t granted_at;      /* clock at the current grant (0 none) */
    uint32_t short_run;       /* short grants in a row */
    uint64_t retry_at;
    uint64_t backoff;
    /* counts (receipt) */
    uint32_t releases, grants, renews, renewed, drops, drops_failed;
    uint32_t retries, revokes, faults, hards, local_refusals, lost_reads, lease_clamped;
    uint32_t foreign, clear_max_cmds, short_grants, ctrl_resends, drops_bad_opcode, late_fixed;
    uint32_t by_reason[SDZP_R_SLOTS];
};

/* Class of a DENIED / REVOKED reason (table in the header comment; unknown codes are HARD). */
uint8_t SdzpClassify(uint32_t reason);

/* Attach (or re-attach after a new mapping) and verify ID/VERSION; seed the sequence from RESULT.
 * Counters and the hard latch survive a re-attach.  0: attached; -1: absent, lost or wrong
 * identity (hard latched). */
int SdzpAttach(struct sdzp *p, const struct sdzp_io *io);
/* Mapping gone (ReleaseHardware): no further page access. */
void SdzpDetach(struct sdzp *p);

/*
 * F-B1: RELEASE / RENEW against the model's own deadline `end` (clock units).  The lease asked for is
 * floor((end - t0) / 1 ms) with t0 read right before the CTRL write (nothing left: not sent, L_LEASE);
 * the clock t1 read after RESULT bounds when m1n1 started the lease.  When t1 + lease could pass `end`
 * by more than SDZP_LEASE_SLACK (a preemption between t0 and the write), the grant is given back at
 * once: DROP, REVOKE with SDZP_L_LATE (RETRY pacing as for a revoke).
 */
struct sdzp_res SdzpReleaseBy(struct sdzp *p, uint64_t end);
/* F2 (first-sound review): after an amp transfer failed, is the grant still held?  Reads STATUS (and
 * GENERATION): OK when GRANTED with our generation, or when nothing can be concluded (no grant held here,
 * a dropped read); otherwise m1n1 revoked it - handled as a refused renewal (DROP, pacing, the short-grant
 * count) and returned with r.low = 1, so the caller treats the NAK as "SDZ lost, ask again". */
struct sdzp_res SdzpCheck(struct sdzp *p);
struct sdzp_res SdzpRenewBy(struct sdzp *p, uint64_t end);
/* The same with a fixed length (B3, the L7 probe): end = t0 + lease_ms, with the same late check. */
struct sdzp_res SdzpRelease(struct sdzp *p, uint32_t lease_ms);
struct sdzp_res SdzpRenew(struct sdzp *p, uint32_t lease_ms);
/* DROP is never refused locally; OK only when RESULT echoes it with OK. */
struct sdzp_res SdzpDrop(struct sdzp *p);
/* CLEAR_MAX (the since-clear tick and poll maxima): an explicit command only. 0 = done. */
int SdzpClearMax(struct sdzp *p);

/* A RETRY/REVOKE outcome is waiting and its time has come (never after a hard refusal). */
int SdzpRetryDue(const struct sdzp *p);
void SdzpRetryTaken(struct sdzp *p);

/*
 * L7 minimal mode (no amp access): ID/VERSION/FACTS, then, when `ask` is set and FACTS says level
 * GUARD (bit 0 clear), one RELEASE with the minimum lease and an unconditional DROP.  On a level
 * that can grant (or an unreadable FACTS) it does not ask and records why.
 */
#define SDZP_PROBE_RAN 0x1u
#define SDZP_PROBE_ASKED 0x2u
#define SDZP_PROBE_GRANTED 0x4u
#define SDZP_PROBE_NOT_ASKED_LEVEL 0x8u /* FACTS bit 0: a RELEASE level, never asked */
#define SDZP_PROBE_NOT_ASKED_FACTS 0x10u /* FACTS unreadable (all ones) */
struct sdzp_probe {
    uint32_t flags;
    uint32_t id, version, facts;
    uint32_t refusals_before, refusals_after, denials_before, denials_after;
    uint32_t release_status, release_result; /* STATUS / RESULT right after the RELEASE */
    uint32_t drop_status;
    uint8_t cls, reason;
};
void SdzpProbe(struct sdzp *p, int ask, struct sdzp_probe *out);

/*
 * Receipt SdzGuardRcpt (layout SDZP_RCPT_VERSION): the driver's protocol counts, the probe, the
 * page's layout-4 counters (reads only: no side effect), the amp-write gate and the clock sample.
 * Every field is a uint32_t; d0-receipt-decode.ps1 prints them in this order (host-tested).
 */
#define SDZP_RCPT_VERSION 7u /* v7: late_fixed (F9); v6 = the L7 / B3 packages */
#define SDZP_GATE_KINDS 6u /* = AG_R_COUNT (speaker_amp_gate.h; host-tested) */
#define SDZP_LONG_GAP_WORDS 40u /* SDZP_LONG_GAP_SLOTS x 5 */
struct sdzp_rcpt {
    uint32_t version;
    uint32_t flags;          /* bit0 io present, bit1 attached, bit2 hard, bit3 granted, bit4 retry pending */
    uint32_t publishes;      /* receipts written (set by the glue) */
    uint32_t hard_reason;
    uint32_t last;           /* [7:0] class, [15:8] reason, [23:16] command */
    uint32_t seq;            /* sequence of the last CTRL write */
    uint32_t last_result;    /* RESULT as answered to the last command */
    uint32_t releases, grants, renews, renewed, drops, drops_failed;
    uint32_t retries, revokes, faults, hards, local_refusals, lost_reads, lease_clamped;
    uint32_t foreign, clear_max_cmds, short_grants, ctrl_resends, drops_bad_opcode, late_fixed;
    uint32_t by_reason[SDZP_R_SLOTS];
    /* L7 probe */
    uint32_t probe_flags;    /* SDZP_PROBE_* */
    uint32_t probe_id, probe_version, probe_facts;
    uint32_t probe_refusals_before, probe_refusals_after, probe_denials_before, probe_denials_after;
    uint32_t probe_release_status, probe_release_result, probe_drop_status;
    uint32_t probe_result;   /* [7:0] cls [15:8] reason */
    /* page registers (all-ones = dropped read) */
    uint32_t id, layout, status, result, lease_ms, generation, revokes_page, refusals, last_quiesce;
    uint32_t tick_gap_max_us, tick_gaps_long, tick_gap_max_covered_us, tick_gaps_long_covered;
    uint32_t tick_gap_max_read_us, tick_skips;
    uint32_t quiesce_revokes[SDZP_QUIESCE_REASONS];
    uint32_t quiesce_idle[SDZP_QUIESCE_REASONS];
    uint32_t access_timeouts, gpio_violations, link_faults, facts, inhibits_cleared;
    uint32_t denials, reasons, long_gaps_seen, reentry_lows;
    uint32_t poll_gap_max_us[SDZP_CPUS];
    uint32_t poll_gap_max_read_us[SDZP_CPUS];
    uint32_t poll_gap_max_covered_us[SDZP_CPUS];
    uint32_t deny[SDZP_DENY_SLOTS];
    uint32_t long_gap[SDZP_LONG_GAP_WORDS]; /* 8 x {duration us, [15:0] reasons [30:16] quiesces, first offset us,
                                             * uncovered us, cover reason (0xff none)} */
    uint32_t covered_gap_max_us[SDZP_COVER_REASONS];
    /* the amp-write gate (SsAmpExecute) and the clock sample (SsReceipt) */
    uint32_t gate_plans, gate_ops, gate_clamped, gate_refused_plans, gate_io_failed;
    uint32_t gate_refused[SDZP_GATE_KINDS]; /* by enum ag_refusal */
    uint32_t gate_last_refused;
    uint32_t clk_flags;                     /* bit0 sampled */
    uint32_t clk_it_delta_lo, clk_it_delta_hi;   /* interrupt time between the samples, 100 ns */
    uint32_t clk_cnt_delta_lo, clk_cnt_delta_hi; /* CNTVCT between the same samples */
    uint32_t clk_cntfrq;                    /* CNTFRQ_EL0 */
};

/* Two samples of the guest's interrupt time and the generic timer's virtual count, taken >= 100 ms
 * apart at PrepareHardware (count only: the receipt carries the deltas, the decoder the ratio). */
struct sdzp_clock {
    uint64_t it0, it1;   /* KeQueryInterruptTime, 100 ns */
    uint64_t cnt0, cnt1; /* CNTVCT_EL0 */
    uint32_t cntfrq;
    uint8_t sampled;
};

/* Fill the receipt: protocol counts, the probe (if any), and the page registers when attached. */
void SdzpReceipt(const struct sdzp *p, const struct sdzp_probe *probe, struct sdzp_rcpt *r);

#ifdef __cplusplus
}
#endif
