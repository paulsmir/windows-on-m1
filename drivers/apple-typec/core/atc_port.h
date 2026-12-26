/* SPDX-License-Identifier: MIT */
/*
 * One USB-C port: decides what happens next.  Plain C without operating system
 * calls, register addresses or machine names.
 *
 * The core compares what the port controller reports with what the hardware has
 * been set to, and takes one step at a time towards it.  It never waits;
 * AtcPortRun returns the time of the next deadline.
 *
 * All functions are called one at a time, by one worker at passive level.
 * Exceptions: AtcPortControllerEvent and AtcPortRole only store a value; they
 * may be called from anywhere, also from inside an operation.
 */
#ifndef ATC_PORT_H
#define ATC_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "axd_altmode.h"
#include "axd_dptx.h"
#include "axd_hpm.h"

typedef struct ATC_CONTROLLER {
  uint32_t Status;
  uint32_t DataStatus;
  bool PlugEvent; /* a cable came or went since the last read */
  bool DataEvent; /* the data status was written since the last read */
  bool AnyEvent;  /* these or any other: the pin was active for a reason */
} ATC_CONTROLLER;

/* What the port tells the display driver. */
typedef enum ATC_EVENT_KIND {
  AtcEventAvailable = 1, /* Value = DP lanes.  A new epoch begins. */
  AtcEventHpd,           /* Value = level */
  AtcEventHpdPulse,
  AtcEventGoing,  /* stop the link and answer with AtcRequestRelease */
  AtcEventAnswer, /* Id, Value = 1 done, 0 refused */
} ATC_EVENT_KIND;

typedef struct ATC_EVENT {
  ATC_EVENT_KIND Kind;
  uint32_t Epoch;
  uint32_t Id;
  uint32_t Value;
  uint64_t Deadline; /* AtcEventGoing: the port goes on without an answer */
} ATC_EVENT;

typedef struct ATC_PORT_OPS {
  uint64_t (*Now)(void *context); /* microseconds */
  /* Clears the pending events, then reads the state.  False: no state, but the
   * two event fields are valid: they may have been cleared already. */
  bool (*ReadController)(void *context, ATC_CONTROLLER *controller);

  /* The PHY.  Called only while the USB controller is in reset. */
  bool (*PhySet)(void *context, AXD_PHY_MODE mode, bool flipped);
  /* The USB controller out of reset, as host, but not running. */
  bool (*UsbUp)(void *context, bool superSpeed);
  /* The USB controller into reset.  Also after a failed UsbUp. */
  void (*UsbDown)(void *context);
  /* True only if registers prove it. */
  bool (*XhciHalted)(void *context);
  void (*XhciStop)(void *context);
  /* The USB controller can reach the memory of Windows and nothing else. */
  bool (*DartReady)(void *context);
  /* Tells the operating system to create or remove the USB host. */
  void (*Report)(void *context, bool host);

  /* The display crossbar.  A route exists only in a DP mode of the PHY. */
  bool (*Route)(void *context, uint32_t pipe);
  void (*Unroute)(void *context);
  bool (*LinkRate)(void *context, uint32_t mbps);
  void (*Event)(void *context, const ATC_EVENT *event);
} ATC_PORT_OPS;

typedef struct ATC_PORT_CONFIG {
  const AXD_HPM_PROFILE *Controller;
  bool DisplayAllowed; /* false: DP alternate modes are treated as USB */
  uint64_t PollPeriod; /* no interrupt: read the controller so often; or 0 */
} ATC_PORT_CONFIG;

/* What the hardware is, or should be, set to. */
typedef struct ATC_SETTING {
  AXD_PHY_MODE Mode;
  bool Flipped;
  uint32_t Plug; /* number of the plug-in */
} ATC_SETTING;

/* Why nothing happens at the moment.  For the event log only. */
typedef enum ATC_WAIT {
  AtcWaitNothing = 0,
  AtcWaitDisplay,   /* the display driver has not released the port */
  AtcWaitHost,      /* the USB host has not been created yet */
  AtcWaitRemoval,   /* the USB host has not been removed; no time limit */
  AtcWaitHalt,      /* the USB controller still runs; no time limit */
  AtcWaitSettle,    /* short fixed pauses */
  AtcWaitResting,   /* set-up failed twice; until the next change */
} ATC_WAIT;

