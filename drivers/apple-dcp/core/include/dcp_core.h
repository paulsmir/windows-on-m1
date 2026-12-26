/* SPDX-License-Identifier: MIT */
/*
 * The DCP of one display pipe as a state machine: start, link, modes, frames,
 * stop.  It never waits.  The caller runs it after an interrupt, after a
 * request and at the time DcpCoreRun returns.
 *
 * Contexts.  DcpCoreInterrupt is the only function that reads the mailbox; it
 * may run at device IRQL and beside the others.  All other functions of one
 * core must be serialized by the caller.  DcpCoreRun(passive = false) uses
 * only Send and Now of the hardware functions; if it meets work that needs
 * more, it sets NeedPassive and stops there.
 *
 * Order of calls and what they mean was taken from this project's m1n1
 * (dcp_ext.c, dcp_iomfb_bootstrap.c, dcp_iomfb_resources.c, dptx_port_ep.c;
 * MIT) and from Asahi Linux (dcp.c, iomfb_template.c, dptxep.c, afk.c;
 * GPL-2.0-only OR MIT, used under MIT).
 */
#ifndef DCP_CORE_H
#define DCP_CORE_H

#include "axd_dptx.h"
#include "dcp_afk.h"
#include "dcp_iomfb.h"
#include "dcp_modes.h"
#include "dcp_rtkit.h"

/* ---- what the platform provides ------------------------------------------ */

#define DCP_DEVICE_PAGE 0x4000u /* smallest mapping of the DARTs */

typedef enum DCP_SPACE {
  DcpSpaceFirmware = 0, /* the coprocessor's own DART */
  DcpSpacePiodma,       /* register DMA stream of the display DART */
} DCP_SPACE;

typedef struct DCP_MEMORY {
  uint8_t *Cpu;
  uint64_t Physical;
  size_t Size;
} DCP_MEMORY;

typedef struct DCP_HW_OPS {
  uint64_t (*Now)(void *context); /* microseconds, monotonic */
  bool (*Send)(void *context, uint8_t endpoint, uint64_t message);
  bool (*Receive)(void *context, uint8_t *endpoint, uint64_t *message);

  /* The rest needs PASSIVE level. */
  uint64_t (*WallClock)(void *context); /* milliseconds since 1970 */
  /*
   * DcpOk only when the coprocessor is confirmed not to run.  The core stops
   * reading the mailbox before this call; the function must first wait for a
   * DcpCoreInterrupt that still runs on another processor.
   */
  DCP_STATUS (*Reset)(void *context);
  DCP_STATUS (*StartCpu)(void *context);
  /* Zeroed, uncached or coherent, aligned to 16 KiB, size a multiple of it. */
  bool (*Allocate)(void *context, size_t size, DCP_MEMORY *memory);
  void (*Free)(void *context, const DCP_MEMORY *memory);
  /*
   * Addresses are as the device sees them.  *address = 0 asks for any address
   * with that alignment, otherwise for exactly this one.  DcpInvalid: the
   * device may know the address in spite of the failure, only a reset helps.
   * Any other error: refused, nothing changed.
   */
  DCP_STATUS (*Map)(void *context, DCP_SPACE space, uint64_t physical,
                    uint64_t size, uint64_t alignment, uint64_t *address);
  /* DcpOk only when the device can no longer reach the memory. */
  DCP_STATUS (*Unmap)(void *context, DCP_SPACE space, uint64_t address,
                      uint64_t size);
  /* CPU view of a buffer inside the firmware's own image, or NULL. */
  uint8_t *(*Resolve)(void *context, uint64_t address, size_t size);
  /* Register block "index" of this pipe, as the firmware counts them. */
  bool (*Register)(void *context, uint32_t index, uint64_t *physical,
                   uint64_t *size);
  /* PHY request.  DcpBusy: DcpCoreLinkDone with the same id follows. */
  DCP_STATUS (*Link)(void *context, const AXD_PHY_OP *op, uint32_t id);
} DCP_HW_OPS;

