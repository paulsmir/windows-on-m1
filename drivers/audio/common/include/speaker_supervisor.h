/*
 * Speaker supervisor (stage 3): the executor between the speaker model
 * (apple_audio_spk_model.h, every decision), the protection context
 * (speaker_protection.h, the thermal model) and the amplifier backend (I2C
 * plans).  It decides nothing itself:
 *   - amp plans only for the model's AMP_DVC / AMP_ACTIVE / AMP_SHUTDOWN
 *     actions, plus the amp bring-up right after a granted SDZ_RELEASE;
 *   - the digital-volume register is only ever SpAmpDvcReg(prot, amp,
 *     open ? user : SS_LOCK_CDB) - the floor too comes from SpAmpDvcReg;
 *   - it remembers the value the amps HOLD and reports LIMIT_CHANGED whenever
 *     SpAmpDvcReg(user) moves away from it while open (cross-review finding 1:
 *     graded limiting reaches the amps, not only the 135 degC cut);
 *   - sense blocks and ticks update the protection context and return the
 *     model event that mirrors it (SENSE_FRESH only for a block whose capture
 *     began after the last AMP_ACTIVE, with its age at delivery);
 *   - SsElapse applies the timer periods that passed as the model's TIME, so a
 *     late tick ages the evidence and the lease belief correctly;
 *   - SpSense / SpPlayback follow the executed sense and amp actions.
 * Host-tested in closed loop with a register + m1n1 lease simulator and
 * slipping timer ticks (apple_audio_spk_loop_test.c).
 */
#pragma once

#include "apple_audio_codecs.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_model.h"
#include "speaker_protection.h"
#include "speaker_sdz_page.h"
#include "apple_audio_spk_feed.h"
#include "speaker_amp_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_LOCK_CDB SP_LOCK_GAIN_CDB   /* user level that SpAmpDvcReg maps to the lock floor */
#define SS_NO_EVENT ((uint8_t)AA_SE_COUNT)
#define SS_TICK_MS 50u                  /* the model's time unit = the protection timer period */
#define SS_TICK_TICKS (SS_TICK_MS * 10000ull)
#define SS_SDZ_DROP_BOUND_MS 50u        /* m1n1 HV_SDZG_DROP_BOUND_MS: SDZ low at most this late after a deadline */

/*
 * C3 / F1 (first-sound review): the amp read-back of the stream path.  SpkAmpRcpt (d0-receipt-decode.ps1):
 * per amp the volume, gain and power registers and the two latched-interrupt registers (0xffffffff: not
 * read), the latched baseline read before ACTIVE, and the speaker model's state at the read.
 */
#define SS_RB_VERSION 2u
/* v2 (receipts package after EXP2770, analysis 5.2): every register on the backend's read list, read after the
 * v1 reads succeeded, into a slot per occasion (the pre-ACTIVE slot is never overwritten by a later occasion),
 * plus the bytes the executed plans wrote.  An extra read that fails is counted (diag_fail), never a fault, and
 * nothing extra is read on a fault exit: the v1 decisions and their timing are unchanged. */
#define SS_RB2_REGS 32u
enum ss_rb2_slot_id { SS_RB2_PRE_ACTIVE = 0, SS_RB2_PERIODIC = 1, SS_RB2_STOP = 2, SS_RB2_SLOTS = 3 };
struct ss_amp_rb2_slot {
    uint32_t seq;                          /* reads into this slot so far */
    uint32_t time_lo, time_hi;             /* 100 ns */
    uint32_t ok[AA_MAX_AMPS];              /* bit i: regs[i] read OK */
    uint8_t val[AA_MAX_AMPS][SS_RB2_REGS]; /* the byte read */
};
enum ss_rb_why { SS_RB_NONE = 0, SS_RB_PRE_ACTIVE = 1, SS_RB_ACTIVE = 2, SS_RB_PERIODIC = 3, SS_RB_STOP = 4 };
enum ss_rb_result { SS_RB_OK = 0, SS_RB_SKIPPED = 1, SS_RB_IO = 2, SS_RB_REVOKED = 3, SS_RB_FAULT = 4, SS_RB_REFUSED = 5,
                    SS_RB_LEVEL = 6 /* an amp louder than held, or not at the programmed gain: a protection fault */ };
