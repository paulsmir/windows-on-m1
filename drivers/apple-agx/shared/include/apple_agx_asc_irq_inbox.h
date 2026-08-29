#ifndef APPLE_AGX_ASC_IRQ_INBOX_H
#define APPLE_AGX_ASC_IRQ_INBOX_H

#include "apple_agx_asc_transport.h"

#define APPLE_AGX_ASC_IRQ_INBOX_CAPACITY 32u
#define APPLE_AGX_ASC_IRQ_INBOX_USABLE \
  (APPLE_AGX_ASC_IRQ_INBOX_CAPACITY - 1u)

/*
 * Fixed storage bridging the line ISR and the Dxgk synchronized DPC drain.
 * The caller must serialize every Push/Pop with the adapter interrupt lock;
 * this object deliberately owns neither locks nor dynamic memory.
 */
typedef struct _APPLE_AGX_ASC_IRQ_INBOX {
  APPLE_AGX_ASC_MESSAGE Messages[APPLE_AGX_ASC_IRQ_INBOX_CAPACITY];
  unsigned int Producer;
  unsigned int Consumer;
  unsigned char Overflowed;
} APPLE_AGX_ASC_IRQ_INBOX;

void AppleAgxAscIrqInboxInitialize(APPLE_AGX_ASC_IRQ_INBOX *Inbox);
unsigned char AppleAgxAscIrqInboxIsEmpty(
    const APPLE_AGX_ASC_IRQ_INBOX *Inbox);
unsigned char AppleAgxAscIrqInboxPushSynchronized(
    APPLE_AGX_ASC_IRQ_INBOX *Inbox, const APPLE_AGX_ASC_MESSAGE *Message);
unsigned char AppleAgxAscIrqInboxPopSynchronized(
    APPLE_AGX_ASC_IRQ_INBOX *Inbox, APPLE_AGX_ASC_MESSAGE *Message);
unsigned char AppleAgxAscIrqInboxDrainSynchronized(
    const APPLE_AGX_ASC_IO *Io, APPLE_AGX_ASC_IRQ_INBOX *Inbox,
    unsigned int MaxMessages, unsigned int *DrainedMessages);
unsigned char AppleAgxAscIrqMessageIsEventWake(
    const APPLE_AGX_ASC_MESSAGE *Message);

#endif /* APPLE_AGX_ASC_IRQ_INBOX_H */
