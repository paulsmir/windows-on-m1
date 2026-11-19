/*
 * Amp-write gate (SPEAKER_STAGE3.md 4.8, condition 1 before B4; D8): every amplifier register access
 * of AppleAudio passes this gate (through the supervisor's SsAmpExecute / SsAmpRead) before it can
 * reach an amplifier.  Pure, host-tested; a named review item.  Part-independent: the write list,
 * the read list, the power modes and the volume range come from the amplifier backend the machine
 * selects (struct aa_amp_ops, apple_audio_amp.h); the amp count and the gain cap from the machine table.
 *
 *   - An explicit write list (aa_amp_ops.rules): register, op kind, mask and the allowed value or
 *     field range, derived from the backend's plans and nothing else.  Any other op - another
 *     register, kind or mask, a value with bits outside the mask or outside the range, an amp index
 *     beyond the machine's, a non-amp block, a delay over 10 ms - is refused and counted, and the
 *     whole plan with it.
 *   - Full bytes (F4): registers whose reset default is known are written as whole bytes; the
 *     read-modify-writes left are judged on the whole resulting byte (AgModify): bits outside the
 *     field must be in the rule's declared `keep` set (format bits, no level), and a failed read is a
 *     failed transfer (M12).
 *   - Listed reads only (AgRead, aa_amp_ops.reads).
 *   - Volume and gain (D8): independent of the protection model and of any runtime state, the
 *     compile-time stage ceiling (speaker_stage.h) bounds both:
 *       the volume (AG_DVC) at least max(the limit passed in, the ceiling's code for this backend)
 *         and at most dvc_max_atten: a louder value is raised (counted), a higher one refused;
 *       the gain (AG_GAIN) at most min(the limit passed in, the machine's gain cap): a higher one is
 *         lowered (counted).
 *   - ACTIVE (D8 / F5): refused for an amp unless, since its last software reset or power loss, a
 *     gain write and a volume write both completed (acknowledged transfers, reported by AgDone).
 *   - Power-up (F6) and reset settle (F-A1): after SDZ low (and at start) no amp transfer, and after a
 *     software reset no transfer to that amp, before a wait of at least AG_POWERUP_DELAY_US (Linux
 *     tas2770: 1-2 ms after SDZ high and after the reset).  In the plan a delay op of that length must
 *     come first (AgPlan); at execution the wait counts only as the bus clock measured it (AgWaited),
 *     and every transfer is checked again right before it goes out (AgLive).
 */
#pragma once

#include "apple_audio_hw.h"
#include "apple_audio_amp.h"
#include "apple_audio_machine.h" /* AA_MAX_AMPS */
#include "speaker_stage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AG_MAX_DELAY_US 10000u
#define AG_POWERUP_DELAY_US 2000u

/* enum ag_check and struct ag_rule: apple_audio_amp.h (the backend's write list). */

/* Refusal kinds (counted). */
enum ag_refusal {
    AG_R_NOT_LISTED = 0,  /* register, kind or mask not on the list (writes and reads) */
    AG_R_VALUE = 1,       /* value outside the rule (or a read-back byte outside `keep`) */
    AG_R_UNIT = 2,        /* amp index beyond the machine's amps */
    AG_R_OP = 3,          /* not an amp write/modify/delay (other block, long delay) */
    AG_R_ACTIVE = 4,      /* ACTIVE without a completed gain and volume write since reset */
    AG_R_POWERUP = 5,     /* a transfer before the measured power-up (or post-reset) wait */
    AG_R_COUNT = 6
};

struct ag_limits {
    uint32_t dvc_min;   /* least attenuation allowed now (the backend's volume code) */
    uint32_t gain_max;  /* largest gain step allowed */
};

struct ag_gate {
    const struct aa_amp_ops *amp;      /* the backend: write and read lists, modes, volume range */
    uint32_t amp_count;
    uint32_t gain_cap;                 /* the machine table's amp_gain_cap_step */
    uint32_t ceiling_dvc;              /* the stage ceiling as this backend's volume code */
    uint8_t dvc_written[AA_MAX_AMPS];  /* volume transfer completed since reset / power-up */
    uint8_t gain_written[AA_MAX_AMPS]; /* gain transfer completed since reset / power-up */
    uint8_t powerup_due;               /* no transfer until a measured wait >= AG_POWERUP_DELAY_US (AgWaited) */
    uint8_t settle_due[AA_MAX_AMPS];   /* after a reset of that amp: no transfer to it until such a wait */
    uint32_t ops, plans, clamped, refused_plans;
    uint32_t io_failed;    /* transfers that failed or were not acknowledged (AgDone) */
    uint32_t reads;        /* listed reads passed */
    uint32_t refused[AG_R_COUNT];
    uint32_t last_refused; /* [7:0] reg, [15:8] unit, [23:16] kind, [31:24] enum ag_refusal */
};

/* amp NULL or amp_count 0: every op refused.  gain_cap: the machine table's amp_gain_cap_step. */
void AgInit(struct ag_gate *g, const struct aa_amp_ops *amp, uint32_t amp_count, uint32_t gain_cap);
/* The stage ceiling (speaker_stage.h) as `amp`'s volume code (0 when amp is NULL: callers check amp). */
uint32_t AgCeilingDvc(const struct aa_amp_ops *amp);
/* SDZ low, or a new grant: every amp is at its power-up defaults; the power-up delay is due. */
void AgPowerLost(struct ag_gate *g);
/* One op, in place: 0 passed, 1 clamped (value rewritten), -1 refused (counted).  Checks only. */
int AgOp(struct ag_gate *g, const struct ag_limits *lim, struct aa_op *op);
/* A whole amp plan: `out` = the gated copy (clamps applied) and 0, or -1 with `out` empty when any
 * op is refused (nothing of the plan may be written).  Checks only: ACTIVE after a gain and volume
 * write in the same plan is judged as if the earlier ops complete; the state moves only through
 * AgDone. */
int AgPlan(struct ag_gate *g, const struct ag_limits *lim, const struct aa_plan *in, struct aa_plan *out);
/* A gated MODIFY op and the byte read back twice (old, again): *full = the whole byte to write, judged
 * (0), or -1: a byte above 0xff, a bit outside the field and the declared keep set, or a kept bit that
 * differs between the two reads (F-C1: an unstable or misdirected read is not written back). */
int AgModify(struct ag_gate *g, const struct aa_op *op, uint32_t old, uint32_t again, uint32_t *full);
/* A read of register `reg` of amp `unit`: 0 allowed (listed), -1 refused (counted). */
int AgRead(struct ag_gate *g, uint32_t unit, uint32_t reg);
/* The executor attempted gated transfer `op`; acked = the transfer completed (every byte acknowledged).
 * A delay op passed here proves nothing (only AgWaited does). */
void AgDone(struct ag_gate *g, const struct aa_op *op, int acked);
/* F-A1: the executor ran delay op `op` and the bus clock measured `elapsed_us` from before the wait to
 * after it.  A measured wait >= AG_POWERUP_DELAY_US clears the power-up and every reset settle; a
 * shorter one clears nothing, whatever the op asked for. */
void AgWaited(struct ag_gate *g, const struct aa_op *op, uint64_t elapsed_us);
/* F-A1: at execution, right before transfer `op` (write, modify or read) goes to the bus: 0 allowed,
 * -1 refused (AG_R_POWERUP counted) while the power-up or that amp's reset settle is not proven. */
int AgLive(struct ag_gate *g, const struct aa_op *op);

#ifdef __cplusplus
}
#endif
