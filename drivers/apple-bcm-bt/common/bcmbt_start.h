/* SPDX-License-Identifier: MIT */
/*
 * Start decision (persistent start, 0.0.17.0; design docs/drivers/wifi-bt/BT_PERSISTENT_START.md,
 * architect review R1-R3).  Pure functions, no OS types: the driver reads the registry
 * values into bcmbt_start_in, calls bcmbt_start_decide, writes back every changed value
 * (each flushed and read back; a failed write = no start), and feeds the start's
 * lifecycle events to bcmbt_start_event.
 *
 * Mode 0 (one-shot) is exactly the pre-0.0.17.0 behaviour: platform gates, then the
 * one-shot Arm consumed before the first chip write; no other value is read or written.
 * Mode 1 (persistent) is honoured only when PersistentForVersion equals the running
 * driver's version (R1, `proven`); otherwise the start is decided as mode 0 and the
 * decision says so.
 */
#ifndef BCMBT_START_H
#define BCMBT_START_H

#include "bcmbt_wire.h"

#define BCMBT_START_MAX_FAILED  2u   /* N: consecutive starts that did not reach READY */
#define BCMBT_START_MAX_UNCLEAN 3u   /* M: consecutive boots that found LiveUnclean */

/* StartDecision receipt: code in bits 0..7, flags above */
enum {
    BCMBT_SD_START = 1,        /* chip start */
    BCMBT_SD_SKIPPED = 2,      /* persistent, SkipNextStart consumed: no start, not a failure */
    BCMBT_SD_QUARANTINE = 3,   /* persistent, FailedStarts >= N or UncleanExits >= M: no start */
    BCMBT_SD_GATES = 4,        /* platform gates failed: no start, nothing read or consumed */
    BCMBT_SD_NOT_ARMED = 5,    /* one-shot mode without Arm = 1 (BTS_ARM, as before) */
};
#define BCMBT_SD_F_RESET       0x0100u  /* ResetFailures consumed: counters 0 */
#define BCMBT_SD_F_VERSION     0x0200u  /* counters from another package version: reset */
#define BCMBT_SD_F_PEND        0x0400u  /* the previous start left StartPending: FailedStarts + 1 */
#define BCMBT_SD_F_UNCLEAN     0x0800u  /* the previous live radio had no orderly D0Exit: UncleanExits + 1 */
#define BCMBT_SD_F_UNPROVEN    0x1000u  /* StartMode 1 but PersistentForVersion != this version: decided as mode 0 */
#define BCMBT_SD_F_PERSISTENT  0x2000u  /* decided as mode 1 */
#define BCMBT_SD_F_QUARANTINED 0x4000u  /* counters at a limit after counting (also with a skip) */

typedef struct bcmbt_start_state {   /* persisted values of the persistent mode */
    uint8_t pend;                    /* StartPending */
    uint8_t uncl;                    /* LiveUnclean */
    uint32_t fs;                     /* FailedStarts */
    uint32_t ue;                     /* UncleanExits */
} bcmbt_start_state;

typedef struct bcmbt_start_in {
    uint8_t mode;      /* StartMode: 1 = persistent, anything else = one-shot */
    uint8_t proven;    /* PersistentForVersion == running version (R1) */
    uint8_t gates;     /* platform gates pass: posted-BAR window, stage >= 3 */
    uint8_t arm;       /* Arm == 1 */
    uint8_t skip;      /* SkipNextStart == 1 */
    uint8_t reset;     /* ResetFailures == 1 */
    uint8_t vmatch;    /* StartsVersion == running version */
    bcmbt_start_state st;
} bcmbt_start_in;

typedef struct bcmbt_start_out {
    uint8_t start;         /* 1 = start the chip */
    uint32_t decision;     /* StartDecision receipt */
    /* values to write back, in this order, before the first chip write; *_w = write it */
    uint8_t arm_w, skip_w, reset_w, version_w;   /* one-shots set to 0; StartsVersion := running */
    uint8_t state_w;       /* write st (all four values) */
    bcmbt_start_state st;  /* new persisted state (pend = 1 when starting persistently) */
} bcmbt_start_out;

void bcmbt_start_decide(const bcmbt_start_in *in, bcmbt_start_out *out);

/* Lifecycle of a persistent start (events after a START decision; one-shot starts feed
 * nothing).  Returns 1 when *st changed and must be written (flushed) back.
 *   READY      setup finished (BTS_READY)              pend 0, fs 0
 *   CLEAN_FAIL a start step failed and returned         pend 0, fs + 1 (only while pend)
 *   RUNNING    child PDO about to be created            uncl 1 (written before the child)
 *   D0EXIT     orderly D0Exit, any target (radio off,   uncl 0, ue 0
 *              sleep, fn1 restart/remove, shutdown)
 *   RESUME     D0Entry with the firmware still alive    uncl 1
 * A boot without D0Exit (power loss, hang, bugcheck, forced reset) is not an event: the
 * next bcmbt_start_decide sees pend/uncl left set. */
typedef enum {
    BCMBT_EV_READY = 0, BCMBT_EV_CLEAN_FAIL, BCMBT_EV_RUNNING, BCMBT_EV_D0EXIT, BCMBT_EV_RESUME,
    BCMBT_EV_COUNT
} bcmbt_start_ev;
int bcmbt_start_event(bcmbt_start_state *st, bcmbt_start_ev ev);

#endif