enum ss_rb_reg { SS_RB_DVC = 0, SS_RB_GAIN = 1, SS_RB_MODE = 2, SS_RB_LAT0 = 3, SS_RB_LAT1 = 4, SS_RB_REGS = 5 };
#define SS_RB_PERIOD (1000ull * 10000ull) /* at most one periodic read-back a second (100 ns) */
/* model word: [0] sdz [1] fault [2] sense [3] sdz_denied [4] drop_failed [5] i2c_failed [6] dvc_dirty [7] fresh,
 * [11:8] amp, [15:12] dvc, [19:16] prot, [23:20] link hw, [27:24] lease, [31:28] link wanted */
#define SS_RB_M_SDZ 1u
#define SS_RB_M_AMP(w) (((w) >> 8) & 0xfu)
#define SS_RB_M_DVC(w) (((w) >> 12) & 0xfu)
struct ss_amp_rb {
    uint32_t version;
    uint32_t stage;                       /* AA_SPK_STAGE_ID */
    uint32_t reads, read_fail, faults, unnamed_new;
    uint32_t last_why, last_result;       /* enum ss_rb_why, enum ss_rb_result */
    uint32_t time_lo, time_hi;            /* clock of the last read-back, 100 ns */
    uint32_t amp[AA_MAX_AMPS][SS_RB_REGS]; /* enum ss_rb_reg */
    uint32_t base_lat[AA_MAX_AMPS][2];    /* LAT_INT0/1 read before ACTIVE: a record, it masks nothing */
    uint32_t model;                       /* the model word above */
    uint32_t held_dvc;                    /* the volume value the supervisor believes held */
    uint32_t prot_state;                  /* speaker_protection state */
    /* v2 */
    uint32_t regs_count;                  /* the backend's read list length (<= SS_RB2_REGS) */
    uint8_t regs[SS_RB2_REGS];            /* index -> register */
    uint8_t written[AA_MAX_AMPS][SS_RB2_REGS]; /* the last byte the executed plans sent (MODIFY: the merged byte) */
    uint32_t written_mask[AA_MAX_AMPS];   /* bit i: regs[i] written since SsPrepare */
    uint32_t diag_reads, diag_fail;       /* extra reads done / failed */
    struct ss_amp_rb2_slot slot[SS_RB2_SLOTS];
};

