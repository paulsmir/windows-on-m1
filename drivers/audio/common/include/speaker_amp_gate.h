/*
 * Amp-write gate (SPEAKER_STAGE3.md 4.8, condition 1 before B4; D8): every TAS2770-family register
 * access of AppleAudio passes this gate (through the supervisor's SsAmpExecute / SsAmpRead) before
 * it can reach an amplifier.  Pure, host-tested; a named review item.
 *
 *   - An explicit write list (AgWriteList): register, op kind, mask and the allowed value or field
 *     range, derived from the TAS2770 plans the driver uses (Tas2770PlanInit / PlanMode / PlanDvc)
 *     and nothing else.  Any other op - another register, kind or mask, a value with bits outside
 *     the mask or outside the range, an amp index beyond the machine's, a non-amp block, a delay
 *     over 10 ms - is refused and counted, and the whole plan with it.
 *   - Full bytes (F4): registers whose reset default is known (Linux tas2770 reg_defaults) are
 *     written as whole bytes; the read-modify-writes left (TDM_CFG0/4/5/6, defaults not in the
 *     reference) are judged on the whole resulting byte (AgModify): bits outside the field must be
 *     in the rule's declared `keep` set (TDM format bits, no level), and a failed read is a failed
 *     transfer (M12).
 *   - Listed reads only (AgRead): the read-back registers.
 *   - Volume and gain (D8): independent of the protection model and of any runtime state, the
 *     compile-time stage ceiling (speaker_stage.h) bounds both:
 *       PLAY_CFG2 (attenuation 0.5 dB/step) at least max(the limit passed in, the stage ceiling
 *         AA_SPK_STAGE_CEILING_DVC) and at most TAS2770_DVC_MAX_ATTEN: a lower value is raised
 *         (counted), a higher one refused;
 *       PLAY_CFG0 (gain 11 dBV + 0.5 dB/step) at most min(the limit passed in,
 *         AA_SPK_STAGE_GAIN_CAP_STEP): a higher one is lowered (counted).
 *   - ACTIVE (D8 / F5): refused for an amp unless, since its last software reset or power loss, a
 *     gain write and a volume write both completed (acknowledged transfers, reported by AgDone).
 *   - Power-up (F6): after SDZ low (and at start) no amp transfer before a delay op of at least
 *     AG_POWERUP_DELAY_US has run (Linux tas2770: 1-2 ms after SDZ high).
 */
#pragma once

#include "apple_audio_hw.h"
#include "speaker_stage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AG_MAX_AMPS 2u
#define AG_MAX_DELAY_US 10000u
#define AG_POWERUP_DELAY_US 2000u

enum ag_check {
    AG_EXACT = 0,      /* value == a */
    AG_ONE_OF = 1,     /* value == a or value == b */
    AG_MODE = 2,       /* PWR_CTRL = ACTIVE 0 / MUTE 1 / SHUTDOWN 2, whole byte (sense powered) */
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
    uint8_t keep;   /* MODIFY: bits outside `mask` that may carry the value read back */
};

/* Refusal kinds (counted). */
enum ag_refusal {
    AG_R_NOT_LISTED = 0,  /* register, kind or mask not on the list (writes and reads) */
    AG_R_VALUE = 1,       /* value outside the rule (or a read-back byte outside `keep`) */
    AG_R_UNIT = 2,        /* amp index beyond the machine's amps */
    AG_R_OP = 3,          /* not an amp write/modify/delay (other block, long delay) */
    AG_R_ACTIVE = 4,      /* ACTIVE without a completed gain and volume write since reset */
    AG_R_POWERUP = 5,     /* a transfer before the power-up delay after SDZ low */
    AG_R_COUNT = 6
};

struct ag_limits {
    uint32_t dvc_min;   /* least attenuation allowed now (PLAY_CFG2 value) */
    uint32_t gain_max;  /* largest PLAY_CFG0 gain step allowed */
};

struct ag_gate {
    uint32_t amp_count;
    uint8_t dvc_written[AG_MAX_AMPS];  /* PLAY_CFG2 transfer completed since reset / power-up */
    uint8_t gain_written[AG_MAX_AMPS]; /* PLAY_CFG0 transfer completed since reset / power-up */
    uint8_t powerup_due;               /* no transfer until a delay >= AG_POWERUP_DELAY_US ran */
    uint32_t ops, plans, clamped, refused_plans;
    uint32_t io_failed;    /* transfers that failed or were not acknowledged (AgDone) */
    uint32_t reads;        /* listed reads passed */
    uint32_t refused[AG_R_COUNT];
    uint32_t last_refused; /* [7:0] reg, [15:8] unit, [23:16] kind, [31:24] enum ag_refusal */
};

const struct ag_rule *AgWriteList(uint32_t *count);
/* The registers AgRead allows. */
const uint8_t *AgReadList(uint32_t *count);
void AgInit(struct ag_gate *g, uint32_t amp_count);
/* SDZ low, or a new grant: every amp is at its power-up defaults; the power-up delay is due. */
void AgPowerLost(struct ag_gate *g);
/* One op, in place: 0 passed, 1 clamped (value rewritten), -1 refused (counted).  Checks only. */
int AgOp(struct ag_gate *g, const struct ag_limits *lim, struct aa_op *op);
/* A whole amp plan: `out` = the gated copy (clamps applied) and 0, or -1 with `out` empty when any
 * op is refused (nothing of the plan may be written).  Checks only: ACTIVE after a gain and volume
 * write in the same plan is judged as if the earlier ops complete; the state moves only through
 * AgDone. */
int AgPlan(struct ag_gate *g, const struct ag_limits *lim, const struct aa_plan *in, struct aa_plan *out);
/* A gated MODIFY op and the byte read back: *full = the whole byte to write, judged (0), or -1. */
int AgModify(struct ag_gate *g, const struct aa_op *op, uint32_t old, uint32_t *full);
/* A read of register `reg` of amp `unit`: 0 allowed (listed), -1 refused (counted). */
int AgRead(struct ag_gate *g, uint32_t unit, uint32_t reg);
/* The executor attempted gated op `op` (a delay too); acked = the transfer completed (every byte
 * acknowledged) or the delay ran. */
void AgDone(struct ag_gate *g, const struct aa_op *op, int acked);

#ifdef __cplusplus
}
#endif