/* ---- one row per chip and pipe ------------------------------------------- */

typedef enum DCP_ROLE {
  DcpRoleIdle = 0, /* started because the firmware expects it, not used */
  DcpRoleMonitor,  /* reads the EDID */
  DcpRoleLink,     /* DisplayPort transmitter */
} DCP_ROLE;

typedef struct DCP_ENDPOINT_ROW {
  uint8_t Number;
  uint8_t Role; /* DCP_ROLE */
  bool Required;
  uint32_t CommandSize; /* request and reply buffer, 0 = no commands */
  uint32_t Unit;        /* of the service that is used */
  const char *Name;     /* its EPICName */
} DCP_ENDPOINT_ROW;

#define DCP_MAX_ENDPOINTS 6u

typedef struct DCP_PIPE_ROW {
  const char *Label; /* for logs only */
  const DCP_IOMFB_ABI *Abi;
  uint16_t RtkitMin, RtkitMax;
  uint32_t EndpointCount;
  DCP_ENDPOINT_ROW Endpoints[DCP_MAX_ENDPOINTS];
  uint32_t LinkCore, LinkDie;
  /* Bandwidth words the firmware rings itself. */
  uint32_t ScratchRegister, ScratchOffset;
  uint32_t DoorbellRegister, DoorbellBit;
  uint64_t ClockHz;
  DCP_PIPE_LIMITS Planes;
  DCP_LIMITS Modes;
  DCP_SWAP_STYLE Style;
} DCP_PIPE_ROW;

/* ---- events -------------------------------------------------------------- */

typedef enum DCP_JOB_KIND {
  DcpJobNone = 0,
  DcpJobBringUp,
  DcpJobConnect,
  DcpJobDisconnect,
  DcpJobReadEdid,
  DcpJobPowerOn,
  DcpJobSetMode,
  DcpJobPowerOff,
  DcpJobStop,
} DCP_JOB_KIND;

typedef enum DCP_EVENT_KIND {
  DcpEventReady = 1,    /* the core accepts requests */
  DcpEventFailed,       /* Value = DCP_FAILURE; call DcpCoreReset */
  DcpEventJobDone,      /* Job, Status, Value = result word */
  DcpEventHotPlug,      /* Value = 1 connected */
  DcpEventModes,        /* Timings changed */
  DcpEventAttributes,   /* Attributes changed */
  DcpEventEdid,         /* Edid changed */
  DcpEventFrameDone,    /* Cookie, Status, Time */
  DcpEventFrameRetired, /* Cookie: the hardware no longer reads it */
} DCP_EVENT_KIND;

/*
 * Every accepted frame gives exactly one FrameDone, then exactly one
 * FrameRetired.  Exception: a poisoned core gives FrameDone but no
 * FrameRetired for a frame that the hardware may still read; its memory must
 * be kept.  Status of FrameDone:
 *   DcpOk           on the screen since Time
 *   DcpBusy         replaced by a newer frame before it was sent
 *   DcpEmpty        no display: finished without hardware
 *   DcpInvalid      refused or dropped by the firmware, or never confirmed
 */
typedef struct DCP_EVENT {
  uint8_t Kind; /* DCP_EVENT_KIND */
  uint8_t Job;  /* DCP_JOB_KIND */
  DCP_STATUS Status;
  uint32_t Value;
  uint64_t Cookie;
  uint64_t Time;
} DCP_EVENT;

typedef enum DCP_FAILURE {
  DcpFailNone = 0,
  DcpFailStartCpu,
  DcpFailBootTimeout,
  DcpFailRtkit,
  DcpFailCrashed,
  DcpFailMemory,
  DcpFailEndpoint,
  DcpFailService,
  DcpFailIomfb,
  DcpFailCallTimeout,
  DcpFailSendQueue,
  DcpFailInbox,
  DcpFailEvents,
  DcpFailFrames,
} DCP_FAILURE;

