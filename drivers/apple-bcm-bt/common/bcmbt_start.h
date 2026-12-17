/* SPDX-License-Identifier: MIT */
/*
 * Start decision (persistent start; design docs/drivers/wifi-bt/BT_PERSISTENT_START.md,
 * architect review R1-R3, cross-review B1-B6).  Pure functions, no OS types.  The driver
 * reads the registry values into bcmbt_start_in, calls bcmbt_start_decide, writes back
 * every changed value (flushed and read back; a failed write = no start), calls
 * bcmbt_start_began after a persistent start, and feeds the boot's points to
 * bcmbt_start_point, writing back what it changes.
 *
 * SAFETY INVARIANT (one, over boots, wherever in a boot a failure happens):
 *   in persistent mode, the number of consecutive chip-writing boots that did not end in
 *   an orderly exit never exceeds K = BCMBT_START_MAX_BAD.
 * Mechanism: StartLive is set together with the start decision, flushed BEFORE the first
 * chip write, and cleared only by the orderly END OF THE BOOT's live period: D0Exit for
 * device removal/stop or system shutdown/restart, or the shutdown notification when
 * ClearAtShutdown is set.  Sleep, radio off and resume change nothing: the boot is not over.  A decision that finds StartLive set counts one bad boot.
 * An orderly exit clears BadBoots only when this boot's start reached READY without a
 * clean failure; otherwise it counts the boot as bad (once).  BadBoots >= K = quarantine.
 * Only ResetFailures or a new package version leave it.
 *
 * Mode 0 (one-shot) is exactly the 0.0.16.0 behaviour: platform gates, then the one-shot
 * Arm consumed before the first chip write; nothing else is read or written.  Mode 1 is
 * honoured only when PersistentForVersion equals the running version (R1, `proven`).
 */
#ifndef BCMBT_START_H
#define BCMBT_START_H

#include "bcmbt_wire.h"

#define BCMBT_START_MAX_BAD 2u   /* K: consecutive bad boots before quarantine */

/* StartDecision receipt: code in bits 0..7, flags in 8..15, PrevExit in 16..18 */
enum {
    BCMBT_SD_START = 1,        /* chip start */
    BCMBT_SD_SKIPPED = 2,      /* persistent, SkipNextStart consumed: no start, not a failure */
    BCMBT_SD_QUARANTINE = 3,   /* persistent, BadBoots >= K: no start */
    BCMBT_SD_GATES = 4,        /* platform gates failed: no start, nothing read or consumed */
    BCMBT_SD_NOT_ARMED = 5,    /* one-shot mode without Arm = 1 (BTS_ARM, as before) */
    BCMBT_SD_UNREADABLE = 6,   /* B6: persistent, an input present but unreadable / wrong type:
                                * no start, nothing written */
};
#define BCMBT_SD_F_RESET       0x0100u  /* ResetFailures consumed: BadBoots 0 */
#define BCMBT_SD_F_VERSION     0x0200u  /* counters from another package version: reset */
#define BCMBT_SD_F_STALE_ARM   0x0400u  /* B5: Arm = 1 found in persistent mode: consumed, not used */
#define BCMBT_SD_F_UNCLEAN     0x0800u  /* the last live period had no orderly exit: BadBoots + 1 */
#define BCMBT_SD_F_UNPROVEN    0x1000u  /* StartMode 1 but PersistentForVersion != this version: decided as mode 0 */
#define BCMBT_SD_F_PERSISTENT  0x2000u  /* decided as mode 1 */
#define BCMBT_SD_F_QUARANTINED 0x4000u  /* BadBoots at the limit after counting (also with a skip) */
/* PrevExit (bits 16..18, persistent mode, 0 before the first live period): how the last
 * live period ended, from what reached the disk.  bit 0 the shutdown notification was
 * persisted for it, bit 1 its orderly clear was persisted, bit 2 StartLive was still set.
 * 3/2 = orderly; 4 = no exit at all (crash, power loss); 5 = shutdown persisted but the
 * exit clear did not (cross-review B4: the D0Exit write lost at system shutdown, or a
 * crash between the two) */
