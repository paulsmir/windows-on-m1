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
 * Safety invariant (architect, 2026-11-17), checked after every event and
 * every action:
 *   SDZ low, or the amp digital volume register at the lock floor, unless fresh
 *   sense data and a valid model exist:
 *     sdz && dvc != FLOOR  =>  dvc == OPEN && prot == PROTECTED && fresh
 *                              && sense && !fault && amp == ACTIVE
 *   When an event falsifies it (sense goes stale, the model faults, the
 *   stream stops, power leaves D0) the very next action is AMP_DVC to the
 *   floor or SDZ_LOW.  A register state after an SDZ release is unknown
 *   (worst case: the part's 0 dB default); it is written to the floor before
 *   anything else and the amps stay in software shutdown until then.
 *
 * Present but unreachable unless enabled: `enabled` = the build flag
 * (AA_SPEAKER_PROTECTION) and the INF switch, read once at PrepareHardware.
 * Disabled, every speaker event is refused and no action is ever returned.
 *
 * Writers: the amp digital volume register is written only by the AMP_DVC
 * action, whose value is SpAmpDvcReg(prot ctx, amp ops, open ? user : lock).
 * SDZ is released only by the SDZ_RELEASE action (a request to m1n1, which may
 * refuse), and m1n1 may drop it at any time (SDZ_LOST).
 */
#pragma once

#include "apple_audio_stream_fsm.h"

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
    AA_SE_SENSE_FRESH,      /* a V/I block captured after the amps went ACTIVE; protection PROTECTED */
    AA_SE_SENSE_LOCKED,     /* protection LOCKED: no sense, sense timeout, stale model */
    AA_SE_PROT_FAULT,       /* protection FAULT: over-temperature, negative power, bad block/rate,
                             * latched amp fault, I2C failure on the amp path */
    /* m1n1 */
    AA_SE_SDZ_LOST,         /* m1n1 dropped SDZ on its own (lease expired, revoked) */
    AA_SE_USER_VOLUME,      /* user level changed */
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
    AA_SA_SDZ_LOW,          /* request m1n1 to drop SDZ (never refused; amps lose all state) */
    AA_SA_AMP_DVC,          /* every amp's digital volume = SpAmpDvcReg(...); open = arg */
    AA_SA_AMP_ACTIVE,       /* every amp to ACTIVE (only at the floor) */
    AA_SA_AMP_SHUTDOWN,     /* every amp to software shutdown */
    AA_SA_HW_OFF,           /* end of the D0Exit teardown: no speaker hardware access after this */
    AA_SA_RES_RELEASE,      /* end of ReleaseHardware */
    AA_SA_COUNT
};

enum aa_spk_prot { AA_SPK_LOCKED = 0, AA_SPK_PROTECTED = 1, AA_SPK_FAULT = 2 };
enum aa_spk_amp { AA_AMP_OFF = 0, AA_AMP_SHUT = 1, AA_AMP_ACTIVE = 2 };   /* OFF = unpowered (SDZ low) */
enum aa_spk_dvc { AA_DVC_UNKNOWN = 0, AA_DVC_FLOOR = 1, AA_DVC_OPEN = 2 };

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
    uint8_t sdz;          /* m1n1 granted the release: amps powered */
    uint8_t sdz_denied;   /* m1n1 refused or revoked: no new request until the next stream Prepare */
    uint8_t amp;          /* enum aa_spk_amp */
    uint8_t dvc;          /* enum aa_spk_dvc */
    uint8_t fresh;        /* a fresh sense block since the amps went ACTIVE and since the last lock */
    uint8_t vol_dirty;    /* user level changed while open */
    struct aa_stream_fsm fsm;
};

struct aa_spk_ev {
    uint8_t kind;         /* enum aa_spk_event */
    uint8_t arg;
};

struct aa_spk_act {
    uint8_t kind;         /* enum aa_spk_action */
    uint8_t arg;          /* AMP_DVC: 1 = open (user level under the protection limit), 0 = lock floor */
};

void AaSpkInit(struct aa_spk_model *m);
/* 0 accepted, -1 refused (model unchanged).  After an accepted event the glue drains. */
int AaSpkEvent(struct aa_spk_model *m, const struct aa_spk_ev *ev);
/* Next action (kind AA_SA_NONE when settled). */
struct aa_spk_act AaSpkNext(const struct aa_spk_model *m);
/* Result of the action AaSpkNext returned. */
void AaSpkDone(struct aa_spk_model *m, struct aa_spk_act a, int ok);
/* The safety invariant above (1 = holds). */
int AaSpkSafe(const struct aa_spk_model *m);

#ifdef __cplusplus
}
#endif