/* ---- state --------------------------------------------------------------- */

typedef enum DCP_CORE_STATE {
  DcpCoreOff = 0,
  DcpCoreBooting,
  DcpCoreReady,
  DcpCoreStopped,  /* firmware quiet, still mapped */
  DcpCoreFailed,   /* needs DcpCoreReset */
  DcpCorePoisoned, /* reset or unmap not confirmed: stays so until reboot */
} DCP_CORE_STATE;

#define DCP_MAX_BLOCKS 128u
#define DCP_MAX_REGISTERS 16u
#define DCP_MAX_SERVICES 8u
#define DCP_MAX_JOBS 8u
#define DCP_MAX_EVENTS 64u
#define DCP_MAX_OUT 64u
#define DCP_INBOX 256u /* power of two */
#define DCP_MAX_HELD 5u
#define DCP_MAX_TIMINGS 128u
#define DCP_AP_REPLY 256u
#define DCP_CALL_OUTPUT 32u

typedef struct DCP_BLOCK {
  bool Used;
  bool Private;  /* ours: the firmware must not name it */
  bool Owned;    /* Memory must be freed */
  bool Firmware; /* mapped there at Address */
  bool Piodma;
  uint32_t Prepared;
  DCP_MEMORY Memory;
  uint64_t Address;
  uint64_t MapSize;
} DCP_BLOCK;

typedef struct DCP_MAIL {
  uint64_t Message;
  uint8_t Endpoint;
} DCP_MAIL;

typedef struct DCP_ENDPOINT {
  const DCP_ENDPOINT_ROW *Row;
  bool Begun;
  bool RxPending; /* the ring may hold unread entries */
  DCP_AFK Afk;
  uint16_t Sequence;
  uint16_t CommandTag;
  bool HasService;
  uint32_t Channel;
  DCP_BLOCK *Tx, *Rx, *Scratch;
  /* One command. */
  bool CommandBusy;
  uint16_t Group;
  uint32_t Command;
  uint32_t CommandSize;
  /* One answer to a call of the firmware that is not sent yet. */
  bool ApPending, ApWaitsLink;
  uint32_t ApLinkId;
  uint32_t ApChannel;
  uint16_t ApTag;
  uint32_t ApSize;
  uint64_t ApDue;
  uint8_t ApReply[DCP_EPIC_AP_CALL_SIZE + DCP_AP_REPLY];
} DCP_ENDPOINT;

typedef struct DCP_NEST {
  DCP_IOMFB_EVENT Event;
  uint32_t Index;
  bool Ready; /* its call has ended; it goes on when it is the innermost */
} DCP_NEST;

typedef struct DCP_JOB {
  uint8_t Kind;
  uint32_t A, B;
  uint32_t Epoch; /* when it was requested */
} DCP_JOB; /* meaning of A and B: dcp_core_display.c */

typedef enum DCP_FRAME_STATE {
  DcpFrameIdle = 0,
  DcpFrameStarting,
  DcpFrameStarted, /* id known, submit not sent yet */
  DcpFrameSubmitting,
  DcpFrameShowing,
} DCP_FRAME_STATE;

typedef struct DCP_HELD {
  uint64_t Cookie;
  uint32_t SwapId;
  bool Reported;
} DCP_HELD;

