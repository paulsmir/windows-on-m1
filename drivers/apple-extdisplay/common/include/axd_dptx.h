/* SPDX-License-Identifier: MIT */
/*
 * DCP(EXT) "dptx-port" endpoint: the host side of the firmware's DisplayPort
 * transmitter.  The DCP firmware owns DP link training (AUX, DPCD, EDID);
 * during training it calls back into the host ("AP calls") to program the
 * PHY: activate/deactivate, link rate, lane count, drive settings.
 *
 * Protocol facts (call indices, wire layouts, remote-port encoding) were
 * observed from the Asahi Linux DCP driver (drivers/gpu/drm/apple/dptxep.[ch],
 * dual-licensed GPL-2.0-only OR MIT, read for behaviour only; no code copied)
 * and cross-checked against macOS 15.7.8 kernelcache strings
 * (AppleATCDPAltModePort: setDriveSettings/getActiveLaneCount/...).
 * Link-rate codes are the DisplayPort DPCD LINK_BW_SET codes.
 *
 * This module is pure: it decodes a request, updates the port model and
 * returns the reply bytes plus the PHY operation the caller must perform.
 * It is written so that the owner of the DCPEXT endpoint (m1n1 broker in the
 * recommended design) can link it unchanged.
 */
#ifndef AXD_DPTX_H
#define AXD_DPTX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum AXD_DPTX_APCALL {
  AxdDptxActivate = 0,
  AxdDptxDeactivate = 1,
  AxdDptxGetMaxDriveSettings = 2,
  AxdDptxSetDriveSettings = 3,
  AxdDptxGetDriveSettings = 4,
  AxdDptxWillChangeLinkConfig = 5,
  AxdDptxDidChangeLinkConfig = 6,
  AxdDptxGetMaxLinkRate = 7,
  AxdDptxGetLinkRate = 8,
  AxdDptxSetLinkRate = 9,
  AxdDptxGetMaxLaneCount = 10,
  AxdDptxGetActiveLaneCount = 11,
  AxdDptxSetActiveLaneCount = 12,
  AxdDptxGetSupportsDownSpread = 13,
  AxdDptxGetDownSpread = 14,
  AxdDptxSetDownSpread = 15,
  AxdDptxGetSupportsLaneMapping = 16,
  AxdDptxSetLaneMap = 17,
  AxdDptxGetSupportsHpd = 18,
  AxdDptxForceHotplugDetect = 19,
  AxdDptxInactiveSinkDetected = 20,
  AxdDptxSetTiledDisplayHints = 21,
  AxdDptxDeviceNotResponding = 22,
  AxdDptxDeviceBusyTimeout = 23,
  AxdDptxDeviceNotStarted = 24,
} AXD_DPTX_APCALL;

/* Host -> DCP service commands on the dptx-port endpoint. */
#define AXD_DPTX_CMD_REQUEST_DISPLAY 6u
#define AXD_DPTX_CMD_RELEASE_DISPLAY 7u
#define AXD_DPTX_CMD_CONNECT 11u
#define AXD_DPTX_CMD_VALIDATE_CONNECTION 12u
#define AXD_DPTX_CMD_SET_HPD_GROUP 8u
#define AXD_DPTX_CMD_SET_HPD 8u

/* Remote-port ("target") word of CONNECT/VALIDATE_CONNECTION. */
#define AXD_DPTX_TARGET_CORE_SHIFT 0u
#define AXD_DPTX_TARGET_ATC_SHIFT 4u
#define AXD_DPTX_TARGET_DIE_SHIFT 8u
#define AXD_DPTX_TARGET_CONNECTED (1u << 15)
#define AXD_DPTX_FIELD_MASK 0xfu

/* DPCD link-rate codes and the PHY rate in Mbit/s per lane. */
#define AXD_DP_LINK_RBR 0x06u
#define AXD_DP_LINK_HBR 0x0au
#define AXD_DP_LINK_HBR2 0x14u
#define AXD_DP_LINK_HBR3 0x1eu

/* Reply layouts (bytes). */
#define AXD_DPTX_REPLY_RATE_SIZE 32u
#define AXD_DPTX_REPLY_LANES_SIZE 32u
#define AXD_DPTX_REPLY_SUPPORT_SIZE 32u
#define AXD_DPTX_REPLY_MAX_DRIVE_SIZE 28u
#define AXD_DPTX_DRIVE_SETTINGS_SIZE 44u
#define AXD_DPTX_VALUE_OFFSET 16u

#define AXD_DP_MAX_DRIVE_LEVEL 3u

typedef enum AXD_PHY_OP_KIND {
  AxdPhyOpNone = 0,
  AxdPhyOpActivate,
  AxdPhyOpDeactivate,
  AxdPhyOpSetLinkRate, /* Value = Mbit/s per lane, 0 = link off */
  AxdPhyOpSetLanes,    /* Value = lane count */
  AxdPhyOpSetDrive,    /* Value = swing, Value2 = pre-emphasis */
} AXD_PHY_OP_KIND;

typedef struct AXD_PHY_OP {
  AXD_PHY_OP_KIND Kind;
  uint32_t Value;
  uint32_t Value2;
} AXD_PHY_OP;

typedef struct AXD_DPTX_PORT {
  /* Configuration from the Type-C side (alt-mode pin assignment). */
  uint32_t AvailableLanes;   /* 0 = PHY not in a DP mode */
  uint32_t MaxLinkRateCode;  /* capability of this PHY, see DESIGN.md U3 */
  bool StandalonePhy;        /* lanes programmable (not an ATC port) */
  /* Model of what the firmware configured. */
  bool Active;
  uint32_t LinkRateCode;
  uint32_t ActiveLanes;
  uint32_t DriveSettings[2];
  bool LinkConfigured;       /* set when a lane count > 0 was committed */
  uint32_t UnhandledCalls;
  uint32_t LastUnhandledCall;
} AXD_DPTX_PORT;

typedef enum AXD_DPTX_RESULT {
  AxdDptxReplied = 0,       /* reply filled; perform Op if not None */
  AxdDptxAckedUnhandled,    /* unknown/no-op call acknowledged with 0 */
  AxdDptxBadRequest,        /* malformed request or reply buffer */
} AXD_DPTX_RESULT;

void AxdDptxPortInit(AXD_DPTX_PORT *port, uint32_t availableLanes,
                     uint32_t maxLinkRateCode, bool standalonePhy);

uint32_t AxdDptxEncodeTarget(uint32_t core, uint32_t atc, uint32_t die);
bool AxdDptxDecodeTarget(uint32_t target, uint32_t *core, uint32_t *atc,
                         uint32_t *die);

/* 0 for unknown codes; 0 for code 0 (link off) too: use the return value. */
bool AxdDpLinkRateMbps(uint32_t code, uint32_t *mbps);

/* SET_HPD request payload (20 bytes, level at offset 16). */
#define AXD_DPTX_SET_HPD_SIZE 20u
void AxdDptxBuildSetHpd(uint8_t request[AXD_DPTX_SET_HPD_SIZE], bool level);
/* CONNECT request payload: {u32 flags, u32 target}. */
#define AXD_DPTX_CONNECT_SIZE 8u
void AxdDptxBuildConnect(uint8_t request[AXD_DPTX_CONNECT_SIZE], uint32_t flags,
                         uint32_t target);

AXD_DPTX_RESULT AxdDptxHandleApCall(AXD_DPTX_PORT *port, uint32_t call,
                                    const uint8_t *request,
                                    size_t requestLength, uint8_t *reply,
                                    size_t replyLength, AXD_PHY_OP *op);

#endif
