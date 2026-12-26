/* SPDX-License-Identifier: MIT */
#include "dcp_iomfb.h"

#include <string.h>

#define TYPE_SET_SHARED 0u
#define TYPE_INITIALIZED 1u
#define TYPE_CALL 2u
#define FLAG_ACK (1ull << 6)
#define HEADER 12u
#define ALIGNMENT 0x40u

#define CTX_CALLBACK 0u
#define CTX_COMMAND 2u
#define CTX_ASYNC 3u
#define CTX_OOB_CALLBACK 4u
#define CTX_OOB_COMMAND 6u
#define CTX_OOB_ASYNC 7u

const DCP_IOMFB_MESSAGE *DcpIomfbFind(const DCP_IOMFB_MESSAGE *list,
                                      size_t count, uint16_t id) {
  size_t low = 0;

  while (count > 0) {
    size_t half = count / 2;

    if (list[low + half].Id == id)
      return &list[low + half];
    if (list[low + half].Id < id) {
      low += half + 1;
      count -= half + 1;
    } else {
      count = half;
    }
  }
  return NULL;
}

/* Where the coprocessor puts the calls it makes to the host. */
static bool CallbackBase(unsigned context, uint32_t *base) {
  switch (context) {
  case CTX_CALLBACK:
    *base = 0x60000u;
    return true;
  case CTX_ASYNC:
    *base = 0x40000u;
    return true;
  case CTX_OOB_CALLBACK:
    *base = 0x68000u;
    return true;
  case CTX_OOB_ASYNC:
    *base = 0x48000u;
    return true;
  default:
    return false;
  }
}

static uint64_t Message(unsigned context, uint32_t offset, uint32_t length) {
  return TYPE_CALL | ((uint64_t)context << 8) | ((uint64_t)offset << 16) |
         ((uint64_t)length << 32);
}

void DcpIomfbInit(DCP_IOMFB *iomfb, uint8_t *shared, const DCP_IOMFB_ABI *abi) {
  memset(iomfb, 0, sizeof(*iomfb));
  iomfb->Shared = shared;
  iomfb->Abi = abi;
}

uint64_t DcpIomfbSetShared(uint64_t address) {
  if (address == 0 || (address & 0xffffu) || (address >> 48))
    return 0;
  return (address << 16) | (4u << 4) | TYPE_SET_SHARED;
}

DCP_STATUS DcpIomfbCall(DCP_IOMFB *iomfb, bool outOfBand, uint16_t method,
                        const void *input, uint32_t inputSize,
                        uint32_t outputSize, uint64_t *message) {
  DCP_IOMFB_CHANNEL *channel = &iomfb->Channel[outOfBand ? 1 : 0];
  const DCP_IOMFB_MESSAGE *known;
  DCP_IOMFB_FRAME *frame;
  uint32_t offset, total;
  uint8_t *packet;
  uint32_t i, level = iomfb->Channel[0].CallbackDepth +
                      iomfb->Channel[1].CallbackDepth;
  unsigned context = outOfBand ? CTX_OOB_COMMAND : CTX_COMMAND;

  *message = 0;
  if (!iomfb->Ready)
    return DcpBusy;
  known = DcpIomfbFind(iomfb->Abi->Methods, iomfb->Abi->MethodCount, method);
  if (known == NULL)
    return DcpUnsupported;
  if (known->InputSize != inputSize || known->OutputSize != outputSize ||
      (inputSize && input == NULL))
    return DcpInvalid;
  if (channel->CallDepth >= DCP_IOMFB_MAX_DEPTH)
    return DcpBusy;
  /* The next call may start only inside a callback newer than the last one. */
  if (channel->CallDepth > 0 &&
      level <= channel->Calls[channel->CallDepth - 1].Level)
    return DcpBusy;

  offset = channel->CallDepth ? channel->Calls[channel->CallDepth - 1].End : 0;
  total = HEADER + inputSize + outputSize; /* sizes are 16 bit in the table */
  if (total > DCP_IOMFB_CHANNEL_SIZE - offset)
    return DcpTooSmall;

  packet = iomfb->Shared + (outOfBand ? 0x8000u : 0u) + offset;
  memset(packet, 0, total);
  packet[0] = (uint8_t)('0' + method % 10u);
  packet[1] = (uint8_t)('0' + method / 10u % 10u);
  packet[2] = (uint8_t)('0' + method / 100u % 10u);
  packet[3] = 'A';
  DcpPut32(packet + 4, inputSize);
  DcpPut32(packet + 8, outputSize);
  if (inputSize)
    memcpy(packet + HEADER, input, inputSize);
  DCP_BARRIER();

  /* An open command of ours decides, not the callback: a call from a callback
   * that arrived by itself is a plain command (Asahi dcp_call_context). */
  for (i = 0; i < channel->CallDepth; i++)
    if (channel->Calls[i].Context == context)
      break;
  if (i < channel->CallDepth)
    context = outOfBand ? CTX_OOB_CALLBACK : CTX_CALLBACK;

  frame = &channel->Calls[channel->CallDepth++];
  frame->Offset = offset;
  frame->End = (offset + total + ALIGNMENT - 1u) & ~(ALIGNMENT - 1u);
  frame->InputSize = inputSize;
  frame->OutputSize = outputSize;
  frame->Level = level;
  frame->Context = (uint8_t)context;
  *message = Message(context, offset, total);
  return DcpOk;
}

