#include "apple_agx_g4_builder.h"
#include "apple_agx_g4_layers.h"
#include "apple_agx_relocation.h"
#include "apple_agx_render_template_vm_slot.h"
#include <string.h>

#define G4_HEAP_BLOCK 0x20000ULL
#define G4_PREEMPT_CLUSTER_UPPER_BOUND 9ULL

static APPLE_AGX_BOOL g4_range_valid(
    const APPLE_AGX_G4_PROCESS_RANGE *range, APPLE_AGX_U32 required) {
  return range->Reserved == 0u && range->Va >= 0x10000ULL &&
      range->Va < (1ULL << 39) && (range->Va & 0xffffULL) == 0ULL &&
      (range->Bytes & 0xffffu) == 0u && range->Bytes >= required &&
      range->Bytes <= (1ULL << 39) - range->Va;
}

/* D3D-G4: Asahi queue/render.rs accepts 1, 2 and 4 samples. */
static APPLE_AGX_BOOL g4_samples_valid(unsigned int samples) {
  return samples == 1u || samples == 2u || samples == 4u;
}

APPLE_AGX_BOOL AppleAgxG4BindProcessObjects(
    const APPLE_AGX_G4_NATIVE_RENDER *Render,
    const APPLE_AGX_G4_PROCESS_RANGE
        Process[APPLE_AGX_G4_PROCESS_RANGE_COUNT],
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount) {
  APPLE_AGX_U32 required[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  APPLE_AGX_U32 i, j;
  if (Render == 0 || Process == 0 || Objects == 0 ||
      ObjectCount < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT ||
      !AppleAgxG4ProcessRequiredBytes(Render, required) ||
      !g4_samples_valid(Render->Samples) ||
      (Render->Flags & (1u << 2)) == 0u)
    return APPLE_AGX_FALSE;
  for (i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    if (!g4_range_valid(&Process[i], required[i]))
      return APPLE_AGX_FALSE;
    for (j = 0u; j < i; ++j)
      if (Process[i].Va < Process[j].Va + Process[j].Bytes &&
          Process[j].Va < Process[i].Va + Process[i].Bytes)
        return APPLE_AGX_FALSE;
  }
  /* UMD emits the complete page/block lists. The retained relocations
   * name only the first 16 descriptors; BM Info gives firmware the full
   * 32-block extent. */
  if (Process[2].Bytes != 32u * G4_HEAP_BLOCK ||
      required[2] > 32u * G4_HEAP_BLOCK ||
      Process[7].Bytes < G4_PREEMPT_CLUSTER_UPPER_BOUND *
          (0x540ULL + 0x280ULL + 0x20ULL))
    return APPLE_AGX_FALSE;
  Objects[41].GpuVa = Process[0].Va;
  Objects[42].GpuVa = Process[1].Va;
  for (i = 43u; i <= 58u; ++i)
    Objects[i].GpuVa = Process[2].Va + (i - 43u) * G4_HEAP_BLOCK;
  Objects[59].GpuVa = Process[8].Va;
  Objects[60].GpuVa = Process[7].Va;
  Objects[61].GpuVa = Process[7].Va +
      G4_PREEMPT_CLUSTER_UPPER_BOUND * 0x540ULL;
  Objects[62].GpuVa = Process[7].Va +
      G4_PREEMPT_CLUSTER_UPPER_BOUND * (0x540ULL + 0x280ULL);
  Objects[63].GpuVa = 0ULL;
  Objects[64].GpuVa = Process[6].Va;
  Objects[65].GpuVa = Process[4].Va;
  Objects[66].GpuVa = Process[5].Va;
  for (i = 67u; i <= 71u; ++i)
    Objects[i].GpuVa = 0ULL;
  Objects[72].GpuVa = Process[3].Va;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxG4ApplySceneRelocations(
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount) {
  APPLE_AGX_EXP208_RELOCATION_OBJECT
      candidate[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  const APPLE_AGX_EXP208_RELOCATION *relocations;
  APPLE_AGX_U32 count, i;
  if (Objects == 0 ||
      ObjectCount < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT)
    return APPLE_AGX_FALSE;
  relocations = AppleAgxRenderTemplateRelocations();
  count = AppleAgxRenderTemplateRelocationCount();
  if (relocations == 0 || count != APPLE_AGX_RENDER_TEMPLATE_RELOCATION_COUNT)
    return APPLE_AGX_FALSE;
  for (i = 0u; i < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT; ++i) {
    candidate[i] = Objects[i];
    if (candidate[i].GpuVa == 0ULL)
      candidate[i].GpuVa = 0x10000ULL;
  }
  /* The generic relocator validates the complete batch before writing any
   * firmware bytes. A temporary nonzero address admits optional pointers;
   * these fields are set to null before the image can be submitted. */
  if (!AppleAgxApplyRelocations(candidate,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT,
      relocations, count)) return APPLE_AGX_FALSE;
  for (i = 0u; i < count; ++i) {
    const APPLE_AGX_EXP208_RELOCATION *r = &relocations[i];
    APPLE_AGX_U32 j;
    if (Objects[r->TargetObject].GpuVa != 0ULL) continue;
    if (r->Encoding == AppleAgxExp208RelocationGpuVaPage32kU32 ||
        r->SourceOffset > Objects[r->SourceObject].Size ||
        Objects[r->SourceObject].Size - r->SourceOffset < 8u)
      return APPLE_AGX_FALSE;
    for (j = 0u; j < 8u; ++j)
      Objects[r->SourceObject].Data[r->SourceOffset + j] = 0u;
  }
  return AppleAgxG4PlaceLayerMetadata(Objects[18].Data, Objects[18].Size,
      Objects[19].Data, Objects[19].Size, Objects[66].GpuVa)
          ? APPLE_AGX_TRUE : APPLE_AGX_FALSE;
}

/* CS 1.6 ICD (EXP1149): G13 depth/stencil (ZLS) attachments. Each buffer
 * description is all zero or has a base; compression needs a base; the ZLS
 * control and ZLS pixel words are present exactly when a buffer is. The
 * parser has already proved every base is mapped and writable for the
 * submitting process (apple_agx_g4_submit.c AGX4_ADDRESS(..., 1)). */
static APPLE_AGX_BOOL g4_zls_attachment_valid(const APPLE_AGX_G4_ZLS *Zls) {
  if (!Zls->Base)
    return !Zls->CompBase && !Zls->Stride && !Zls->CompStride;
  return Zls->Base >= 0x10000ULL &&
      (Zls->CompBase ? Zls->CompBase >= 0x10000ULL : !Zls->CompStride);
}

static APPLE_AGX_BOOL g4_has_zls(const APPLE_AGX_G4_NATIVE_RENDER *Render) {
  return Render->Depth.Base || Render->Stencil.Base;
}

static APPLE_AGX_BOOL g4_zls_valid(const APPLE_AGX_G4_NATIVE_RENDER *Render) {
  if (!g4_zls_attachment_valid(&Render->Depth) ||
      !g4_zls_attachment_valid(&Render->Stencil))
    return APPLE_AGX_FALSE;
  if (!g4_has_zls(Render))
    return !Render->ZlsCtrl && !Render->IspZlsPixels;
  /* ISP_ZLS_PIXELS = (width - 1) | ((height - 1) << 15), the render size
   * (Asahi agx_pipe.c CR_ISP_ZLS_PIXELS) -- zero for a 1x1 render. The ZLS
   * control word may be zero too: a 32F depth buffer that is neither loaded
   * nor stored (cleared, then discarded) packs to 0 (agx_pack_zls_control);
   * EXP1904N, Night Raid GT2 (BindFailure 332). */
  return Render->WidthPx && Render->HeightPx &&
      Render->WidthPx <= 0x8000u && Render->HeightPx <= 0x8000u &&
      Render->IspZlsPixels == ((APPLE_AGX_U64)(Render->WidthPx - 1u) |
                               ((APPLE_AGX_U64)(Render->HeightPx - 1u) << 15));
}

/* EXP1903N: Night Raid GT2's scene failed here (BindFailure 23); *Refused
 * names the first failing predicate, in the order checked below. */
APPLE_AGX_BOOL AppleAgxG4BindNativeObjectsEx(
    const APPLE_AGX_G4_SUBMIT_VIEW *View,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount, APPLE_AGX_U32 *Refused) {
  APPLE_AGX_G4_NATIVE_RENDER render;
  APPLE_AGX_G4_ATTACHMENT color, all[APPLE_AGX_G4_MAX_ATTACHMENTS];
  APPLE_AGX_U64 minimum;
  APPLE_AGX_U32 refused = 0u;
#define G4_REFUSE(n, expression) if (!refused && (expression)) refused = (n)
  if (View == 0 || Objects == 0 || View->Render == 0 ||
      View->RenderBytes != sizeof(render) || View->Attachments == 0 ||
      View->AttachmentCount == 0u ||
      View->AttachmentCount > APPLE_AGX_G4_MAX_ATTACHMENTS ||
      !AppleAgxG4ColorClassValid(View->ColorFormat) ||
      ObjectCount < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT) {
    if (Refused != 0) *Refused = 1u;
    return APPLE_AGX_FALSE;
  }
  memcpy(&render, View->Render, sizeof(render));
  memcpy(&color, View->Attachments, sizeof(color));
  memcpy(all, View->Attachments, View->AttachmentCount * sizeof(all[0]));
  /* A multisampled colour target holds every sample. D3D-G7: a depth-only
   * render's attachment 0 is the buffer holding its depth (the template
   * names object 40 only in the firmware attachment list). D3D-G11: a
   * render without colour and depth/stencil (stream output, UAV-only pixel
   * shaders) names the device scratch page as its attachment 0 -- the sink
   * Asahi gives every unbound output (AGX_SCRATCH_PAGE_ADDRESS). */
  minimum = View->ColorFormat == APPLE_AGX_G4_COLOR_NONE ? 1u :
      (APPLE_AGX_U64)render.WidthPx * render.HeightPx *
      AppleAgxG4ColorBytes(View->ColorFormat) * render.Samples;
  G4_REFUSE(2u, View->ColorFormat == APPLE_AGX_G4_COLOR_NONE && g4_has_zls(&render) &&
      (!render.Depth.Base || render.Depth.Base < color.Pointer ||
       render.Depth.Base - color.Pointer >= color.Size));
  /* EXP1287: only a render without colour has a zero-byte sample. */
  G4_REFUSE(3u, !render.SampleSizeBytes && View->ColorFormat != APPLE_AGX_G4_COLOR_NONE);
  G4_REFUSE(4u, !render.WidthPx || !render.HeightPx || !minimum);
  G4_REFUSE(5u, !render.Layers || render.Layers > APPLE_AGX_G4_MAX_LAYERS);
  G4_REFUSE(6u, !g4_samples_valid(render.Samples));
  G4_REFUSE(7u, !AppleAgxG4TileBufferValid(render.SampleSizeBytes, render.Samples,
          render.UtileWidthPx, render.UtileHeightPx));
  G4_REFUSE(8u, (render.Flags & (1u << 2)) == 0u);
  G4_REFUSE(9u, (render.Flags & ~APPLE_AGX_G4_RENDER_FLAGS_ALLOWED) != 0u);
  /* A vertex-stage scratch render runs the vertex helper program. */
  G4_REFUSE(10u, (render.Flags & (1u << 0)) != 0u && render.VertexHelper.Binary == 0u);
  G4_REFUSE(11u, !render.VdmCtrlStreamBase || !render.IspScissorBase ||
      !render.IspDbiasBase || (render.IspOclQryBase & 7ULL));
  G4_REFUSE(12u, !g4_zls_valid(&render));
  G4_REFUSE(13u, color.Pad || color.Flags);
  G4_REFUSE(14u, color.Pointer < 0x10000ULL);
  G4_REFUSE(15u, color.Size < minimum);
  G4_REFUSE(16u, color.Size > 0xffffffffULL);
  G4_REFUSE(17u, !AppleAgxG4LayersInAttachments(&render, all, View->AttachmentCount,
      View->ColorFormat == APPLE_AGX_G4_COLOR_NONE ? 0u :
      AppleAgxG4ColorBytes(View->ColorFormat)));
#undef G4_REFUSE
  if (Refused != 0) *Refused = refused;
  if (refused) return APPLE_AGX_FALSE;
  Objects[37].GpuVa = render.VdmCtrlStreamBase;
  Objects[38].GpuVa = render.IspScissorBase;
  Objects[39].GpuVa = render.IspDbiasBase;
  Objects[40].GpuVa = color.Pointer;
  Objects[63].GpuVa = render.SamplerHeap;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxG4BindNativeObjects(
    const APPLE_AGX_G4_SUBMIT_VIEW *View,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount) {
  return AppleAgxG4BindNativeObjectsEx(View, Objects, ObjectCount, 0);
}

static void g4_put16(unsigned char *p, APPLE_AGX_U32 value) {
  p[0] = (unsigned char)value;
  p[1] = (unsigned char)(value >> 8);
}
static void g4_put32(unsigned char *p, APPLE_AGX_U32 value) {
  g4_put16(p, value);
  g4_put16(p + 2u, value >> 16);
}
static void g4_put64(unsigned char *p, APPLE_AGX_U64 value) {
  g4_put32(p, (APPLE_AGX_U32)value);
  g4_put32(p + 4u, (APPLE_AGX_U32)(value >> 32));
}
static APPLE_AGX_BOOL g4_patch_buffer_manager(
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    const APPLE_AGX_G4_PROCESS_RANGE *process, APPLE_AGX_U32 backed,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *objects) {
  unsigned char *info = objects[1].Data;
  unsigned char *init = objects[16].Data;
  unsigned char *ctl = objects[20].Data;
  APPLE_AGX_U32 blocks;
  if (!info || objects[1].Size < 0x8cu ||
      !init || objects[16].Size < 20u ||
      !ctl || objects[20].Size < 8u ||
      process[2].Bytes % G4_HEAP_BLOCK)
    return APPLE_AGX_FALSE;
  blocks = backed ? backed : (APPLE_AGX_U32)(process[2].Bytes / G4_HEAP_BLOCK);
  /* Asahi buffer.rs/queue/render.rs: every render gets at least its
   * min_tvb_blocks; only blocks the KMD backed may be named. rc80: beyond
   * the 32-block range the KMD's TVB window continues the heap (the KMD
   * proves those mappings), up to APPLE_AGX_G4_TVB_HEAP_BLOCKS; the page
   * and block lists must hold every named block. */
  if (blocks > (process[2].Bytes / G4_HEAP_BLOCK < APPLE_AGX_G4_TVB_WINDOW_BLOCKS ?
                process[2].Bytes / G4_HEAP_BLOCK : APPLE_AGX_G4_TVB_HEAP_BLOCKS) ||
      blocks < AppleAgxG4MinTvbBlocks(render->WidthPx, render->HeightPx) ||
      process[0].Bytes < (APPLE_AGX_U64)blocks * 16u ||
      process[1].Bytes < (APPLE_AGX_U64)blocks * 8u)
    return APPLE_AGX_FALSE;
  /* Asahi fw/buffer.rs Info (G13/V13_5), InitBuffer and BlockControl.
   * The page and block lists themselves are written by the KMD. */
  g4_put32(info + 0x24u, blocks * 16u);
  g4_put32(info + 0x28u, blocks * 4u);
  g4_put32(info + 0x2cu, blocks);
  g4_put32(info + 0x30u, blocks);
  g4_put32(info + 0x48u, blocks * 4u - 1u);
  g4_put32(info + 0x84u, blocks * 4u);
  g4_put32(info + 0x88u, blocks * 4u);
  g4_put32(init + 0x10u, blocks);
  g4_put32(ctl, blocks);
  g4_put32(ctl + 4u, blocks);
  return APPLE_AGX_TRUE;
}
static APPLE_AGX_U32 g4_get32(const unsigned char *p) {
  return (APPLE_AGX_U32)p[0] | ((APPLE_AGX_U32)p[1] << 8) |
      ((APPLE_AGX_U32)p[2] << 16) | ((APPLE_AGX_U32)p[3] << 24);
}
static APPLE_AGX_U32 g4_align4(APPLE_AGX_U32 value) {
  return (value + 3u) & ~3u;
}

APPLE_AGX_BOOL AppleAgxG4PatchRenderScalars(
    const APPLE_AGX_G4_NATIVE_RENDER *Render,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount) {
  unsigned char *work, *ta;
  APPLE_AGX_U32 tiles_x, tiles_y, mtile_x, mtile_y, utiles_x, utiles_y;
  APPLE_AGX_U32 utile, blocks, tile_config, tile_counts, rgn_size, tpc_stride;
  APPLE_AGX_U32 mtile1, mtile2, samples_log2;
  if (Render == 0 || Objects == 0 ||
      ObjectCount < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT ||
      Objects[18].Data == 0 || Objects[18].Size < 0x900u ||
      Objects[19].Data == 0 || Objects[19].Size < 0x56cu ||
      !Render->WidthPx || !Render->HeightPx || !Render->Layers ||
      Render->Layers > APPLE_AGX_G4_MAX_LAYERS ||
      !g4_samples_valid(Render->Samples) || !Render->UtileWidthPx ||
      !Render->UtileHeightPx ||
      (Render->Flags & (1u << 2)) == 0u)
    return APPLE_AGX_FALSE;
  work = Objects[18].Data;
  ta = Objects[19].Data;
  tiles_x = ((APPLE_AGX_U32)Render->WidthPx + 31u) / 32u;
  tiles_y = ((APPLE_AGX_U32)Render->HeightPx + 31u) / 32u;
  mtile_x = g4_align4((tiles_x + 3u) / 4u);
  mtile_y = g4_align4((tiles_y + 3u) / 4u);
  utiles_x = mtile_x * (32u / Render->UtileWidthPx);
  utiles_y = mtile_y * (32u / Render->UtileHeightPx);
  /* D3D-G4 (Asahi queue/render.rs): utile_config carries log2(samples);
   * the tile buffer holds every sample of a utile, in 2 KiB blocks. */
  samples_log2 = Render->Samples == 4u ? 2u : Render->Samples == 2u ? 1u : 0u;
  utile = ((Render->UtileWidthPx / 16u) << 12) |
      ((Render->UtileHeightPx / 16u) << 14) | samples_log2;
  blocks = ((((APPLE_AGX_U32)Render->SampleSizeBytes *
      Render->UtileWidthPx * Render->UtileHeightPx) << samples_log2) +
      2047u) / 2048u;
  tile_config = 0x280u | ((Render->Flags & (1u << 1)) ? 0x10000u : 0u) |
      (Render->Layers > 1u ? APPLE_AGX_G4_TILE_CONFIG_LAYERED : 0u);
  tile_counts = ((tiles_y - 1u) << 12) | (tiles_x - 1u);
  rgn_size = g4_align4(5u * mtile_x * mtile_y *
      (32u / Render->UtileWidthPx) *
      (32u / Render->UtileHeightPx)) / 4u;
  tpc_stride = 2u * utiles_x * utiles_y;
  mtile1 = 3u * mtile_x | ((2u * mtile_x) << 9) | (mtile_x << 18);
  mtile2 = 3u * mtile_y | ((2u * mtile_y) << 9) | (mtile_y << 18);
  /* G13/V13_5 RunFragment/RunVertex embedded parameters; offsets follow
   * Asahi fw/{fragment,vertex}.rs and m1n1 cmdqueue.py. */
  g4_put32(work + 0x80u, utile);
  g4_put32(ta + 0x88u, utile);
  g4_put64(work + 0x88u, Render->Bg.ResourceSpec);
  g4_put64(work + 0x90u, Render->Bg.Usc);
  g4_put64(work + 0x170u, ((APPLE_AGX_U64)4u * rgn_size) << 24);
  g4_put64(work + 0x1c0u, APPLE_AGX_G4_USC_EXECUTION_BASE);
  g4_put64(ta + 0x120u, APPLE_AGX_G4_USC_EXECUTION_BASE);
  g4_put32(work + 0x3c8u, Render->Eot.ResourceSpec);
  g4_put32(work + 0x3ccu, Render->Eot.Usc);
  g4_put64(work + 0x610u, Render->PartialBg.ResourceSpec);
  g4_put64(work + 0x618u, Render->PartialBg.Usc);
  g4_put64(work + 0x640u, Render->PartialBg.ResourceSpec);
  g4_put64(work + 0x648u, Render->PartialBg.Usc);
  g4_put32(work + 0x70cu, Render->PartialEot.ResourceSpec);
  g4_put32(work + 0x714u, Render->PartialEot.Usc);
  g4_put32(work + 0x72cu, Render->PartialEot.ResourceSpec);
  g4_put32(work + 0x734u, Render->PartialEot.Usc);
  g4_put64(work + 0xa0u, Render->IspScissorBase);
  g4_put64(work + 0x4c8u, Render->IspScissorBase);
  g4_put64(work + 0xa8u, Render->IspDbiasBase);
  g4_put64(work + 0x4b8u, Render->IspDbiasBase);
  /* D3D-G3: isp_oclqry_base in JobParameters1 (between isp_zls_pixels and
   * zls_ctrl) and JobParameters3 (after the dbias and scissor arrays), as
   * Asahi fw/fragment.rs and queue/render.rs; 0 without occlusion queries. */
  g4_put64(work + 0xd0u, Render->IspOclQryBase);
  g4_put64(work + 0x4d8u, Render->IspOclQryBase);
  g4_put64(work + 0x48u, Render->PppMultisampleCtrl);
  g4_put64(work + 0x98u, Render->PppMultisampleCtrl);
  g4_put64(ta + 0x90u, Render->PppMultisampleCtrl);
  g4_put32(work + 0x50u, Render->Samples);
  g4_put16(work + 0x54u, mtile_y);
  g4_put16(work + 0x56u, mtile_x);
  /* G13/V13_5 RunFragment header: two unknown U64 fields precede the
   * merge pair, and one unknown U64 separates it from tile_count.
   * Keep those fields intact; the embedded JobParameters2 copy below is
   * separate from these firmware-consumed header scalars. */
  g4_put32(work + 0x68u, Render->IspMergeUpperX);
  g4_put32(work + 0x6cu, Render->IspMergeUpperY);
  g4_put64(work + 0x78u, tiles_x * tiles_y);
  /* JobParameters2 has an unknown U64 before ISP_MTILE_SIZE.
   * The packed utile Y/X pair follows it at +0x20 within the structure. */
  g4_put16(work + 0x3e8u, utiles_y);
  g4_put16(work + 0x3eau, utiles_x);
  g4_put32(work + 0x3d8u, Render->IspMergeUpperX);
  g4_put32(work + 0x3dcu, Render->IspMergeUpperY);
  g4_put32(work + 0x3f0u, tile_counts);
  g4_put32(work + 0x3f4u, blocks);
  g4_put32(work + 0x6d0u, blocks);
  g4_put32(work + 0x748u, Render->SampleSizeBytes);
  g4_put64(work + 0x180u, tile_config);
  g4_put64(work + 0x6f0u, tile_config);
  g4_put32(work + 0x3f8u, Render->IspBgObjDepth);
  g4_put32(work + 0x3fcu, Render->IspBgObjVals | 0x400u);
  g4_put32(work + 0x740u, Render->IspBgObjDepth);
  g4_put32(work + 0x744u, Render->IspBgObjVals);
  g4_put32(work + 0xb0u, 0xc000u |
      ((Render->Flags & (1u << 18)) ? 0x40000u : 0u));
  g4_put32(work + 0x6d8u, 0xc000u |
      ((Render->Flags & (1u << 18)) ? 0x40000u : 0u));
  g4_put32(ta + 0x3c4u, rgn_size);
  g4_put32(ta + 0x3c8u, 0x88u);
  g4_put32(ta + 0x3ccu, Render->PppCtrl);
  g4_put16(ta + 0x3d0u, Render->WidthPx - 1u);
  g4_put16(ta + 0x3d2u, Render->HeightPx - 1u);
  g4_put32(ta + 0x3d4u, tile_counts);
  g4_put32(ta + 0x3d8u, mtile1);
  g4_put32(ta + 0x3dcu, mtile2);
  /* TilingParameters tiles_per_mtile (Asahi fw/vertex.rs, queue/render.rs
   * get_tiling_params): 32x32 tiles per macro tile -- equal to the utile count
   * only for 32x32 utiles (EXP208 2560x1600 -> 320). EXP1309: with the utile
   * count a 4x render (32x16 or 16x16 utiles) was tiled over half or a
   * quarter of its area. The TPC stride below counts utiles (8 bytes each,
   * in words). A packed x/y pair broke multi-macro-tile scenes (R163). */
  g4_put32(ta + 0x3e0u, mtile_x * mtile_y);
  g4_put32(ta + 0x3e4u, tpc_stride);
  g4_put32(ta + 0x3e8u, 0x100u);
  g4_put32(ta + APPLE_AGX_G4_TA_LAYERS_OFFSET, AppleAgxG4TaLayersWord(Render->Layers));
  if (!AppleAgxG4PlaceLayerMetadata(work, Objects[18].Size, ta, Objects[19].Size,
          Objects[66].GpuVa)) return APPLE_AGX_FALSE;
  g4_put32(ta + 0x3f0u, Render->VertexHelper.Cfg);
  g4_put32(ta + 0xe8u, g4_get32(ta + 0xe8u) | 1u);
  g4_put32(ta + 0x140u, Render->VertexHelper.Binary);
  g4_put64(ta + 0x148u, Render->VertexHelper.Data);
  g4_put32(work + 0x1d0u, Render->FragmentHelper.Binary);
  g4_put64(work + 0x1d8u, Render->FragmentHelper.Data);
  g4_put32(work + 0x408u, Render->FragmentHelper.Cfg);
  g4_put32(work + 0x8b4u, Render->SamplerCount);
  g4_put32(work + 0x8b8u, (APPLE_AGX_U32)Render->SamplerCount + 1u);
  g4_put32(work + 0x8bcu, (Render->Flags & (1u << 1)) ? 1u : 0u);
  g4_put32(ta + 0x550u, Render->SamplerCount);
  g4_put32(ta + 0x554u, (APPLE_AGX_U32)Render->SamplerCount + 1u);
  /* RunVertex uses_scratch (Asahi fw/vertex.rs, queue/render.rs: set from
   * DRM_ASAHI_RENDER_VERTEX_SCRATCH): the fifth word after EncoderParams
   * (ta+0x530..0x558: sampler_array at +0x18, sampler_count/max above),
   * just before JobMeta -- m1n1's StartTACmdStruct3 keeps the same six
   * words (unk_550[6]) between sampler_max and stamp1. EXP1319: the vertex
   * helper needs it to run with the scratch it was given. */
  g4_put32(ta + 0x568u, (Render->Flags & (1u << 0)) ? 1u : 0u);
  if (g4_has_zls(Render)) {
    /* G13 (< G14X: no register array), V13_5. Asahi queue/render.rs fills
     * JobParameters1 (work+0x80) and JobParameters3 (work+0x4b8); field
     * order from Asahi fw/fragment.rs, offsets agree with m1n1
     * Start3DStruct2/3 (AuxFBInfo is 0x18 bytes from V13_0B4) and with every
     * field patched above. Load, store and partial use the same base. The
     * colour-only path leaves these template bytes untouched. */
    const APPLE_AGX_G4_ZLS *z = &Render->Depth, *st = &Render->Stencil;
    g4_put64(work + 0xc8u, Render->IspZlsPixels);   /* JP1 isp_zls_pixels */
    g4_put64(work + 0xd8u, Render->ZlsCtrl);        /* JP1 zls_ctrl */
    g4_put64(work + 0xe0u, z->Base);                /* z_load */
    g4_put64(work + 0xe8u, z->Base);                /* z_store */
    g4_put64(work + 0xf0u, st->Base);               /* s_load */
    g4_put64(work + 0xf8u, st->Base);               /* s_store */
    g4_put64(work + 0x100u, z->Stride);             /* z_load_stride */
    g4_put64(work + 0x108u, z->Stride);             /* z_store_stride */
    g4_put64(work + 0x110u, st->Stride);            /* s_load_stride */
    g4_put64(work + 0x118u, st->Stride);            /* s_store_stride */
    g4_put64(work + 0x120u, z->CompBase);           /* z_load_comp */
    g4_put64(work + 0x128u, z->CompStride);         /* z_load_comp_stride */
    g4_put64(work + 0x130u, z->CompBase);           /* z_store_comp */
    g4_put64(work + 0x138u, z->CompStride);         /* z_store_comp_stride */
    g4_put64(work + 0x140u, st->CompBase);          /* s_load_comp */
    g4_put64(work + 0x148u, st->CompStride);        /* s_load_comp_stride */
    g4_put64(work + 0x150u, st->CompBase);          /* s_store_comp */
    g4_put64(work + 0x158u, st->CompStride);        /* s_store_comp_stride */
    g4_put64(work + 0x650u, Render->ZlsCtrl);       /* JP3 zls_ctrl (reload) */
    g4_put64(work + 0x660u, z->Base);               /* JP3 z_load */
    g4_put64(work + 0x668u, z->Stride);             /* z_partial_stride */
    g4_put64(work + 0x670u, z->CompStride);         /* z_partial_comp_stride */
    g4_put64(work + 0x678u, z->Base);               /* z_store */
    g4_put64(work + 0x680u, z->Base);               /* z_partial */
    g4_put64(work + 0x688u, z->CompBase);           /* z_partial_comp */
    g4_put64(work + 0x690u, st->Base);              /* s_load */
    g4_put64(work + 0x698u, st->Stride);            /* s_partial_stride */
    g4_put64(work + 0x6a0u, st->CompStride);        /* s_partial_comp_stride */
    g4_put64(work + 0x6a8u, st->Base);              /* s_store */
    g4_put64(work + 0x6b0u, st->Base);              /* s_partial */
    g4_put64(work + 0x6b8u, st->CompBase);          /* s_partial_comp */
    g4_put64(work + 0x768u, Render->IspZlsPixels);  /* JP3 isp_zls_pixels */
  }
  /* B19 defaults (architect 2026-11-27, EXP3021 C2/C3/C5/C6 NO_REGRESSION, KEEP on parity): four fields take Asahi's
   * value for this G13 / V13_5 layout instead of the EXP208 template's (WIC field diff, investigation/analysis/
   * WIC-FIELDDIFF-render-15.7.8-vs-13.5.md). Each refusal fails the render closed. */
  {
    const APPLE_AGX_U64 tpc = AppleAgxG4TpcBytes(Render);   /* C2: queue/render.rs tpc_size, one cluster */
    int known = 0;
    const APPLE_AGX_U64 unk290 = AppleAgxG4Unk290(13u, &known);   /* C5: this layout is G13 */
    if (!tpc || !known) return APPLE_AGX_FALSE;
    g4_put64(ta + 0x46cu, tpc);                    /* RunVertex tpc_size (m1n1 "tvb_size"; template 0x4000) */
    g4_put64(ta + 0x130u, 0x1cu);                  /* C3 JP1 unk_f0: 0x1c + align(meta1_blocks, 4), one cluster (template 0x20) */
    g4_put64(work + 0x658u, unk290);               /* C5 JP3 unk_290 (template: the G14 0x4040404) */
    g4_put32(work + 0xb8u, Render->WidthPx);       /* C6 JP1 aux_fb width (template 16) */
    g4_put32(work + 0xbcu, Render->HeightPx);      /* C6 JP1 aux_fb height */
    g4_put32(work + 0x6e0u, Render->WidthPx);      /* C6 JP3 aux_fb width */
    g4_put32(work + 0x6e4u, Render->HeightPx);     /* C6 JP3 aux_fb height */
  }
  return APPLE_AGX_TRUE;
}

/* D3D-G2: the 3D microsequence's attachment list (Start3D, template object
 * 15 at +0x94: 16 entries {u64 address, u32 size in 128-byte cache lines,
 * u16 0x17, u16 1}, then the u32 count at +0x194). Asahi queue/mod.rs
 * build_attachments fills it from every SET_FRAGMENT_ATTACHMENTS entry the
 * submission names (colour targets, depth, stencil). The captured template
 * names one 16 KiB colour buffer; the firmware gets the real list. */
#define G4_FRAGMENT_ATTACHMENTS_OFFSET 0x94u
#define G4_FRAGMENT_ATTACHMENT_BYTES 16u
#define G4_FIRMWARE_MAX_ATTACHMENTS 16u
static APPLE_AGX_BOOL g4_patch_fragment_attachments(
    const APPLE_AGX_G4_SUBMIT_VIEW *View,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects) {
  unsigned char *list = Objects[15].Data;
  APPLE_AGX_U32 index;
  if (list == 0 || View->Attachments == 0 || View->AttachmentCount == 0u ||
      View->AttachmentCount > APPLE_AGX_G4_MAX_ATTACHMENTS ||
      APPLE_AGX_G4_MAX_ATTACHMENTS > G4_FIRMWARE_MAX_ATTACHMENTS ||
      Objects[15].Size < G4_FRAGMENT_ATTACHMENTS_OFFSET +
          G4_FIRMWARE_MAX_ATTACHMENTS * G4_FRAGMENT_ATTACHMENT_BYTES + 4u)
    return APPLE_AGX_FALSE;
  list += G4_FRAGMENT_ATTACHMENTS_OFFSET;
  for (index = 0u; index < G4_FIRMWARE_MAX_ATTACHMENTS; ++index) {
    unsigned char *entry = list + index * G4_FRAGMENT_ATTACHMENT_BYTES;
    APPLE_AGX_G4_ATTACHMENT attachment;
    APPLE_AGX_U64 lines;
    memset(entry, 0, G4_FRAGMENT_ATTACHMENT_BYTES);
    if (index >= View->AttachmentCount) continue;
    memcpy(&attachment, (const unsigned char *)View->Attachments +
               index * sizeof(attachment), sizeof(attachment));
    lines = (attachment.Size + 127u) >> 7;
    if (!attachment.Pointer || !lines || lines > 0xffffffffULL)
      return APPLE_AGX_FALSE;
    g4_put64(entry, attachment.Pointer);
    g4_put32(entry + 8u, (APPLE_AGX_U32)lines);
    g4_put16(entry + 12u, 0x17u);
    g4_put16(entry + 14u, 1u);
  }
  g4_put32(list + G4_FIRMWARE_MAX_ATTACHMENTS * G4_FRAGMENT_ATTACHMENT_BYTES,
           View->AttachmentCount);
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxG4BuildTa3dEx(
    const APPLE_AGX_G4_SUBMIT_VIEW *View,
    void *Arena, APPLE_AGX_U32 ArenaBytes,
    APPLE_AGX_U32 VmSlot,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount, APPLE_AGX_U32 *FailedStep) {
  APPLE_AGX_G4_NATIVE_RENDER render;
  APPLE_AGX_U32 step = 1u, predicate = 0u;
  if (FailedStep != 0) *FailedStep = 0u;
  if (View == 0 || View->Render == 0 ||
      View->RenderBytes != sizeof(render) || Arena == 0 ||
      Objects == 0 || VmSlot == 0u || VmSlot >= 63u) goto Refused;
  memcpy(&render, View->Render, sizeof(render));
  ++step;
  if (!AppleAgxG4BindProcessObjects(&render, View->Process,
          Objects, ObjectCount)) goto Refused;
  ++step;
  if (!AppleAgxG4BindNativeObjectsEx(View, Objects, ObjectCount, &predicate)) {
    step = 300u + predicate;
    goto Refused;
  }
  ++step;
  if (!g4_patch_buffer_manager(&render, View->Process, View->HeapBlocks,
          Objects)) goto Refused;
  ++step;
  if (!AppleAgxRenderTemplateSelectVmSlot(Arena, ArenaBytes, VmSlot)) goto Refused;
  ++step;
  if (!AppleAgxG4ApplySceneRelocations(Objects, ObjectCount)) goto Refused;
  ++step;
  if (!AppleAgxG4PatchRenderScalars(&render, Objects, ObjectCount)) goto Refused;
  ++step;
  if (!g4_patch_fragment_attachments(View, Objects)) goto Refused;
  return APPLE_AGX_TRUE;
Refused:
  if (FailedStep != 0) *FailedStep = step;
  return APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxG4BuildTa3d(
    const APPLE_AGX_G4_SUBMIT_VIEW *View,
    void *Arena, APPLE_AGX_U32 ArenaBytes,
    APPLE_AGX_U32 VmSlot,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount) {
  return AppleAgxG4BuildTa3dEx(View, Arena, ArenaBytes, VmSlot, Objects,
                               ObjectCount, 0);
}

APPLE_AGX_BOOL AppleAgxG4StageJob(
    const APPLE_AGX_EXP208_JOB_PARAMETERS *Parameters,
    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,
    APPLE_AGX_U32 ObjectCount,
    APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  APPLE_AGX_EXP208_RELOCATION_OBJECT
      candidate[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  APPLE_AGX_U32 i;
  if (Parameters == 0 || Objects == 0 || Job == 0 ||
      ObjectCount < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT)
    return APPLE_AGX_FALSE;
  for (i = 0u; i < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT; ++i) {
    candidate[i] = Objects[i];
    if (candidate[i].GpuVa == 0ULL) candidate[i].GpuVa = 0x10000ULL;
  }
  if (!AppleAgxExp208BuildJob(Parameters, candidate,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT,
      AppleAgxRenderTemplateRelocations(),
      AppleAgxRenderTemplateRelocationCount(), Job) ||
      !AppleAgxG4ApplySceneRelocations(Objects, ObjectCount))
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}
