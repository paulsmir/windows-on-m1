/*
 * Guest side of m1n1's speaker SDZ guard page (P2, docs/drivers/audio/SPEAKER_STAGE3.md section 4,
 * page layout 3 of m1n1 hv_apple_audio_guard.h).  Pure: the page is reached through injected
 * 32-bit accessors and a clock, so the protocol is host-tested against a fake page and against
 * m1n1's own guard state machine.
 *
 * Access rules (m1n1 layout 3):
 *   - aligned 32-bit accesses only; LEASE_MS is written, then read back, before CTRL (a 64-bit
 *     store at 0x04 would be split by the hypervisor into CTRL then LEASE_MS: the command would
 *     run with the old lease, so this module never issues one);
 *   - a dropped page access reads 0xffffffff, and no register can legitimately read all ones:
 *     any all-ones read = "page lost", latched for the device's lifetime (fail closed);
 *   - RELEASE only from LOW; DENIED and REVOKED are left only by DROP; after a DROP, SDZ stays
 *     low at least HV_SDZG_MIN_LOW_MS (10 ms) before a grant, and after a quiesce a guard tick
 *     must run first (INHIBITED).  The guest cannot see ticks: it waits 10 ms after its own DROP,
 *     and treats INHIBITED / TICK_STALE / LOW_TIME as "retry later".
 *   - GENERATION is recorded at a grant; a different value at RENEW = a grant this driver did not
 *     make (a revoke and a re-grant in between): a protection fault.
 *
 * What the supervisor does with each outcome (SdzpClassify, speaker_supervisor.c SsActionDone):
 *   OK       the command took effect;
 *   RETRY    INHIBITED, TICK_STALE, LOW_TIME, or a local deferral: speaker stays muted, the
 *            page is DROPped at once, a new RELEASE after max(10 ms past that DROP, backoff);
 *   REVOKED  EXPIRED, LATE_RENEW, LINK_OFF, QUIESCE: m1n1 has SDZ low; the model loses SDZ
 *            (SDZ_LOST: amps unpowered, evidence gone = locked), the page is DROPped, and the
 *            normal ramp (RELEASE, floor first, ACTIVE, fresh sense, open) runs again after
 *            the backoff;
 *   FAULT    generation changed under a live lease: protection FAULT (latched until the next
 *            PrepareHardware), the model drops SDZ;
 *   HARD     NOT_BUILT, PLATFORM, NOT_ARMED, RESET, LEASE, CADENCE, PROTOCOL, CPUS, FILTER,
 *            AMP_BUS, any unknown code, a page that is absent, has the wrong ID/layout or was
 *            lost: no further RELEASE for the device's lifetime (refused locally, counted in the
 *            receipt).  DROP is never refused locally.
 */
#pragma once

#include "apple_audio_hw.h" /* integer types for kernel and host builds */