static bool ParseTag(const uint8_t *header, uint16_t *id) {
  unsigned i;

  if (header[3] != 'D')
    return false;
  for (i = 0; i < 3; i++)
    if (header[i] < '0' || header[i] > '9')
      return false;
  *id = (uint16_t)((header[2] - '0') * 100 + (header[1] - '0') * 10 +
                   (header[0] - '0'));
  return true;
}

DCP_STATUS DcpIomfbMessage(DCP_IOMFB *iomfb, uint64_t message,
                           DCP_IOMFB_EVENT *event) {
  unsigned context = (unsigned)(message >> 8) & 0xfu;
  uint32_t offset = (uint32_t)(message >> 16) & 0xffffu;
  uint32_t length = (uint32_t)(message >> 32);
  const DCP_IOMFB_MESSAGE *known;
  DCP_IOMFB_CHANNEL *channel;
  uint8_t header[HEADER];
  uint8_t *packet;
  uint32_t base;

  memset(event, 0, sizeof(*event));
  if ((message & 0xfu) == TYPE_INITIALIZED) {
    if (iomfb->Ready)
      return DcpInvalid;
    iomfb->Ready = true;
    event->Kind = DcpIomfbInitialized;
    return DcpOk;
  }
  if ((message & 0xfu) != TYPE_CALL)
    return DcpUnsupported;
  if (!iomfb->Ready)
    return DcpInvalid;

  event->Context = (uint8_t)context;
  event->OutOfBand = context >= CTX_OOB_CALLBACK;
  channel = &iomfb->Channel[event->OutOfBand ? 1 : 0];

  if (message & FLAG_ACK) {
    uint32_t i = channel->CallDepth;

    /* The newest call of this context.  A command may end while a call inside
     * a callback is open, if that callback had crossed it on the way. */
    while (i > 0 && channel->Calls[i - 1].Context != context)
      i--;
    if (i == 0)
      return DcpInvalid;
    event->Kind = DcpIomfbCallDone;
    event->Frame = (uint8_t)(i - 1);
    event->Level = channel->Calls[i - 1].Level;
    event->Nested = event->Level > 0;
    event->OutputSize = channel->Calls[i - 1].OutputSize;
    return DcpOk;
  }

  if (!CallbackBase(context, &base) || length < HEADER ||
      offset > DCP_IOMFB_CHANNEL_SIZE ||
      length > DCP_IOMFB_CHANNEL_SIZE - offset ||
      channel->CallbackDepth >= DCP_IOMFB_MAX_DEPTH)
    return DcpInvalid;
  DCP_BARRIER();
  packet = iomfb->Shared + base + offset;
  memcpy(header, packet, HEADER);
  event->InputSize = DcpGet32(header + 4);
  event->OutputSize = DcpGet32(header + 8);
  if (event->InputSize > length - HEADER ||
      event->OutputSize != length - HEADER - event->InputSize ||
      !ParseTag(header, &event->Id))
    return DcpInvalid;
  event->Kind = DcpIomfbCallback;
  event->Input = packet + HEADER;
  event->Output = packet + HEADER + event->InputSize;
  memset(event->Output, 0, event->OutputSize);
  known = DcpIomfbFind(iomfb->Abi->Callbacks, iomfb->Abi->CallbackCount,
                       event->Id);
  event->Known = known != NULL && known->InputSize == event->InputSize &&
                 known->OutputSize == event->OutputSize;
  if (event->Known)
    event->Action = known->Action;
  channel->CallbackDepth++;
  event->Level =
      iomfb->Channel[0].CallbackDepth + iomfb->Channel[1].CallbackDepth;
  return DcpOk;
}

