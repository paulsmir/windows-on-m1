#include "apple_agx_asc_irq_inbox.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct _FAKE_ASC_IRQ_IO {
  unsigned int Control[4];
  unsigned long long Values[4];
  unsigned int Read32Count;
  unsigned int Read64Count;
  unsigned int FailRead32At;
} FAKE_ASC_IRQ_IO;

static unsigned char Read32(void *Context, unsigned int Offset,
                            unsigned int *Value) {
  FAKE_ASC_IRQ_IO *io = (FAKE_ASC_IRQ_IO *)Context;
  assert(Offset == J313_AGX_G2_ASC_OUTBOX_CTRL_OFFSET);
  if (io->FailRead32At != 0u &&
      io->Read32Count + 1u == io->FailRead32At) {
    ++io->Read32Count;
    return 0u;
  }
  *Value = io->Control[io->Read32Count++];
  return 1u;
}

static unsigned char Read64(void *Context, unsigned int Offset,
                            unsigned long long *Value) {
  FAKE_ASC_IRQ_IO *io = (FAKE_ASC_IRQ_IO *)Context;
  assert(Offset == J313_AGX_G2_ASC_OUTBOX0_OFFSET ||
         Offset == J313_AGX_G2_ASC_OUTBOX1_OFFSET);
  *Value = io->Values[io->Read64Count++];
  return 1u;
}

static void TestBoundedDrainAndEventWakeClassification(void) {
  APPLE_AGX_ASC_IRQ_INBOX inbox;
  APPLE_AGX_ASC_IO transport;
  APPLE_AGX_ASC_MESSAGE message;
  FAKE_ASC_IRQ_IO fake;
  unsigned int drained = 0u;

  memset(&fake, 0, sizeof(fake));
  memset(&transport, 0, sizeof(transport));
  fake.Control[0] = 0u;
  fake.Control[1] = APPLE_AGX_ASC_MAILBOX_EMPTY;
  fake.Values[0] = 0x0042000000000000ULL;
  fake.Values[1] = 0x20u;
  transport.Context = &fake;
  transport.Read32 = Read32;
  transport.Read64 = Read64;
  AppleAgxAscIrqInboxInitialize(&inbox);

  assert(AppleAgxAscIrqInboxDrainSynchronized(
      &transport, &inbox, 4u, &drained));
  assert(drained == 1u);
  assert(AppleAgxAscIrqInboxPopSynchronized(&inbox, &message));
  assert(AppleAgxAscIrqMessageIsEventWake(&message));

  message.Endpoint = 0x21u;
  assert(!AppleAgxAscIrqMessageIsEventWake(&message));
  message.Endpoint = 0x20u;
  message.Payload = 0x0041000000000000ULL;
  assert(!AppleAgxAscIrqMessageIsEventWake(&message));
}

static void TestFullInboxDoesNotConsumeHardwareMessage(void) {
  APPLE_AGX_ASC_IRQ_INBOX inbox;
  APPLE_AGX_ASC_IO transport;
  APPLE_AGX_ASC_MESSAGE message;
  FAKE_ASC_IRQ_IO fake;
  unsigned int drained = 99u;
  unsigned int index;

  memset(&fake, 0, sizeof(fake));
  memset(&transport, 0, sizeof(transport));
  transport.Context = &fake;
  transport.Read32 = Read32;
  transport.Read64 = Read64;
  AppleAgxAscIrqInboxInitialize(&inbox);
  for (index = 0u; index < APPLE_AGX_ASC_IRQ_INBOX_USABLE; ++index) {
    message.Payload = index;
    message.Endpoint = 0x20u;
    assert(AppleAgxAscIrqInboxPushSynchronized(&inbox, &message));
  }

  assert(!AppleAgxAscIrqInboxDrainSynchronized(
      &transport, &inbox, 1u, &drained));
  assert(drained == 0u);
  assert(fake.Read32Count == 0u);
  assert(fake.Read64Count == 0u);
  assert(inbox.Overflowed);
}

static void TestPartialDrainReportsProgressOnTransportFailure(void) {
  APPLE_AGX_ASC_IRQ_INBOX inbox;
  APPLE_AGX_ASC_IO transport;
  APPLE_AGX_ASC_MESSAGE message;
  FAKE_ASC_IRQ_IO fake;
  unsigned int drained = 99u;

  memset(&fake, 0, sizeof(fake));
  memset(&transport, 0, sizeof(transport));
  fake.Control[0] = 0u;
  fake.FailRead32At = 2u;
  fake.Values[0] = 0x0042000000000000ULL;
  fake.Values[1] = 0x20u;
  transport.Context = &fake;
  transport.Read32 = Read32;
  transport.Read64 = Read64;
  AppleAgxAscIrqInboxInitialize(&inbox);

  assert(!AppleAgxAscIrqInboxDrainSynchronized(
      &transport, &inbox, 4u, &drained));
  assert(drained == 1u);
  assert(AppleAgxAscIrqInboxPopSynchronized(&inbox, &message));
  assert(AppleAgxAscIrqMessageIsEventWake(&message));
}

int main(void) {
  APPLE_AGX_ASC_IRQ_INBOX inbox;
  APPLE_AGX_ASC_MESSAGE message;
  unsigned int index;

  AppleAgxAscIrqInboxInitialize(&inbox);
  assert(AppleAgxAscIrqInboxIsEmpty(&inbox));
  for (index = 0u; index < APPLE_AGX_ASC_IRQ_INBOX_USABLE; ++index) {
    message.Payload = 0x4200000000000000ULL | index;
    message.Endpoint = 0x20u;
    assert(AppleAgxAscIrqInboxPushSynchronized(&inbox, &message));
  }
  message.Payload = 0xffffu;
  message.Endpoint = 0x21u;
  assert(!AppleAgxAscIrqInboxPushSynchronized(&inbox, &message));
  assert(inbox.Overflowed);

  for (index = 0u; index < APPLE_AGX_ASC_IRQ_INBOX_USABLE; ++index) {
    message.Payload = 0ULL;
    message.Endpoint = 0u;
    assert(AppleAgxAscIrqInboxPopSynchronized(&inbox, &message));
    assert(message.Payload == (0x4200000000000000ULL | index));
    assert(message.Endpoint == 0x20u);
  }
  assert(!AppleAgxAscIrqInboxPopSynchronized(&inbox, &message));
  assert(AppleAgxAscIrqInboxIsEmpty(&inbox));

  AppleAgxAscIrqInboxInitialize(&inbox);
  for (index = 0u; index < 1000u; ++index) {
    message.Payload = index;
    message.Endpoint = index & 0xffu;
    assert(AppleAgxAscIrqInboxPushSynchronized(&inbox, &message));
    message.Payload = ~0ULL;
    message.Endpoint = ~0u;
    assert(AppleAgxAscIrqInboxPopSynchronized(&inbox, &message));
    assert(message.Payload == index);
    assert(message.Endpoint == (index & 0xffu));
  }

  TestBoundedDrainAndEventWakeClassification();
  TestFullInboxDoesNotConsumeHardwareMessage();
  TestPartialDrainReportsProgressOnTransportFailure();

  puts("apple_agx_asc_irq_inbox_test: ok");
  return 0;
}
