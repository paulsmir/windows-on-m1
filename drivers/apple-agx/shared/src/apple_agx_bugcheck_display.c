#include "apple_agx_bugcheck_display.h"

#define APPLE_AGX_SCANOUT_NULL ((void *)0)

/* Counts the pauses of the broker client against the one budget. */
typedef struct _BUGCHECK_IO {
  APPLE_AGX_SCANOUT_IO Inner;
  APPLE_AGX_SCANOUT_U32 Left;
} BUGCHECK_IO;

static APPLE_AGX_SCANOUT_U64 BugcheckNow(void *Context) {
  (void)Context; /* the poll budget bounds the wait, no clock runs here */
  return 0ULL;
}
static APPLE_AGX_SCANOUT_BOOL BugcheckRead32(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                             APPLE_AGX_SCANOUT_U32 *Value) {
  BUGCHECK_IO *io = (BUGCHECK_IO *)Context;
  return io->Inner.Read32(io->Inner.Context, Offset, Value);
}
static APPLE_AGX_SCANOUT_BOOL BugcheckRead64(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                             APPLE_AGX_SCANOUT_U64 *Value) {
  BUGCHECK_IO *io = (BUGCHECK_IO *)Context;
  return io->Inner.Read64(io->Inner.Context, Offset, Value);
}
static APPLE_AGX_SCANOUT_BOOL BugcheckWrite32(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                              APPLE_AGX_SCANOUT_U32 Value) {
  BUGCHECK_IO *io = (BUGCHECK_IO *)Context;
  return io->Inner.Write32(io->Inner.Context, Offset, Value);
}
static APPLE_AGX_SCANOUT_BOOL BugcheckWrite64(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                              APPLE_AGX_SCANOUT_U64 Value) {
  BUGCHECK_IO *io = (BUGCHECK_IO *)Context;
  return io->Inner.Write64(io->Inner.Context, Offset, Value);
}
static APPLE_AGX_SCANOUT_BOOL BugcheckPause(void *Context) {
  BUGCHECK_IO *io = (BUGCHECK_IO *)Context;
  if (io->Left == 0u)
    return APPLE_AGX_SCANOUT_FALSE;
  --io->Left;
  return io->Inner.Pause(io->Inner.Context);
}

APPLE_AGX_SCANOUT_RESULT AppleAgxBugcheckTakeOver(
    APPLE_AGX_SCANOUT_CLIENT *Client, APPLE_AGX_SCANOUT_U32 MaxPolls) {
  BUGCHECK_IO io;
  if (Client == APPLE_AGX_SCANOUT_NULL || !Client->Qualified ||
      Client->Io.Pause == APPLE_AGX_SCANOUT_NULL || MaxPolls == 0u)
    return AppleAgxScanoutInvalidArgument;
  io.Inner = Client->Io;
  io.Left = MaxPolls;
  Client->Io.Context = &io;
  Client->Io.NowMs = BugcheckNow;
  Client->Io.Read32 = BugcheckRead32;
  Client->Io.Read64 = BugcheckRead64;
  Client->Io.Write32 = BugcheckWrite32;
  Client->Io.Write64 = BugcheckWrite64;
  Client->Io.Pause = BugcheckPause;
  Client->MaxPolls = MaxPolls;
  for (;;) {
    APPLE_AGX_SCANOUT_U32 state;
    if (!BugcheckRead32(
            &io, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_STATE, &state))
      return AppleAgxScanoutTransportFailed;
    if (state == APPLE_AGX_SCANOUT_STATE_UNREGISTERED)
      return AppleAgxScanoutOk; /* the boot framebuffer is on the panel */
    if (state == APPLE_AGX_SCANOUT_STATE_READY ||
        state == APPLE_AGX_SCANOUT_STATE_ACTIVE) {
      APPLE_AGX_SCANOUT_U64 receipt;
      APPLE_AGX_SCANOUT_RESULT result;
      if (!BugcheckRead64(&io, APPLE_AGX_SCANOUT_MMIO_OFFSET +
                                   APPLE_AGX_SCANOUT_REG_RECEIPT_SEQUENCE, &receipt))
        return AppleAgxScanoutTransportFailed;
      /* A stopped CPU may have used a number the copy does not know. */
      if (Client->NextSequence <= receipt)
        Client->NextSequence = receipt + 1ULL;
      result = AppleAgxScanoutRelease(Client, ~0ULL);
      if (result == AppleAgxScanoutOk)
        return result;
      /* Not quiesced or busy: a present is in flight.  Anything else ends it. */
      if (result != AppleAgxScanoutNotQuiesced &&
          result != AppleAgxScanoutBrokerRejected &&
          result != AppleAgxScanoutStaleSequence)
        return result;
    } else if (state != APPLE_AGX_SCANOUT_STATE_PENDING &&
               state != APPLE_AGX_SCANOUT_STATE_QUIESCING) {
      return AppleAgxScanoutBrokerRejected;
    }
    if (!BugcheckPause(&io))
      return AppleAgxScanoutPollLimit;
  }
}

void AppleAgxBugcheckWrite(const APPLE_AGX_BUGCHECK_SURFACE *Surface,
                           const unsigned char *Source,
                           APPLE_AGX_SCANOUT_U32 SourceWidth,
                           APPLE_AGX_SCANOUT_U32 SourceHeight,
                           APPLE_AGX_SCANOUT_U32 SourceStride,
                           APPLE_AGX_SCANOUT_U32 X, APPLE_AGX_SCANOUT_U32 Y) {
  APPLE_AGX_SCANOUT_U32 bytes, row, column;
  if (Surface == APPLE_AGX_SCANOUT_NULL || Surface->Pixels == APPLE_AGX_SCANOUT_NULL ||
      Source == APPLE_AGX_SCANOUT_NULL || X >= Surface->Width || Y >= Surface->Height)
    return;
  if (SourceStride / 4u >= SourceWidth)
    bytes = 4u;
  else if (SourceStride / 3u >= SourceWidth)
    bytes = 3u;
  else
    return;
  if (SourceWidth > Surface->Width - X)
    SourceWidth = Surface->Width - X;
  if (SourceHeight > Surface->Height - Y)
    SourceHeight = Surface->Height - Y;
  for (row = 0u; row < SourceHeight; ++row) {
    const unsigned char *from = Source + (APPLE_AGX_SCANOUT_U64)row * SourceStride;
    volatile APPLE_AGX_SCANOUT_U32 *to = (volatile APPLE_AGX_SCANOUT_U32 *)(
        Surface->Pixels + (APPLE_AGX_SCANOUT_U64)(Y + row) * Surface->Pitch + X * 4ULL);
    for (column = 0u; column < SourceWidth; ++column, from += bytes)
      to[column] = 0xff000000u | (APPLE_AGX_SCANOUT_U32)from[0] |
                   (APPLE_AGX_SCANOUT_U32)from[1] << 8 |
                   (APPLE_AGX_SCANOUT_U32)from[2] << 16;
  }
}
