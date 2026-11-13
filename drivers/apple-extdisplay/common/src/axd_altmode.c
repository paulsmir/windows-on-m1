/* SPDX-License-Identifier: MIT */
#include "axd_altmode.h"
#include "axd_dptx.h"

static void EmitP(AXD_ACTIONS *a, AXD_ACTION_KIND kind, uint8_t port,
                  uint8_t pipe, uint32_t value, uint32_t value2) {
  if (a->Count >= AXD_MAX_ACTIONS) {
    a->Overflow = true;
    return;
  }
  a->Items[a->Count].Kind = kind;
  a->Items[a->Count].Port = port;
  a->Items[a->Count].Pipe = pipe;
  a->Items[a->Count].Value = value;
  a->Items[a->Count].Value2 = value2;
  a->Count++;
}

static void Emit(AXD_ACTIONS *a, AXD_ACTION_KIND kind, uint8_t port,
                 uint32_t value, uint32_t value2) {
  EmitP(a, kind, port, AXD_NO_PIPE, value, value2);
}

bool AxdPinAssignment(uint8_t letter, AXD_PHY_MODE *mode, uint32_t *lanes) {
  AXD_PHY_MODE m;
  switch (letter) {
  case 'C':
  case 'E':
    m = AxdPhyDp4;
    break;
  case 'D':
    m = AxdPhyUsb3Dp2;
    break;
  default:
    return false;
  }
  if (mode)
    *mode = m;
  if (lanes)
    *lanes = AxdPhyModeDpLanes(m);
  return true;
}

uint32_t AxdPhyModeDpLanes(AXD_PHY_MODE mode) {
  return mode == AxdPhyDp4 ? 4u : mode == AxdPhyUsb3Dp2 ? 2u : 0u;
}

/* The ATC PHY must not change mode while the USB controller drives it. */
static void SetPhy(AXD_ACTIONS *a, uint8_t port, AXD_PHY_MODE mode,
                   bool flipped, bool superspeed) {
  Emit(a, AxdActUsbStop, port, 0, 0);
  Emit(a, AxdActPhyMode, port, mode, flipped);
  Emit(a, AxdActUsbStart, port, superspeed, 0);
}

static bool IsDpState(AXD_PORT_STATE s) {
  return s == AxdPortDpConfigured || s == AxdPortDpPipeBusy ||
         s == AxdPortDpLinkPending || s == AxdPortDpActive ||
         s == AxdPortDpLinkFailed;
}

static void ResetPort(AXD_PORT *p) {
  p->State = AxdPortDetached;
  p->Flipped = false;
  p->Usb3Partner = false;
  p->PinAssignment = 0;
  p->PhyMode = AxdPhyOff;
  p->HpdLevel = false;
  p->TargetConnected = false;
  p->PhyReady = false;
  p->Pipe = AXD_NO_PIPE;
}

bool AxdPlatformValid(const AXD_PLATFORM *platform) {
  uint32_t i;
  uint32_t ports;

  if (platform == NULL || platform->PortCount == 0 ||
      platform->PortCount > AXD_MAX_PORTS || platform->PipeCount == 0 ||
      platform->PipeCount > AXD_MAX_PIPES)
    return false;
  ports = (1u << platform->PortCount) - 1u;
  for (i = 0; i < platform->PipeCount; i++)
    if (platform->Pipes[i].RouteMask == 0 ||
        (platform->Pipes[i].RouteMask & ~ports) != 0 ||
        platform->Pipes[i].Core > 0xfu)
      return false;
  for (i = 0; i < platform->PortCount; i++)
    if (platform->Ports[i].AtcIndex > 0xfu || platform->Ports[i].Die > 0xfu)
      return false;
  return true;
}

bool AxdControllerInit(AXD_CONTROLLER *ctl, const AXD_PLATFORM *platform,
                       uint8_t enabledMask) {
  uint32_t i;
  if (ctl == NULL || !AxdPlatformValid(platform))
    return false;
  ctl->Platform = platform;
  for (i = 0; i < AXD_MAX_PORTS; i++)
    ResetPort(&ctl->Ports[i]);
  for (i = 0; i < AXD_MAX_PIPES; i++)
    ctl->PipeOwner[i] = AXD_NO_PORT;
  ctl->EnabledMask =
      (uint8_t)(enabledMask & ((1u << platform->PortCount) - 1u));
  ctl->Rejected = 0;
  return true;
}

