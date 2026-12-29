/* SPDX-License-Identifier: MIT */
/*
 * Life of one display pipe with a monitor that comes and goes: port, link,
 * modes, mode set, pictures, loss, restart.  Portable; the operating system
 * part supplies the functions in DEX_PIPE_OPS and calls everything here one at
 * a time, together with the DCP_CORE it belongs to.
 *
 * The pictures lie in one range that the pipe can only read.  The range is
 * either open or hidden; hidden, the pipe sees one black page.  Every change
 * of the picture (mode set, loss, end) hides it first.  That is why no request
 * of Windows has to wait for a coprocessor before memory is free again.
 */
#ifndef DISPLAY_EXT_PIPE_H
#define DISPLAY_EXT_PIPE_H

#include "dcp_core.h"
#include "display_ext_route.h"

typedef struct DEX_PICTURE {
  uint64_t Sequence; /* of the flip */
  uint64_t Offset;   /* in the range */
  bool Black;
  uint32_t Format, Width, Height, Stride;
  DCP_RECT Source, Target;
} DEX_PICTURE;

typedef struct DEX_MODE {
  bool On;
  uint32_t Timing, Color; /* ids of the core */
} DEX_MODE;

typedef struct DEX_PIPE_OPS {
  uint64_t (*Now)(void *context); /* microseconds, the core's clock */
  /* PASSIVE: the port driver. */
  bool (*Acquire)(void *context, uint32_t epoch);
  void (*Release)(void *context, uint32_t epoch);
  /* PASSIVE: the range.  Hide and Show: true = confirmed. */
  bool (*MapRange)(void *context);
  bool (*Hide)(void *context);
  bool (*Show)(void *context, uint64_t *address);
  /* PASSIVE: a monitor is there (its modes and EDID are in the core), or it
   * has gone.  The function copies what it needs. */
  void (*Monitor)(void *context, bool present);
  /* PASSIVE: the end of DexPipeCommit. */
  void (*Committed)(void *context, uint32_t id, bool done);
  /*
   * PASSIVE: the pipe reads no picture of any earlier flip, for this reason.
   * Until the next Opened no flip reaches the screen.
   */
  void (*Released)(void *context, DEX_RELEASE reason);
  void (*Opened)(void *context);
  /* The newest picture that was not taken yet.  Up to DISPATCH. */
  bool (*Take)(void *context, DEX_PICTURE *picture);
  void (*Shown)(void *context, uint64_t sequence);
  /* Any IRQL: DcpBackendSilence. */
  void (*Silence)(void *context);
} DEX_PIPE_OPS;

typedef enum DEX_MONITOR_STATE {
  DexMonitorNone = 0,
  DexMonitorConnecting, /* the link is being made */
  DexMonitorReading,    /* modes and EDID are awaited */
  DexMonitorPresent,    /* Windows knows it */
  DexMonitorLeaving,    /* the core is told */
} DEX_MONITOR_STATE;

/* How far it has come: where a start ends that shows no picture. */
typedef enum DEX_STAGE {
  DexStageNone = 0,
  DexStagePort,    /* a port offers its lanes */
  DexStageCore,    /* the coprocessor has been started */
  DexStageReady,   /* and takes requests */
  DexStageHeld,    /* the port is ours; the monitor's plug is awaited */
  DexStageLinking, /* DisplayPort link */
  DexStageReading, /* the link is there: mode list and EDID */
  DexStagePresent, /* Windows knows the monitor */
  DexStageMode,    /* a mode is set */
  DexStageOpen,    /* pictures are shown */
} DEX_STAGE;

typedef struct DEX_PIPE_COUNTS {
  uint32_t Failures, Restarts, Losses, Pulses, Aborted, Floods;
  uint32_t LastFailure; /* DCP_FAILURE */
} DEX_PIPE_COUNTS;