typedef struct DCP_CORE {
  /* Caller sets these through DcpCoreInit. */
  const DCP_PIPE_ROW *Row;
  const DCP_HW_OPS *Ops;
  void *Context;

  DCP_CORE_STATE State;
  DCP_FAILURE Failure;
  bool NeedPassive; /* run again with passive = true */
  bool Passive;
  bool Progress;
  volatile bool Listening; /* the interrupt may read the mailbox */
  uint32_t LinkId;         /* of the last Link request, never used twice */

  DCP_MAIL In[DCP_INBOX];
  volatile uint32_t InHead; /* written by the interrupt only */
  volatile uint32_t InTail; /* written by DcpCoreRun only */
  DCP_MAIL Out[DCP_MAX_OUT];
  uint32_t OutHead, OutCount;
  DCP_EVENT Events[DCP_MAX_EVENTS];
  uint32_t EventHead, EventCount;
  uint32_t OldLists; /* mode lists dropped: no monitor had been asked for */

  /* Everything from here on is cleared by DcpCoreReset. */
  uint64_t HeldSince;   /* mail waits for a passive run since then, 0 = none */
  bool Judge;           /* all mail is handled: deadlines count now */
  uint32_t LimitedRuns; /* in a row that ended at the limit */
  uint64_t PassTime;    /* one pass compares all deadlines with one time */
  uint64_t SendTried;   /* the mailbox was full then, 0 = it is not */
  uint64_t SendWaited;  /* for how long, without the times we did not look */
  uint32_t Boot; /* step */
  uint32_t BootEndpoint;
  uint64_t BootDeadline;
  DCP_RTK Rtk;
  uint8_t *CrashText; /* the firmware's crash report, valid until reset */
  size_t CrashSize;
  DCP_ENDPOINT Endpoints[DCP_MAX_ENDPOINTS];
  DCP_BLOCK Blocks[DCP_MAX_BLOCKS]; /* [0] unused: 0 means "none" */
  struct {
    bool Used;
    uint32_t Index;
    uint64_t Address, Size;
  } Registers[DCP_MAX_REGISTERS];

  /* IOMFB. */
  DCP_IOMFB Iomfb;
  uint64_t SharedAddress;
  DCP_NEST Nest[2 * DCP_IOMFB_MAX_DEPTH]; /* innermost last */
  uint32_t NestDepth;
  bool Stashed; /* a callback waits for passive level */
  DCP_IOMFB_EVENT Stash;
  DCP_PROPERTY Property;
  uint32_t UnknownCallbacks;
  uint16_t LastUnknown;
  uint8_t CallOwner; /* 0 none, 1 job, 2 frame */
  const uint8_t *Reply; /* of the last service call, private copy */
  uint32_t ReplySize;

  /* Requests. */
  DCP_JOB Jobs[DCP_MAX_JOBS]; /* [0] runs */
  uint32_t JobCount;
  uint32_t Step;
  bool StepSent, StepDone;
  DCP_STATUS StepStatus; /* what the service answered */
  uint64_t StepDeadline;
  uint32_t JobValue;
  uint8_t Output[DCP_CALL_OUTPUT];

  /* Display. */
  AXD_DPTX_PORT Port;
  uint32_t LinkTarget;
  bool Connected; /* by the host: the cable is there */
  bool MonitorAsked; /* the firmware has been told to look for this monitor */
  bool PropertyOld;  /* the transfer under way is about an earlier monitor */
  uint32_t Epoch; /* grows whenever the picture is lost */
  bool Powered;
  bool MainDisplay;
  bool ModeValid;
  uint32_t ScreenWidth, ScreenHeight; /* 0: no mode since power-on */
  DCP_TIMING *Timings;
  uint32_t TimingCount;
  DCP_TIMING_COUNTS TimingCounts;
  DCP_ATTRIBUTES Attributes;
  uint8_t *Edid;
  size_t EdidSize;

  /* Frames. */
  bool HasNext;
  DCP_FRAME Next;
  uint64_t NextCookie;
  DCP_FRAME_STATE FrameState;
  DCP_FRAME Frame;
  DCP_HELD Active; /* until it is submitted; then the last of Held */
  uint64_t FrameDeadline;
  uint64_t WaitDeadline; /* a frame waits for the channel, 0 = none */
  bool EarlyDone; /* completed before its submit was acknowledged */
  bool ClearAll;
  uint32_t HeldCount;
  DCP_HELD Held[DCP_MAX_HELD]; /* the hardware may read these, oldest first */
  uint32_t MissedFrames;
  uint32_t BlankId; /* swap that blanks the screen, 0 = none */
  bool BlankDone;   /* it is on the screen: no frame is read any more */
  uint8_t *Submit;
} DCP_CORE;

