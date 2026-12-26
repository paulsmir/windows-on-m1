/* SPDX-License-Identifier: MIT */
#include "axd_dptx.h"

static uint32_t Get32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t Get64(const uint8_t *p) {
  return (uint64_t)Get32(p) | ((uint64_t)Get32(p + 4) << 32);
}

static void Put32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static void Put64(uint8_t *p, uint64_t v) {
  Put32(p, (uint32_t)v);
  Put32(p + 4, (uint32_t)(v >> 32));
}

static void Zero(uint8_t *p, size_t n) {
  size_t i;
  for (i = 0; i < n; i++)
    p[i] = 0;
}

void AxdDptxPortInit(AXD_DPTX_PORT *port, uint32_t availableLanes,
                     uint32_t maxLinkRateCode, bool standalonePhy) {
  if (port == NULL)
    return;
  port->AvailableLanes = availableLanes;
  port->MaxLinkRateCode = maxLinkRateCode;
  port->StandalonePhy = standalonePhy;
  port->Active = false;
  port->LinkRateCode = 0;
  port->ActiveLanes = 0;
  port->DriveSettings[0] = 0;
  port->DriveSettings[1] = 0;
  port->LinkConfigured = false;
  port->UnhandledCalls = 0;
  port->LastUnhandledCall = 0;
}

uint32_t AxdDptxEncodeTarget(uint32_t core, uint32_t atc, uint32_t die) {
  return ((core & AXD_DPTX_FIELD_MASK) << AXD_DPTX_TARGET_CORE_SHIFT) |
         ((atc & AXD_DPTX_FIELD_MASK) << AXD_DPTX_TARGET_ATC_SHIFT) |
         ((die & AXD_DPTX_FIELD_MASK) << AXD_DPTX_TARGET_DIE_SHIFT) |
         AXD_DPTX_TARGET_CONNECTED;
}

bool AxdDptxDecodeTarget(uint32_t target, uint32_t *core, uint32_t *atc,
                         uint32_t *die) {
  const uint32_t known = 0xfffu | AXD_DPTX_TARGET_CONNECTED;
  if ((target & ~known) != 0 || (target & AXD_DPTX_TARGET_CONNECTED) == 0)
    return false;
  if (core)
    *core = (target >> AXD_DPTX_TARGET_CORE_SHIFT) & AXD_DPTX_FIELD_MASK;
  if (atc)
    *atc = (target >> AXD_DPTX_TARGET_ATC_SHIFT) & AXD_DPTX_FIELD_MASK;
  if (die)
    *die = (target >> AXD_DPTX_TARGET_DIE_SHIFT) & AXD_DPTX_FIELD_MASK;
  return true;
}

bool AxdDpLinkRateMbps(uint32_t code, uint32_t *mbps) {
  uint32_t v;
  switch (code) {
  case 0:
    v = 0;
    break;
  case AXD_DP_LINK_RBR:
    v = 1620;
    break;
  case AXD_DP_LINK_HBR:
    v = 2700;
    break;
  case AXD_DP_LINK_HBR2:
    v = 5400;
    break;
  case AXD_DP_LINK_HBR3:
    v = 8100;
    break;
  default:
    return false;
  }
  if (mbps)
    *mbps = v;
  return true;
}

void AxdDptxBuildSetHpd(uint8_t request[AXD_DPTX_SET_HPD_SIZE], bool level) {
  Zero(request, AXD_DPTX_SET_HPD_SIZE);
  Put32(request + 16, level ? 1u : 0u);
}

void AxdDptxBuildConnect(uint8_t request[AXD_DPTX_CONNECT_SIZE], uint32_t flags,
                         uint32_t target) {
  Put32(request, flags);
  Put32(request + 4, target);
}

static bool LanesValid(uint64_t lanes) {
  return lanes == 0 || lanes == 1 || lanes == 2 || lanes == 4;
}