static uint8_t FreePipeFor(const AXD_CONTROLLER *ctl, uint8_t port) {
  uint8_t pipe;
  for (pipe = 0; pipe < ctl->Platform->PipeCount; pipe++)
    if (ctl->PipeOwner[pipe] == AXD_NO_PORT &&
        (ctl->Platform->Pipes[pipe].RouteMask & (1u << port)) != 0)
      return pipe;
  return AXD_NO_PIPE;
}

static void Allocate(AXD_CONTROLLER *ctl, uint8_t port, uint8_t pipe,
                     AXD_ACTIONS *a) {
  const AXD_PORT_DESC *d = &ctl->Platform->Ports[port];
  ctl->PipeOwner[pipe] = port;
  ctl->Ports[port].Pipe = pipe;
  EmitP(a, AxdActXbarRoute, port, pipe, d->DfpEndpoint, d->NativeDfpPort);
  EmitP(a, AxdActDptxConnect, port, pipe,
        AxdDptxEncodeTarget(ctl->Platform->Pipes[pipe].Core, d->AtcIndex,
                            d->Die),
        0);
  EmitP(a, AxdActDptxHpd, port, pipe, 1, 0);
  ctl->Ports[port].State = AxdPortDpLinkPending;
}

/* Allocate a reachable free pipe, or wait for one. */
static void Request(AXD_CONTROLLER *ctl, uint8_t port, AXD_ACTIONS *a) {
  uint8_t pipe = FreePipeFor(ctl, port);
  if (pipe != AXD_NO_PIPE)
    Allocate(ctl, port, pipe, a);
  else
    ctl->Ports[port].State = AxdPortDpPipeBusy;
}

/* Release the pipe held by `port` (HPD low first, display release, crossbar
 * release, then the WDDM target), then hand it to a waiting port it reaches. */
static void ReleasePipe(AXD_CONTROLLER *ctl, uint8_t port, AXD_ACTIONS *a) {
  AXD_PORT *p = &ctl->Ports[port];
  uint8_t pipe = p->Pipe;
  uint8_t other;

  if (pipe == AXD_NO_PIPE || ctl->PipeOwner[pipe] != port)
    return;
  EmitP(a, AxdActDptxHpd, port, pipe, 0, 0);
  EmitP(a, AxdActDptxRelease, port, pipe, 0, 0);
  EmitP(a, AxdActXbarRelease, port, pipe, 0, 0);
  if (p->TargetConnected) {
    EmitP(a, AxdActTarget, port, pipe, 0, 0);
    p->TargetConnected = false;
  }
  ctl->PipeOwner[pipe] = AXD_NO_PORT;
  p->Pipe = AXD_NO_PIPE;
  for (other = 0; other < ctl->Platform->PortCount; other++) {
    if (other != port && ctl->Ports[other].State == AxdPortDpPipeBusy &&
        (ctl->EnabledMask & (1u << other)) &&
        (ctl->Platform->Pipes[pipe].RouteMask & (1u << other))) {
      Allocate(ctl, other, pipe, a);
      break;
    }
  }
}

static AXD_RESULT Reject(AXD_CONTROLLER *ctl) {
  ctl->Rejected++;
  return AxdRejected;
}

