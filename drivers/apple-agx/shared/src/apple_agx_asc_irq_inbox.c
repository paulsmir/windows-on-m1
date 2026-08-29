#include "apple_agx_asc_irq_inbox.h"

#define ASC_IRQ_NULL ((void *)0)

static unsigned int AppleAgxAscIrqInboxNext(unsigned int Index) {
  ++Index;
  return Index == APPLE_AGX_ASC_IRQ_INBOX_CAPACITY ? 0u : Index;
}

void AppleAgxAscIrqInboxInitialize(APPLE_AGX_ASC_IRQ_INBOX *Inbox) {
  unsigned int index;
  if (Inbox == ASC_IRQ_NULL)
    return;
  for (index = 0u; index < APPLE_AGX_ASC_IRQ_INBOX_CAPACITY; ++index) {
    Inbox->Messages[index].Payload = 0ULL;
    Inbox->Messages[index].Endpoint = 0u;
  }
  Inbox->Producer = 0u;
  Inbox->Consumer = 0u;
  Inbox->Overflowed = 0u;
}

unsigned char AppleAgxAscIrqInboxIsEmpty(
    const APPLE_AGX_ASC_IRQ_INBOX *Inbox) {
  return (unsigned char)(Inbox != ASC_IRQ_NULL &&
                         Inbox->Producer == Inbox->Consumer);
}

unsigned char AppleAgxAscIrqInboxPushSynchronized(
    APPLE_AGX_ASC_IRQ_INBOX *Inbox, const APPLE_AGX_ASC_MESSAGE *Message) {
  unsigned int next;
  if (Inbox == ASC_IRQ_NULL || Message == ASC_IRQ_NULL)
    return 0u;
  next = AppleAgxAscIrqInboxNext(Inbox->Producer);
  if (next == Inbox->Consumer) {
    Inbox->Overflowed = 1u;
    return 0u;
  }
  Inbox->Messages[Inbox->Producer] = *Message;
  Inbox->Producer = next;
  return 1u;
}

unsigned char AppleAgxAscIrqInboxPopSynchronized(
    APPLE_AGX_ASC_IRQ_INBOX *Inbox, APPLE_AGX_ASC_MESSAGE *Message) {
  if (Inbox == ASC_IRQ_NULL || Message == ASC_IRQ_NULL ||
      Inbox->Producer == Inbox->Consumer)
    return 0u;
  *Message = Inbox->Messages[Inbox->Consumer];
  Inbox->Consumer = AppleAgxAscIrqInboxNext(Inbox->Consumer);
  return 1u;
}

unsigned char AppleAgxAscIrqInboxDrainSynchronized(
    const APPLE_AGX_ASC_IO *Io, APPLE_AGX_ASC_IRQ_INBOX *Inbox,
    unsigned int MaxMessages, unsigned int *DrainedMessages) {
  APPLE_AGX_ASC_MESSAGE message;
  unsigned int drained = 0u;

  if (DrainedMessages != ASC_IRQ_NULL)
    *DrainedMessages = 0u;
  if (Io == ASC_IRQ_NULL || Inbox == ASC_IRQ_NULL || MaxMessages == 0u ||
      DrainedMessages == ASC_IRQ_NULL)
    return 0u;
  while (drained < MaxMessages) {
    APPLE_AGX_ASC_BOOL received = APPLE_AGX_ASC_FALSE;
    if (AppleAgxAscIrqInboxNext(Inbox->Producer) == Inbox->Consumer) {
      Inbox->Overflowed = 1u;
      *DrainedMessages = drained;
      return 0u;
    }
    if (AppleAgxAscTryReceive(Io, &message, &received) !=
        AppleAgxAscResultOk) {
      *DrainedMessages = drained;
      return 0u;
    }
    if (received == APPLE_AGX_ASC_FALSE)
      break;
    if (!AppleAgxAscIrqInboxPushSynchronized(Inbox, &message)) {
      *DrainedMessages = drained;
      return 0u;
    }
    ++drained;
  }
  *DrainedMessages = drained;
  return 1u;
}

unsigned char AppleAgxAscIrqMessageIsEventWake(
    const APPLE_AGX_ASC_MESSAGE *Message) {
  return (unsigned char)(
      Message != ASC_IRQ_NULL && Message->Endpoint == 0x20u &&
      ((Message->Payload >> 48u) & 0xffffULL) == 0x42ULL);
}

#undef ASC_IRQ_NULL