#ifdef __cplusplus
extern "C" {
#endif

/* Page layout 3 (m1n1 hv_apple_audio_guard.h; checked against it by the host test). */
#define SDZP_ID_VALUE 0x475a4453u /* 'S' 'D' 'Z' 'G' */
#define SDZP_LAYOUT 3u
#define SDZP_DROPPED 0xffffffffu
#define SDZP_REG_ID 0x00u
#define SDZP_REG_CTRL 0x04u
#define SDZP_REG_LEASE_MS 0x08u
#define SDZP_REG_STATUS 0x0cu
#define SDZP_REG_VERSION 0x10u
#define SDZP_REG_GENERATION 0x14u
#define SDZP_REG_REVOKES 0x18u
#define SDZP_REG_REFUSALS 0x1cu
#define SDZP_REG_LAST_QUIESCE 0x20u
#define SDZP_REG_TICK_GAP_MAX_US 0x24u
#define SDZP_REG_TICK_GAPS_LONG 0x28u
#define SDZP_REG_REASONS 0x2cu
#define SDZP_REG_TICK_GAP_MAX_COVERED_US 0x30u
#define SDZP_REG_TICK_GAPS_LONG_COVERED 0x34u
#define SDZP_REG_TICK_GAP_MAX_READ_US 0x38u /* the read clears it (since-read maximum) */
#define SDZP_REG_TICK_SKIPS 0x3cu
#define SDZP_REG_QUIESCE_REVOKES(r) ((r) < 8u ? 0x40u + 4u * (r) : 0x80u + 4u * ((r) - 8u))
#define SDZP_REG_QUIESCE_IDLE(r) ((r) < 8u ? 0x60u + 4u * (r) : 0xa0u + 4u * ((r) - 8u))
#define SDZP_REG_ACCESS_TIMEOUTS 0xc0u
#define SDZP_REG_GPIO_VIOLATIONS 0xc4u
#define SDZP_REG_LINK_FAULTS 0xc8u
#define SDZP_REG_LIVE 0xccu
#define SDZP_REG_INHIBITS_CLEARED 0xd0u
#define SDZP_REG_POLL_GAP_MAX_US(c) (0x100u + 4u * (c))
#define SDZP_PAGE_BYTES 0x1000u

#define SDZP_CTRL_DROP 0u
#define SDZP_CTRL_RELEASE 1u
#define SDZP_CTRL_RENEW 2u

#define SDZP_LEASE_MS_MIN 1u
#define SDZP_LEASE_MS_MAX 250u
#define SDZP_QUIESCE_REASONS 13u
#define SDZP_CPUS 16u

enum sdzp_state { SDZP_LOW = 0, SDZP_GRANTED = 1, SDZP_DENIED = 2, SDZP_REVOKED = 3 };

/* m1n1's reason codes (STATUS [7:4] up to 14, REASONS [7:0] full). */
enum sdzp_reason {
    SDZP_R_NONE = 0,
    SDZP_R_NOT_BUILT = 1,
    SDZP_R_PLATFORM = 2,
    SDZP_R_NOT_ARMED = 3,
    SDZP_R_RESET = 4,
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
    SDZP_L_IDENTITY = 36,   /* ID or VERSION other than layout 3 */
    SDZP_L_LEASE = 37,      /* lease 0, or LEASE_MS read back other than written: no CTRL sent */
    SDZP_L_STALE = 38,      /* page not LOW before a RELEASE: DROPped first */
    SDZP_L_GENERATION = 39, /* GENERATION changed under a live lease */
    SDZP_L_BELIEF = 40,     /* RENEW without a grant this driver holds */
    SDZP_L_NOT_APPLIED = 41, /* RELEASE left the page LOW: the command did not land */
    SDZP_L_UNEXPECTED = 42, /* any other state/result combination */
    SDZP_R_SLOTS = 43
};

enum sdzp_class { SDZP_OK = 0, SDZP_RETRY = 1, SDZP_REVOKE = 2, SDZP_FAULT = 3, SDZP_HARD = 4 };

/* Retry pacing, in the clock's 100 ns units (KeQueryInterruptTime). */
#define SDZP_MS(x) ((uint64_t)(x) * 10000ull)
#define SDZP_MIN_LOW SDZP_MS(10)       /* m1n1 HV_SDZG_MIN_LOW_MS, measured from after our DROP */
#define SDZP_BACKOFF_MIN SDZP_MS(50)   /* one supervisor tick */
#define SDZP_BACKOFF_MAX SDZP_MS(1600)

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
    uint8_t state;  /* page state read back (0xff: not read / lost) */
    uint8_t low;    /* the page read back a non-GRANTED state: m1n1 holds SDZ low */
};

struct sdzp {
    const struct sdzp_io *io; /* NULL: no page */
    uint8_t attached;         /* ID and layout verified */
    uint8_t hard;             /* latched: no RELEASE/RENEW reaches the page */
    uint8_t hard_reason;
    uint8_t granted;          /* this driver holds a grant (generation recorded) */
    uint8_t retry_pending;
    uint8_t last_cls, last_reason, last_cmd;
    uint32_t generation;
    uint32_t last_status;     /* last STATUS read (not all-ones) */
    uint32_t last_reasons;    /* REASONS read right after the last refused command, before its DROP */
    uint64_t low_at;          /* clock after the last DROP that read back LOW (0 none) */
    uint64_t retry_at;
    uint64_t backoff;
    /* counts (receipt) */
    uint32_t releases, grants, renews, renewed, drops, drops_failed;
    uint32_t retries, revokes, faults, hards, local_refusals, lost_reads, lease_clamped;
    uint32_t by_reason[SDZP_R_SLOTS];
};