AXD_DPTX_RESULT AxdDptxHandleApCall(AXD_DPTX_PORT *port, uint32_t call,
                                    const uint8_t *request,
                                    size_t requestLength, uint8_t *reply,
                                    size_t replyLength, AXD_PHY_OP *op) {
  size_t i;
  uint32_t mbps;

  if (port == NULL || op == NULL || (replyLength != 0 && reply == NULL) ||
      (requestLength != 0 && request == NULL))
    return AxdDptxBadRequest;
  op->Kind = AxdPhyOpNone;
  op->Value = 0;
  op->Value2 = 0;

  switch (call) {
  case AxdDptxActivate:
  case AxdDptxDeactivate:
    /* Echo the request with a zero status word. */
    if (replyLength < 4)
      return AxdDptxBadRequest;
    for (i = 0; i < replyLength; i++)
      reply[i] = i < requestLength ? request[i] : 0;
    Put32(reply, 0);
    if (call == AxdDptxActivate) {
      if (port->AvailableLanes == 0) {
        /* PHY is not in a DP mode: refuse rather than drive lanes that
         * currently carry USB. */
        Put32(reply, 1);
        return AxdDptxReplied;
      }
      port->Active = true;
      op->Kind = AxdPhyOpActivate;
    } else {
      port->Active = false;
      port->LinkConfigured = false;
      port->ActiveLanes = 0;
      port->LinkRateCode = 0;
      op->Kind = AxdPhyOpDeactivate;
    }
    return AxdDptxReplied;

  case AxdDptxGetMaxDriveSettings:
    if (replyLength < AXD_DPTX_REPLY_MAX_DRIVE_SIZE)
      return AxdDptxBadRequest;
    Zero(reply, replyLength);
    Put32(reply + AXD_DPTX_VALUE_OFFSET, AXD_DP_MAX_DRIVE_LEVEL);
    Put32(reply + AXD_DPTX_VALUE_OFFSET + 4, AXD_DP_MAX_DRIVE_LEVEL);
    return AxdDptxReplied;

  case AxdDptxSetDriveSettings:
  case AxdDptxGetDriveSettings:
    if (replyLength < AXD_DPTX_DRIVE_SETTINGS_SIZE ||
        requestLength < AXD_DPTX_DRIVE_SETTINGS_SIZE)
      return AxdDptxBadRequest;
    for (i = 0; i < replyLength; i++)
      reply[i] = i < AXD_DPTX_DRIVE_SETTINGS_SIZE ? request[i] : 0;
    if (call == AxdDptxSetDriveSettings) {
      /* Fields 5 and 7 (offsets 32 and 40) are the two values bounded by
       * GET_MAX_DRIVE_SETTINGS.  Reading them as voltage swing and
       * pre-emphasis level is a labelled hypothesis (DESIGN.md U4). */
      uint32_t swing = Get32(request + 32);
      uint32_t emph = Get32(request + 40);
      Put32(reply, 0);
      if (swing > AXD_DP_MAX_DRIVE_LEVEL || emph > AXD_DP_MAX_DRIVE_LEVEL) {
        Put32(reply, 1);
        return AxdDptxReplied;
      }
      port->DriveSettings[0] = swing;
      port->DriveSettings[1] = emph;
      op->Kind = AxdPhyOpSetDrive;
      op->Value = swing;
      op->Value2 = emph;
    } else {
      /* Status word of GET_DRIVE_SETTINGS carries the lane count. */
      Put32(reply, port->ActiveLanes ? port->ActiveLanes : port->AvailableLanes);
      Put32(reply + 32, port->DriveSettings[0]);
      Put32(reply + 36, 0);
      Put32(reply + 40, port->DriveSettings[1]);
    }
    return AxdDptxReplied;

  case AxdDptxWillChangeLinkConfig:
  case AxdDptxDidChangeLinkConfig:
    if (replyLength)
      Zero(reply, replyLength);
    return AxdDptxReplied;

  case AxdDptxGetMaxLinkRate:
  case AxdDptxGetLinkRate:
    if (replyLength < AXD_DPTX_REPLY_RATE_SIZE)
      return AxdDptxBadRequest;
    Zero(reply, replyLength);
    Put32(reply + AXD_DPTX_VALUE_OFFSET, call == AxdDptxGetMaxLinkRate
                                             ? port->MaxLinkRateCode
                                             : port->LinkRateCode);
    return AxdDptxReplied;

  case AxdDptxSetLinkRate: {
    uint32_t code;
    if (replyLength < AXD_DPTX_REPLY_RATE_SIZE ||
        requestLength < AXD_DPTX_REPLY_RATE_SIZE)
      return AxdDptxBadRequest;
    code = Get32(request + AXD_DPTX_VALUE_OFFSET);
    Zero(reply, replyLength);
    if (!AxdDpLinkRateMbps(code, &mbps) ||
        (code != 0 && code > port->MaxLinkRateCode)) {
      Put32(reply, 1);
      return AxdDptxReplied;
    }
    port->LinkRateCode = code;
    Put32(reply + AXD_DPTX_VALUE_OFFSET, code);
    op->Kind = AxdPhyOpSetLinkRate;
    op->Value = mbps;
    return AxdDptxReplied;
  }

  case AxdDptxGetMaxLaneCount:
  case AxdDptxGetActiveLaneCount:
    if (replyLength < AXD_DPTX_REPLY_LANES_SIZE)
      return AxdDptxBadRequest;
    Zero(reply, replyLength);
    if (call == AxdDptxGetMaxLaneCount && port->AvailableLanes == 0) {
      Put32(reply, 1);
      return AxdDptxReplied;
    }
    Put64(reply + AXD_DPTX_VALUE_OFFSET, call == AxdDptxGetMaxLaneCount
                                             ? port->AvailableLanes
                                             : port->ActiveLanes);
    return AxdDptxReplied;

  case AxdDptxSetActiveLaneCount: {
    uint64_t lanes;
    if (replyLength < AXD_DPTX_REPLY_LANES_SIZE ||
        requestLength < AXD_DPTX_REPLY_LANES_SIZE)
      return AxdDptxBadRequest;
    lanes = Get64(request + AXD_DPTX_VALUE_OFFSET);
    Zero(reply, replyLength);
    if (!LanesValid(lanes) || lanes > port->AvailableLanes) {
      /* Fail closed: an ATC port's lanes are fixed by the Type-C pin
       * assignment; the firmware must not train more than were granted. */
      Put32(reply, 1);
      return AxdDptxReplied;
    }
    port->ActiveLanes = (uint32_t)lanes;
    port->LinkConfigured = lanes != 0;
    Put64(reply + AXD_DPTX_VALUE_OFFSET, lanes);
    if (port->StandalonePhy) {
      op->Kind = AxdPhyOpSetLanes;
      op->Value = (uint32_t)lanes;
    }
    return AxdDptxReplied;
  }

  case AxdDptxGetSupportsHpd:
  case AxdDptxGetSupportsDownSpread:
  case AxdDptxGetSupportsLaneMapping:
    if (replyLength < AXD_DPTX_REPLY_SUPPORT_SIZE)
      return AxdDptxBadRequest;
    /* HPD comes from the Type-C controller, not from a DP HPD pin; no
     * down-spread or lane remapping is offered. */
    Zero(reply, replyLength);
    return AxdDptxReplied;

  default:
    port->UnhandledCalls++;
    port->LastUnhandledCall = call;
    for (i = 0; i < replyLength; i++)
      reply[i] = i < requestLength ? request[i] : 0;
    if (replyLength >= 4)
      Put32(reply, 0);
    return AxdDptxAckedUnhandled;
  }
}