struct ss_ctx {
    struct sp_ctx prot;
    struct aa_spk_model model;
    const struct aa_amp_ops *amp;
    uint32_t amp_count;
    struct aa_amp_cfg cfg[AA_MAX_AMPS];
    int32_t user_gain_cdb;
    uint32_t active_seq;           /* sense block sequence number at the last AMP_ACTIVE */
    uint8_t active_seq_valid;
    uint32_t held_dvc;             /* value the amps hold (0xffffffff unknown) */
    uint32_t planned_dvc;          /* value of the AMP_DVC plan in flight */
    uint64_t time_base;            /* 100 ns time up to which TIME has been applied */
    /* m1n1's SDZ guard page (speaker_sdz_page.h).  Survives SsPrepare: its counts, its hard latch
     * and its 10 ms low time belong to the device, not to one PrepareHardware. */
    struct sdzp page;
    struct sdzp_res sdz_release;   /* outcome of the last RELEASE request (SsSdzRequest) */
    struct sdzp_res sdz_renew;     /* outcome of the last RENEW request */
    uint8_t sdz_fresh;             /* bit 0: sdz_release, bit 1: sdz_renew not yet consumed by SsActionDone */
    struct ag_gate gate;           /* amp-write gate state (SsAmpGate) */
    struct ss_amp_rb rb;           /* C3: the stream-path amp read-back receipt (SsReadBack*) */
    uint8_t lat_seen[AA_MAX_AMPS][2]; /* LAT0/LAT1 bits seen by any read since SsPrepare (reading clears them) */
    uint64_t rb_last;              /* clock of the last read-back (100 ns; the 1 Hz bound) */
    uint32_t sense_refused;        /* sense blocks refused (capture_start in the future, F10) */
    uint64_t sdz_grace_until;      /* F7: SDZ may still be high until this time (the model's lease ran out) */
    uint64_t sdz_lease_end;        /* the model's end of the last granted RELEASE / RENEW (F7(i)) */
    /* sense connected to the protection model (SsSenseFeed) */
    uint32_t feed_gen;             /* generation and sequence of the last block fed (feed_any 0: none) */
    uint32_t feed_seq;
    uint8_t feed_any;
    uint8_t prev_judge;            /* the previous block was played over completely: its level can be judged */
    uint32_t prev_uv[AA_MAX_AMPS]; /* its measured V, microvolt RMS */
    uint32_t prev_dvc;             /* the volume register held over all of it */
    uint64_t dvc_since;            /* since when held_dvc holds */
    uint32_t sense_hold;           /* clean blocks still to come before evidence counts again */
    uint32_t sense_doubts;         /* blocks that locked the volume */
    uint32_t sense_implausible;    /* of these, blocks whose data contradict the playback */
    uint32_t sense_strikes;        /* implausible blocks not yet forgiven */
    uint32_t sense_clean;          /* clean blocks since the last strike */
    uint32_t sense_last_why;       /* enum ss_feed_why of the last doubt */
    uint32_t sense_fed;            /* blocks fed */
    uint32_t sense_why[10];        /* doubts by enum ss_feed_why */
};

/*
 * PrepareHardware.  `enabled` = build flag and INF switch.  Initialises the
 * protection context from the machine table and submits the model's
 * PREPARE_HW (arg: enabled, parameters valid).  Returns the model's verdict
 * (0 accepted).
 */
int SsPrepare(struct ss_ctx *ss, const struct aa_machine *m, int enabled, int cold_boot, uint64_t now);

/* I2C plan for a model action (AMP_DVC / AMP_ACTIVE / AMP_SHUTDOWN).  -1: no
 * plan can be built (e.g. SpAmpDvcReg says FAULT for an open request): report the
 * action failed. */
int SsAmpPlan(struct ss_ctx *ss, struct aa_spk_act a, struct aa_plan *plan);
/* Bring-up of amp `amp` after m1n1 granted SDZ (reset + link config; no volume write). */
int SsAmpInitPlan(const struct ss_ctx *ss, uint32_t amp, struct aa_plan *plan);
/*
 * The amp-write gate (SPEAKER_STAGE3.md 4.8): the one function every amplifier register write of
 * the driver passes before it may reach an amp.  `out` = the plan with every op on the write list
 * and the volume/gain fields clamped to the protection limit (SsAmpLimits); -1 (out empty) when
 * any op is refused - nothing of that plan may be written.
 */
int SsAmpGate(struct ss_ctx *ss, const struct aa_plan *in, struct aa_plan *out);

/* An amp I2C bus (P1).  0 = the transfer completed (every byte acknowledged); anything else = NAK,
 * no acknowledge within the timeout, or a bus error. */
struct ss_amp_bus {
    int (*read)(void *ctx, uint32_t amp, uint32_t reg, uint32_t *value);
    int (*write)(void *ctx, uint32_t amp, uint32_t reg, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t us); /* may return early: the executor measures (F-A1) */
    uint64_t (*now_us)(void *ctx);            /* monotonic microseconds; NULL: no wait can be proven */
    void *ctx;
};
#define SS_WAIT_TRIES 8u /* delay_us calls per delay op before the wait counts as failed */
#define SS_AMP_OK 0
#define SS_AMP_IO (-1)      /* a transfer failed (or no bus): the action failed, the model's fault path */
#define SS_AMP_REFUSED (-2) /* the gate refused the plan: nothing was written */
/*
 * The only amp executor: SsAmpGate, then the gated copy op by op (MODIFY = read, then write), each
 * transfer reported to the gate (AgDone: "volume written" = completed transfer); stops at the
 * first failed transfer.  A failure is reported to the model as a failed action, which for a
 * lowering write (AMP_DVC, AMP_SHUTDOWN) latches FAULT and drops SDZ through the page next.
 */
