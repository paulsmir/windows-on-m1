#ifndef APPLE_AGX_DISPLAY_POWER_H
#define APPLE_AGX_DISPLAY_POWER_H

/* Internal-panel display power state, pure part (no MMIO, no
 * locks, no Windows types).
 *
 * Windows side: DxgkDdiSetPowerState for the video-output child (the
 * monitor D-state) says whether the panel should be dark; the source
 * visibility (DxgkDdiSetVidPnSourceVisibility) re-offers an owed transition,
 * and a source made visible also means monitor on.  Broker side (apple_agx_scanout.h CAP_DISPLAY_POWER):
 * BLANK is a clear swap completed by its latch (or stored at once on a
 * panel that is already dark), ON is always stored at once and the next
 * present lights the panel.  This module decides which broker command is
 * owed and whether presents may reach the broker; the caller issues the
 * command and reports its outcome.  Presents reach the broker only in On.
 *
 *   state       input                         next        action
 *   On          monitor off (D1..D3)          Blanking    BLANK
 *   Blanking    BLANK stored / latched        Blank       -
 *   Blanking    BLANK swap pending            Blanking    - (wait latch)
 *   Blanking    BLANK busy / failed           On          - (panel lit)
 *   Blank       monitor on (D0) or visible,   Unblanking  ON
 *               and the panel has a path
 *   Unblanking  ON stored                     On          -
 *   Unblanking  ON busy / failed / swap       On          - (forced)
 *   any         input that owes nothing       same        -
 *
 * A refused ON must not leave the picture waiting for an input that may
 * never come: presents are shown again.  The broker refuses them while it is
 * still blank (every present path retries) and lights the panel itself when
 * the blank lease, no longer renewed, runs out.
 *
 * After every completion the owed command (if any) is offered again by the
 * next input (monitor or visibility).  Without the capability (Supported
 * FALSE) the state stays On and no action is ever returned. */

typedef unsigned int APPLE_AGX_DISPLAY_POWER_U32;
typedef unsigned char APPLE_AGX_DISPLAY_POWER_BOOL;

#define APPLE_AGX_DISPLAY_POWER_FALSE ((APPLE_AGX_DISPLAY_POWER_BOOL)0u)
#define APPLE_AGX_DISPLAY_POWER_TRUE ((APPLE_AGX_DISPLAY_POWER_BOOL)1u)

typedef enum _APPLE_AGX_DISPLAY_POWER_STATE {
  AppleAgxDisplayPowerOn = 0,
  AppleAgxDisplayPowerBlanking = 1,
  AppleAgxDisplayPowerBlank = 2,
  AppleAgxDisplayPowerUnblanking = 3,
} APPLE_AGX_DISPLAY_POWER_STATE;

typedef enum _APPLE_AGX_DISPLAY_POWER_ACTION {
  AppleAgxDisplayPowerActionNone = 0,
  AppleAgxDisplayPowerActionBlank = 1,
  AppleAgxDisplayPowerActionOn = 2,
} APPLE_AGX_DISPLAY_POWER_ACTION;

typedef enum _APPLE_AGX_DISPLAY_POWER_OUTCOME {
  AppleAgxDisplayPowerStored = 0,      /* receipt at once, no swap */
  AppleAgxDisplayPowerSwapPending = 1, /* one swap until its latch */
  AppleAgxDisplayPowerLatched = 2,     /* that swap latched */
  AppleAgxDisplayPowerBusy = 3,        /* nothing queued */
  AppleAgxDisplayPowerFailed = 4,      /* refused or transport failure */
} APPLE_AGX_DISPLAY_POWER_OUTCOME;

typedef struct _APPLE_AGX_DISPLAY_POWER {
  APPLE_AGX_DISPLAY_POWER_BOOL Supported;
  APPLE_AGX_DISPLAY_POWER_BOOL MonitorOff;
  APPLE_AGX_DISPLAY_POWER_BOOL SourceVisible;
  /* The panel has a committed path.  Without one there is nothing to show:
   * a dark panel stays dark, and a D0 is remembered until there is. */
  APPLE_AGX_DISPLAY_POWER_BOOL PathActive;
  APPLE_AGX_DISPLAY_POWER_STATE State;
  /* Receipt counters. */
  APPLE_AGX_DISPLAY_POWER_U32 Transitions;
  APPLE_AGX_DISPLAY_POWER_U32 BlanksIssued;
  APPLE_AGX_DISPLAY_POWER_U32 OnsIssued;
  APPLE_AGX_DISPLAY_POWER_U32 Failures;
  APPLE_AGX_DISPLAY_POWER_U32 Busy;
  /* Refused ONs that still ended in On. */
  APPLE_AGX_DISPLAY_POWER_U32 ForcedOns;
  /* A completion that does not belong to the current state. */
  APPLE_AGX_DISPLAY_POWER_U32 Unexpected;
  APPLE_AGX_DISPLAY_POWER_STATE LastFrom;
  APPLE_AGX_DISPLAY_POWER_STATE LastTo;
} APPLE_AGX_DISPLAY_POWER;

/* State On, monitor on, source visible; Supported as given. */
void AppleAgxDisplayPowerInit(APPLE_AGX_DISPLAY_POWER *Power,
                              APPLE_AGX_DISPLAY_POWER_BOOL Supported);
/* The panel gained or lost its path; no action by itself. */
void AppleAgxDisplayPowerSetPath(APPLE_AGX_DISPLAY_POWER *Power,
                                 APPLE_AGX_DISPLAY_POWER_BOOL Active);
/* Monitor D-state input (Off: D1..D3).  Returns the owed action and, when
 * it is not None, moves to Blanking / Unblanking. */
APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerSetMonitor(
    APPLE_AGX_DISPLAY_POWER *Power, APPLE_AGX_DISPLAY_POWER_BOOL Off);
/* Source visibility input; re-offers an owed action.  Visible with a path
 * also sets the monitor on: Windows need not send D0 (DXGKARG_COMMITVIDPN_FLAGS). */
APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerSetVisible(
    APPLE_AGX_DISPLAY_POWER *Power, APPLE_AGX_DISPLAY_POWER_BOOL Visible);
/* The owed action without a new input (moves state like the inputs). */
APPLE_AGX_DISPLAY_POWER_ACTION AppleAgxDisplayPowerNextAction(
    APPLE_AGX_DISPLAY_POWER *Power);
/* Outcome of the broker command for Action (see the table). */
void AppleAgxDisplayPowerComplete(APPLE_AGX_DISPLAY_POWER *Power,
                                  APPLE_AGX_DISPLAY_POWER_ACTION Action,
                                  APPLE_AGX_DISPLAY_POWER_OUTCOME Outcome);
/* TRUE only in On: presents and layer commits may reach the broker. */
APPLE_AGX_DISPLAY_POWER_BOOL AppleAgxDisplayPowerPresentsShown(
    const APPLE_AGX_DISPLAY_POWER *Power);

#endif /* APPLE_AGX_DISPLAY_POWER_H */
