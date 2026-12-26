/* SPDX-License-Identifier: MIT */
/*
 * DisplayPort alternate mode policy for the USB-C ports of an Apple SoC
 * machine and the external display pipes they share.
 *
 * Nothing machine-specific is compiled in: the number of ports and pipes,
 * which ports each pipe's display crossbar reaches, each port's crossbar
 * DFP endpoint, native DP DFP port, ATC instance and die come from an
 * AXD_PLATFORM table generated from the machine's ADT
 * (tools/tb_extdisplay/gen_platform.py, platform/axd_platform_<machine>.h).
 * Example: the MacBook Air M1 table has two ports and one pipe (dispext0 reaching atc0
 * and atc1 through display-crossbar0), so one external display at a time.
 * DFP ports other than the native one are tunnelled DP-IN adapters of the
 * ACIO router, out of scope here.
 * Pin assignments follow the VESA DisplayPort Alt Mode on USB Type-C
 * standard: C and E = four DP lanes (USB 2.0 only), D = two DP lanes plus
 * USB SuperSpeed; A, B and F are deprecated and refused.
 *
 * Inputs are normalized port events; the decoding of controller registers
 * into these events lives with the port-controller driver.  Outputs are an
 * ordered list of actions for the owners of the PHY, crossbar, DCPEXT and the
 * WDDM target.  The teardown order never changes PHY mode under a live link,
 * and every PHY mode change is bracketed by UsbStop/UsbStart because the ATC
 * PHY cannot switch modes while DWC3 is running (Asahi dwc3-apple.c).
 */
#ifndef AXD_ALTMODE_H
#define AXD_ALTMODE_H

#include <stdbool.h>
#include <stdint.h>

#define AXD_MAX_PORTS 8u
#define AXD_MAX_PIPES 4u
#define AXD_MAX_ACTIONS 12u
#define AXD_NO_PORT 0xffu
#define AXD_NO_PIPE 0xffu

/* Per-machine description (generated from the ADT). */
typedef struct AXD_PORT_DESC {
  uint8_t AtcIndex;      /* ATC PHY instance (DPTX remote-port "atc" field) */
  uint8_t Die;           /* SoC die (DPTX remote-port "die" field) */
  uint8_t DfpEndpoint;   /* index in the crossbar's dfp-endpoints list */
  uint8_t NativeDfpPort; /* dp-switch-dfp-port of atcN-dpphy */
} AXD_PORT_DESC;

typedef struct AXD_PIPE_DESC {
  uint8_t RouteMask; /* bit n: the pipe's crossbar reaches port n */
  uint8_t Core;      /* DPTX remote-port "core" field */
} AXD_PIPE_DESC;

typedef struct AXD_PLATFORM {
  uint8_t PortCount;
  uint8_t PipeCount;
  AXD_PORT_DESC Ports[AXD_MAX_PORTS];
  AXD_PIPE_DESC Pipes[AXD_MAX_PIPES];
} AXD_PLATFORM;

typedef enum AXD_PHY_MODE {
  AxdPhyOff = 0,
  AxdPhyUsb2,
  AxdPhyUsb3,
  AxdPhyUsb3Dp2, /* pin assignment D */
  AxdPhyDp4,     /* pin assignments C/E */
} AXD_PHY_MODE;

typedef enum AXD_PORT_STATE {
  AxdPortDetached = 0,
  AxdPortUsb,           /* attached, no DP configured */
  AxdPortDpConfigured,  /* PHY in a DP mode, HPD low */
  AxdPortDpPipeBusy,    /* HPD high but every reachable pipe is in use */
  AxdPortDpLinkPending, /* pipe routed, DCPEXT training */
  AxdPortDpActive,      /* link up, target reported connected */
  AxdPortDpLinkFailed,  /* training failed; waits for HPD low or exit */
} AXD_PORT_STATE;

typedef enum AXD_EVENT_KIND {
  AxdEvAttach = 1,  /* A = orientation flipped, B = USB3 capable partner */
  AxdEvDetach,
  AxdEvDpConfigure, /* A = pin assignment letter ('C', 'D', 'E') */
  AxdEvHpd,         /* A = level, B = IRQ_HPD pulse */
  AxdEvDpExit,
  AxdEvLinkResult,  /* A = 1 trained, 0 failed (from the DCPEXT owner) */
  AxdEvPhyResult,   /* A = 1 PHY is in the requested DP mode, 0 failed.
                       PHY changes are asynchronous (requested by the guest
                       port driver after it stopped xHCI); no crossbar or
                       DPTX action happens before this confirms DP mode. */
} AXD_EVENT_KIND;

typedef struct AXD_EVENT {
  AXD_EVENT_KIND Kind;
  uint8_t Port;
  uint32_t A;
  uint32_t B;
} AXD_EVENT;