typedef struct ATC_PORT {
  const ATC_PORT_OPS *Ops;
  void *Context;
  ATC_PORT_CONFIG Config;

  volatile bool ControllerEvent;
  volatile bool HostRole; /* the operating system owns a USB host */

  /* The controller. */
  bool ReadFailed; /* its interrupt must stay masked */
  uint32_t ReadFailures;
  bool PlugEvent; /* kept until a read succeeds */
  bool DataEvent;
  uint64_t ReadAgain; /* 0 = nothing planned */
  ATC_SETTING Seen;
  uint64_t SeenAt;
  bool Hpd;
  bool HpdPulse;
  bool HpdLost;         /* low and high again between two reads */
  uint32_t DataStatus;  /* of the last read */

  /* The hardware. */
  ATC_SETTING Now;
  bool UsbUp;
  bool Reported; /* the last report was "host" */
  uint64_t ReportedAt;
  uint64_t SettleUntil;
  uint64_t RunningSince; /* the USB controller should be halted, but is not */
  uint64_t HaltedSince;
  bool Dismissed; /* the present host has been told to go */

  /* Set-up that failed. */
  uint32_t Failures;
  uint64_t TryAgain;

  /* Power. */
  bool Asleep;
  bool Restore; /* first the setting from before the sleep */
  ATC_SETTING Before;

  /* The display driver. */
  bool Listener;
  uint32_t Epoch;
  bool Offered;
  bool Told; /* the listener knows of this epoch */
  bool HpdTold;
  bool Claimed;
  uint32_t Pipe;
  bool Going;
  uint64_t GoingUntil;

  ATC_WAIT Wait;
  uint64_t Next;
} ATC_PORT;

/* The hardware is off, the USB controller is in reset. */
void AtcPortInit(ATC_PORT *port, const ATC_PORT_CONFIG *config,
                 const ATC_PORT_OPS *ops, void *context);

/* Returns the time of the next call, 0 = only after an event. */
uint64_t AtcPortRun(ATC_PORT *port);

/* From the interrupt; the caller masks it until a run has read the controller
 * (ReadFailed is false). */
static inline void AtcPortControllerEvent(ATC_PORT *port) {
  port->ControllerEvent = true;
}
/* From now on: how often to look without an interrupt; 0 = never. */
void AtcPortPoll(ATC_PORT *port, uint64_t period);
/* The operating system has created (true) or removed the USB host. */
static inline void AtcPortRole(ATC_PORT *port, bool host) {
  port->HostRole = host;
}

/* Everything off, without asking the operating system: its USB host sleeps or
 * is gone.  Complete when AtcPortIsOff.  The power may then be cut. */
void AtcPortSleep(ATC_PORT *port);
bool AtcPortIsOff(const ATC_PORT *port);
/* The power is back and the hardware is off, whatever AtcPortIsOff said before.
 * A USB host that still exists finds its controller working after the runs until
 * AtcPortIsRestored. */
void AtcPortWake(ATC_PORT *port);
bool AtcPortIsRestored(const ATC_PORT *port);

/* ---- the display driver --------------------------------------------------- */

/* The listener is told everything from the beginning. */
void AtcPortListen(ATC_PORT *port, bool listener);

typedef enum ATC_REQUEST_KIND {
  AtcRequestAcquire = 1, /* Value = display pipe */
  AtcRequestLink,        /* Link */
  AtcRequestRelease,
} ATC_REQUEST_KIND;

typedef struct ATC_REQUEST {
  ATC_REQUEST_KIND Kind;
  uint32_t Epoch; /* a request for an earlier epoch is refused */
  uint32_t Id;
  uint32_t Value;
  AXD_PHY_OP Link;
} ATC_REQUEST;

/* Ends with one AtcEventAnswer before it returns. */
void AtcPortRequest(ATC_PORT *port, const ATC_REQUEST *request);

/* ---- policy, for tests ---------------------------------------------------- */

AXD_PHY_MODE AtcPortMode(const AXD_HPM_PORT_STATUS *status,
                         bool displayAllowed);
uint32_t AtcPortLanes(AXD_PHY_MODE mode);

#endif
