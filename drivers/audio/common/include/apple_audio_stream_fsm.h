/*
 * Stream / power state machine of one headphone-link direction (render or
 * capture).  Pure data, no locking, host-tested exhaustively
 * (apple_audio_core_test.c TestStreamFsm).  The driver glue holds one lock
 * around every event + its actions and only ever changes hardware through the
 * actions this module returns (review audio-0160 re-review: one table instead
 * of state spread over flags).
 *
 * Logical state (what ACX / PnP asked for):
 *   acx     STOP / PAUSE / RUN       (ACX stream state)
 *   power   DX / D0_NOIRQ / D0       (D0_NOIRQ = inside D0Entry .. before
 *                                     PostInterruptsEnabled, and after
 *                                     PreInterruptsDisabled .. D0Exit)
 *   faulted ADMAC channel error seen while streaming; cleared by Run, Release
 *           or a power cycle
 *   owned   an ACXSTREAM holds this direction (Create .. Cleanup)
 * Hardware state (what was actually done):
 *   hw      OFF / PREPARED / STREAMING
 *
 * desired(hw) = OFF       if acx == STOP or power == DX or prep_failed
 *             = STREAMING if acx == RUN and power == D0 and !faulted and dma_ok
 *             = PREPARED  otherwise
 * Actions move hw one edge at a time toward desired:
 *   OFF -> PREPARED      PREPARE   (link acquire + direction hardware)
 *   PREPARED -> STREAM.  START     (SERDES arm, DMA, SERDES run, render ramp from mute)
 *   STREAM. -> PREPARED  STOP      (render mixer to mute first, SERDES/DMA stop)
 *   PREPARED -> OFF      UNPREPARE (direction power down + link release)
 * Consequences tested: never streaming without the DMA interrupt (N1), Run of a
 * running stream does nothing (N2), a fault stops muted and stays stopped until
 * a Run (N4 serialised by the glue lock), nothing powered in Dx.
 */
#pragma once

#include "apple_audio_hw.h" /* fixed-width types (kernel and host) */

#ifdef __cplusplus
extern "C" {
#endif

enum aa_acx_state { AA_ACX_STOP = 0, AA_ACX_PAUSE = 1, AA_ACX_RUN = 2 };
enum aa_power_state { AA_PWR_DX = 0, AA_PWR_D0_NOIRQ = 1, AA_PWR_D0 = 2 };
enum aa_hw_state { AA_HW_OFF = 0, AA_HW_PREPARED = 1, AA_HW_STREAMING = 2 };

enum aa_stream_event {
    AA_EV_CREATE = 0,        /* ACX CreateStream: take ownership */
    AA_EV_PREPARE,           /* EvtAcxStreamPrepareHardware */
    AA_EV_RUN,               /* EvtAcxStreamRun */
    AA_EV_PAUSE,             /* EvtAcxStreamPause */
    AA_EV_RELEASE,           /* EvtAcxStreamReleaseHardware */
    AA_EV_CLEANUP,           /* ACXSTREAM EvtCleanupCallback: drop ownership */
    AA_EV_D0_ENTRY,          /* EvtDeviceD0Entry (interrupt not yet connected) */
    AA_EV_POST_IRQ_ENABLED,  /* EvtDeviceD0EntryPostInterruptsEnabled */
    AA_EV_PRE_IRQ_DISABLE,   /* EvtDeviceD0ExitPreInterruptsDisabled */
    AA_EV_D0_EXIT,           /* EvtDeviceD0Exit */
    AA_EV_ADMAC_ERROR,       /* ADMAC channel error (passive follow-up of the DPC) */
    AA_EV_COUNT
};

enum aa_stream_action {
    AA_ACT_PREPARE = 1u,
    AA_ACT_START = 2u,
    AA_ACT_STOP = 4u,
    AA_ACT_UNPREPARE = 8u
};

struct aa_stream_fsm {
    uint8_t acx;
    uint8_t power;
    uint8_t hw;
    uint8_t faulted;
    uint8_t owned;
    uint8_t dma_ok;      /* input from the device model: packets allocated + mappable (1 standalone) */
    uint8_t prep_failed; /* a power restore could not re-prepare: OFF until Run/Prepare/Release */
};

void AaFsmInit(struct aa_stream_fsm *f);
/* Applies a logical event; 0 accepted, -1 refused (state unchanged). */
int AaFsmEvent(struct aa_stream_fsm *f, enum aa_stream_event ev);
uint8_t AaFsmDesired(const struct aa_stream_fsm *f);
/* Next single action toward desired (0 = settled). */
uint32_t AaFsmNextAction(const struct aa_stream_fsm *f);
/* The glue reports each action: ok = done (hw advances); !ok = failed.
 * PREPARE failed -> acx back to STOP (the prepare/restore is refused);
 * START failed  -> faulted (stays PREPARED until the next Run);
 * STOP / UNPREPARE are best effort and always advance (teardown never sticks). */
void AaFsmActionDone(struct aa_stream_fsm *f, uint32_t action, int ok);
/* Same, for actions driven by a power event (restore): a failed PREPARE sets
 * prep_failed instead of forcing acx to STOP behind ACX's back. */
void AaFsmActionDoneRestore(struct aa_stream_fsm *f, uint32_t action, int ok);
/* Headset detection may rewrite bias/DAC controls only while capture is not prepared. */
int AaFsmHsDetectAllowed(const struct aa_stream_fsm *capture);

#ifdef __cplusplus
}
#endif
