/*
 * Speaker model of AppleAudio: the single owner of every decision that touches
 * the speaker amplifiers, their shutdown line (SDZ, held by m1n1), the V/I
 * sense capture and the speaker render stream.  Pure data, no locking, like
 * apple_audio_dev_model.h: the glue holds LinkLock around every event, executes
 * exactly the actions returned here one at a time and reports each result.
 * Host-tested by a breadth-first search over every reachable state with every
 * event and every action-failure pattern (apple_audio_spk_model_test.c).
 *
 * It joins the protection state (LOCKED / PROTECTED / FAULT, computed by
 * speaker_protection.c from V/I sense blocks and the watchdog tick, mirrored
 * here by the SENSE_* / PROT_FAULT events) with the speaker stream FSM
 * (apple_audio_stream_fsm.h) and the amplifier/SDZ hardware state.
 *
 * Safety invariant (architect, 2026-11-17; rework after the cross-review),
 * checked after every event, every action and every passage of time:
 *   SDZ low, or the HELD amp digital-volume register at the lock floor, unless
 *   fresh sense data and a valid model exist - and "fresh" is bounded in time
 *   by m1n1, not by the driver's timer:
 *     sdz && lease > 0 && dvc != FLOOR  =>  dvc == OPEN && !dvc_dirty
 *         && prot == PROTECTED && fresh && age < AA_SPK_FRESH_UNITS
 *         && lease <= AA_SPK_FRESH_UNITS - age && sense && !fault && amp == ACTIVE
 *   - TIME (one timer period passes; m1n1's lease and the evidence age move,
 *     the driver does nothing) is an environment event: a late, skipped or
 *     blocked driver timer is TIME without TICK.  The lease the driver asks for
 *     before opening never outlives the evidence, so SDZ drops in m1n1 no later
 *     than the evidence expires, whether or not the driver runs.
 *   - dvc_dirty: the held register no longer equals SpAmpDvcReg (protection
 *     limit or user level changed while open); the next action rewrites it.
 *   - A driver event that breaks the invariant is repaired by the very next
 *     action (AMP_DVC or SDZ_LOW).  A failed SDZ_LOW keeps SDZ high, latches
 *     FAULT and falls back to the I2C floor and shutdown; both drop paths
 *     failing leaves only m1n1's lease as the bound (counted by the test).
 *   A register after an SDZ release is unknown (worst case the part's 0 dB
 *   default); it is written to the floor before anything else.
 *
 * Present but unreachable unless enabled: `enabled` = the build flag
 * (AA_SPEAKER_PROTECTION) and the INF switch, read once at PrepareHardware.
 * Disabled, every speaker event is refused and no action is ever returned.
 *
 * Writers: the amp digital volume register is written only by the AMP_DVC
 * action, whose value is SpAmpDvcReg(prot ctx, amp ops, open ? user : lock).
 * SDZ is released only by the SDZ_RELEASE action (a request to m1n1, which may
 * refuse), and m1n1 may drop it at any time (SDZ_LOST).  A refusal blocks new requests until the
 * next stream Prepare/Release/Cleanup or D0Entry, or until SDZ_RETRY (the supervisor's backoff
 * after a transient page answer, speaker_sdz_page.h).
 */
#pragma once

#include "apple_audio_stream_fsm.h"
#include "speaker_stage.h"

/*
 * Ceiling-only mode (architect decision D11, SPEAKER_STAGE3.md 4.9), selected only by the build's stage
 * ceiling (speaker_stage.h, the same property the amp-write gate enforces): when the ceiling lies above
 * the lock floor and at or below S, the model may open the volume to the ceiling WITHOUT sense data
 * (AMP_DVC arg 2, dvc CEIL).  The invariant then reads
 *   SDZ low, OR the held volume at or below S (FLOOR or CEIL), OR fresh evidence (the rule below).
 * Everything else is unchanged: floor first after a release, ACTIVE only at the floor, the lease (the
 * floor lease while at the ceiling: the dead-man for a hung guest), fault -> SDZ low.  Above S nothing
 * changes: OPEN still needs fresh evidence.  Sense is no prerequisite for SDZ in this mode (a failed or
 * absent sense start does not block the release).  The default build (ceiling = the floor) and the
 * host-only uncapped build are evidence-only, as before.
 *
 * AA_SPK_SENSE_EVIDENCE (build property AaSpkSense=evidence, default off): the sense blocks reach the protection model
 * (SsSenseFeed), so the ceiling-only mode is switched off whatever the stage: without fresh evidence the volume is the
 * floor and SDZ needs a running capture.  The gate's stage ceiling stays: evidence never opens above it.
 */