int SsAmpExecute(struct ss_ctx *ss, const struct ss_amp_bus *bus, const struct aa_plan *plan);
/* F-A2: the amp buses may be touched: m1n1 holds a grant for this driver on an attached page.  m1n1
 * grants a RELEASE only after its amp-bus power action ran cleanly (D6), so a grant is the fact that
 * the amp controllers are powered.  SsAmpExecute and SsAmpRead call no adapter function without it
 * (SS_AMP_IO); the glue brings the amp controller up inside the adapter, after this fact. */
int SsAmpBusPowered(const struct ss_ctx *ss);
/* C3: the read-back hooks of the glue's drain (before an action: the latched baseline before AMP_ACTIVE and
 * the stop read before AMP_SHUTDOWN; after AMP_ACTIVE: the registers) and of the protection timer (at most
 * SS_RB_PERIOD apart while ACTIVE).  A named latched fault, any latched bit read after ACTIVE (the read before it
 * cleared the older ones), a volume louder than held or a gain other than the programmed one (SS_RB_LEVEL) is a
 * protection fault (SpAmpFault + PROT_FAULT); a failed read is a fault too, or SDZ_LOST when m1n1 revoked the
 * grant meanwhile.  1 = the model changed (the caller re-plans / drains); the receipt is ss->rb. */
int SsReadBackBefore(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now);
/* Run-order change (after EXP2774): called before an action executes; for FSM_START with SDZ held (the amp init and
 * the floor write after the release done), the 32-register SpkAmpRcpt v2 snapshot into the PRE_ACTIVE slot, before
 * the DMA starts.  1 when it read, 0 otherwise; never a decision. */
int SsReadBackInit(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now);
int SsReadBackAfter(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct aa_spk_act a, uint64_t now);
int SsReadBackTick(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint64_t now);
/* A listed amp register read (the gate's read list): SS_AMP_OK with *value, SS_AMP_REFUSED (not
 * listed, or before the power-up delay), SS_AMP_IO (no bus, failed transfer, RX empty). */
int SsAmpRead(struct ss_ctx *ss, const struct ss_amp_bus *bus, uint32_t amp, uint32_t reg, uint32_t *value);
/*
 * B3 "prepare without run" (SPEAKER_SHEETS B3 = S1; flag build, registry switch, speaker model OFF so
 * nothing else drives SDZ or the amps): RELEASE (250 ms lease) -> per amp the init plan (2 ms power-up,
 * reset, whole-byte writes, shutdown) and the floor volume -> read back PAGE, PLAY_CFG2, PWR_CTRL ->
 * with `pulse`: the SDZ-pulse sub-step (one harmless listed write, PLAY_CFG2 = 0xc9 mute; DROP; wait
 * the low time; re-grant; 2 ms; read PLAY_CFG2 back: 0xc9 kept or 0x00 reset by the pulse) ->
 * SHUTDOWN -> DROP.  Never ACTIVE.  Every amp access goes through the gate.  0 = done; -1 with the
 * step and the cause in the receipt (SDZ dropped whenever it was granted).
 */
