/*
 * Device model of AppleAudio: the single owner of every decision that touches
 * hardware, DMA memory or stream ownership.  Pure data, no locking; the driver
 * glue holds LinkLock around every event and executes exactly the actions
 * this module returns, one at a time, reporting each result.  Host-tested by
 * a breadth-first search over every reachable state with every event and
 * every action-failure pattern (apple_audio_core_test.c TestDeviceModel).
 *
 * It wraps the per-direction stream FSM (apple_audio_stream_fsm.h) and adds
 * what the review rounds found missing from it: DART tables/translation,
 * packet allocation/mapping, the codec probe, the DPC fault edge, deferred
 * stream cleanup, resource (MMIO) lifetime, and a failed power restore.
 *
 * The speaker direction (AA_RT_SPEAKER, Track B) is a full direction here: ACX ownership, packet
 * memory, DART slots and mapping, exactly as render.  Its FSM actions are the DMA permission, not the
 * link: FSM_START grants the speaker executor the mapped packets (the speaker model's FSM_START may
 * start the ADMAC channel only while granted), FSM_STOP revokes the grant and stops the speaker data
 * if it still runs (MMIO only), PREPARE / UNPREPARE do nothing in hardware.  The speaker link, the
 * amplifiers and SDZ belong to the speaker model (apple_audio_spk_model.h), which runs under its own
 * lock; the grant (StreamLock) is the only shared state, so neither lock waits for the other.
 *
 * Ordering: no event assumes an order that Microsoft does not document.  Each
 * event is legal in every state; where ACX/KMDF ordering is undocumented
 * (docs/drivers/audio/AUDIT_0.1.x.md, ordering table) the model makes both
 * orders safe - e.g. FreeRtPackets before or after cleanup, ACX callbacks
 * while out of D0, ReleaseHardware without a preceding D0Exit.
 */
#pragma once

#include "apple_audio_stream_fsm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_MODEL_STREAM_IDS 2u /* ACXSTREAM objects per direction the model tells apart */

enum aa_model_event {
    /* PnP / power (device-wide) */
    AA_ME_PREPARE_HW = 0,   /* EvtDevicePrepareHardware: MMIO mapped (glue maps first) */
    AA_ME_RELEASE_HW,       /* EvtDeviceReleaseHardware: MMIO unmapped by the last action */
    AA_ME_D0_ENTRY,         /* EvtDeviceD0Entry: probe, DART back, re-prepare (no start) */
    AA_ME_POST_IRQ,         /* EvtDeviceD0EntryPostInterruptsEnabled */
    AA_ME_PRE_IRQ,          /* EvtDeviceD0ExitPreInterruptsDisabled */
    AA_ME_D0_EXIT,          /* EvtDeviceD0Exit */
    /* ACX stream object `id` of direction `dir` */
    AA_ME_CREATE,
    AA_ME_ALLOC,            /* EvtAcxStreamAllocateRtPackets */
    AA_ME_FREE,             /* EvtAcxStreamFreeRtPackets */
    AA_ME_PREPARE,
    AA_ME_RUN,
    AA_ME_PAUSE,
    AA_ME_RELEASE,
    AA_ME_CLEANUP,          /* EvtCleanupCallback (at PASSIVE, or from the deferred work item:
                             * until then the object keeps the slot, CREATE stays BUSY) */
    /* ADMAC: the DPC runs at DISPATCH and cannot take LinkLock.  It stops the data
     * directly (SERDES + channel) and flags the direction; the glue applies this
     * event under LinkLock before the next event.  The model applies it at any
     * point of any sequence, which covers every interleaving the glue can see. */
    AA_ME_DPC_FAULT,
    AA_ME_FAULT_WORK,       /* the passive fault work item (no other effect) */
    AA_ME_COUNT
};

