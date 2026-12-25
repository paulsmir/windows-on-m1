#ifndef APPLE_AGX_BUGCHECK_DISPLAY_H
#define APPLE_AGX_BUGCHECK_DISPLAY_H

#include "apple_agx_scanout.h"

/* Give the panel back to the boot framebuffer during a stop error: wait out a
 * command another CPU left with the broker, then RELEASE, retried while a
 * present is still on its way to the panel.  At most MaxPolls Io.Pause calls.
 * Client is the caller's copy; Io.NowMs may stand still. */
APPLE_AGX_SCANOUT_RESULT AppleAgxBugcheckTakeOver(
    APPLE_AGX_SCANOUT_CLIENT *Client, APPLE_AGX_SCANOUT_U32 MaxPolls);

typedef struct _APPLE_AGX_BUGCHECK_SURFACE {
  volatile unsigned char *Pixels; /* 32 bits per pixel, B first */
  APPLE_AGX_SCANOUT_U32 Width;
  APPLE_AGX_SCANOUT_U32 Height;
  APPLE_AGX_SCANOUT_U32 Pitch;
} APPLE_AGX_BUGCHECK_SURFACE;

/* DxgkDdiSystemDisplayWrite: one image block, clipped to the surface.  The
 * documentation names 32- and 24-bit sources; SourceStride tells which. */
void AppleAgxBugcheckWrite(const APPLE_AGX_BUGCHECK_SURFACE *Surface,
                           const unsigned char *Source,
                           APPLE_AGX_SCANOUT_U32 SourceWidth,
                           APPLE_AGX_SCANOUT_U32 SourceHeight,
                           APPLE_AGX_SCANOUT_U32 SourceStride,
                           APPLE_AGX_SCANOUT_U32 X, APPLE_AGX_SCANOUT_U32 Y);

#endif