typedef enum AXD_ACTION_KIND {
  AxdActPhyMode = 1,   /* Port, Value = AXD_PHY_MODE, Value2 = flipped */
  AxdActUsbStop,       /* Port: the USB controller must release the PHY
                          (DWC3/xHCI down) before the mode changes */
  AxdActUsbStart,      /* Port, Value = 1 if SuperSpeed is usable after it */
  AxdActXbarRoute,     /* Port, Pipe, Value = crossbar DFP endpoint,
                          Value2 = DFP port (native atcN-dpphy port) */
  AxdActXbarRelease,   /* Port */
  AxdActDptxConnect,   /* Port, Value = DPTX remote target word */
  AxdActDptxHpd,       /* Port, Value = level */
  AxdActDptxIrqHpd,    /* Port */
  AxdActDptxRelease,   /* Port */
  AxdActTarget,        /* Port, Value = 1 connected / 0 disconnected */
} AXD_ACTION_KIND;

typedef struct AXD_ACTION {
  AXD_ACTION_KIND Kind;
  uint8_t Port;
  uint8_t Pipe; /* AXD_NO_PIPE for USB/PHY actions */
  uint32_t Value;
  uint32_t Value2;
} AXD_ACTION;

typedef struct AXD_ACTIONS {
  uint32_t Count;
  AXD_ACTION Items[AXD_MAX_ACTIONS];
  bool Overflow;
} AXD_ACTIONS;

typedef struct AXD_PORT {
  AXD_PORT_STATE State;
  bool Flipped;
  bool Usb3Partner;
  uint8_t PinAssignment;
  AXD_PHY_MODE PhyMode;
  bool HpdLevel;
  bool TargetConnected;
  bool PhyReady; /* DP mode confirmed by AxdEvPhyResult */
  uint8_t Pipe;  /* pipe owned, AXD_NO_PIPE if none */
} AXD_PORT;

typedef enum AXD_RESULT {
  AxdOk = 0,
  AxdIgnoredDisabledPort, /* e.g. the port carrying the m1n1 proxy link */
  AxdRejected,            /* event invalid in the current state */
  AxdBadEvent,
} AXD_RESULT;

typedef struct AXD_CONTROLLER {
  const AXD_PLATFORM *Platform;
  AXD_PORT Ports[AXD_MAX_PORTS];
  uint8_t PipeOwner[AXD_MAX_PIPES]; /* AXD_NO_PORT when free */
  uint8_t EnabledMask;
  uint32_t Rejected;
} AXD_CONTROLLER;

/* False when the platform table is inconsistent (counts out of range, a
 * pipe that reaches no port or a port beyond PortCount). */
bool AxdPlatformValid(const AXD_PLATFORM *platform);
bool AxdControllerInit(AXD_CONTROLLER *ctl, const AXD_PLATFORM *platform,
                       uint8_t enabledMask);
AXD_RESULT AxdControllerHandle(AXD_CONTROLLER *ctl, const AXD_EVENT *event,
                               AXD_ACTIONS *actions);

/* m1n1 USB mailbox contract (USB session DESIGN 5.4, m1n1 branch
 * usb/typec-dma-policy): EL2 posts PHY_PLAN (0x40) + PLAN_SEQ (0x44); the
 * guest port driver answers with PHY_REQUEST (0x2c) echoing the plan and
 * REQUEST_SEQ (0x48); PHY_RESULT (0x30) is fed back as AxdEvPhyResult. */
#define AXD_MBX_PHY_REQUEST 0x2cu
#define AXD_MBX_PHY_RESULT 0x30u
#define AXD_MBX_PHY_PLAN 0x40u
#define AXD_MBX_PLAN_SEQ 0x44u
#define AXD_MBX_REQUEST_SEQ 0x48u
#define AXD_PLAN_HOST (1u << 8)
#define AXD_PLAN_FLIPPED (1u << 9)
#define AXD_PLAN_SUPERSPEED (1u << 10)
#define AXD_PLAN_REASON_SHIFT 12u
#define AXD_PLAN_VALID (1u << 31)

typedef enum AXD_PLAN_REASON {
  AxdPlanAttach = 0,
  AxdPlanDpEnter = 1, /* DP enter or reconfigure */
  AxdPlanDpExit = 2,
  AxdPlanDetach = 3,
} AXD_PLAN_REASON;

/* Encode a PHY_PLAN word.  Mode codes: 0 OFF, 1 USB2, 2 USB3, 3 DP,
 * 4 USB3_DP (= HV_TYPEC_PHY_* in m1n1 hv_usb_typec.h).  OFF requires HOST,
 * SUPERSPEED and FLIPPED clear (detach plan); SUPERSPEED without HOST and
 * SUPERSPEED in USB2 or four-lane DP mode are refused. */
bool AxdPhyPlanEncode(AXD_PHY_MODE mode, bool host, bool flipped,
                      bool superspeed, AXD_PLAN_REASON reason,
                      uint32_t *word);

/* PHY_RESULT code -> AxdEvPhyResult: 1 done -> ok; 2..8 refused/failed ->
 * not ok; 0 pending (or unknown codes) -> no event (returns false). */
bool AxdPhyResultToEvent(uint32_t code, uint8_t port, AXD_EVENT *event);

/* Pin assignment -> PHY mode and DP lane count; false for refused letters. */
bool AxdPinAssignment(uint8_t letter, AXD_PHY_MODE *mode, uint32_t *lanes);
uint32_t AxdPhyModeDpLanes(AXD_PHY_MODE mode);

#endif