#define SS_B3_RCPT_VERSION 1u
enum ss_b3_step {
    SS_B3_STEP_NONE = 0, SS_B3_STEP_RELEASE = 1, SS_B3_STEP_INIT = 2, SS_B3_STEP_FLOOR = 3,
    SS_B3_STEP_READBACK = 4, SS_B3_STEP_PULSE = 5, SS_B3_STEP_REGRANT = 6, SS_B3_STEP_SHUTDOWN = 7,
    SS_B3_STEP_DROP = 8, SS_B3_STEP_DONE = 9
};
enum ss_b3_result { SS_B3_OK = 0, SS_B3_NOT_ALLOWED = 1, SS_B3_REFUSED = 2, SS_B3_IO = 3, SS_B3_GATE = 4 };
struct ss_b3_rcpt {
    uint32_t version;
    uint32_t stage;                 /* AA_SPK_STAGE_ID of the build */
    uint32_t step, result;          /* step reached (failed at), enum ss_b3_result */
    uint32_t release, release_reason; /* page class / reason of the RELEASE */
    uint32_t regrant, regrant_reason; /* the same for the pulse's re-grant */
    uint32_t grants, drops, drops_failed;
    uint32_t readback[AA_MAX_AMPS][3];  /* roles PAGE, DVC, MODE after init + floor (0xffffffff: not read) */
    uint32_t pulse_written;             /* volume value written before the pulse (dvc_max_atten) */
    uint32_t pulse_readback[AA_MAX_AMPS]; /* the volume register after the re-grant */
    uint32_t gate_refused_plans, gate_io_failed;
};
int SsB3Prepare(struct ss_ctx *ss, const struct ss_amp_bus *bus, int pulse, struct ss_b3_rcpt *r);
#ifdef AA_SPK_GUARD_TEST
/*
 * Guard checkpoints 2 and 3 (SPEAKER_GUARD_DEEP_IDLE.md section 6), test package only (/p:AaSpkGuardTest=true),
 * never with a ceiling above the silent one.
 * SsLeaseTest (speaker model OFF, no stream): RELEASE with a 250 ms lease -> per amp the init plan and the floor ->
 *   no page access and no renewal for SS_GT_SILENT_US -> one look at the page.  Pass: m1n1 holds SDZ low, reason
 *   EXPIRED.  The look itself would also end an expired lease, so WHEN the pin went low is read from m1n1's own
 *   report (transition times), never from this receipt.  Never ACTIVE.  Ends with SDZ low in every case.
 * SsClockTest (a running silent stream with the endpoint muted): the amps' latched bits and mode, the speaker
 *   clock off for SS_GT_STOP_US, the same registers, the clock on again (always tried), twice the same registers.
 *   A measurement: SS_GT_OK = the sequence ran; the samples are the answer.  set() returns 0 when done.
 *   A fault the reference names in any sample is a protection fault (SsAmpLatched): AMP_FAULT, clock on, amps off.
 */
#if !defined(AA_SPK_STAGE_SILENT)
#error "AA_SPK_GUARD_TEST needs the silent stage"
#endif
#define SS_GT_RCPT_VERSION 2u /* 2: lost_looks, AMP_FAULT, LOOK_LOST */
#define SS_GT_LOOKS 2u         /* looks at the page after the silence; the protocol latches HARD above SDZP_LOST_CAP */
#define SS_GT_SILENT_US 400000u
#define SS_GT_STOP_US 20000u
#define SS_GT_LEASE 2u /* checkpoint 2 */
#define SS_GT_CLOCK 3u /* checkpoint 3 */
enum ss_gt_result {
    SS_GT_OK = 0, SS_GT_NOT_ALLOWED = 1, SS_GT_REFUSED = 2, SS_GT_IO = 3, SS_GT_GATE = 4, SS_GT_ARMED = 5,
    SS_GT_NOT_EXPIRED = 6, SS_GT_OTHER_REASON = 7, SS_GT_AMP_FAULT = 8, SS_GT_LOOK_LOST = 9
};
enum ss_gt_sample { SS_GT_BEFORE = 0, SS_GT_STOPPED = 1, SS_GT_RESTARTED = 2, SS_GT_SETTLED = 3, SS_GT_SAMPLES = 4 };
struct ss_gt_rcpt {
    uint32_t version, stage, which, result;
    uint32_t release, release_reason;          /* checkpoint 2: page class / reason of the RELEASE */
    uint32_t dvc[AA_MAX_AMPS];                 /* the volume code read back before the test (0xffffffff: not read) */
    uint32_t setup_us;                         /* checkpoint 2: grant to the start of the silence */
    uint32_t silent_us;                        /* checkpoint 2: measured time without a page access */
    uint32_t end_low, end_reason;              /* checkpoint 2: SDZ held low by m1n1, and why */
    uint32_t stopped_us, restored;             /* checkpoint 3: clock off time; 1 = the clock is on again */
    uint32_t sample[SS_GT_SAMPLES][AA_MAX_AMPS][3]; /* checkpoint 3: LAT0, LAT1, MODE (0xffffffff: not read) */
    uint32_t lost_looks;                       /* checkpoint 2: looks at the page that got no answer */
};
int SsLeaseTest(struct ss_ctx *ss, const struct ss_amp_bus *bus, struct ss_gt_rcpt *r);
int SsClockTestReady(const struct ss_ctx *ss);
int SsClockTest(struct ss_ctx *ss, const struct ss_amp_bus *bus, int (*set)(void *ctx, int on), void *ctx,
                struct ss_gt_rcpt *r);
