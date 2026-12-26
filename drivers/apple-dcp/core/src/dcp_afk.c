/* SPDX-License-Identifier: MIT */
#include "dcp_afk.h"

#include <string.h>

#define MSG_SHIFT 48u
#define MSG_INIT 0x80u
#define MSG_RECV 0x85u
#define MSG_START_ACK 0x86u
#define MSG_GETBUF 0x89u
#define MSG_INIT_TX 0x8au
#define MSG_INIT_RX 0x8bu
#define MSG_INIT_ACK 0xa0u
#define MSG_GETBUF_ACK 0xa1u
#define MSG_SEND 0xa2u
#define MSG_START 0xa3u
#define MSG_SHUTDOWN 0xc0u
#define MSG_SHUTDOWN_ACK 0xc1u

#define ADDRESS_MASK 0xffffffffffffull

#define RING_SIZE_AT 0u
#define RING_READ_AT 64u
#define RING_WRITE_AT 128u

#define ENTRY_MAGIC 0x494f5020u /* "IOP " */
#define CALL_MAGIC 0x69706378u

static uint64_t Msg(unsigned type) { return (uint64_t)type << MSG_SHIFT; }

uint64_t DcpAfkBegin(DCP_AFK *afk) {
  memset(afk, 0, sizeof(*afk));
  afk->State = DcpAfkWaitBuffer;
  return Msg(MSG_INIT);
}

uint64_t DcpAfkShutdown(void) { return Msg(MSG_SHUTDOWN); }

static bool RingInit(DCP_AFK *afk, DCP_RING *ring, uint64_t message) {
  size_t base = (size_t)((message >> 32) & 0xffffu) * DCP_AFK_BLOCK;
  size_t size = (size_t)((message >> 16) & 0xffffu) * DCP_AFK_BLOCK;
  uint32_t dataSize;

  if ((uint16_t)message != afk->Tag || ring->Ready ||
      size <= DCP_AFK_RING_HEADER || base > afk->MemorySize ||
      size > afk->MemorySize - base)
    return false;
  dataSize = DcpSharedRead32(afk->Memory + base + RING_SIZE_AT);
  if (dataSize != size - DCP_AFK_RING_HEADER)
    return false;
  ring->Header = afk->Memory + base;
  ring->Data = ring->Header + DCP_AFK_RING_HEADER;
  ring->Size = dataSize;
  ring->Ready = true;
  return true;
}

DCP_STATUS DcpAfkMessage(DCP_AFK *afk, uint64_t message,
                         DCP_AFK_ACTION *action, uint64_t *reply) {
  unsigned type = (unsigned)(message >> MSG_SHIFT);

  *action = DcpAfkNone;
  *reply = 0;
  switch (type) {
  case MSG_INIT_ACK:
    return DcpOk;
  case MSG_GETBUF:
    if (afk->State != DcpAfkWaitBuffer || afk->WantedSize != 0)
      break;
    afk->WantedSize = (size_t)((message >> 16) & 0xffffu) * DCP_AFK_BLOCK;
    afk->Tag = (uint16_t)message;
    if (afk->WantedSize == 0)
      break;
    *action = DcpAfkNeedBuffer;
    return DcpOk;
  case MSG_INIT_TX:
  case MSG_INIT_RX:
    if (afk->State != DcpAfkWaitRings ||
        !RingInit(afk, type == MSG_INIT_TX ? &afk->Tx : &afk->Rx, message))
      break;
    if (afk->Tx.Ready && afk->Rx.Ready) {
      afk->State = DcpAfkWaitStart;
      *reply = Msg(MSG_START);
      *action = DcpAfkSendReply;
    }
    return DcpOk;
  case MSG_START_ACK:
    if (afk->State != DcpAfkWaitStart)
      break;
    afk->State = DcpAfkStarted;
    *action = DcpAfkNowStarted;
    return DcpOk;
  case MSG_RECV:
    if (!afk->Rx.Ready)
      break;
    *action = DcpAfkDataAvailable;
    return DcpOk;
  case MSG_SHUTDOWN_ACK:
    afk->State = DcpAfkStopped;
    *action = DcpAfkNowStopped;
    return DcpOk;
  default:
    return DcpUnsupported;
  }
  afk->State = DcpAfkFailed;
  return DcpInvalid;
}

DCP_STATUS DcpAfkProvideBuffer(DCP_AFK *afk, uint8_t *memory, size_t size,
                               uint64_t address, uint64_t *reply) {
  if (afk->State != DcpAfkWaitBuffer || afk->WantedSize == 0)
    return DcpInvalid;
  if (memory == NULL || size < afk->WantedSize || address == 0 ||
      (address & ~ADDRESS_MASK) || (address & (DCP_AFK_BLOCK - 1u)))
    return DcpTooSmall;
  afk->Memory = memory;
  afk->MemorySize = afk->WantedSize;
  afk->State = DcpAfkWaitRings;
  *reply = Msg(MSG_GETBUF_ACK) | address;
  return DcpOk;
}

/* ---- ring ---------------------------------------------------------------- */

