/*
 * Amp-write gate (SPEAKER_STAGE3.md 4.8, condition 1 before B4): every TAS2770-family register
 * write of AppleAudio passes AgPlan (through the supervisor's SsAmpGate) before it can reach an
 * amplifier.  Pure, host-tested; a named review item.
 *
 *   - An explicit write list (AgWriteList): register, op kind, mask and the allowed value or
 *     field range, derived from the TAS2770 plans the driver uses (Tas2770PlanInit / PlanMode /
 *     PlanDvc) and nothing else.  Any other op - another register, kind or mask, a value with
 *     bits outside the mask or outside the range, an amp index beyond the machine's, a read, a
 *     non-amp block, a delay over 10 ms - is refused and counted, and the whole plan with it.
 *   - Volume and gain fields are clamped to the protection model's limit:
 *       PLAY_CFG2 (digital volume, attenuation 0.5 dB/step): at least the protection limit's
 *         attenuation = SpAmpDvcReg(prot, amp, 0 dB) (the lock floor when LOCKED or FAULT, the
 *         group limit when PROTECTED); at most TAS2770_DVC_MAX_ATTEN; a lower value is raised to
 *         the limit (counted), a higher one refused;
 *       PLAY_CFG0 [4:0] (amp gain, 11 dBV + 0.5 dB/step): at most the gain the protection model
 *         was computed for (its amp_gain_step), capped by the machine and the part; a higher one
 *         is lowered (counted).
 *   - Backstop for H2: PWR_CTRL ACTIVE is refused for an amp whose digital volume was not written
 *     since its last software reset or power loss.  "Written" means the I2C transfer completed
 *     (architect 2026-11-19): the gate only checks; the executor reports each transfer (AgDone).
 *     An unacknowledged volume write makes the register unknown again; any attempted software
 *     reset (acknowledged or not) does too.
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AG_MAX_AMPS 2u
#define AG_MAX_DELAY_US 10000u

enum ag_check {
    AG_EXACT = 0,      /* value == a */
    AG_ONE_OF = 1,     /* value == a or value == b */
    AG_MODE = 2,       /* PWR_CTRL[1:0] = ACTIVE / MUTE / SHUTDOWN (ACTIVE needs the volume written) */
    AG_GAIN = 3,       /* value <= the gain limit (clamped) */
    AG_DVC = 4,        /* dvc limit <= value <= TAS2770_DVC_MAX_ATTEN (raised to the limit) */
    AG_SLOT_PAIR = 5,  /* (s << 4) | s, s <= 15 */
    AG_SENSE_SLOT = 6  /* 0x40 | s, s <= 63 */
};

struct ag_rule {
    uint8_t reg;
    uint8_t kind;   /* AA_OP_WRITE / AA_OP_MODIFY */
    uint8_t mask;
    uint8_t check;  /* enum ag_check */
    uint8_t a, b;
};

/* Refusal kinds (counted). */
enum ag_refusal {
    AG_R_NOT_LISTED = 0,  /* register, kind or mask not on the list */
    AG_R_VALUE = 1,       /* value outside the rule */
    AG_R_UNIT = 2,        /* amp index beyond the machine's amps */
    AG_R_OP = 3,          /* not an amp write/modify/delay (read, other block, long delay) */
    AG_R_ACTIVE = 4,      /* ACTIVE with the volume not written since reset (H2) */
    AG_R_COUNT = 5
};

struct ag_limits {
    uint32_t dvc_min;   /* least attenuation allowed now (PLAY_CFG2 value) */
    uint32_t gain_max;  /* largest PLAY_CFG0 gain step allowed */
};

struct ag_gate {
    uint32_t amp_count;
    uint8_t dvc_written[AG_MAX_AMPS]; /* PLAY_CFG2 transfer completed since the amp's last reset / power-up */
    uint32_t ops, plans, clamped, refused_plans;
    uint32_t io_failed;    /* transfers that failed or were not acknowledged (AgDone) */
    uint32_t refused[AG_R_COUNT];
    uint32_t last_refused; /* [7:0] reg, [15:8] unit, [23:16] kind, [31:24] enum ag_refusal */
};

const struct ag_rule *AgWriteList(uint32_t *count);
void AgInit(struct ag_gate *g, uint32_t amp_count);
/* SDZ low, or a new grant: every amp is at its power-up defaults. */
void AgPowerLost(struct ag_gate *g);
/* One op, in place: 0 passed, 1 clamped (value rewritten), -1 refused (counted).  Checks only. */
int AgOp(struct ag_gate *g, const struct ag_limits *lim, struct aa_op *op);
/* A whole amp plan: `out` = the gated copy (clamps applied) and 0, or -1 with `out` empty when any
 * op is refused (nothing of the plan may be written).  Checks only: ACTIVE after a volume write in
 * the same plan is judged as if the earlier ops complete; the state moves only through AgDone. */
int AgPlan(struct ag_gate *g, const struct ag_limits *lim, const struct aa_plan *in, struct aa_plan *out);
/* The executor attempted gated op `op`; acked = the transfer completed (every byte acknowledged). */
void AgDone(struct ag_gate *g, const struct aa_op *op, int acked);

#ifdef __cplusplus
}
#endif