AXD_RESULT AxdControllerHandle(AXD_CONTROLLER *ctl, const AXD_EVENT *event,
                               AXD_ACTIONS *actions) {
  AXD_PORT *p;
  uint8_t port;
  AXD_PHY_MODE mode;

  if (ctl == NULL || ctl->Platform == NULL || event == NULL ||
      actions == NULL)
    return AxdBadEvent;
  actions->Count = 0;
  actions->Overflow = false;
  port = event->Port;
  if (port >= ctl->Platform->PortCount)
    return AxdBadEvent;
  if ((ctl->EnabledMask & (1u << port)) == 0)
    return AxdIgnoredDisabledPort;
  p = &ctl->Ports[port];

  switch (event->Kind) {
  case AxdEvAttach:
    if (p->State != AxdPortDetached)
      return Reject(ctl);
    p->Flipped = event->A != 0;
    p->Usb3Partner = event->B != 0;
    p->PhyMode = p->Usb3Partner ? AxdPhyUsb3 : AxdPhyUsb2;
    p->State = AxdPortUsb;
    SetPhy(actions, port, p->PhyMode, p->Flipped, p->Usb3Partner);
    return AxdOk;

  case AxdEvDetach:
    if (p->State == AxdPortDetached)
      return AxdOk;
    ReleasePipe(ctl, port, actions);
    SetPhy(actions, port, AxdPhyOff, false, false);
    ResetPort(p);
    return AxdOk;

  case AxdEvDpConfigure:
    if (event->A > 0xff || !AxdPinAssignment((uint8_t)event->A, &mode, NULL))
      return Reject(ctl);
    if (p->State == AxdPortDpConfigured && p->PinAssignment == event->A)
      return AxdOk;
    if (p->State != AxdPortUsb)
      return Reject(ctl); /* reconfiguration requires DP exit first */
    p->PinAssignment = (uint8_t)event->A;
    p->PhyMode = mode;
    p->PhyReady = false;
    p->State = AxdPortDpConfigured;
    SetPhy(actions, port, mode, p->Flipped,
           mode == AxdPhyUsb3Dp2 && p->Usb3Partner);
    return AxdOk;

  case AxdEvHpd:
    if (!IsDpState(p->State))
      return Reject(ctl);
    if (event->A) {
      /* A failed link stays failed until HPD drops (sink replug) or DP
       * exits; IRQ_HPD on a failed link does not retrain. */
      p->HpdLevel = true;
      if (p->State == AxdPortDpConfigured) {
        if (!p->PhyReady)
          return AxdOk; /* remembered; acted on at AxdEvPhyResult */
        Request(ctl, port, actions);
      } else if (event->B && (p->State == AxdPortDpActive ||
                              p->State == AxdPortDpLinkPending)) {
        Emit(actions, AxdActDptxIrqHpd, port, 0, 0);
      }
      return AxdOk;
    }
    p->HpdLevel = false;
    ReleasePipe(ctl, port, actions);
    p->State = AxdPortDpConfigured;
    return AxdOk;

  case AxdEvDpExit:
    if (!IsDpState(p->State))
      return Reject(ctl);
    ReleasePipe(ctl, port, actions);
    p->HpdLevel = false;
    p->PhyReady = false;
    p->PinAssignment = 0;
    p->PhyMode = p->Usb3Partner ? AxdPhyUsb3 : AxdPhyUsb2;
    p->State = AxdPortUsb;
    SetPhy(actions, port, p->PhyMode, p->Flipped, p->Usb3Partner);
    return AxdOk;

  case AxdEvPhyResult:
    if (!IsDpState(p->State))
      return AxdOk; /* USB-mode confirmations are not this policy's concern */
    if (!event->A) {
      p->PhyReady = false;
      return Reject(ctl);
    }
    if (p->PhyReady)
      return AxdOk;
    p->PhyReady = true;
    if (p->State == AxdPortDpConfigured && p->HpdLevel)
      Request(ctl, port, actions);
    return AxdOk;

  case AxdEvLinkResult:
    if (p->State != AxdPortDpLinkPending || p->Pipe == AXD_NO_PIPE)
      return Reject(ctl);
    if (event->A) {
      p->State = AxdPortDpActive;
      p->TargetConnected = true;
      EmitP(actions, AxdActTarget, port, p->Pipe, 1, 0);
    } else {
      ReleasePipe(ctl, port, actions);
      p->State = AxdPortDpLinkFailed;
    }
    return AxdOk;

  default:
    return AxdBadEvent;
  }
}

bool AxdPhyPlanEncode(AXD_PHY_MODE mode, bool host, bool flipped,
                      bool superspeed, AXD_PLAN_REASON reason,
                      uint32_t *word) {
  uint32_t code;

  if (word == NULL || (uint32_t)reason > (uint32_t)AxdPlanDetach)
    return false;
  switch (mode) {
  case AxdPhyOff:
    if (host || superspeed || flipped)
      return false;
    code = 0;
    break;
  case AxdPhyUsb2:
    code = 1;
    break;
  case AxdPhyUsb3:
    code = 2;
    break;
  case AxdPhyDp4:
    code = 3;
    break;
  case AxdPhyUsb3Dp2:
    code = 4;
    break;
  default:
    return false;
  }
  if (superspeed && (!host || code == 1 || code == 3))
    return false;
  *word = code | (host ? AXD_PLAN_HOST : 0u) |
          (flipped ? AXD_PLAN_FLIPPED : 0u) |
          (superspeed ? AXD_PLAN_SUPERSPEED : 0u) |
          ((uint32_t)reason << AXD_PLAN_REASON_SHIFT) | AXD_PLAN_VALID;
  return true;
}

bool AxdPhyResultToEvent(uint32_t code, uint8_t port, AXD_EVENT *event) {
  if (event == NULL || code == 0 || code > 8)
    return false;
  event->Kind = AxdEvPhyResult;
  event->Port = port;
  event->A = code == 1 ? 1u : 0u;
  event->B = code;
  return true;
}