static size_t AlignBlock(size_t size) {
  return (size + DCP_AFK_BLOCK - 1u) & ~(size_t)(DCP_AFK_BLOCK - 1u);
}

static bool ReadIndexes(const DCP_RING *ring, uint32_t *read,
                        uint32_t *write) {
  if (!ring->Ready)
    return false;
  *read = DcpSharedRead32(ring->Header + RING_READ_AT);
  *write = DcpSharedRead32(ring->Header + RING_WRITE_AT);
  return *read < ring->Size && *write < ring->Size &&
         (*read & (DCP_AFK_BLOCK - 1u)) == 0 &&
         (*write & (DCP_AFK_BLOCK - 1u)) == 0;
}

DCP_STATUS DcpRingReceive(DCP_RING *ring, DCP_RING_ENTRY *entry, void *buffer,
                          size_t capacity) {
  uint8_t head[DCP_AFK_ENTRY_HEADER];
  uint32_t read, write;
  size_t used, limit;

  memset(entry, 0, sizeof(*entry));
  if (!ReadIndexes(ring, &read, &write))
    return DcpInvalid;
  if (read == write)
    return DcpEmpty;

  memcpy(head, ring->Data + read, sizeof(head));
  if (DcpGet32(head) != ENTRY_MAGIC)
    return DcpInvalid;
  entry->Size = DcpGet32(head + 4);
  limit = write > read ? write : ring->Size;
  if (entry->Size > ring->Size - read - DCP_AFK_ENTRY_HEADER) {
    /* The entry did not fit before the end: only its header is here, the
     * whole entry is at the start.  Legal only if the writer has wrapped. */
    if (write > read)
      return DcpInvalid;
    read = 0;
    limit = write;
    if (limit == 0)
      return DcpInvalid;
    memcpy(head, ring->Data, sizeof(head));
    if (DcpGet32(head) != ENTRY_MAGIC)
      return DcpInvalid;
    entry->Size = DcpGet32(head + 4);
    if (entry->Size > ring->Size - DCP_AFK_ENTRY_HEADER)
      return DcpInvalid;
  }
  entry->Channel = DcpGet32(head + 8);
  entry->Type = DcpGet32(head + 12);

  used = AlignBlock(DCP_AFK_ENTRY_HEADER + (size_t)entry->Size);
  if (used > limit - read)
    return DcpInvalid;
  if (entry->Size > capacity)
    return DcpTooSmall;
  if (entry->Size)
    memcpy(buffer, ring->Data + read + DCP_AFK_ENTRY_HEADER, entry->Size);
  read += (uint32_t)used;
  DcpSharedWrite32(ring->Header + RING_READ_AT, read == ring->Size ? 0 : read);
  return DcpOk;
}

DCP_STATUS DcpRingSend(DCP_RING *ring, uint32_t channel, uint32_t type,
                       const DCP_PART *parts, size_t count, uint64_t *message) {
  uint8_t head[DCP_AFK_ENTRY_HEADER];
  uint32_t read, write, at;
  size_t payload = 0, used, i;

  *message = 0;
  if (!ReadIndexes(ring, &read, &write))
    return DcpInvalid;
  for (i = 0; i < count; i++) {
    if (parts[i].Size > ring->Size - payload)
      return DcpTooSmall;
    payload += parts[i].Size;
  }
  used = AlignBlock(DCP_AFK_ENTRY_HEADER + payload);
  /* One block always stays free: equal indexes mean "empty". */
  if (used >= ring->Size)
    return DcpTooSmall;

  DcpPut32(head, ENTRY_MAGIC);
  DcpPut32(head + 4, (uint32_t)payload);
  DcpPut32(head + 8, channel);
  DcpPut32(head + 12, type);

  at = write;
  if (write < read) {
    if (used >= read - write)
      return DcpFull;
  } else {
    size_t tail = ring->Size - write;

    if (used > tail || (used == tail && read == 0)) {
      if (used >= read)
        return DcpFull;
      /* The reader sees from the size that the entry cannot fit here and
       * looks at the start.  The tail is a multiple of the block, so "aligned
       * size does not fit" and "payload does not fit" are the same test. */
      memcpy(ring->Data + write, head, sizeof(head));
      at = 0;
    }
  }
  memcpy(ring->Data + at, head, sizeof(head));
  used = DCP_AFK_ENTRY_HEADER;
  for (i = 0; i < count; i++) {
    if (parts[i].Size)
      memcpy(ring->Data + at + used, parts[i].Data, parts[i].Size);
    used += parts[i].Size;
  }
  at += (uint32_t)AlignBlock(used);
  if (at == ring->Size)
    at = 0;
  DcpSharedWrite32(ring->Header + RING_WRITE_AT, at);
  DCP_BARRIER();
  *message = Msg(MSG_SEND) | at;
  return DcpOk;
}

/* ---- EPIC ---------------------------------------------------------------- */

