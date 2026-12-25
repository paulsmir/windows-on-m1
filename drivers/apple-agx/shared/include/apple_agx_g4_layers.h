#ifndef APPLE_AGX_G4_LAYERS_H
#define APPLE_AGX_G4_LAYERS_H

#include "apple_agx_g4_submit.h"

/* Layered rendering: what a render of more than one layer needs besides the
 * layer count. A render of one layer takes none of these paths.
 *
 * Behaviour from Asahi drm/asahi queue/render.rs (get_tiling_params,
 * tile_config) and buffer.rs (tvb_layermeta_pointer): the heap metadata
 * buffer is 0x200 bytes, followed by 0x100 bytes of layer metadata when there
 * is more than one layer. RunVertex and RunFragment name both. */
#define APPLE_AGX_G4_MAX_LAYERS 2048u
#define APPLE_AGX_G4_LAYER_METADATA_OFFSET 0x200u
/* TilingParameters word 10 (Asahi unk_28), RunVertex + 0x3ec. */
#define APPLE_AGX_G4_TA_LAYERS_OFFSET 0x3ecu
#define APPLE_AGX_G4_TA_ONE_LAYER 0x8000u
#define APPLE_AGX_G4_TA_LAYERED 0xe000u
#define APPLE_AGX_G4_TILE_CONFIG_LAYERED 1u
/* tvb_layermeta: Asahi fw/vertex.rs and fw/fragment.rs JobParameters1. m1n1
 * records one layer only and calls the same fields tvb_heapmeta_addr2 and
 * tvb_heapmeta_addr, so the template's relocations 19+0x98 and 18+0x168 name
 * the heap metadata itself. */
#define APPLE_AGX_G4_TA_LAYER_METADATA 0x98u
#define APPLE_AGX_G4_WORK_LAYER_METADATA 0x168u

static inline unsigned int AppleAgxG4TaLayersWord(unsigned int layers) {
  return layers > 1u ? APPLE_AGX_G4_TA_LAYERED | (layers - 1u)
                     : APPLE_AGX_G4_TA_ONE_LAYER;
}

/* Every pass of the template's relocations points the two layer metadata
 * fields back at the heap metadata: the builder, the bind path, the staged
 * job and the copy the firmware reads each run one. Call this after each. The
 * layer count comes from the job's own word, so the two cannot disagree; a
 * job of one layer is left untouched. 0: the objects are too small. */
static inline int AppleAgxG4PlaceLayerMetadata(unsigned char *work,
    unsigned int work_bytes, unsigned char *ta, unsigned int ta_bytes,
    unsigned long long heap_metadata) {
  unsigned int word, i;
  if (!work || !ta || work_bytes < APPLE_AGX_G4_WORK_LAYER_METADATA + 8u ||
      ta_bytes < APPLE_AGX_G4_TA_LAYERS_OFFSET + 4u) return 0;
  word = (unsigned int)ta[APPLE_AGX_G4_TA_LAYERS_OFFSET] |
      (unsigned int)ta[APPLE_AGX_G4_TA_LAYERS_OFFSET + 1u] << 8;
  if ((word & APPLE_AGX_G4_TA_LAYERED) != APPLE_AGX_G4_TA_LAYERED) return 1;
  if (!heap_metadata) return 0;
  heap_metadata += APPLE_AGX_G4_LAYER_METADATA_OFFSET;
  for (i = 0u; i < 8u; ++i)
    work[APPLE_AGX_G4_WORK_LAYER_METADATA + i] =
        ta[APPLE_AGX_G4_TA_LAYER_METADATA + i] =
            (unsigned char)(heap_metadata >> (8u * i));
  return 1;
}

/* One plane of a layered depth/stencil buffer: `last` whole layer strides and
 * then at least `tail` bytes must lie inside the attachment holding `base`. */
static inline int AppleAgxG4LayerPlaneFits(const APPLE_AGX_G4_ATTACHMENT *list,
    unsigned int count, unsigned long long base, unsigned long long stride,
    unsigned long long last, unsigned long long tail) {
  unsigned int i;
  if (!base) return 1;
  for (i = 0u; i < count; ++i)
    if (base >= list[i].Pointer && base - list[i].Pointer < list[i].Size)
      return last * stride + tail <= list[i].Size - (base - list[i].Pointer);
  return 0;
}

/* The GPU writes every layer the render names. The strides are Mesa's
 * (agx_pipe.c agx_cmdbuf): (16 KiB pages - 1) << 14 | 1, and for the
 * compression metadata (128-byte lines - 1) << 14. `color_bytes` is 0 without
 * a colour target; its attachment is the first. TRUE for one layer: nothing
 * new is refused there. */
static inline int AppleAgxG4LayersInAttachments(
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    const APPLE_AGX_G4_ATTACHMENT *list, unsigned int count,
    unsigned int color_bytes) {
  unsigned long long pixels, last;
  if (!render || !list || !count) return 0;
  if (render->Layers == 1u) return 1;
  if (!render->Layers || render->Layers > APPLE_AGX_G4_MAX_LAYERS) return 0;
  pixels = (unsigned long long)render->WidthPx * render->HeightPx * render->Samples;
  last = render->Layers - 1u;
  if (color_bytes && list[0].Size < pixels * color_bytes * render->Layers) return 0;
  return AppleAgxG4LayerPlaneFits(list, count, render->Depth.Base,
             (((unsigned long long)render->Depth.Stride >> 14) + 1ULL) << 14,
             last, pixels * 2ULL) &&
         AppleAgxG4LayerPlaneFits(list, count, render->Stencil.Base,
             (((unsigned long long)render->Stencil.Stride >> 14) + 1ULL) << 14,
             last, pixels) &&
         AppleAgxG4LayerPlaneFits(list, count, render->Depth.CompBase,
             (((unsigned long long)render->Depth.CompStride >> 14) + 1ULL) << 7,
             last, 1ULL) &&
         AppleAgxG4LayerPlaneFits(list, count, render->Stencil.CompBase,
             (((unsigned long long)render->Stencil.CompStride >> 14) + 1ULL) << 7,
             last, 1ULL);
}

#endif