void SsGuardTestReset(struct ss_gt_rcpt *r, uint32_t which, uint32_t result);
#endif /* AA_SPK_GUARD_TEST */
/* F7: link bring-up (FSM_PREPARE / FSM_START / SENSE_START) allowed: not while FAULT is latched, and
 * not within SS_SDZ_DROP_BOUND_MS after the model's lease belief ran out on its own. */
int SsLinkAllowed(const struct ss_ctx *ss, uint64_t now);
/* SdzGuardRcpt: SdzpReceipt plus the gate's counters and the clock sample (NULL: not sampled). */
void SsReceipt(const struct ss_ctx *ss, const struct sdzp_probe *probe, const struct sdzp_clock *clk,
               struct sdzp_rcpt *r);
/* The protection model's limit now: the least digital-volume attenuation allowed
 * (SpAmpDvcReg at 0 dB; the lock floor when LOCKED or FAULT) and the amp gain the protection model
 * was computed for (capped by the machine and the part; 0 without parameters). */
struct ag_limits SsAmpLimits(const struct ss_ctx *ss);
/*
 * After the glue executed the model's action: protection bookkeeping, then AaSpkDone, then the
 * page outcome of a failed SDZ_RELEASE / SDZ_RENEW (the class table of speaker_sdz_page.h):
 *   - RENEW read back a state in which m1n1 holds SDZ low (REVOKE, RETRY, HARD with the page
 *     read): AA_SE_SDZ_LOST - the amps are unpowered, no amp write follows, the evidence is gone
 *     (the model is locked); the protocol already DROPped the page;
 *   - FAULT (generation changed under the lease): SpAmpFault + AA_SE_PROT_FAULT - latched until
 *     the next PrepareHardware, SDZ_LOW next;
 *   - RETRY / REVOKE: SsSdzRetryEvent delivers AA_SE_SDZ_RETRY after the backoff, then the normal
 *     ramp runs again (RELEASE, floor first);
 *   - HARD: nothing more this device lifetime (the page refuses locally).
 */
void SsActionDone(struct ss_ctx *ss, struct aa_spk_act a, int ok, uint64_t now, uint32_t sense_seq);
/* The model's SDZ request on the guard page (ctrl SDZP_CTRL_DROP / RELEASE / RENEW); 0 = done.
 * lease_end: SsLeaseEnd of the action (RELEASE / RENEW; ignored for DROP).  F-B1: the page layer turns
 * it into milliseconds with the clock read right before the CTRL write and gives a grant back that
 * landed too late (SdzpReleaseBy / SdzpRenewBy). */
int SsSdzRequest(struct ss_ctx *ss, uint32_t ctrl, uint64_t lease_end);
/* The model's own end of the lease an SDZ_RELEASE / SDZ_RENEW asks for: time_base + units periods
 * (clock units); 0 for any other action. */
uint64_t SsLeaseEnd(const struct ss_ctx *ss, struct aa_spk_act a);
/* AA_SE_SDZ_RETRY when a RETRY/REVOKE outcome's time has come and the model waits for it, else
 * SS_NO_EVENT.  The glue submits it from the protection timer. */