enum aa_model_action {
    AA_MA_NONE = 0,
    AA_MA_PROBE,            /* codec identity, init, mixer mute, jack init */
    AA_MA_DART_ENABLE,      /* tables allocated if absent, translation on (+ invalidate) */
    AA_MA_DART_DISABLE,     /* translation off, tables kept */
    AA_MA_DART_FREE,        /* tables freed (all packets become unmapped) */
    AA_MA_MAP,              /* PTEs for the direction's packets + invalidate */
    AA_MA_UNMAP,            /* PTEs cleared (+ invalidate when hardware is accessible) */
    AA_MA_PK_ALLOC,         /* packet memory allocated (no hardware) */
    AA_MA_PK_FREE,          /* packet memory freed (no hardware) */
    AA_MA_FSM_PREPARE,      /* stream FSM actions (link, direction hardware) */
    AA_MA_FSM_START,        /* ... SERDES/DMA start, render ramp from mute */
    AA_MA_FSM_STOP,         /* ... render mixer mute first, SERDES/DMA stop */
    AA_MA_FSM_UNPREPARE,
    AA_MA_HW_OFF,           /* end of the D0Exit teardown: no hardware access after this */
    AA_MA_RES_UNMAP,        /* end of ReleaseHardware: MMIO unmapped */
    AA_MA_RECEIPT_RESTORE,  /* a power restore failed: write the receipt (no hardware) */
    AA_MA_COUNT
};

struct aa_dir_model {
    struct aa_stream_fsm fsm;
    uint8_t owner;            /* 0 = none, else stream id + 1 */
    uint8_t exists[AA_MODEL_STREAM_IDS];
    uint8_t tok_pk[AA_MODEL_STREAM_IDS]; /* stream id holds the packet token */
    uint8_t pk_alloc;         /* packet memory allocated */
    uint8_t pk_mapped;        /* PTEs present for the packets */
    uint8_t map_failed;       /* MAP failed: no DMA until the packets change or the next D0 */
    uint8_t dmarun;           /* ADMAC channel + SERDES actually running */
    uint8_t fault_pending;    /* DPC stopped the data; FSM not told yet */
    uint8_t restore_failed;   /* receipt owed for a failed power restore */
};

struct aa_dev_model {
    uint8_t res;              /* MMIO mapped */
    uint8_t res_wanted;       /* cleared by ReleaseHardware until RES_UNMAP */
    uint8_t hw_ok;            /* hardware accessible (D0Entry .. end of D0Exit) */
    uint8_t power;            /* enum aa_power_state (target) */
    uint8_t probed;           /* PROBE done in this D0 */
    uint8_t dart_tables;
    uint8_t dart_on;
    uint8_t mixer_muted;      /* render mixer at the mute code */
    uint8_t in_restore;       /* actions come from a power event (failure = receipt, not refusal) */
    struct aa_dir_model d[AA_RT_DIRS];
};

struct aa_model_ev {
    uint8_t kind;             /* enum aa_model_event */
    uint8_t dir;              /* enum aa_rt_dir (stream / fault events) */
    uint8_t id;               /* stream object id (stream events) */
};

struct aa_model_act {
    uint8_t kind;             /* enum aa_model_action */
    uint8_t dir;
};

void AaModelInit(struct aa_dev_model *m);
/* Applies an event's logical effect; 0 accepted, -1 refused (model unchanged),
 * 1 = a pending DPC fault was taken instead: drain AaModelNext/AaModelDone, then
 * submit the same event again.  After an accepted event the glue drains too. */
int AaModelEvent(struct aa_dev_model *m, const struct aa_model_ev *ev);
/* Next action (kind AA_MA_NONE when settled). */
struct aa_model_act AaModelNext(const struct aa_dev_model *m);
void AaModelDone(struct aa_dev_model *m, struct aa_model_act a, int ok);
/* True if the action touches MMIO (used by the test's "no hardware access outside D0"). */
int AaModelActionIsMmio(const struct aa_dev_model *m, struct aa_model_act a);
/* Headset detection gate (capture not prepared). */
int AaModelHsDetectAllowed(const struct aa_dev_model *m);

#ifdef __cplusplus
}
#endif