DCP_STATUS DcpIomfbFinish(DCP_IOMFB *iomfb, const DCP_IOMFB_EVENT *event,
                          void *output, uint32_t outputSize) {
  DCP_IOMFB_CHANNEL *channel = &iomfb->Channel[event->OutOfBand ? 1 : 0];
  DCP_IOMFB_FRAME *call;
  uint32_t i;

  if (event->Kind != DcpIomfbCallDone || event->Frame >= channel->CallDepth)
    return DcpInvalid;
  call = &channel->Calls[event->Frame];
  if (call->OutputSize != outputSize || (outputSize && output == NULL))
    return DcpTooSmall;
  DCP_BARRIER();
  if (outputSize)
    memcpy(output,
           iomfb->Shared + (event->OutOfBand ? 0x8000u : 0u) + call->Offset +
               HEADER + call->InputSize,
           outputSize);
  channel->CallDepth--;
  for (i = event->Frame; i < channel->CallDepth; i++)
    channel->Calls[i] = channel->Calls[i + 1];
  return DcpOk;
}

uint64_t DcpIomfbAnswer(DCP_IOMFB *iomfb, const DCP_IOMFB_EVENT *event) {
  DCP_IOMFB_CHANNEL *channel = &iomfb->Channel[event->OutOfBand ? 1 : 0];

  if (event->Kind != DcpIomfbCallback || channel->CallbackDepth == 0)
    return 0;
  channel->CallbackDepth--;
  DCP_BARRIER();
  return Message(event->Context, 0, 0) | FLAG_ACK;
}

/* ---- property transfer --------------------------------------------------- */

void DcpPropertyInit(DCP_PROPERTY *property, uint8_t *buffer, size_t capacity) {
  memset(property, 0, sizeof(*property));
  property->Buffer = buffer;
  property->Capacity = capacity;
}

DCP_STATUS DcpPropertyStart(DCP_PROPERTY *property, const uint8_t *input,
                            size_t size) {
  /* A new start replaces an unfinished transfer: after a lost end message the
   * next mode list must still get through. */
  property->Active = false;
  if (size < 4)
    return DcpInvalid;
  property->Length = DcpGet32(input);
  property->Received = 0;
  if (property->Length == 0)
    return DcpInvalid;
  if (property->Length > property->Capacity)
    return DcpTooSmall;
  memset(property->Buffer, 0, property->Length);
  property->Active = true;
  return DcpOk;
}

DCP_STATUS DcpPropertyChunk(DCP_PROPERTY *property, const uint8_t *input,
                            size_t size) {
  uint32_t offset, length;

  if (!property->Active)
    return DcpInvalid;
  if (size < DCP_PROPERTY_CHUNK + 8u)
    goto fail;
  offset = DcpGet32(input + DCP_PROPERTY_CHUNK);
  length = DcpGet32(input + DCP_PROPERTY_CHUNK + 4u);
  if (length > DCP_PROPERTY_CHUNK || offset > property->Length ||
      length > property->Length - offset ||
      length > property->Length - property->Received)
    goto fail;
  if (length)
    memcpy(property->Buffer + offset, input, length);
  property->Received += length;
  return DcpOk;

fail:
  property->Active = false;
  return DcpInvalid;
}

DCP_STATUS DcpPropertyEnd(DCP_PROPERTY *property, const uint8_t *input,
                          size_t size, char key[DCP_PROPERTY_KEY + 1]) {
  bool complete = property->Active && property->Received == property->Length;

  property->Active = false;
  key[0] = '\0';
  if (!complete || size < DCP_PROPERTY_KEY)
    return DcpInvalid;
  memcpy(key, input, DCP_PROPERTY_KEY);
  key[DCP_PROPERTY_KEY] = '\0';
  return DcpOk;
}