void DcpEpicBuildHeader(uint8_t out[DCP_EPIC_HEADER_SIZE], uint16_t sequence,
                        uint8_t category, uint16_t subType, uint16_t tag,
                        uint32_t payloadSize) {
  memset(out, 0, DCP_EPIC_HEADER_SIZE);
  out[0] = 2;
  DcpPut16(out + 1, sequence);
  DcpPut32(out + 16, payloadSize);
  out[20] = 4;
  out[21] = category;
  DcpPut16(out + 22, subType);
  DcpPut16(out + 32, tag);
  if (category == DCP_EPIC_CAT_REPLY && payloadSize >= 4) {
    out[35] = 8;
    DcpPut32(out + 36, payloadSize - 4);
  }
}

DCP_STATUS DcpEpicParse(const void *entry, size_t size, DCP_EPIC *epic) {
  const uint8_t *p = entry;

  memset(epic, 0, sizeof(*epic));
  if (size < DCP_EPIC_HEADER_SIZE)
    return DcpInvalid;
  epic->Sequence = DcpGet16(p + 1);
  epic->PayloadSize = DcpGet32(p + 16);
  epic->Category = p[21];
  epic->SubType = DcpGet16(p + 22);
  epic->Tag = DcpGet16(p + 32);
  if (epic->PayloadSize > size - DCP_EPIC_HEADER_SIZE)
    return DcpInvalid;
  epic->Payload = p + DCP_EPIC_HEADER_SIZE;
  return DcpOk;
}

void DcpEpicBuildCommand(uint8_t out[DCP_EPIC_COMMAND_SIZE], uint64_t rxAddress,
                         uint32_t rxSize, uint64_t txAddress, uint32_t txSize) {
  memset(out, 0, DCP_EPIC_COMMAND_SIZE);
  DcpPut64(out + 4, rxAddress);
  DcpPut64(out + 12, txAddress);
  DcpPut32(out + 20, rxSize);
  DcpPut32(out + 24, txSize);
}

bool DcpEpicParseCommandReply(const void *payload, size_t size,
                              uint32_t *returnCode) {
  if (size < DCP_EPIC_COMMAND_SIZE)
    return false;
  *returnCode = DcpGet32(payload);
  return true;
}

void DcpEpicBuildCall(uint8_t out[DCP_EPIC_CALL_SIZE], uint16_t group,
                      uint32_t command, uint32_t dataSize) {
  memset(out, 0, DCP_EPIC_CALL_SIZE);
  DcpPut16(out + 2, group);
  DcpPut32(out + 4, command);
  DcpPut32(out + 8, dataSize);
  DcpPut32(out + 12, CALL_MAGIC);
}

DCP_STATUS DcpEpicParseCallReply(const void *buffer, size_t size,
                                 uint16_t group, uint32_t command,
                                 const uint8_t **data, uint32_t *dataSize) {
  const uint8_t *p = buffer;

  if (size < DCP_EPIC_CALL_SIZE || DcpGet32(p + 12) != CALL_MAGIC ||
      DcpGet16(p + 2) != group || DcpGet32(p + 4) != command ||
      DcpGet32(p + 8) > size - DCP_EPIC_CALL_SIZE)
    return DcpInvalid;
  *data = p + DCP_EPIC_CALL_SIZE;
  *dataSize = DcpGet32(p + 8);
  return DcpOk;
}

DCP_STATUS DcpEpicParseApCall(const void *payload, size_t size, uint32_t *call,
                              const uint8_t **data, uint32_t *dataSize) {
  const uint8_t *p = payload;

  if (size < DCP_EPIC_AP_CALL_SIZE || DcpGet32(p + 16) != CALL_MAGIC ||
      DcpGet32(p + 12) > size - DCP_EPIC_AP_CALL_SIZE)
    return DcpInvalid;
  *call = DcpGet32(p + 8);
  *data = p + DCP_EPIC_AP_CALL_SIZE;
  *dataSize = DcpGet32(p + 12);
  return DcpOk;
}

/* ---- AV service ---------------------------------------------------------- */

#define EDID_LEAD 8u
#define EDID_BLOCK 128u

void DcpAvBuildEdidRequest(uint8_t out[DCP_AV_EDID_REQUEST_SIZE],
                           uint64_t maxSize) {
  memset(out, 0, DCP_AV_EDID_REQUEST_SIZE);
  DcpPut64(out, maxSize);
}

DCP_STATUS DcpAvParseEdidReply(const void *data, size_t size, uint64_t maxSize,
                               const uint8_t **edid, size_t *edidSize) {
  const uint8_t *p = data;
  uint64_t used;

  if (size < DCP_AV_EDID_REQUEST_SIZE || DcpGet64(p) != maxSize)
    return DcpInvalid;
  used = DcpGet64(p + 32);
  if (used > size - DCP_AV_EDID_REQUEST_SIZE || used > maxSize ||
      used < EDID_LEAD + EDID_BLOCK)
    return DcpInvalid;
  used -= EDID_LEAD;
  p += DCP_AV_EDID_REQUEST_SIZE + EDID_LEAD;
  if (used != ((uint64_t)p[126] + 1u) * EDID_BLOCK)
    return DcpInvalid;
  *edid = p;
  *edidSize = (size_t)used;
  return DcpOk;
}