#define BCMBT_SD_PREV_SHIFT    16u

typedef struct bcmbt_start_state {   /* persisted (service Parameters) */
    uint8_t live;      /* StartLive: a live period began and has not ended orderly */
    uint32_t bad;      /* BadBoots: consecutive bad boots */
    uint32_t seq;      /* LiveSeq: number of the current/last live period (never 0 once used) */
    uint32_t shut;     /* ShutdownSeq: live period the shutdown notification saw */
    uint32_t exit;     /* ExitClearSeq: live period whose orderly clear was written */
} bcmbt_start_state;

typedef struct bcmbt_start_in {
    uint8_t mode;      /* StartMode: 1 = persistent, anything else = one-shot */
    uint8_t proven;    /* PersistentForVersion == running version (R1) */
    uint8_t gates;     /* platform gates pass: posted-BAR window, stage >= 3 */
    uint8_t arm;       /* Arm == 1 */
    uint8_t skip;      /* SkipNextStart == 1 */
    uint8_t reset;     /* ResetFailures == 1 */
    uint8_t vmatch;    /* StartsVersion == running version */
    uint8_t unreadable;/* B6: Arm, SkipNextStart, ResetFailures or a state value exists but
                        * could not be read as a DWORD (absent = 0 is fine) */
    uint8_t same_boot; /* a re-decision (resume with a chip re-boot) after a persistent start
                        * of this same boot: its StartLive is this boot's, not a crash */
    bcmbt_start_state st;
} bcmbt_start_in;

typedef struct bcmbt_start_out {
    uint8_t start;         /* 1 = start the chip */
    uint32_t decision;     /* StartDecision receipt */
    /* values to write back before the first chip write; *_w = write it */
    uint8_t arm_w, skip_w, reset_w, version_w;   /* one-shots set to 0; StartsVersion := running */
    uint8_t state_w;       /* write st (all values) */
    bcmbt_start_state st;  /* new persisted state */
} bcmbt_start_out;

void bcmbt_start_decide(const bcmbt_start_in *in, bcmbt_start_out *out);

/* Volatile state of this driver instance's persistent start (lost with the boot). */
typedef struct bcmbt_start_boot {
    uint8_t started;   /* a persistent start was made (and its writes were durable) */
    uint8_t ready;     /* it reached READY */
    uint8_t failed;    /* a start step failed and returned */
    uint8_t counted;   /* this start was already counted as bad */
} bcmbt_start_boot;

/* Call after a persistent START whose writes were durable (also for a resume re-boot). */
void bcmbt_start_began(bcmbt_start_boot *b);

/* Points of a boot.  Returns 1 when *st changed and must be written (flushed) back.
 *   READY      chip bring-up of the staged stages finished        (volatile only)
 *   CLEAN_FAIL a start step failed and returned                    (volatile only)
 *   EXIT       D0Exit that ends the boot's live period: device     orderly clear
 *              removal/stop (D3Final) or system shutdown/restart
 *              (not sleep, hibernate or radio off: no point at all)
 *   SHUTDOWN   IRP_MJ_SHUTDOWN (registered for persistent starts)  shut := seq; with
 *              clear_at_shutdown also the orderly clear
 * The orderly clear: live 0, exit := seq; BadBoots 0 when READY without failure, else
 * BadBoots + 1 (once per start).  Nothing happens without a persistent start. */
typedef enum {
    BCMBT_PT_READY = 0, BCMBT_PT_CLEAN_FAIL, BCMBT_PT_EXIT, BCMBT_PT_SHUTDOWN,
    BCMBT_PT_COUNT
} bcmbt_start_pt;
int bcmbt_start_point(bcmbt_start_state *st, bcmbt_start_boot *b, bcmbt_start_pt pt, int clear_at_shutdown);

#endif
