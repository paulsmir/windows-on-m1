/* SPDX-License-Identifier: MIT */
/*
 * RTKit management messages: version handshake, endpoint map, power states,
 * buffer requests.  Pure state machine: the caller owns the mailbox, the
 * buffers and all waiting.
 *
 * Layouts were read from m1n1 src/rtkit.c (MIT); m1n1 boots the external DCP
 * with them on hardware (EXP2477).
 */
#ifndef DCP_RTKIT_H
#define DCP_RTKIT_H

#include "dcp_base.h"

#define DCP_RTK_EP_MGMT 0u
#define DCP_RTK_EP_CRASHLOG 1u
#define DCP_RTK_EP_SYSLOG 2u
#define DCP_RTK_EP_DEBUG 3u
#define DCP_RTK_EP_IOREPORT 4u
#define DCP_RTK_EP_OSLOG 8u
#define DCP_RTK_EP_TRACEKIT 0xau
#define DCP_RTK_FIRST_APP_EP 0x20u

typedef enum DCP_RTK_STATE {
  DcpRtkWaitHello = 0,
  DcpRtkWaitEndpoints,
  DcpRtkReady,
  DcpRtkFailed,
} DCP_RTK_STATE;

typedef struct DCP_RTK {
  DCP_RTK_STATE State;
  uint16_t HostMinVersion;
  uint16_t HostMaxVersion;
  uint16_t Version;
  uint32_t EndpointMap[8];
  bool IopPowerSeen;
  bool ApPowerSeen;
  uint16_t IopPower;
  uint16_t ApPower;
} DCP_RTK;

void DcpRtkInit(DCP_RTK *rtk, uint16_t minVersion, uint16_t maxVersion);

/* Handles one message of endpoint 0.  *reply is valid when *hasReply. */
DCP_STATUS DcpRtkMgmtMessage(DCP_RTK *rtk, uint64_t message, bool *hasReply,
                             uint64_t *reply);

bool DcpRtkHasEndpoint(const DCP_RTK *rtk, uint8_t endpoint);
uint64_t DcpRtkStartEndpoint(uint8_t endpoint);
uint64_t DcpRtkSetIopPower(uint16_t state);
uint64_t DcpRtkSetApPower(uint16_t state);

/* Buffer request of a system endpoint (crash log, syslog, IO report). */
typedef struct DCP_RTK_BUFFER {
  size_t Size;      /* bytes */
  uint64_t Address; /* 0: the host must provide the buffer */
} DCP_RTK_BUFFER;

bool DcpRtkParseBufferRequest(uint64_t message, DCP_RTK_BUFFER *request);
/* False if the address does not fit into the message, or if no answer is due:
 * a buffer that the firmware chose itself is not confirmed. */
bool DcpRtkBufferReply(const DCP_RTK_BUFFER *request, uint64_t address,
                       uint64_t *reply);

#endif