#if (AA_SPK_STAGE_CEILING_CDB > AA_SPK_STAGE_FLOOR_CDB) && (AA_SPK_STAGE_CEILING_CDB <= AA_SPK_STAGE_S_CDB) && \
    !defined(AA_SPK_SENSE_EVIDENCE)
#define AA_SPK_CEILING_ONLY 1
#else
#define AA_SPK_CEILING_ONLY 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum aa_spk_event {
    /* PnP / power */
    AA_SE_PREPARE_HW = 0,   /* arg bit 0: enabled (build flag + INF switch); bit 1: protection params valid */
    AA_SE_RELEASE_HW,
    AA_SE_D0_ENTRY,
    AA_SE_POST_IRQ,
    AA_SE_PRE_IRQ,
    AA_SE_D0_EXIT,
    /* ACX speaker render stream (one object) */
    AA_SE_CREATE,
    AA_SE_PREPARE,
    AA_SE_RUN,
    AA_SE_PAUSE,
    AA_SE_RELEASE,
    AA_SE_CLEANUP,
    AA_SE_DMA_FAULT,        /* speaker TX ADMAC channel error (passive follow-up of the DPC) */
    /* Protection (speaker_protection.c state after a sense block or a tick) */
    AA_SE_SENSE_FRESH,      /* a V/I block captured after the amps went ACTIVE; protection PROTECTED;
                             * arg = the block's age at delivery in timer periods */
    AA_SE_SENSE_LOCKED,     /* protection LOCKED: no sense, sense timeout, stale model */
    AA_SE_PROT_FAULT,       /* protection FAULT: over-temperature, negative power, bad block/rate,
                             * latched amp fault, I2C failure on the amp path */
    /* m1n1 */
    AA_SE_SDZ_LOST,         /* m1n1 dropped SDZ on its own (lease expired, revoked) */
    AA_SE_SDZ_RETRY,        /* a transient m1n1 refusal or revoke has backed off: SDZ may be
                             * requested again (only while SDZ is low and a request was refused) */
    AA_SE_USER_VOLUME,      /* user level changed */
    AA_SE_LIMIT_CHANGED,    /* SpAmpDvcReg(user) differs from the held register (protection limit moved) */
    AA_SE_TICK,             /* the driver's protection timer ran (renewal opportunity) */
    AA_SE_TIME,             /* ENVIRONMENT: one timer period passed (evidence ages, lease runs down);
                             * the driver runs nothing for it - AaSpkTime(), not AaSpkEvent() */
    AA_SE_COUNT
};

enum aa_spk_action {
    AA_SA_NONE = 0,
    AA_SA_FSM_PREPARE,      /* speaker link up (MCA FE/BE, clocks), TX direction prepared */
    AA_SA_FSM_START,        /* TX DMA + SERDES run (amps may still be in shutdown) */
    AA_SA_FSM_STOP,
    AA_SA_FSM_UNPREPARE,    /* link down: only after SDZ low and sense stopped */
    AA_SA_SENSE_START,      /* V/I sense capture DMA (RX slots of the speaker link) */
    AA_SA_SENSE_STOP,
    AA_SA_SDZ_RELEASE,      /* request m1n1 to raise SDZ; may be refused */
    AA_SA_SDZ_LOW,          /* request m1n1 to drop SDZ; a failed request keeps SDZ high (FAULT) */
    AA_SA_SDZ_RENEW,        /* renew the m1n1 lease for arg timer periods (never beyond the evidence) */
    AA_SA_AMP_DVC,          /* every amp's digital volume; arg 0 = the lock floor, 1 = open under the protection
                             * limit (fresh evidence), 2 = open under the stage ceiling (ceiling-only mode, no
                             * evidence: the executor writes max(user, ceiling) attenuation, never louder than S) */
    AA_SA_AMP_ACTIVE,       /* every amp to ACTIVE (only at the floor) */
    AA_SA_AMP_SHUTDOWN,     /* every amp to software shutdown */
    AA_SA_HW_OFF,           /* end of the D0Exit teardown: no speaker hardware access after this */
    AA_SA_RES_RELEASE,      /* end of ReleaseHardware */
    AA_SA_COUNT
};