typedef struct DEX_PIPE {
  const DEX_PIPE_OPS *Ops;
  void *Context;
  DCP_CORE *Core;
  uint32_t Port;    /* number of the PHY for the firmware */
  uint32_t MaxRate; /* DisplayPort link rate code */

  bool Running;  /* the adapter wants the pipe */
  bool Dead;     /* not confirmed to be stopped: off until the next boot */
  bool Untried;  /* no reset yet since DexPipeStart */
  bool Work;     /* a wish or an event waits for PASSIVE level */
  bool Passive;  /* a passive run is needed */
  bool Ready;    /* the core takes requests */
  bool Ranged;
  uint32_t Tries; /* starts since the last success */
  uint64_t RetryAt;

  bool PortOffered, PortHeld;
  uint32_t Epoch, Lanes;
  bool Plugged; /* the monitor's plug signal */
  uint64_t GoingBy; /* the port must be free then, 0 = it stays */

  DEX_MONITOR_STATE Monitor;
  uint64_t MonitorBy; /* 0 = no limit */
  bool ModesNew, EdidAsked, EdidDone;
  bool Unplugged; /* the firmware says so */
  uint32_t MonitorTries;
  bool NoMonitor; /* no more tries before the next plug */
  uint64_t PresentAt;

  DEX_MODE Want; /* the last one that was committed */
  volatile bool Dropped; /* Windows has not taken it back, but it ended here */
  bool Asleep;           /* the monitor shall be dark; Want stays */
  DEX_MODE Have; /* what the core shows */
  bool Known;    /* Have is true */
  bool Setting;  /* a mode set runs */
  DEX_MODE Set;  /* that one */
  uint32_t SetTries;
  bool Powering;

  bool CommitPending;
  uint32_t CommitId;
  DEX_MODE Commit;

  bool Visible;
  bool Hidden;     /* confirmed */
  bool Open;       /* pictures may be sent */
  uint64_t Black;  /* cookie of the black picture that opens it, 0 = none */
  uint32_t Blacks; /* how many so far */
  uint64_t Address;
  DEX_PICTURE Last; /* the newest picture taken */
  bool HasLast;
  bool Send;      /* it must be sent */
  uint32_t Again; /* how often it was sent once more */
  bool Late;      /* DexPipeLate */
  volatile bool Flood; /* more messages than the core can take */

  DEX_PIPE_COUNTS Counts;
} DEX_PIPE;

void DexPipeInit(DEX_PIPE *pipe, const DEX_PIPE_OPS *ops, void *context,
                 DCP_CORE *core, uint32_t port, uint32_t maxRate);

/* ---- wishes: they take effect in the next DexPipeRun(passive) ------------- */

/* First comes a reset, also without a port: the pipe is proved to be silent and
 * ours before anything depends on it, or it stays off. */
void DexPipeStart(DEX_PIPE *pipe);
DEX_STAGE DexPipeStage(const DEX_PIPE *pipe);
/*
 * PASSIVE.  Hides the pictures, releases the port and stops the coprocessor by
 * a reset.  True: confirmed; DexPipeStart may follow.
 */
bool DexPipeStop(DEX_PIPE *pipe);

/* Events of the port. */
void DexPipePort(DEX_PIPE *pipe, uint32_t epoch, uint32_t lanes);
void DexPipePlug(DEX_PIPE *pipe, uint32_t epoch, bool plugged);
void DexPipePulse(DEX_PIPE *pipe, uint32_t epoch);
void DexPipeGoing(DEX_PIPE *pipe, uint32_t epoch, uint64_t deadline);

/*
 * Ends with Ops->Committed(id).  Off, or a mode without a monitor: at once.
 * Only one at a time; a new one replaces the old one, which then fails.  A
 * caller that does not wait any longer commits the mode from before again.
 */
void DexPipeCommit(DEX_PIPE *pipe, uint32_t id, const DEX_MODE *mode);
void DexPipeVisible(DEX_PIPE *pipe, bool visible);
/* The monitor's own power.  A commit is still tried on it. */
void DexPipeAsleep(DEX_PIPE *pipe, bool asleep);
/* It does not follow the other target of its source: end it. */
void DexPipeLate(DEX_PIPE *pipe);

/*
 * In the interrupt of the coprocessor's mailbox, at any time, also while a run
 * or a stop is going on.  A run must follow.  Afterwards the line is down, or
 * will be as soon as the reset that is going on has ended.
 */
void DexPipeInterrupt(DEX_PIPE *pipe);

/*
 * After an interrupt, a wish, a picture or the time it returned.  passive:
 * false in a DPC; then pipe->Passive says whether a passive run must follow.
 * Returns the next time in microseconds, 0 = none, not in the future = again.
 */
uint64_t DexPipeRun(DEX_PIPE *pipe, bool passive);

#endif