void DcpCoreInit(DCP_CORE *core, const DCP_PIPE_ROW *row, const DCP_HW_OPS *ops,
                 void *context);

/*
 * PASSIVE.  Resets the coprocessor, then starts it.  Ready or Failed follows.
 * DcpInvalid with the state still Off: the reset was refused before anything
 * of ours was mapped, so it may be tried again.
 */
DCP_STATUS DcpCoreStart(DCP_CORE *core);

/*
 * PASSIVE, any state.  Stops the coprocessor by a reset, removes all mappings,
 * frees the memory and finishes all requests and frames.  DcpInvalid: not
 * confirmed; nothing was freed and the core cannot be started again.
 */
DCP_STATUS DcpCoreReset(DCP_CORE *core);

/*
 * Interrupt: empties the mailbox.  False: the line stays asserted, so mask it.
 * Either the inbox is full: call again after DcpCoreRun and unmask on true.  Or
 * the core does not listen (off, in a reset, poisoned) and did not touch the
 * mailbox: unmask after the next successful DcpCoreStart.
 */
bool DcpCoreInterrupt(DCP_CORE *core);

/*
 * Returns the time of the next deadline, 0 if there is none.  The work of one
 * call is limited; a time that is not in the future means that more is
 * waiting: run again, from a new DPC.
 */
uint64_t DcpCoreRun(DCP_CORE *core, bool passive);

bool DcpCoreNextEvent(DCP_CORE *core, DCP_EVENT *event);

/* ---- requests; each ends in one JobDone ---------------------------------- */

/*
 * lanes and rate: what the port offers.  port: number of the PHY.  Value of
 * JobDone: lanes in use, 0 if no link came up within two seconds.
 */
DCP_STATUS DcpCoreConnect(DCP_CORE *core, uint32_t port, uint32_t lanes,
                          uint32_t maxRateCode);
/* Takes effect at once for frames; the firmware is told in order.  Timings,
 * Attributes and Edid of the monitor are gone. */
DCP_STATUS DcpCoreDisconnect(DCP_CORE *core);
/* DcpEmpty: the display was lost after the request. */
DCP_STATUS DcpCoreReadEdid(DCP_CORE *core);
DCP_STATUS DcpCorePowerOn(DCP_CORE *core);
/*
 * Both ids from Timings; what is not listed there or is over the limits of the
 * pipe gives JobDone(DcpInvalid).  DcpEmpty: the display was lost after the
 * request; the list may have changed, choose again.  Value is the firmware's
 * own answer: 2 on the internal panel, not yet known for a monitor.
 */
DCP_STATUS DcpCoreSetMode(DCP_CORE *core, uint32_t timingId, uint32_t colorId);
/*
 * Frames retire here if the blank picture was confirmed.  Otherwise, for
 * example without a cable, the last ones retire with the next frame that is
 * shown or with DcpCoreReset.
 */
DCP_STATUS DcpCorePowerOff(DCP_CORE *core);
/* Powers down and quiets the firmware.  DcpCoreReset comes next. */
DCP_STATUS DcpCoreStop(DCP_CORE *core);

/* The port driver has carried out Link request id.  Late answers are ignored.
 * Run the core afterwards: the answer to the firmware goes out there. */
void DcpCoreLinkDone(DCP_CORE *core, uint32_t id, DCP_STATUS status);

/*
 * Queues a frame; the latest one wins.  DcpBusy: no mode is set now.  The
 * buffers stay with the hardware until FrameRetired.  NULL: a black picture;
 * its FrameDone means that no earlier buffer is read any more.
 */
DCP_STATUS DcpCorePresent(DCP_CORE *core, const DCP_FRAME *frame,
                          uint64_t cookie);

#endif