/* Class of a DENIED / REVOKED reason (table in the header comment; unknown codes are HARD). */
uint8_t SdzpClassify(uint32_t reason);

/* Attach (or re-attach after a new mapping) and verify ID/VERSION.  Counters and the hard latch
 * survive a re-attach.  0: attached; -1: absent, lost or wrong identity (hard latched). */
int SdzpAttach(struct sdzp *p, const struct sdzp_io *io);
/* Mapping gone (ReleaseHardware): no further page access. */
void SdzpDetach(struct sdzp *p);

struct sdzp_res SdzpRelease(struct sdzp *p, uint32_t lease_ms);
struct sdzp_res SdzpRenew(struct sdzp *p, uint32_t lease_ms);
/* DROP is never refused locally; OK only when the page reads back LOW. */
struct sdzp_res SdzpDrop(struct sdzp *p);

/* A RETRY/REVOKE outcome is waiting and its time has come (never after a hard refusal). */
int SdzpRetryDue(const struct sdzp *p);
void SdzpRetryTaken(struct sdzp *p);

/*
 * L7 minimal mode (no amp access): ID/VERSION, then, when `ask` is set, one RELEASE with the
 * minimum lease and an unconditional DROP.  At the GUARD level the answer is DENIED(NOT_BUILT).
 */
struct sdzp_probe {
    uint32_t id, version;
    uint32_t refusals_before, refusals_after;
    uint32_t release_status, release_reasons; /* STATUS / REASONS right after the RELEASE */
    uint32_t drop_status;
    uint8_t asked, granted, cls, reason;
};
void SdzpProbe(struct sdzp *p, int ask, struct sdzp_probe *out);

/*
 * Receipt SdzGuardRcpt (layout SDZP_RCPT_VERSION): the driver's protocol counts and the page's
 * layout-3 counters, counts only.  Every field is a uint32_t; d0-receipt-decode.ps1 prints them
 * in this order (host-tested).
 */
#define SDZP_RCPT_VERSION 2u
#define SDZP_GATE_KINDS 5u /* = AG_R_COUNT (speaker_amp_gate.h; host-tested) */
struct sdzp_rcpt {
    uint32_t version;
    uint32_t flags;          /* bit0 io present, bit1 attached, bit2 hard, bit3 granted, bit4 retry pending */
    uint32_t publishes;      /* receipts written (set by the glue) */
    uint32_t hard_reason;
    uint32_t last;           /* [7:0] class, [15:8] reason, [23:16] command */
    uint32_t releases, grants, renews, renewed, drops, drops_failed;
    uint32_t retries, revokes, faults, hards, local_refusals, lost_reads, lease_clamped;
    uint32_t by_reason[SDZP_R_SLOTS];
    /* L7 probe */
    uint32_t probe_flags;    /* bit0 ran, bit1 asked, bit2 granted (then DROPped) */
    uint32_t probe_id, probe_version, probe_refusals_before, probe_refusals_after;
    uint32_t probe_release_status, probe_release_reasons, probe_drop_status, probe_result; /* [7:0] cls [15:8] reason */
    /* page registers (all-ones = dropped read) */
    uint32_t id, layout, status, generation, revokes_page, refusals, last_quiesce;
    uint32_t tick_gap_max_us, tick_gaps_long, reasons, tick_gap_max_covered_us, tick_gaps_long_covered;
    uint32_t tick_gap_max_read_us, tick_skips;
    uint32_t quiesce_revokes[SDZP_QUIESCE_REASONS];
    uint32_t quiesce_idle[SDZP_QUIESCE_REASONS];
    uint32_t access_timeouts, gpio_violations, link_faults, live, inhibits_cleared;
    uint32_t poll_gap_max_us[SDZP_CPUS];
    /* v2: the amp-write gate (SsAmpExecute) and the clock sample (SsReceipt) */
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
