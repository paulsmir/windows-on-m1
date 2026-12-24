/*
 * Speaker amplifier backend contract (review track A item 6, portability).
 *
 * Common code (the amp-write gate, the speaker supervisor, the protection model) speaks only of what
 * this header names: register roles, power modes, a write list and a read list, plan builders and a
 * latched-fault decode.  Each amplifier part provides one `struct aa_amp_ops` in
 * apple_audio_codecs.c; the machine table selects it (aa_amp_desc.kind -> AaAmpOps).  Machine facts
 * (amp count, gain cap, TDM slots, buses) come from the machine table, never from here.
 *
 * Macros, enums and structs only (kernel and host builds).
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Write-list value checks (the gate's Judge). */
enum ag_check {
    AG_EXACT = 0,      /* value == a */
    AG_ONE_OF = 1,     /* value == a or value == b */
    AG_MODE = 2,       /* a power mode of the backend (mode[]), whole byte (sense powered) */
    AG_GAIN = 3,       /* amp gain field <= min(the gain limit, the machine cap): a higher value is lowered */
    AG_DVC = 4,        /* volume >= max(the limit, the stage ceiling), <= dvc_max_atten: a lower value is raised */
    AG_SLOT_PAIR = 5,  /* (s << 4) | s, s <= 15 */
    AG_SENSE_SLOT = 6, /* enable bit 0x40 set, the slot in the 6-bit field below it */
    AG_RESET = 7       /* software reset (value == a): volume and gain back at the part's defaults */
};

struct ag_rule {
    uint8_t reg;
    uint8_t kind;   /* AA_OP_WRITE / AA_OP_MODIFY */
    uint8_t mask;
    uint8_t check;  /* enum ag_check */
    uint8_t a, b;
    uint8_t keep;   /* MODIFY: bits outside `mask` that may carry the value read back */
};

/* One amplifier on a speaker link, as its init plan needs it (filled from the machine table). */
struct aa_amp_cfg {
    uint8_t rx_slot;      /* audio slot this amp plays */
    uint8_t vsense_slot;  /* 8-bit TX slot units */
    uint8_t isense_slot;
    uint8_t gain_step;    /* requested amp gain step (clamped to cap) */
    uint8_t gain_cap;     /* machine cap */
    uint32_t sample_rate;
};

/* Registers common code reads by role (B3 read-back, latched faults). */
enum aa_amp_reg_role {
    AA_AMP_REG_PAGE = 0,
    AA_AMP_REG_MODE = 1,  /* the power-mode register */
    AA_AMP_REG_DVC = 2,   /* the digital-volume register */
    AA_AMP_REG_LAT0 = 3,  /* latched faults, first and second register */
    AA_AMP_REG_LAT1 = 4,
    AA_AMP_REG_GAIN = 5,  /* the amp gain register */
    AA_AMP_REG_COUNT = 6
};

enum aa_amp_mode { AA_AMP_MODE_ACTIVE = 0, AA_AMP_MODE_MUTE = 1, AA_AMP_MODE_SHUTDOWN = 2, AA_AMP_MODE_COUNT = 3 };

struct aa_amp_ops {
    uint32_t dvc_lock_floor;                       /* volume register value that means "locked" */
    uint32_t dvc_max_atten;                        /* the most attenuating volume value (mute) */
    uint32_t gain_field_max;                       /* largest value the gain register's field can hold */
    uint32_t (*dvc_reg_for_cdb)(int32_t gain_cdb); /* rounds toward attenuation */
    uint32_t (*amp_gain_reg)(uint32_t requested_step, uint32_t cap_step);
    uint8_t mode[AA_AMP_MODE_COUNT];               /* whole mode-register byte per mode */
    uint8_t reg[AA_AMP_REG_COUNT];                 /* enum aa_amp_reg_role -> register */
    const struct ag_rule *rules;                   /* the write list */
    uint32_t rule_count;
    const uint8_t *reads;                          /* the read list */
    uint32_t read_count;
    int (*plan_init)(const struct aa_amp_cfg *cfg, uint8_t amp, struct aa_plan *plan);
    int (*plan_mode)(uint8_t amp, uint32_t mode_value, struct aa_plan *plan);
    int (*plan_dvc)(uint8_t amp, uint32_t reg, struct aa_plan *plan);
    int (*latched_fault)(uint8_t lat0, uint8_t lat1);
    /* for the sense plausibility check */
    int32_t (*cdb_for_dvc)(uint32_t reg);          /* centi-dB of a volume register value (<= 0) */
    uint32_t (*full_scale_mv)(uint32_t gain_step); /* RMS output of a full-scale sine at 0 dB volume, 0 = unknown */
};

#ifdef __cplusplus
}
#endif
