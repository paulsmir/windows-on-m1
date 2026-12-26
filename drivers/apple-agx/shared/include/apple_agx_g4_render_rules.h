#ifndef APPLE_AGX_G4_RENDER_RULES_H
#define APPLE_AGX_G4_RENDER_RULES_H
#include "apple_agx_g4_submit.h"

/* The rules a render must meet before a scene can be built for it. One copy,
 * two callers: the submit parser (apple_agx_g4_submit.c) refuses the job while
 * DxgkDdiSubmitCommandVirtual can still answer STATUS_INVALID_PARAMETER, which
 * puts only the submitting device in error; the builder
 * (apple_agx_g4_builder.c) is the second line. A job queued behind a busy slot
 * is built later, by the worker: a rule only the builder knew stopped the
 * scheduler for every process. Pure functions, no access to GPU memory. */

/* Rule numbers. 2..16 are AppleAgxG4RenderRefusal's, shared by the parser and
 * the builder (BindFailure 300 + number). The ones below are the parser's own:
 * the builder does not look at these words. A submit, preflight or begin
 * receipt names either kind as Subsite 3 (AppleAgxG4FailureRule), Kind 4
 * (render), Ordinal = number. The numbers are a stable diagnostic ABI: never
 * reuse one. 23 is the next free one; arch/layers takes it for "the layers do
 * not fit the attachments" (it was 17 on that branch). */
enum {
  AppleAgxG4RuleScissorAlign = 17,   /* IspScissorBase not on 64 bytes */
  AppleAgxG4RuleDbiasAlign = 18,     /* IspDbiasBase not on 64 bytes */
  AppleAgxG4RuleZlsPixels = 19,      /* ISP_ZLS_PIXELS above 16384 or bit 30+ */
  AppleAgxG4RuleSamplerCount = 20,   /* more than 1024 samplers */
  AppleAgxG4RuleSamplerPair = 21,    /* sampler count without heap, or reverse */
  AppleAgxG4RuleFragmentHelper = 22  /* helper without argument, or reverse */
};

/* One queue-lifetime buffer manager owns exactly this heap range. */
#define APPLE_AGX_G4_HEAP_RANGE 2u
#define APPLE_AGX_G4_HEAP_RANGE_BYTES (APPLE_AGX_G4_TVB_WINDOW_BLOCKS * 0x20000u)

/* D3D-G4: Asahi queue/render.rs accepts 1, 2 and 4 samples. */
static inline int AppleAgxG4SamplesValid(unsigned int samples) {
  return samples == 1u || samples == 2u || samples == 4u;
}

static inline int AppleAgxG4HasZls(const APPLE_AGX_G4_NATIVE_RENDER *render) {
  return render->Depth.Base || render->Stencil.Base;
}

/* CS 1.6 ICD (EXP1149): G13 depth/stencil (ZLS) attachments. Each buffer
 * description is all zero or has a base; compression needs a base; the ZLS
 * control and ZLS pixel words are present exactly when a buffer is. The
 * parser proves that every base is mapped and writable for the submitting
 * process. */
static inline int AppleAgxG4ZlsAttachmentValid(const APPLE_AGX_G4_ZLS *zls) {
  if (!zls->Base)
    return !zls->CompBase && !zls->Stride && !zls->CompStride;
  return zls->Base >= 0x10000ULL &&
      (zls->CompBase ? zls->CompBase >= 0x10000ULL : !zls->CompStride);
}

static inline int AppleAgxG4ZlsValid(const APPLE_AGX_G4_NATIVE_RENDER *render) {
  if (!AppleAgxG4ZlsAttachmentValid(&render->Depth) ||
      !AppleAgxG4ZlsAttachmentValid(&render->Stencil))
    return 0;
  if (!AppleAgxG4HasZls(render))
    return !render->ZlsCtrl && !render->IspZlsPixels;
  /* ISP_ZLS_PIXELS = (width - 1) | ((height - 1) << 15), the render size
   * (Asahi agx_pipe.c CR_ISP_ZLS_PIXELS) -- zero for a 1x1 render. The ZLS
   * control word may be zero too: a 32F depth buffer that is neither loaded
   * nor stored (cleared, then discarded) packs to 0 (agx_pack_zls_control);
   * EXP1904N, Night Raid GT2 (BindFailure 332). */
  return render->WidthPx && render->HeightPx &&
      render->WidthPx <= 0x8000u && render->HeightPx <= 0x8000u &&
      render->IspZlsPixels ==
          ((unsigned long long)(render->WidthPx - 1u) |
           ((unsigned long long)(render->HeightPx - 1u) << 15));
}

/* 0 when a scene can be built for `render`, else the number of the first
 * failing rule (EXP1903N: BindFailure 300 + number). `first` is attachment 0. */
static inline unsigned int AppleAgxG4RenderRefusal(
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned int color_format,
    const APPLE_AGX_G4_ATTACHMENT *first) {
  /* A multisampled colour target holds every sample. D3D-G7: a depth-only
   * render's attachment 0 is the buffer holding its depth (the template
   * names object 40 only in the firmware attachment list). D3D-G11: a
   * render without colour and depth/stencil (stream output, UAV-only pixel
   * shaders) names the device scratch page as its attachment 0 -- the sink
   * Asahi gives every unbound output (AGX_SCRATCH_PAGE_ADDRESS). */
  const unsigned long long minimum = color_format == APPLE_AGX_G4_COLOR_NONE ? 1u :
      (unsigned long long)render->WidthPx * render->HeightPx *
      AppleAgxG4ColorBytes(color_format) * render->Samples;
  if (color_format == APPLE_AGX_G4_COLOR_NONE && AppleAgxG4HasZls(render) &&
      (!render->Depth.Base || render->Depth.Base < first->Pointer ||
       render->Depth.Base - first->Pointer >= first->Size)) return 2u;
  /* EXP1287: only a render without colour has a zero-byte sample. */
  if (!render->SampleSizeBytes && color_format != APPLE_AGX_G4_COLOR_NONE) return 3u;
  if (!render->WidthPx || !render->HeightPx || !minimum) return 4u;
  if (render->Layers != 1u) return 5u;
  if (!AppleAgxG4SamplesValid(render->Samples)) return 6u;
  if (!AppleAgxG4TileBufferValid(render->SampleSizeBytes, render->Samples,
          render->UtileWidthPx, render->UtileHeightPx)) return 7u;
  if ((render->Flags & (1u << 2)) == 0u) return 8u;
  if ((render->Flags & ~APPLE_AGX_G4_RENDER_FLAGS_ALLOWED) != 0u) return 9u;
  /* A vertex-stage scratch render runs the vertex helper program. */
  if ((render->Flags & (1u << 0)) != 0u && render->VertexHelper.Binary == 0u) return 10u;
  if (!render->VdmCtrlStreamBase || !render->IspScissorBase ||
      !render->IspDbiasBase || (render->IspOclQryBase & 7ULL)) return 11u;
  if (!AppleAgxG4ZlsValid(render)) return 12u;
  if (first->Pad || first->Flags) return 13u;
  if (first->Pointer < 0x10000ULL) return 14u;
  if (first->Size < minimum) return 15u;
  if (first->Size > 0xffffffffULL) return 16u;
  return 0u;
}

#endif
