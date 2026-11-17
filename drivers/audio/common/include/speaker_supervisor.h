/*
 * Speaker supervisor (stage 3): the executor between the speaker model
 * (apple_audio_spk_model.h, every decision), the protection context
 * (speaker_protection.h, the thermal model) and the amplifier backend (I2C
 * plans).  It decides nothing itself:
 *   - amp plans only for the model's AMP_DVC / AMP_ACTIVE / AMP_SHUTDOWN
 *     actions, plus the amp bring-up right after a granted SDZ_RELEASE;
 *   - the digital-volume register is only ever SpAmpDvcReg(prot, amp,
 *     open ? user : SS_LOCK_CDB) - the floor too comes from SpAmpDvcReg;
 *   - sense blocks and ticks update the protection context and return the
 *     model event that mirrors it (SENSE_FRESH only for a block captured after
 *     the last AMP_ACTIVE);
 *   - SpSense / SpPlayback follow the executed sense and amp actions.
 * Host-tested in closed loop with a register simulator
 * (apple_audio_spk_loop_test.c).
 */
#pragma once

#include "apple_audio_codecs.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_model.h"
#include "speaker_protection.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_MAX_AMPS 2u
#define SS_LOCK_CDB (-10000)       /* user level that SpAmpDvcReg maps to the lock floor */
#define SS_NO_EVENT ((uint8_t)AA_SE_COUNT)

struct ss_ctx {
    struct sp_ctx prot;
    struct aa_spk_model model;
    const struct aa_amp_ops *amp;
    uint32_t amp_count;
    struct tas2770_link_cfg cfg[SS_MAX_AMPS];
    int32_t user_gain_cdb;
    uint32_t active_seq;           /* sense block sequence number at the last AMP_ACTIVE */
    uint8_t active_seq_valid;
};

/*
 * PrepareHardware.  `enabled` = build flag and INF switch.  Initialises the
 * protection context from the machine table and submits the model's
 * PREPARE_HW (arg: enabled, parameters valid).  Returns the model's verdict
 * (0 accepted).
 */
int SsPrepare(struct ss_ctx *ss, const struct aa_machine *m, int enabled, int cold_boot);

/* I2C plan for a model action (AMP_DVC / AMP_ACTIVE / AMP_SHUTDOWN).  -1: no
 * plan can be built (e.g. SpAmpDvcReg says FAULT): report the action failed. */
int SsAmpPlan(struct ss_ctx *ss, struct aa_spk_act a, struct aa_plan *plan);
/* Bring-up of amp `amp` after m1n1 granted SDZ (reset + link config; no volume write). */
int SsAmpInitPlan(const struct ss_ctx *ss, uint32_t amp, struct aa_plan *plan);
/* After the glue executed the model's action: protection bookkeeping, then AaSpkDone. */
void SsActionDone(struct ss_ctx *ss, struct aa_spk_act a, int ok, uint64_t now, uint32_t sense_seq);

/* One V/I block (sequence number `seq` from the sense DMA); returns the model event or SS_NO_EVENT. */
uint8_t SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate,
                     uint64_t now, uint32_t seq);
/* Protection watchdog tick. */
uint8_t SsTick(struct ss_ctx *ss, uint64_t now);
/* User level (centi-dB, <= 0). */
uint8_t SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb);
/* Latched amp fault read back (OCE/OTE/brownout). */
uint8_t SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1);

#ifdef __cplusplus
}
#endif