enum aa_spk_prot { AA_SPK_LOCKED = 0, AA_SPK_PROTECTED = 1, AA_SPK_FAULT = 2 };
enum aa_spk_amp { AA_AMP_OFF = 0, AA_AMP_SHUT = 1, AA_AMP_ACTIVE = 2 };   /* OFF = unpowered (SDZ low) */
enum aa_spk_dvc { AA_DVC_UNKNOWN = 0, AA_DVC_FLOOR = 1, AA_DVC_OPEN = 2, AA_DVC_CEIL = 3 /* at or below S */ };

#define AA_SPK_FRESH_UNITS 4u /* lock_timeout 200 ms / 50 ms timer period */
#define AA_SPK_LEASE_UNITS 5u /* lease at the floor: 250 ms (cap, architect R6) */

struct aa_spk_model {
    uint8_t enabled;      /* build flag + INF switch (PrepareHardware) */
    uint8_t res;          /* resources held */
    uint8_t res_wanted;
    uint8_t hw_ok;        /* hardware accessible (D0Entry .. end of D0Exit) */
    uint8_t power;        /* enum aa_power_state */
    uint8_t prot;         /* enum aa_spk_prot, mirror of the protection context */
    uint8_t fault;        /* latched until the next PrepareHardware */
    uint8_t sense;        /* V/I capture running */
    uint8_t sense_failed; /* SENSE_START failed: no retry until the next stream Prepare */
    uint8_t sdz;          /* m1n1 granted the release: amps powered (while lease > 0) */
    uint8_t lease;        /* m1n1 lease left, in timer periods; m1n1 drops SDZ when it reaches 0 */
    uint8_t sdz_denied;   /* m1n1 refused or revoked: no new request until the next stream Prepare */
    uint8_t drop_failed;  /* an SDZ_LOW request failed: I2C path, retry at the next event */
    uint8_t i2c_failed;   /* an amp write failed: no amp write until the next event */
    uint8_t amp;          /* enum aa_spk_amp */
    uint8_t dvc;          /* enum aa_spk_dvc: what the amp register HOLDS */
    uint8_t dvc_dirty;    /* held register != its value now (limit or user level changed while OPEN or CEIL) */
    uint8_t fresh;        /* a sense block captured after the amps went ACTIVE, still within the window */
    uint8_t age;          /* timer periods since the newest fresh block was captured */
    uint8_t renew_due;    /* the timer asked for a lease renewal */
    struct aa_stream_fsm fsm;
};

struct aa_spk_ev {
    uint8_t kind;         /* enum aa_spk_event */
    uint8_t arg;
};

struct aa_spk_act {
    uint8_t kind;         /* enum aa_spk_action */
    uint8_t arg;          /* AMP_DVC: 0 = lock floor, 1 = open (user level under the protection limit),
                           *   2 = open under the stage ceiling (ceiling-only mode);
                           * SDZ_RENEW: lease in timer periods */
};

void AaSpkInit(struct aa_spk_model *m);
/* 0 accepted, -1 refused (model unchanged).  After an accepted event the glue drains. */
int AaSpkEvent(struct aa_spk_model *m, const struct aa_spk_ev *ev);
/* Next action (kind AA_SA_NONE when settled). */
struct aa_spk_act AaSpkNext(const struct aa_spk_model *m);
/* Result of the action AaSpkNext returned. */
void AaSpkDone(struct aa_spk_model *m, struct aa_spk_act a, int ok);
/* Environment: one timer period passes (no actions follow). */
void AaSpkTime(struct aa_spk_model *m);
/* The safety invariant above (1 = holds). */
int AaSpkSafe(const struct aa_spk_model *m);
/* Both drop paths failed: only m1n1's lease bounds the exposure. */
int AaSpkLeaseBound(const struct aa_spk_model *m);

#ifdef __cplusplus
}
#endif
