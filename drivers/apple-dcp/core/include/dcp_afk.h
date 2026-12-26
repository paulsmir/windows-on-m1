/* SPDX-License-Identifier: MIT */
/*
 * AFK endpoints of the DCP: buffer negotiation, the two ring buffers, and the
 * EPIC messages inside them.
 *
 * Layouts and ring rules were read from m1n1 src/afk.c (MIT) and Asahi Linux
 * drivers/gpu/drm/apple/afk.[ch] (GPL-2.0-only OR MIT, used under MIT); this is
 * a new implementation.
 */
#ifndef DCP_AFK_H
#define DCP_AFK_H

#include "dcp_base.h"

#define DCP_AFK_BLOCK 64u
#define DCP_AFK_RING_HEADER 192u
#define DCP_AFK_ENTRY_HEADER 16u

typedef struct DCP_RING {
  uint8_t *Header; /* shared memory */
  uint8_t *Data;   /* Header + DCP_AFK_RING_HEADER */
  uint32_t Size;   /* bytes of Data, copied once and checked */
  bool Ready;
} DCP_RING;

typedef enum DCP_AFK_STATE {
  DcpAfkIdle = 0,
  DcpAfkWaitBuffer, /* INIT sent, or buffer requested */
  DcpAfkWaitRings,
  DcpAfkWaitStart,
  DcpAfkStarted,
  DcpAfkStopped,
  DcpAfkFailed,
} DCP_AFK_STATE;

typedef struct DCP_AFK {
  DCP_AFK_STATE State;
  uint8_t *Memory;
  size_t MemorySize;
  size_t WantedSize;
  uint16_t Tag;
  uint16_t Sequence;
  DCP_RING Tx;
  DCP_RING Rx;
} DCP_AFK;

typedef enum DCP_AFK_ACTION {
  DcpAfkNone = 0,
  DcpAfkSendReply,     /* send *reply */
  DcpAfkNeedBuffer,    /* allocate WantedSize, then DcpAfkProvideBuffer */
  DcpAfkDataAvailable, /* drain Rx */
  DcpAfkNowStarted,
  DcpAfkNowStopped,
} DCP_AFK_ACTION;

uint64_t DcpAfkBegin(DCP_AFK *afk); /* returns the INIT message */
uint64_t DcpAfkShutdown(void);
DCP_STATUS DcpAfkMessage(DCP_AFK *afk, uint64_t message,
                         DCP_AFK_ACTION *action, uint64_t *reply);
/* memory: mapped at address in the coprocessor's space, at least WantedSize. */
DCP_STATUS DcpAfkProvideBuffer(DCP_AFK *afk, uint8_t *memory, size_t size,
                               uint64_t address, uint64_t *reply);

/* ---- ring ---------------------------------------------------------------- */

typedef struct DCP_RING_ENTRY {
  uint32_t Channel;
  uint32_t Type; /* DCP_EPIC_TYPE_* */
  uint32_t Size;
} DCP_RING_ENTRY;

typedef struct DCP_PART {
  const void *Data;
  size_t Size;
} DCP_PART;

/*
 * Copies the next entry out, then frees it in the ring.  DcpTooSmall leaves
 * the entry in place and reports its size.  DcpInvalid means the ring cannot
 * be trusted any more: the endpoint must be restarted.
 */
DCP_STATUS DcpRingReceive(DCP_RING *ring, DCP_RING_ENTRY *entry, void *buffer,
                          size_t capacity);
/*
 * Queues one entry made of several parts.  *message is the doorbell.
 *
 * Entries are never split, so one that needs half the ring or more can get
 * DcpFull for ever, even from an empty ring, depending on where the indexes
 * stand.  Keep entries below half of ring->Size and pass larger data by
 * address, as DcpEpicBuildCommand does.
 */
DCP_STATUS DcpRingSend(DCP_RING *ring, uint32_t channel, uint32_t type,
                       const DCP_PART *parts, size_t count, uint64_t *message);

/* ---- EPIC ---------------------------------------------------------------- */

#define DCP_EPIC_HEADER_SIZE 40u
#define DCP_EPIC_COMMAND_SIZE 30u
#define DCP_EPIC_CALL_SIZE 64u
#define DCP_EPIC_AP_CALL_SIZE 68u

#define DCP_EPIC_TYPE_NOTIFY 0u
#define DCP_EPIC_TYPE_COMMAND 3u
#define DCP_EPIC_TYPE_REPLY 4u
#define DCP_EPIC_TYPE_NOTIFY_ACK 8u

#define DCP_EPIC_CAT_REPORT 0x00u
#define DCP_EPIC_CAT_NOTIFY 0x10u
#define DCP_EPIC_CAT_REPLY 0x20u
#define DCP_EPIC_CAT_COMMAND 0x30u

#define DCP_EPIC_SUB_ANNOUNCE 0x30u
#define DCP_EPIC_SUB_TEARDOWN 0x32u
#define DCP_EPIC_SUB_STD_SERVICE 0xc0u

typedef struct DCP_EPIC {
  uint16_t Sequence;
  uint8_t Category;
  uint16_t SubType;
  uint16_t Tag;
  const uint8_t *Payload;
  uint32_t PayloadSize;
} DCP_EPIC;

void DcpEpicBuildHeader(uint8_t out[DCP_EPIC_HEADER_SIZE], uint16_t sequence,
                        uint8_t category, uint16_t subType, uint16_t tag,
                        uint32_t payloadSize);
DCP_STATUS DcpEpicParse(const void *entry, size_t size, DCP_EPIC *epic);

/* Payload of a command: where the coprocessor finds request and reply. */
void DcpEpicBuildCommand(uint8_t out[DCP_EPIC_COMMAND_SIZE], uint64_t rxAddress,
                         uint32_t rxSize, uint64_t txAddress, uint32_t txSize);
bool DcpEpicParseCommandReply(const void *payload, size_t size,
                              uint32_t *returnCode);

/* Host -> service call, placed in the tx buffer of a command. */
void DcpEpicBuildCall(uint8_t out[DCP_EPIC_CALL_SIZE], uint16_t group,
                      uint32_t command, uint32_t dataSize);
DCP_STATUS DcpEpicParseCallReply(const void *buffer, size_t size,
                                 uint16_t group, uint32_t command,
                                 const uint8_t **data, uint32_t *dataSize);

/* Service -> host call ("AP call", for example the DPTX port requests). */
DCP_STATUS DcpEpicParseApCall(const void *payload, size_t size, uint32_t *call,
                              const uint8_t **data, uint32_t *dataSize);

/* ---- AV service: read the monitor's EDID --------------------------------- */

#define DCP_AV_GROUP 1u
#define DCP_AV_COPY_EDID 7u
#define DCP_AV_EDID_REQUEST_SIZE 48u

void DcpAvBuildEdidRequest(uint8_t out[DCP_AV_EDID_REQUEST_SIZE],
                           uint64_t maxSize);
DCP_STATUS DcpAvParseEdidReply(const void *data, size_t size, uint64_t maxSize,
                               const uint8_t **edid, size_t *edidSize);

#endif