struct aa_spk_ev SsSdzRetryEvent(struct ss_ctx *ss);
/* SDZ_RENEW / SDZ_RELEASE: the lease to request from m1n1, in milliseconds: the time left to the
 * model's own expiry (time_base + units periods), rounded down, never a modulo (D10); 0 when
 * nothing is left (the command is then not sent). */
uint32_t SsLeaseMs(const struct ss_ctx *ss, struct aa_spk_act a, uint64_t now);

/* Apply the timer periods elapsed since the last call as the model's TIME (before any event). */
uint32_t SsElapse(struct ss_ctx *ss, uint64_t now);
/*
 * One block from the feed (AA_SPK_SENSE_EVIDENCE builds; the speaker lock held).  It is judged first, then fed through
 * SsSenseBlock.  Any doubt locks the volume at once (SpDoubt, SENSE_LOCKED), restarts the thermal model from the worst
 * case and asks for SS_FEED_HOLD clean blocks before evidence opens the volume again.  An implausible block is also a
 * strike; the third one not forgiven (SS_FEED_FORGIVE clean blocks forgive one) latches FAULT until the device restarts.
 * Judged only while the amps were ACTIVE over the whole block:
 *   STUCK  a channel that does not move at all (the hardware has a noise floor of 7..10 LSB, EXP2780);
 *   RAIL   more than SS_FEED_RAILS samples at full scale: the power would be underestimated;
 *   RATIO  V / I outside 0.6 .. 3 times the nominal impedance, V at least SS_FEED_RATIO_UV;
 *   LOW / HIGH  the measured V more than 6 dB away from what was sent (render level x volume x amp gain).
 * The limits are provisional: EXP2780 measured the noise, the level and the impedance wait for sheet S-SENSE v2.
 */
enum ss_feed_why {
    SS_FEED_OK = 0, SS_FEED_GAP = 1, SS_FEED_TIME = 2, SS_FEED_BAD = 3, SS_FEED_STUCK = 4, SS_FEED_RAIL = 5,
    SS_FEED_RATIO = 6, SS_FEED_LOW = 7, SS_FEED_HIGH = 8
};
#define SS_FEED_HOLD 20u        /* 1 s */
#define SS_FEED_STRIKES 3u
#define SS_FEED_FORGIVE 12000u  /* 10 min */
#define SS_FEED_RAILS 4u
#define SS_FEED_RATIO_UV 28000u /* 65 LSB */
#define SS_FEED_LEVEL_UV 40000u /* a level below this is not judged */
#define SS_FEED_NOISE_UV 20000u
#ifdef AA_SPK_SENSE_EVIDENCE
struct aa_spk_ev SsSenseFeed(struct ss_ctx *ss, const struct aa_feed_block *b, uint64_t now);

/* SpkFeedRcpt v1 (counts only, no decision reads it): 24 x u32 */
struct ss_feed_rcpt {
    uint32_t version, bytes, stage_id;
    uint32_t fed, doubts, implausible, strikes, last_why;
    uint32_t why[10];
    uint32_t dropped, gaps, hold;
    uint32_t prot_state, prot_fault, held_dvc;
};
void SsFeedReceipt(const struct ss_ctx *ss, const struct aa_feed *f, struct ss_feed_rcpt *r);
#endif

/* One V/I block (sequence number and capture start time from the sense DMA). */
struct aa_spk_ev SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate,
                              uint64_t now, uint32_t seq, uint64_t capture_start);
/* Protection watchdog tick (mirror only; the glue submits AA_SE_TICK itself). */
struct aa_spk_ev SsTick(struct ss_ctx *ss, uint64_t now);
/* LIMIT_CHANGED if the held register is no longer SpAmpDvcReg(user) while open. */
struct aa_spk_ev SsLimitEvent(const struct ss_ctx *ss);
/* User level (centi-dB, <= 0). */
struct aa_spk_ev SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb);
/* Latched amp fault read back (OCE/OTE/brownout). */
struct aa_spk_ev SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1);

#ifdef __cplusplus
}
#endif
