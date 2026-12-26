/* SPDX-License-Identifier: MIT */
/*
 * One frame for the DCP: the "swap start" and "swap submit" messages.
 *
 * Layout: this project's m1n1 src/dcp_iomfb_present.c (MIT), which drives the
 * internal panel, and Asahi Linux drivers/gpu/drm/apple/iomfb_template.h
 * (GPL-2.0-only OR MIT).  Limits (scaling, 32 pixels, no part off the screen):
 * Asahi plane.c; breaking them crashes the coprocessor.
 */
#ifndef DCP_FRAME_H
#define DCP_FRAME_H

#include "dcp_base.h"

#define DCP_MAX_LAYERS 4u

#define DCP_FORMAT_BGRA8 0x42475241u  /* bytes B, G, R, A */
#define DCP_FORMAT_RGBA8 0x52474241u  /* bytes R, G, B, A */

typedef struct DCP_RECT {
  uint32_t X, Y, Width, Height;
} DCP_RECT;

typedef struct DCP_LAYER {
  uint64_t Address; /* in the display DART; 0 = layer off */
  uint32_t Format;
  uint32_t Width, Height, Stride;
  DCP_RECT Source;
  DCP_RECT Target;
  bool Premultiplied;
} DCP_LAYER;

typedef struct DCP_FRAME {
  DCP_LAYER Layers[DCP_MAX_LAYERS]; /* bottom first */
} DCP_FRAME;

/* Offsets of one firmware version; surfaces are arrays with these strides. */
typedef struct DCP_SWAP_LAYOUT {
  uint32_t StartSize, SubmitSize;
  uint32_t StartResult;
  uint32_t SubmitResult;
  uint32_t Flags1, Flags2, SwapId, SurfaceIds, Source, SurfaceFlags, Target;
  uint32_t Enabled, Completed, Background;
  uint32_t BacklightUnknown, BacklightValue, BacklightPower;
  uint32_t Surfaces, SurfaceStride, Addresses;
  uint32_t SurfaceNull;
  uint32_t OtherNull; /* run of flags that are always 1 */
  uint32_t OtherNullCount;
  uint32_t PointerNull[2];
} DCP_SWAP_LAYOUT;

extern const DCP_SWAP_LAYOUT DcpSwapLayout13_5;

/* Per pipe: values that differ between a panel and an external display. */
typedef struct DCP_SWAP_STYLE {
  uint64_t Flags1, Flags2;
  uint32_t Background;
  uint8_t ColorSpace, Transfer;
  uint8_t PixelSize;
  bool Panel; /* carries a backlight value */
  uint32_t Backlight;
} DCP_SWAP_STYLE;

typedef struct DCP_PIPE_LIMITS {
  uint32_t Layers;
  uint32_t MinTarget; /* pixels, both directions */
  uint32_t MaxUp;     /* target <= source * MaxUp */
  uint32_t MaxDown;   /* source <= target * MaxDown */
} DCP_PIPE_LIMITS;

DCP_STATUS DcpCheckFrame(const DCP_FRAME *frame, const DCP_PIPE_LIMITS *limits,
                         uint32_t screenWidth, uint32_t screenHeight);

/* The start request itself is all zero. */
bool DcpParseSwapStart(const DCP_SWAP_LAYOUT *layout, const uint8_t *reply,
                       uint32_t *swapId);

/*
 * The frame must have passed DcpCheckFrame.  A NULL frame blanks the screen.
 * clearAll also removes surfaces that an earlier owner left behind.
 */
void DcpBuildSwap(const DCP_SWAP_LAYOUT *layout, const DCP_SWAP_STYLE *style,
                  const DCP_FRAME *frame, uint32_t layers, uint32_t screenWidth,
                  uint32_t screenHeight, bool clearAll, uint32_t swapId,
                  uint8_t *out);
bool DcpParseSwapResult(const DCP_SWAP_LAYOUT *layout, const uint8_t *reply);

#endif
