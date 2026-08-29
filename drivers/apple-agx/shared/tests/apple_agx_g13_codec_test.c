#include "apple_agx_g13_codec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void PutU32(unsigned char *bytes, unsigned int value) {
  bytes[0] = (unsigned char)value;
  bytes[1] = (unsigned char)(value >> 8);
  bytes[2] = (unsigned char)(value >> 16);
  bytes[3] = (unsigned char)(value >> 24);
}

static void PutU64(unsigned char *bytes, unsigned long long value) {
  PutU32(bytes, (unsigned int)value);
  PutU32(bytes + 4, (unsigned int)(value >> 32));
}

static void TestRunMessageExactBytes(void) {
  APPLE_AGX_G13_RUN_COMMAND command;
  unsigned char message[APPLE_AGX_G13_RUN_MESSAGE_SIZE];
  unsigned char expected[APPLE_AGX_G13_RUN_MESSAGE_SIZE];

  memset(&command, 0, sizeof(command));
  memset(message, 0xa5, sizeof(message));
  command.QueueType = AppleAgxG13Queue3d;
  command.CommandQueueAddress = 0x123456789a8ULL;
  command.Head = 0x340u;
  command.EventNumber = 127u;
  command.NewQueue = 1u;
  command.Timestamp = 0x1122334455667788ULL;
  assert(AppleAgxG13EncodeRunCommand(&command, message));
  memset(expected, 0, sizeof(expected));
  PutU32(expected, 1u);
  PutU64(expected + 4, 0x123456789a8ULL);
  PutU32(expected + 12, 0x340u);
  PutU32(expected + 16, 127u);
  PutU32(expected + 20, 1u);
  PutU64(expected + 24, 0x1122334455667788ULL);
  assert(memcmp(message, expected, sizeof(message)) == 0);
}

static void TestJoinedOrderAndValidation(void) {
  APPLE_AGX_G13_RUN_COMMAND ta;
  APPLE_AGX_G13_RUN_COMMAND d3;
  APPLE_AGX_G13_JOINED_RUN joined;

  memset(&ta, 0, sizeof(ta));
  memset(&d3, 0, sizeof(d3));
  ta.QueueType = AppleAgxG13QueueTa;
  ta.CommandQueueAddress = 0x1502000000ULL;
  ta.EventNumber = 4u;
  ta.NewQueue = 1u;
  d3.QueueType = AppleAgxG13Queue3d;
  d3.CommandQueueAddress = 0x1502100000ULL;
  d3.EventNumber = 5u;
  d3.NewQueue = 1u;
  assert(AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
  assert(joined.QueueOrder[0] == AppleAgxG13Queue3d);
  assert(joined.QueueOrder[1] == AppleAgxG13QueueTa);
  assert(joined.Messages[0][0] == 1u);
  assert(joined.Messages[1][0] == 0u);

  d3.QueueType = AppleAgxG13QueueCompute;
  assert(!AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
  d3.QueueType = AppleAgxG13Queue3d;
  ta.EventNumber = 128u;
  assert(!AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
  ta.EventNumber = 4u;
  ta.CommandQueueAddress = 3u;
  assert(!AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
  ta.CommandQueueAddress = 0x1502000000ULL;
  ta.NewQueue = 2u;
  assert(!AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
  ta.NewQueue = 1u;
  ta.Head = 0x500u;
  assert(!AppleAgxG13BuildJoinedRun(&d3, &ta, &joined));
}

static void TestQueuePublication(void) {
  APPLE_AGX_G13_QUEUE_PUBLICATION publication;

  assert(APPLE_AGX_G13_GPU_DONE_POINTER_OFFSET == 0u);
  assert(APPLE_AGX_G13_GPU_READ_POINTER_OFFSET == 0x30u);
  assert(APPLE_AGX_G13_CPU_WRITE_POINTER_OFFSET == 0x40u);
  assert(AppleAgxG13PrepareQueuePublication(0x1503870000ULL, 0x4ffu,
                                            &publication));
  assert(publication.RingIndex == 0x4ffu);
  assert(publication.NextWritePointer == 0u);
  assert(publication.ExpectedDonePointer == 0u);
  assert(publication.RingSlot[0] == 0u);
  assert(publication.RingSlot[2] == 0x87u);
  assert(publication.RingSlot[3] == 0x03u);
  assert(publication.RingSlot[4] == 0x15u);
  assert(!AppleAgxG13PrepareQueuePublication(0ULL, 0u, &publication));
  assert(!AppleAgxG13PrepareQueuePublication(0x1503870000ULL, 0x500u,
                                             &publication));
}

static void TestEventDecode(void) {
  unsigned char message[APPLE_AGX_G13_EVENT_MESSAGE_SIZE];
  APPLE_AGX_G13_EVENT event;

  memset(message, 0, sizeof(message));
  PutU32(message, AppleAgxG13EventFlag);
  PutU64(message + 4, 1ULL);
  PutU64(message + 12, 0x8000000000000000ULL);
  assert(AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(event.Kind == AppleAgxG13EventFlag);
  assert(!event.TerminalFault);
  assert(AppleAgxG13EventHasNumber(&event, 0u));
  assert(AppleAgxG13EventHasNumber(&event, 127u));
  assert(!AppleAgxG13EventHasNumber(&event, 126u));
  assert(AppleAgxG13CompletionSatisfied(&event, 127u, 5u, 0xfffffff0u,
                                        3u, 3u));
  assert(!AppleAgxG13CompletionSatisfied(&event, 127u, 5u, 6u, 3u, 3u));
  assert(!AppleAgxG13CompletionSatisfied(&event, 127u, 5u, 5u, 2u, 3u));
  assert(!AppleAgxG13CompletionSatisfied(&event, 126u, 5u, 5u, 3u, 3u));
  assert(!AppleAgxG13CompletionSatisfied(&event, 127u, 5u, 5u,
                                         0x500u, 0x500u));

  memset(message, 0x5a, sizeof(message));
  PutU32(message, AppleAgxG13EventTimeout);
  PutU64(message + 4, 0x1122334455667788ULL);
  PutU32(message + 12, 0xfffffffdu);
  assert(AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(event.Kind == AppleAgxG13EventTimeout && event.TerminalFault);
  assert(event.TimeoutCounter == 0x1122334455667788ULL);
  assert(event.TimeoutStampIndex == -3);

  memset(message, 0, sizeof(message));
  PutU32(message, AppleAgxG13EventFault);
  assert(AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(event.TerminalFault);
  PutU32(message, AppleAgxG13EventChannelError);
  assert(AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(event.TerminalFault);
  PutU32(message, AppleAgxG13EventGrowTvb);
  PutU32(message + 4, 3u);
  PutU32(message + 8, 4u);
  PutU32(message + 12, 5u);
  assert(AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(event.Kind == AppleAgxG13EventGrowTvb && event.RequiresHandler);
  assert(!event.TerminalFault);
  assert(event.GrowTvbVmId == 3u);
  assert(event.GrowTvbBufferManagerId == 4u);
  assert(event.GrowTvbCounter == 5u);
  PutU32(message, 99u);
  assert(!AppleAgxG13DecodeEvent(message, sizeof(message), &event));
  assert(!AppleAgxG13DecodeEvent(message, sizeof(message) - 1u, &event));
}

int main(void) {
  TestRunMessageExactBytes();
  TestQueuePublication();
  TestJoinedOrderAndValidation();
  TestEventDecode();
  puts("apple_agx_g13_codec_test: ok");
  return 0;
}
