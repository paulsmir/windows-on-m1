/* SPDX-License-Identifier: MIT */
#include "dcp_frame.h"

#include <string.h>

#define SET_BACKGROUND 0x80000000u
#define BOOT_LAYERS 7u /* layers that the boot picture can occupy */
#define BYTES_PER_PIXEL 4u

const DCP_SWAP_LAYOUT DcpSwapLayout13_5 = {
    .StartSize = 0x18,
    .SubmitSize = 0x1884,
    .StartResult = 0x14,
    .SubmitResult = 5,
    .Flags1 = 0x40,
    .Flags2 = 0x48,
    .SwapId = 0x50,
    .SurfaceIds = 0x54,
    .Source = 0x64,
    .SurfaceFlags = 0xa4,
    .Target = 0xc4,
    .Enabled = 0x104,
    .Completed = 0x108,
    .Background = 0x10c,
    .BacklightUnknown = 0x2e7,
    .BacklightValue = 0x2ef,
    .BacklightPower = 0x2f3,
    .Surfaces = 0x468,
    .SurfaceStride = 0x22c,
    .Addresses = 0xd18,
    .SurfaceNull = 0x1877,
    .OtherNull = 0x187b,
    .OtherNullCount = 5,
    .PointerNull = {0x1881, 0x1882},
};

static bool Inside(const DCP_RECT *r, uint32_t width, uint32_t height) {
  return r->Width != 0 && r->Height != 0 && r->Width <= width &&
         r->X <= width - r->Width && r->Height <= height &&
         r->Y <= height - r->Height;
}

static bool ScaleOk(uint32_t source, uint32_t target,
                    const DCP_PIPE_LIMITS *limits) {
  return (uint64_t)target <= (uint64_t)source * limits->MaxUp &&
         (uint64_t)source <= (uint64_t)target * limits->MaxDown;
}

DCP_STATUS DcpCheckFrame(const DCP_FRAME *frame, const DCP_PIPE_LIMITS *limits,
                         uint32_t screenWidth, uint32_t screenHeight) {
  uint32_t i, used = 0;

  for (i = 0; i < DCP_MAX_LAYERS; i++) {
    const DCP_LAYER *l = &frame->Layers[i];

    if (l->Address == 0)
      continue;
    if (i >= limits->Layers ||
        (l->Format != DCP_FORMAT_BGRA8 && l->Format != DCP_FORMAT_RGBA8))
      return DcpUnsupported;
    if (l->Width == 0 || l->Height == 0 || (l->Stride & 63u) ||
        (uint64_t)l->Stride < (uint64_t)l->Width * BYTES_PER_PIXEL ||
        (uint64_t)l->Stride * l->Height > 0xffffffffu ||
        !Inside(&l->Source, l->Width, l->Height) ||
        !Inside(&l->Target, screenWidth, screenHeight) ||
        l->Target.Width < limits->MinTarget ||
        l->Target.Height < limits->MinTarget ||
        !ScaleOk(l->Source.Width, l->Target.Width, limits) ||
        !ScaleOk(l->Source.Height, l->Target.Height, limits))
      return DcpInvalid;
    used++;
  }
  return used ? DcpOk : DcpInvalid;
}

bool DcpParseSwapStart(const DCP_SWAP_LAYOUT *layout, const uint8_t *reply,
                       uint32_t *swapId) {
  *swapId = DcpGet32(reply);
  return *swapId != 0 && DcpGet32(reply + layout->StartResult) == 0;
}

static void PutRect(uint8_t *out, const DCP_RECT *r) {
  DcpPut32(out, r->X);
  DcpPut32(out + 4, r->Y);
  DcpPut32(out + 8, r->Width);
  DcpPut32(out + 12, r->Height);
}

static void PutSurface(uint8_t *out, const DCP_LAYER *l,
                       const DCP_SWAP_STYLE *style, uint32_t id) {
  out[2] = l->Premultiplied ? 1 : 0;
  DcpPut32(out + 11, l->Format);
  out[19] = style->Transfer;
  out[20] = style->ColorSpace;
  DcpPut32(out + 21, l->Stride);
  DcpPut16(out + 25, style->PixelSize);
  out[27] = 1; /* one pixel per element, both ways */
  out[28] = 1;
  DcpPut32(out + 33, l->Width);
  DcpPut32(out + 37, l->Height);
  DcpPut32(out + 41, l->Height * l->Stride);
  DcpPut32(out + 53, id);
  DcpPut64(out + 81, 1);  /* component and plane lists are present, empty */
  DcpPut64(out + 329, 1);
}

void DcpBuildSwap(const DCP_SWAP_LAYOUT *layout, const DCP_SWAP_STYLE *style,
                  const DCP_FRAME *frame, uint32_t layers, uint32_t screenWidth,
                  uint32_t screenHeight, bool clearAll, uint32_t swapId,
                  uint8_t *out) {
  uint32_t enabled = 0, i;
  bool covered = false;

  memset(out, 0, layout->SubmitSize);
  memset(out + layout->SurfaceNull, 1, DCP_MAX_LAYERS);
  memset(out + layout->OtherNull, 1, layout->OtherNullCount);
  out[layout->PointerNull[0]] = 1;
  out[layout->PointerNull[1]] = 1;
  DcpPut64(out + layout->Flags1, style->Flags1);
  DcpPut64(out + layout->Flags2, style->Flags2);
  DcpPut32(out + layout->SwapId, swapId);

  for (i = 0; frame != NULL && i < layers && i < DCP_MAX_LAYERS; i++) {
    const DCP_LAYER *l = &frame->Layers[i];

    enabled |= 1u << i; /* enabled without a surface: the layer goes away */
    if (l->Address == 0)
      continue;
    DcpPut32(out + layout->SurfaceIds + 4 * i, 3u + i);
    PutRect(out + layout->Source + 16 * i, &l->Source);
    DcpPut32(out + layout->SurfaceFlags + 4 * i, 1);
    PutRect(out + layout->Target + 16 * i, &l->Target);
    PutSurface(out + layout->Surfaces + layout->SurfaceStride * i, l, style,
               3u + i);
    DcpPut64(out + layout->Addresses + 8 * i, l->Address);
    out[layout->SurfaceNull + i] = 0;
    if (l->Target.Width == screenWidth && l->Target.Height == screenHeight)
      covered = true;
  }
  if (clearAll || !covered) {
    enabled |= SET_BACKGROUND | BOOT_LAYERS;
    DcpPut32(out + layout->Background, style->Background);
  }
  DcpPut32(out + layout->Enabled, enabled);
  DcpPut32(out + layout->Completed, enabled);
  if (style->Panel) {
    DcpPut64(out + layout->BacklightUnknown, 1);
    DcpPut32(out + layout->BacklightValue, style->Backlight);
    out[layout->BacklightPower] = style->Backlight ? 0x40 : 0;
  }
}

bool DcpParseSwapResult(const DCP_SWAP_LAYOUT *layout, const uint8_t *reply) {
  return DcpGet32(reply + layout->SubmitResult) == 0;
}
