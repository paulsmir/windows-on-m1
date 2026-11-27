#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_g4_builder.h"
#include "apple_agx_render_template_rebase.h"
#include "apple_agx_render_template_vm_slot.h"
#include "apple_agx_exp208_adapter.h"

static unsigned long long get64(const unsigned char *data) {
  unsigned long long value = 0;
  for (unsigned i = 0; i < 8; ++i) value |= (unsigned long long)data[i] << (8u * i);
  return value;
}

typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V2 Header;
  APPLE_AGX_G4_NATIVE_HEADER AttachCommand;
  APPLE_AGX_G4_ATTACHMENT Attachment;
  APPLE_AGX_G4_NATIVE_HEADER RenderCommand;
  APPLE_AGX_G4_NATIVE_RENDER Render;
} G4_PACKET;

typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V2 Header;
  APPLE_AGX_G4_NATIVE_HEADER AttachCommand;
  APPLE_AGX_G4_ATTACHMENT Attachment[2];
  APPLE_AGX_G4_NATIVE_HEADER RenderCommand;
  APPLE_AGX_G4_NATIVE_RENDER Render;
} G4_PACKET_ZLS;

typedef struct {
  const G4_PACKET *Packet;
  unsigned Calls;
} ACCESS_CONTEXT;

static int graph_access(void *opaque, unsigned long long va,
                        unsigned int bytes, int write) {
  ACCESS_CONTEXT *context = opaque;
  const G4_PACKET *packet = context->Packet;
  ++context->Calls;
  if (!write && va == packet->Header.Base.CommandVa &&
      bytes == packet->Header.Base.CommandBytes) return 1;
  for (unsigned i = 0; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i)
    if (write && va == packet->Header.Process[i].Va &&
        bytes == packet->Header.Process[i].Bytes) return 1;
  if (write && va == packet->Attachment.Pointer &&
      bytes == packet->Attachment.Size) return 1;
  if (!write && bytes == 1u) {
    const unsigned long long native[] = {
      packet->Render.VdmCtrlStreamBase, packet->Render.IspScissorBase,
      packet->Render.IspDbiasBase, packet->Render.SamplerHeap,
      packet->Render.FragmentHelper.Data, 0x1100060000ULL,
      0x1100020000ULL, 0x1100030000ULL,
      0x1100040000ULL, 0x1100050000ULL
    };
    for (unsigned i = 0; i < sizeof(native) / sizeof(native[0]); ++i)
      if (va == native[i]) return 1;
  }
  return 0;
}

/* The depth attachment of the EXP1150 case: its range and its base. */
static APPLE_AGX_G4_ATTACHMENT zls_depth;
static int graph_access_zls(void *opaque, unsigned long long va,
                            unsigned int bytes, int write) {
  if (write && zls_depth.Pointer == 0x34000000ULL &&
      ((va == zls_depth.Pointer && bytes == zls_depth.Size) ||
       (va == zls_depth.Pointer && bytes == 1u)))
    return 1;
  return graph_access(opaque, va, bytes, write);
}

int main(void) {
  APPLE_AGX_G4_NATIVE_RENDER render = {0};
  APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT] = {{0}};
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT] = {{0}};
  unsigned char dummy[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT] = {0};
  APPLE_AGX_U32 required[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  unsigned i;
  render.WidthPx = 1280;
  render.HeightPx = 720;
  render.Layers = 1;
  render.UtileWidthPx = render.UtileHeightPx = 32;
  render.Samples = 1;
  render.SampleSizeBytes = 8;
  render.Flags = 1u << 2; /* Asahi no vertex clustering. */
  render.VdmCtrlStreamBase = 0x30000000ULL;
  render.IspScissorBase = 0x31000000ULL;
  render.IspDbiasBase = 0x32000000ULL;
  render.SamplerHeap = 0x34000000ULL;
  render.PppMultisampleCtrl = 0x88ULL;
  render.PppCtrl = 0x202u;
  /* Real scene geometry must replace the 16x16 recorded template. */
  {
    float merge_x = 1.732051f / render.WidthPx;
    float merge_y = 1.732051f / render.HeightPx;
    memcpy(&render.IspMergeUpperX, &merge_x, sizeof(merge_x));
    memcpy(&render.IspMergeUpperY, &merge_y, sizeof(merge_y));
  }
  render.Bg.Usc = 0x20004u;
  render.Bg.ResourceSpec = 0x123u;
  render.Eot.Usc = 0x30004u;
  render.Eot.ResourceSpec = 0x456u;
  render.PartialBg.Usc = 0x40004u;
  render.PartialEot.Usc = 0x50004u;
  render.FragmentHelper.Binary = 0x60004u;
  render.FragmentHelper.Data = 0x35000000ULL;
  render.FragmentHelper.Cfg = 0x1234u;
  assert(AppleAgxG4ProcessRequiredBytes(&render, required));
  for (i = 0; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    ranges[i].Va = 0x10000000ULL + (unsigned long long)i * 0x1000000ULL;
    ranges[i].Bytes = required[i];
    objects[i].Data = &dummy[i];
  }
  for (i = 0; i < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT; ++i) {
    objects[i].Data = &dummy[i];
    objects[i].Size = 1;
  }
  assert(AppleAgxG4BindProcessObjects(&render, ranges, objects,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  assert(objects[41].GpuVa == ranges[0].Va);
  assert(objects[42].GpuVa == ranges[1].Va);
  assert(objects[43].GpuVa == ranges[2].Va);
  assert(objects[58].GpuVa == ranges[2].Va + 15ULL * 0x20000ULL);
  assert(objects[59].GpuVa == ranges[8].Va);
  assert(objects[60].GpuVa == ranges[7].Va);
  assert(objects[61].GpuVa == ranges[7].Va + 9ULL * 0x540ULL);
  assert(objects[62].GpuVa == ranges[7].Va + 9ULL * (0x540ULL + 0x280ULL));
  assert(objects[64].GpuVa == ranges[6].Va);
  assert(objects[65].GpuVa == ranges[4].Va);
  assert(objects[66].GpuVa == ranges[5].Va);
  assert(objects[72].GpuVa == ranges[3].Va);
  /* The sampler heap comes from Mesa once the render is bound. */
  assert(objects[63].GpuVa == 0ULL);
  {
    unsigned char *arena = malloc(AppleAgxRenderTemplateBytes());
    APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
    assert(arena);
    assert(AppleAgxRenderTemplateMaterialize(
        arena, AppleAgxRenderTemplateBytes(), &roots));
    assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
        arena, AppleAgxRenderTemplateBytes(), 0x800000000ULL,
        0x1503800000ULL, 0x1503800000ULL,
        AppleAgxRenderTemplateBytes(), objects,
        APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
    {
      G4_PACKET packet = {0};
      ACCESS_CONTEXT graph = {0};
      APPLE_AGX_G4_SUBMIT_VIEW view = {0};
      packet.Header.Base.Magic = APPLE_AGX_G4_PRIVATE_MAGIC;
      packet.Header.Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA;
      packet.Header.Base.HeaderBytes = sizeof(packet.Header);
      packet.Header.Base.CommandBytes = sizeof(packet) - sizeof(packet.Header);
      packet.Header.Base.CommandVa = 0x20000ULL;
      packet.Header.Base.Reserved = APPLE_AGX_G4_COLOR_BGRA8;
      memcpy(packet.Header.Process, ranges, sizeof(ranges));
      packet.AttachCommand.Type = APPLE_AGX_G4_FRAGMENT_ATTACHMENTS;
      packet.AttachCommand.Size = sizeof(packet.Attachment);
      packet.AttachCommand.VdmBarrier = 0xffffu;
      packet.AttachCommand.CdmBarrier = 0xffffu;
      packet.Attachment.Pointer = 0x33000000ULL;
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL;
      packet.RenderCommand.Type = APPLE_AGX_G4_RENDER;
      packet.RenderCommand.Size = sizeof(render);
      packet.Render = render;
      graph.Packet = &packet;
      assert(AppleAgxG4ParseSubmit(&packet, sizeof(packet), sizeof(packet),
          packet.Header.Base.CommandVa, packet.Header.Base.CommandBytes,
          graph_access, &graph, &view) == AppleAgxG4ParseOk);
      assert(graph.Calls >= 15u);
      /* EXP1150: a GL window job lists colour then depth (Mesa
       * append_attachments); the KMD rejected any count but one. Parse
       * proves both attachments; bind uses attachment 0. */
      {
        G4_PACKET_ZLS zls = {0};
        G4_PACKET shadow = packet;
        ACCESS_CONTEXT zgraph = {0};
        APPLE_AGX_G4_SUBMIT_VIEW zview = {0};
        zls.Header = packet.Header;
        zls.Header.Base.CommandBytes = sizeof(zls) - sizeof(zls.Header);
        zls.AttachCommand = packet.AttachCommand;
        zls.AttachCommand.Size = sizeof(zls.Attachment);
        zls.Attachment[0] = packet.Attachment;
        zls.Attachment[1].Pointer = 0x34000000ULL;
        zls.Attachment[1].Size = 1280ULL * 720ULL * 4ULL;
        zls.RenderCommand = packet.RenderCommand;
        zls.Render = packet.Render;
        zls.Render.Depth.Base = 0x34000000ULL;
        zls.Render.ZlsCtrl = 0x80080ULL;
        zls.Render.IspZlsPixels = (1280u - 1u) | ((720u - 1u) << 15);
        shadow.Header = zls.Header;
        shadow.Render = zls.Render;
        zgraph.Packet = &shadow;
        zls_depth = zls.Attachment[1];
        assert(AppleAgxG4ParseSubmit(&zls, sizeof(zls), sizeof(zls),
            zls.Header.Base.CommandVa, zls.Header.Base.CommandBytes,
            graph_access_zls, &zgraph, &zview) == AppleAgxG4ParseOk);
        assert(zview.AttachmentCount == 2u);
        assert(AppleAgxG4BindNativeObjects(&zview, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        assert(objects[40].GpuVa == zls.Attachment[0].Pointer);
        /* D3D-G7: a depth-only render (NONE colour class) binds its depth
         * attachment as attachment 0 -- the template names object 40 only
         * in the firmware attachment list, which carries the real list. */
        {
          APPLE_AGX_G4_SUBMIT_VIEW depth_only = zview;
          G4_PACKET_ZLS bare = zls;
          depth_only.ColorFormat = APPLE_AGX_G4_COLOR_NONE;
          depth_only.Attachments = &zls.Attachment[1];
          depth_only.AttachmentCount = 1u;
          assert(AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
          assert(objects[40].GpuVa == zls.Attachment[1].Pointer);
          /* EXP1287: a single-sampled depth-only render has a zero-byte
           * tile-buffer sample (Mesa agx_build_tilebuffer_layout); a
           * multisampled or colour render never does. */
          bare.Render.SampleSizeBytes = 0u;
          depth_only.Render = (const unsigned char *)&bare.Render;
          assert(AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
          bare.Render.Samples = 2u;
          assert(!AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
          bare.Render.Samples = 1u;
          {
            APPLE_AGX_G4_SUBMIT_VIEW colour = zview;
            unsigned refused = 0u;
            colour.Render = (const unsigned char *)&bare.Render;
            assert(!AppleAgxG4BindNativeObjects(&colour, objects,
                APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
            /* EXP1903N: the receipt names the predicate (3 zero sample) */
            assert(!AppleAgxG4BindNativeObjectsEx(&colour, objects,
                APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &refused) &&
                refused == 3u);
          }
          bare = zls;
          depth_only.Render = zview.Render;
          /* Attachment 0 must hold the render's depth buffer. */
          depth_only.Attachments = &zls.Attachment[0];
          assert(!AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
          {
            unsigned refused = 0u;
            assert(!AppleAgxG4BindNativeObjectsEx(&depth_only, objects,
                APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &refused) &&
                refused == 2u);
          }
          /* D3D-G11: a render without colour and depth/stencil binds its
           * attachment 0 (the device scratch page) as the sink. */
          bare.Render.Depth.Base = 0ULL;
          bare.Render.ZlsCtrl = 0ULL;
          bare.Render.IspZlsPixels = 0u;
          bare.Render.SampleSizeBytes = 0u;
          depth_only.Render = (const unsigned char *)&bare.Render;
          depth_only.Attachments = &zls.Attachment[0];
          assert(AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
          assert(objects[40].GpuVa == zls.Attachment[0].Pointer);
          /* A stencil buffer without depth still needs its depth base. */
          bare.Render.Stencil.Base = zls.Render.Depth.Base;
          bare.Render.ZlsCtrl = zls.Render.ZlsCtrl;
          bare.Render.IspZlsPixels = zls.Render.IspZlsPixels;
          assert(!AppleAgxG4BindNativeObjects(&depth_only, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        }
        zview.AttachmentCount = APPLE_AGX_G4_MAX_ATTACHMENTS + 1u;
        assert(!AppleAgxG4BindNativeObjects(&zview, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        /* An unmapped depth range is refused at parse time. */
        zls_depth.Pointer = 0x37000000ULL;
        memset(&zview, 0, sizeof(zview));
        assert(AppleAgxG4ParseSubmit(&zls, sizeof(zls), sizeof(zls),
            zls.Header.Base.CommandVa, zls.Header.Base.CommandBytes,
            graph_access_zls, &zgraph, &zview) == AppleAgxG4ParseUnmapped);
      }
      /* D3D-G4: 2x and 4x multisampled renders bind when the colour
       * target holds every sample; other counts never do. 4x at 8 bytes a
       * sample needs a 32x16 utile (D3D-G6). */
      packet.Render.UtileHeightPx = 16u;
      packet.Render.Samples = 4u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL * 4ULL;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Samples = 2u;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      /* EXP1337: DRM_ASAHI_RENDER_VERTEX_SCRATCH binds only with the vertex
       * helper program that uses the scratch. */
      packet.Render.Flags |= 1u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.VertexHelper.Binary = 0x2000u;
      packet.Render.VertexHelper.Data = 0x35000000ULL;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Flags &= ~1u;
      packet.Render.VertexHelper.Binary = 0u;
      packet.Render.VertexHelper.Data = 0u;
      packet.Render.Samples = 3u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Samples = 8u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL;
      packet.Render.Samples = 1u;
      packet.Render.UtileHeightPx = 32u;
      packet.Render.SampleSizeBytes = 3u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      /* D3D-G6: a sample is a multiple of 8 bytes and a utile's samples fit
       * the tile buffer (Mesa agx_tilebuffer.c: 32767 bytes; rc110: the KMD
       * accepts the full 32 KiB, so a 32 B/px 32x32 utile passes and 40 B/px
       * does not). */
      packet.Render.SampleSizeBytes = 24u;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.SampleSizeBytes = 12u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.SampleSizeBytes = 40u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.SampleSizeBytes = 32u;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.UtileHeightPx = 16u;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Samples = 4u;
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL * 4ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.SampleSizeBytes = 8u;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL;
      packet.Render.Samples = 1u;
      packet.Render.UtileHeightPx = 32u;
      packet.Render.SampleSizeBytes = 8u;
      /* D3D-G3: an occlusion heap binds; a misaligned one does not. */
      packet.Render.IspOclQryBase = 0x36000000ULL;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.IspOclQryBase = 0x36000004ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.IspOclQryBase = 0ULL;
      /* CS 1.6 ICD: a GL window always carries depth. A consistent ZLS
       * description (base -> control and ZLS pixels; compression only with
       * a base; strides only with a base) binds; anything else refuses. */
      packet.Render.Depth.Base = 0x34000000ULL;
      packet.Render.Depth.Stride = 0x1400u;
      packet.Render.ZlsCtrl = 0x80000ULL | 0x80ULL;
      packet.Render.IspZlsPixels = (1280u - 1u) | ((720u - 1u) << 15);
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Stencil.Base = 0x35000000ULL;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      /* EXP1904N (Night Raid GT2, BindFailure 332): a depth buffer that is
       * neither loaded nor stored (cleared, then discarded) packs a zero
       * ZLS control word in Asahi (agx_pack_zls_control: 32F, no load/store,
       * no compression) -- a valid transient depth/stencil. */
      packet.Render.ZlsCtrl = 0ULL;
      assert(AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.ZlsCtrl = 0x80080ULL;
      /* ISP_ZLS_PIXELS is the render size (agx_pipe.c CR_ISP_ZLS_PIXELS):
       * any other value refuses, zero included for 1280x720 ... */
      packet.Render.IspZlsPixels = 0u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.IspZlsPixels = (1279u - 1u) | ((720u - 1u) << 15);
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      /* ... and zero is exactly a 1x1 render's value */
      {
        G4_PACKET one = packet;
        APPLE_AGX_G4_SUBMIT_VIEW one_view = view;
        one.Render.WidthPx = one.Render.HeightPx = 1u;
        one.Render.IspZlsPixels = 0u;
        one_view.Native = (const unsigned char *)&one;
        one_view.Render = (const unsigned char *)&one.Render;
        one_view.Attachments = &one.Attachment;
        assert(AppleAgxG4BindNativeObjects(&one_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      }
      packet.Render.IspZlsPixels = (1280u - 1u) | ((720u - 1u) << 15);
      packet.Render.Depth.Base = 0ULL;
      packet.Render.Depth.CompBase = 0x36000000ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Render.Depth.CompBase = 0ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT)); /* stride w/o base */
      packet.Render.Depth.Stride = 0u;
      packet.Render.Stencil.Base = 0ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT)); /* control w/o base */
      packet.Render.ZlsCtrl = 0ULL;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT)); /* pixels w/o base */
      packet.Render.IspZlsPixels = 0u;
      packet.Attachment.Size = 1024u;
      assert(!AppleAgxG4BindNativeObjects(&view, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      packet.Attachment.Size = 1280ULL * 720ULL * 4ULL;
      /* EXP1035: R8/A8 upload blits render 1-byte targets; the binding
       * minimum follows the colour class carried in the private header. */
      {
        G4_PACKET narrow = packet;
        ACCESS_CONTEXT narrow_graph = {0};
        APPLE_AGX_G4_SUBMIT_VIEW narrow_view = {0};
        narrow.Header.Base.Reserved = APPLE_AGX_G4_COLOR_1BYTE;
        narrow.Attachment.Size = 1280ULL * 720ULL;
        narrow_graph.Packet = &narrow;
        assert(AppleAgxG4ParseSubmit(&narrow, sizeof(narrow), sizeof(narrow),
            narrow.Header.Base.CommandVa, narrow.Header.Base.CommandBytes,
            graph_access, &narrow_graph, &narrow_view) == AppleAgxG4ParseOk);
        assert(narrow_view.ColorFormat == APPLE_AGX_G4_COLOR_1BYTE);
        assert(AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow_view.ColorFormat = APPLE_AGX_G4_COLOR_2BYTE;
        assert(!AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow.Attachment.Size = 1280ULL * 720ULL * 2ULL;
        assert(AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow_view.ColorFormat = APPLE_AGX_G4_COLOR_BGRA8;
        assert(!AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        /* D3D-G10a: 8- and 16-byte classes bind only a target that holds
         * 8 or 16 bytes per pixel. */
        narrow_view.ColorFormat = APPLE_AGX_G4_COLOR_8BYTE;
        narrow.Attachment.Size = 1280ULL * 720ULL * 4ULL;
        assert(!AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow.Attachment.Size = 1280ULL * 720ULL * 8ULL;
        assert(AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow_view.ColorFormat = APPLE_AGX_G4_COLOR_16BYTE;
        assert(!AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow.Attachment.Size = 1280ULL * 720ULL * 16ULL;
        assert(AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow_view.ColorFormat = 7u;
        narrow.Attachment.Size = 1280ULL * 720ULL * 4ULL;
        assert(!AppleAgxG4BindNativeObjects(&narrow_view, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        narrow.Header.Base.Reserved = 7u;
        memset(&narrow_graph, 0, sizeof(narrow_graph));
        narrow_graph.Packet = &narrow;
        assert(AppleAgxG4ParseSubmit(&narrow, sizeof(narrow), sizeof(narrow),
            narrow.Header.Base.CommandVa, narrow.Header.Base.CommandBytes,
            graph_access, &narrow_graph, &narrow_view) ==
            AppleAgxG4ParseUnsupported);
      }
      assert(AppleAgxG4BuildTa3d(&view, arena,
          AppleAgxRenderTemplateBytes(), 1u, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[1].Data + 0x24u) ==
          ((32u * 16u) | ((unsigned long long)(32u * 4u) << 32)));
      assert(get64(objects[1].Data + 0x2cu) ==
          (32u | ((unsigned long long)32u << 32)));
      assert(get64(objects[20].Data) ==
          (32u | ((unsigned long long)32u << 32)));
      assert(objects[37].GpuVa == render.VdmCtrlStreamBase);
      assert(objects[38].GpuVa == render.IspScissorBase);
      assert(objects[39].GpuVa == render.IspDbiasBase);
      assert(objects[40].GpuVa == packet.Attachment.Pointer);
      assert(objects[63].GpuVa == render.SamplerHeap);
      /* D3D-G2: the 3D microsequence's firmware attachment list is the
       * submission's, as Asahi build_attachments fills it: address, size in
       * 128-byte cache lines, 0x17, 1; the count after 16 entries (the
       * captured template named one 16 KiB colour buffer: 0x80 lines). */
      {
        const unsigned char *list = objects[15].Data + 0x94u;
        unsigned int i;
        assert(get64(list) == packet.Attachment.Pointer);
        assert((get64(list + 8u) & 0xffffffffULL) ==
               (packet.Attachment.Size + 127u) / 128u);
        assert(((get64(list + 8u) >> 32) & 0xffffu) == 0x17u &&
               (get64(list + 8u) >> 48) == 1u);
        for (i = 1u; i < 16u; ++i)
          assert(get64(list + i * 16u) == 0u && get64(list + i * 16u + 8u) == 0u);
        assert((get64(list + 16u * 16u) & 0xffffffffULL) == view.AttachmentCount);
      }
      /* D3D-G3: the occlusion heap is isp_oclqry_base in JobParameters1
       * (work+0xd0) and JobParameters3 (work+0x4d8), as Asahi
       * queue/render.rs fills both; a render without one leaves them 0. */
      assert(get64(objects[18].Data + 0xd0u) == 0u &&
             get64(objects[18].Data + 0x4d8u) == 0u);
      assert(AppleAgxRenderTemplateMaterialize(
          arena, AppleAgxRenderTemplateBytes(), &roots));
      assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
          arena, AppleAgxRenderTemplateBytes(), 0x800000000ULL,
          0x1503800000ULL, 0x1503800000ULL,
          AppleAgxRenderTemplateBytes(), objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
      packet.Render.IspOclQryBase = 0x36000000ULL;
      assert(AppleAgxG4BuildTa3d(&view, arena,
          AppleAgxRenderTemplateBytes(), 1u, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[18].Data + 0xd0u) == 0x36000000ULL &&
             get64(objects[18].Data + 0x4d8u) == 0x36000000ULL);
      /* Neighbours: JP1 zls_pixels/zls_ctrl, JP3 scissor array. */
      assert(get64(objects[18].Data + 0x4c8u) == render.IspScissorBase);
      packet.Render.IspOclQryBase = 0ULL;
      /* Dynamic TVB (Asahi buffer.rs ensure_blocks): the KMD backs the first
       * HeapBlocks of the heap range and the buffer manager, InitBM and
       * BlockControl describe exactly those blocks. A 1280x720 render needs
       * min_tvb_blocks = align(ceil(40 * 23 / 128), 8) = 8; rc80: past the
       * 32-block range the KMD's TVB window continues the heap, up to
       * 32 + 2048 blocks (apple_agx_g3_tvb.h). */
      {
        static const unsigned int bad[] = {7u, APPLE_AGX_G4_TVB_HEAP_BLOCKS + 1u};
        unsigned int i;
        for (i = 0u; i < 2u; ++i) {
          assert(AppleAgxRenderTemplateMaterialize(
              arena, AppleAgxRenderTemplateBytes(), &roots));
          assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
              arena, AppleAgxRenderTemplateBytes(), 0x800000000ULL,
              0x1503800000ULL, 0x1503800000ULL,
              AppleAgxRenderTemplateBytes(), objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
          view.HeapBlocks = bad[i];
          assert(!AppleAgxG4BuildTa3d(&view, arena,
              AppleAgxRenderTemplateBytes(), 1u, objects,
              APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        }
        assert(AppleAgxRenderTemplateMaterialize(
            arena, AppleAgxRenderTemplateBytes(), &roots));
        assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
            arena, AppleAgxRenderTemplateBytes(), 0x800000000ULL,
            0x1503800000ULL, 0x1503800000ULL,
            AppleAgxRenderTemplateBytes(), objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
        view.HeapBlocks = 8u;
        assert(AppleAgxG4BuildTa3d(&view, arena,
            AppleAgxRenderTemplateBytes(), 1u, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
        assert(get64(objects[1].Data + 0x24u) ==
            ((8u * 16u) | ((unsigned long long)(8u * 4u) << 32)));
        assert(get64(objects[1].Data + 0x2cu) ==
            (8u | ((unsigned long long)8u << 32)));
        assert((get64(objects[1].Data + 0x48u) & 0xffffffffULL) == 8u * 4u - 1u);
        assert(get64(objects[1].Data + 0x84u) ==
            ((8u * 4u) | ((unsigned long long)(8u * 4u) << 32)));
        assert((get64(objects[16].Data + 0x10u) & 0xffffffffULL) == 8u);
        assert(get64(objects[20].Data) ==
            (8u | ((unsigned long long)8u << 32)));
        /* The page list and blocks keep the full reserved window. */
        assert(objects[43].GpuVa == ranges[2].Va);
        /* rc80: a grown heap (Asahi auto_grow to 3 x max_pages: 1104 pages
         * -> 828 blocks; the whole window) is named exactly, past the floor,
         * while the declared process range stays the 32-block floor. */
        {
          static const unsigned int grown[] = {33u, 828u, APPLE_AGX_G4_TVB_HEAP_BLOCKS};
          unsigned int j;
          for (j = 0u; j < 3u; ++j) {
            unsigned int n = grown[j];
            assert(AppleAgxRenderTemplateMaterialize(
                arena, AppleAgxRenderTemplateBytes(), &roots));
            assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
                arena, AppleAgxRenderTemplateBytes(), 0x800000000ULL,
                0x1503800000ULL, 0x1503800000ULL,
                AppleAgxRenderTemplateBytes(), objects,
                APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
            view.HeapBlocks = n;
            assert(AppleAgxG4BuildTa3d(&view, arena,
                AppleAgxRenderTemplateBytes(), 1u, objects,
                APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
            assert(get64(objects[1].Data + 0x24u) ==
                ((n * 16u) | ((unsigned long long)(n * 4u) << 32)));
            assert(get64(objects[1].Data + 0x2cu) ==
                (n | ((unsigned long long)n << 32)));
            assert((get64(objects[1].Data + 0x48u) & 0xffffffffULL) == n * 4u - 1u);
            assert(get64(objects[1].Data + 0x84u) ==
                ((n * 4u) | ((unsigned long long)(n * 4u) << 32)));
            assert((get64(objects[16].Data + 0x10u) & 0xffffffffULL) == n);
            assert(get64(objects[20].Data) == (n | ((unsigned long long)n << 32)));
            assert(objects[43].GpuVa == ranges[2].Va &&
                   objects[58].GpuVa == ranges[2].Va + 15ULL * 0x20000ULL);
          }
        }
        view.HeapBlocks = 0u;
      }
    }
    assert(get64(objects[13].Data + 24u) == ranges[3].Va);
    assert(get64(objects[18].Data + 2220u) == render.SamplerHeap);
    assert(get64(objects[19].Data + 1352u) == render.SamplerHeap);
    assert(get64(objects[19].Data + 80u) == ranges[4].Va);
    assert(get64(objects[19].Data + 208u) == render.VdmCtrlStreamBase);
    /* Source-backed G13/V13_5 RunFragment header (Asahi fragment.rs and
     * m1n1 WorkCommand3D): unknown U64 at 0x60, merge pair at 0x68,
     * unknown U64 at 0x70, tile_count at 0x78. The old writes were eight
     * bytes early, corrupting unknown fields and retaining 16x16 scalars. */
    assert(get64(objects[18].Data + 0x68u) ==
        ((unsigned long long)render.IspMergeUpperX |
         ((unsigned long long)render.IspMergeUpperY << 32)));
    assert(get64(objects[18].Data + 0x78u) == 40ULL * 23ULL);
    assert(get64(objects[18].Data + 0x60u) == 0ULL);
    assert(get64(objects[18].Data + 0x70u) == 0ULL);
    /* Asahi JobParameters2 / m1n1 Start3DStruct1 ISP_MTILE_SIZE.
     * 1280x720 uses 12x8 utiles per macro tile, not template4x4.
     * The unknown U64 at0x3e0 must not receive this packed pair. */
    assert((get64(objects[18].Data + 0x3e8u) & 0xffffffffULL) ==
        (8ULL | (12ULL << 16)));
    assert(get64(objects[18].Data + 0x3e0u) == 0ULL);
    {
      APPLE_AGX_G4_NATIVE_RENDER full = render;
      full.WidthPx = 2560;
      full.HeightPx = 1600;
      assert(AppleAgxG4PatchRenderScalars(&full, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[18].Data + 0x3e8u) & 0xffffffffULL) ==
          (16ULL | (20ULL << 16)));
      assert(get64(objects[18].Data + 0x3e0u) == 0ULL);
      assert(AppleAgxG4PatchRenderScalars(&render, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
    }
    /* EXP1337: RunVertex uses_scratch is the word before JobMeta (whose
     * stamp pointer the template keeps at ta+0x570): 1 with
     * DRM_ASAHI_RENDER_VERTEX_SCRATCH, 0 (the template's value) without. */
    {
      APPLE_AGX_G4_NATIVE_RENDER vs = render;
      assert((get64(objects[19].Data + 0x568u) & 0xffffffffULL) == 0u);
      vs.Flags |= 1u;
      vs.VertexHelper.Binary = 0x2000u;
      assert(AppleAgxG4PatchRenderScalars(&vs, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[19].Data + 0x568u) & 0xffffffffULL) == 1u);
      assert((get64(objects[19].Data + 0x56cu) & 0xffffffffULL) == 0u);
      assert(AppleAgxG4PatchRenderScalars(&render, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[19].Data + 0x568u) & 0xffffffffULL) == 0u);
    }
    /* B19 conformance set (apple_agx_g4_submit.h APPLE_AGX_G4_RENDER_CONF_*): the template values the WIC diff found
     * (tpc_size 0x4000, unk_f0 0x20, unk_290 = the G14 0x4040404, aux_fb 16x16), the off path leaves every byte, and
     * each flag changes exactly its field to Asahi's value. */
    {
      static unsigned char work0[0x1000], ta0[0x1000];
      const unsigned wsz = objects[18].Size, tsz = objects[19].Size;
      APPLE_AGX_G4_NATIVE_RENDER c = render;
      unsigned i;
      assert(wsz <= sizeof(work0) && tsz <= sizeof(ta0));
      assert(get64(objects[19].Data + 0x46cu) == 0x4000ULL);
      assert(get64(objects[19].Data + 0x130u) == 0x20ULL);
      assert(get64(objects[18].Data + 0x658u) == 0x4040404ULL);
      assert((get64(objects[18].Data + 0xb8u) & 0xffffffffULL) == 16u && (get64(objects[18].Data + 0xbcu) & 0xffffffffULL) == 16u);
      assert((get64(objects[18].Data + 0x6e0u) & 0xffffffffULL) == 16u && (get64(objects[18].Data + 0x6e4u) & 0xffffffffULL) == 16u);
      memcpy(work0, objects[18].Data, wsz); memcpy(ta0, objects[19].Data, tsz);
      assert(AppleAgxG4PatchRenderScalars(&render, objects, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(!memcmp(work0, objects[18].Data, wsz) && !memcmp(ta0, objects[19].Data, tsz));   /* off path */
      /* C2: Asahi tpc_size, one cluster; within the UMD's 8-cluster TPC range */
      c.Flags = render.Flags | APPLE_AGX_G4_RENDER_CONF_TPC_SIZE;
      assert(AppleAgxG4PatchRenderScalars(&c, objects, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[19].Data + 0x46cu) == 0x3000ULL);
      for (i = 0; i < tsz; ++i) if (i < 0x46cu || i >= 0x474u) assert(objects[19].Data[i] == ta0[i]);
      assert(!memcmp(work0, objects[18].Data, wsz));
      {
        APPLE_AGX_G4_NATIVE_RENDER big = c;
        unsigned int bytes[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
        big.WidthPx = 4096u; big.HeightPx = 4096u;
        assert(AppleAgxG4TpcBytes(&big) == 0x20000ULL);
        assert(AppleAgxG4TpcBytes(&c) == 0x3000ULL);
        assert(AppleAgxG4ProcessRequiredBytes(&big, bytes) && bytes[6] >= 0x20000u);
        assert(AppleAgxG4ProcessRequiredBytes(&c, bytes) && bytes[6] >= 0x3000u);
      }
      memcpy(objects[19].Data, ta0, tsz);
      /* C3 */
      c.Flags = render.Flags | APPLE_AGX_G4_RENDER_CONF_VTX_UNK_F0;
      assert(AppleAgxG4PatchRenderScalars(&c, objects, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[19].Data + 0x130u) == 0x1cULL);
      for (i = 0; i < tsz; ++i) if (i < 0x130u || i >= 0x138u) assert(objects[19].Data[i] == ta0[i]);
      memcpy(objects[19].Data, ta0, tsz);
      /* C5: the per-generation table */
      {
        int known = 0;
        assert(AppleAgxG4Unk290(13u, &known) == 0ULL && known);
        assert(AppleAgxG4Unk290(14u, &known) == 0x4040404ULL && known);
        assert(AppleAgxG4Unk290(15u, &known) == 0ULL && !known);
        assert(AppleAgxG4Unk290(16u, &known) == 0ULL && !known);
      }
      c.Flags = render.Flags | APPLE_AGX_G4_RENDER_CONF_UNK_290;
      assert(AppleAgxG4PatchRenderScalars(&c, objects, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[18].Data + 0x658u) == 0ULL);
      for (i = 0; i < wsz; ++i) if (i < 0x658u || i >= 0x660u) assert(objects[18].Data[i] == work0[i]);
      memcpy(objects[18].Data, work0, wsz);
      /* C6 */
      c.Flags = render.Flags | APPLE_AGX_G4_RENDER_CONF_AUX_FB;
      assert(AppleAgxG4PatchRenderScalars(&c, objects, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[18].Data + 0xb8u) & 0xffffffffULL) == 1280u && (get64(objects[18].Data + 0xbcu) & 0xffffffffULL) == 720u);
      assert((get64(objects[18].Data + 0x6e0u) & 0xffffffffULL) == 1280u && (get64(objects[18].Data + 0x6e4u) & 0xffffffffULL) == 720u);
      for (i = 0; i < wsz; ++i)
        if ((i < 0xb8u || i >= 0xc0u) && (i < 0x6e0u || i >= 0x6e8u)) assert(objects[18].Data[i] == work0[i]);
      memcpy(objects[18].Data, work0, wsz);
      /* an unknown bit above the conformance mask stays refused by the submit view parser */
      assert((APPLE_AGX_G4_RENDER_FLAGS_ALLOWED & (1u << 28)) == 0u);
    }
    /* D3D-G4: multisampling (Asahi queue/render.rs). utile_config carries
     * log2(samples) in the 3D and TA jobs, tib_blocks covers sample_size
     * x pixels per utile x samples in 2 KiB blocks, and the 3D job's sample
     * count is the render's. */
    {
      APPLE_AGX_G4_NATIVE_RENDER ms = render;
      const unsigned long long utile = (2u << 12) | (1u << 14);
      ms.UtileWidthPx = 32u; ms.UtileHeightPx = 16u; ms.SampleSizeBytes = 8u;
      ms.Samples = 4u;
      assert(AppleAgxG4PatchRenderScalars(&ms, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[18].Data + 0x80u) & 0xffffffffULL) == (utile | 2u));
      assert((get64(objects[19].Data + 0x88u) & 0xffffffffULL) == (utile | 2u));
      assert((get64(objects[18].Data + 0x3f4u) & 0xffffffffULL) == 8u);
      assert((get64(objects[18].Data + 0x6d0u) & 0xffffffffULL) == 8u);
      assert((get64(objects[18].Data + 0x50u) & 0xffffffffULL) == 4u);
      /* EXP1309: TilingParameters.tiles_per_mtile counts 32x32 tiles, not
       * utiles (Asahi queue/render.rs get_tiling_params; fw/vertex.rs
       * offset 0x1c): 1280x720 has 12x8 tiles per macro tile whatever the
       * utile; the TPC stride counts utiles (2 per 32x16-utile tile). With
       * the utile count the tiler covered only the top half (32x16) or the
       * top-left quarter (16x16) of a 4x render. */
      assert((get64(objects[19].Data + 0x3e0u) & 0xffffffffULL) == 96ULL);
      assert((get64(objects[19].Data + 0x3e4u) & 0xffffffffULL) == 384ULL);
      ms.Samples = 2u;
      assert(AppleAgxG4PatchRenderScalars(&ms, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[18].Data + 0x80u) & 0xffffffffULL) == (utile | 1u));
      assert((get64(objects[18].Data + 0x3f4u) & 0xffffffffULL) == 4u);
      assert((get64(objects[18].Data + 0x50u) & 0xffffffffULL) == 2u);
      ms.Samples = 3u;
      assert(!AppleAgxG4PatchRenderScalars(&ms, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(AppleAgxG4PatchRenderScalars(&render, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert((get64(objects[18].Data + 0x80u) & 3u) == 0u);
    }
    /* Without ZLS the depth/stencil fields keep the template's bytes (the
     * validated colour-only path is unchanged). */
    {
      static const unsigned zls_offsets[] = {
        0xc8u, 0xd8u, 0xe0u, 0xe8u, 0xf0u, 0xf8u, 0x100u, 0x108u, 0x110u,
        0x118u, 0x120u, 0x128u, 0x130u, 0x138u, 0x140u, 0x148u, 0x150u,
        0x158u, 0x650u, 0x660u, 0x668u, 0x670u, 0x678u, 0x680u, 0x688u,
        0x690u, 0x698u, 0x6a0u, 0x6a8u, 0x6b0u, 0x6b8u, 0x768u};
      unsigned long long before[sizeof(zls_offsets) / sizeof(zls_offsets[0])];
      unsigned i;
      APPLE_AGX_G4_NATIVE_RENDER zls = render;
      for (i = 0; i < sizeof(zls_offsets) / sizeof(zls_offsets[0]); ++i)
        before[i] = get64(objects[18].Data + zls_offsets[i]);
      assert(AppleAgxG4PatchRenderScalars(&render, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      for (i = 0; i < sizeof(zls_offsets) / sizeof(zls_offsets[0]); ++i)
        assert(get64(objects[18].Data + zls_offsets[i]) == before[i]);
      /* G13/V13_5 (Asahi fw/fragment.rs + queue/render.rs, m1n1
       * Start3DStruct2/3): JobParameters1 at work+0x80, JobParameters3 at
       * work+0x4b8; load/store/partial all use the attachment base. */
      zls.ZlsCtrl = 0x80080ULL;
      zls.IspZlsPixels = (1280u - 1u) | ((720u - 1u) << 15);
      zls.Depth.Base = 0x34000000ULL; zls.Depth.Stride = 0x1400u;
      zls.Depth.CompBase = 0x34400000ULL; zls.Depth.CompStride = 0x80u;
      zls.Stencil.Base = 0x35000000ULL; zls.Stencil.Stride = 0x500u;
      zls.Stencil.CompBase = 0x35400000ULL; zls.Stencil.CompStride = 0x40u;
      assert(AppleAgxG4PatchRenderScalars(&zls, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
      assert(get64(objects[18].Data + 0xc8u) == zls.IspZlsPixels);
      assert(get64(objects[18].Data + 0xd8u) == zls.ZlsCtrl);
      assert(get64(objects[18].Data + 0xe0u) == zls.Depth.Base);
      assert(get64(objects[18].Data + 0xe8u) == zls.Depth.Base);
      assert(get64(objects[18].Data + 0xf0u) == zls.Stencil.Base);
      assert(get64(objects[18].Data + 0xf8u) == zls.Stencil.Base);
      assert(get64(objects[18].Data + 0x100u) == 0x1400u);
      assert(get64(objects[18].Data + 0x108u) == 0x1400u);
      assert(get64(objects[18].Data + 0x110u) == 0x500u);
      assert(get64(objects[18].Data + 0x118u) == 0x500u);
      assert(get64(objects[18].Data + 0x120u) == zls.Depth.CompBase);
      assert(get64(objects[18].Data + 0x128u) == 0x80u);
      assert(get64(objects[18].Data + 0x130u) == zls.Depth.CompBase);
      assert(get64(objects[18].Data + 0x138u) == 0x80u);
      assert(get64(objects[18].Data + 0x140u) == zls.Stencil.CompBase);
      assert(get64(objects[18].Data + 0x148u) == 0x40u);
      assert(get64(objects[18].Data + 0x150u) == zls.Stencil.CompBase);
      assert(get64(objects[18].Data + 0x158u) == 0x40u);
      assert(get64(objects[18].Data + 0x650u) == zls.ZlsCtrl);
      assert(get64(objects[18].Data + 0x660u) == zls.Depth.Base);
      assert(get64(objects[18].Data + 0x668u) == 0x1400u);
      assert(get64(objects[18].Data + 0x670u) == 0x80u);
      assert(get64(objects[18].Data + 0x678u) == zls.Depth.Base);
      assert(get64(objects[18].Data + 0x680u) == zls.Depth.Base);
      assert(get64(objects[18].Data + 0x688u) == zls.Depth.CompBase);
      assert(get64(objects[18].Data + 0x690u) == zls.Stencil.Base);
      assert(get64(objects[18].Data + 0x698u) == 0x500u);
      assert(get64(objects[18].Data + 0x6a0u) == 0x40u);
      assert(get64(objects[18].Data + 0x6a8u) == zls.Stencil.Base);
      assert(get64(objects[18].Data + 0x6b0u) == zls.Stencil.Base);
      assert(get64(objects[18].Data + 0x6b8u) == zls.Stencil.CompBase);
      assert(get64(objects[18].Data + 0x768u) == zls.IspZlsPixels);
      /* Neighbouring source-backed fields are not disturbed. */
      assert(get64(objects[18].Data + 0xa8u) == render.IspDbiasBase);
      assert(get64(objects[18].Data + 0x170u) == (480ULL << 24));
      assert(get64(objects[18].Data + 0x640u) == render.PartialBg.ResourceSpec);
      assert((get64(objects[18].Data + 0x740u) & 0xffffffffULL) == render.IspBgObjDepth);
      /* Restore the colour-only state for the checks below. */
      for (i = 0; i < sizeof(zls_offsets) / sizeof(zls_offsets[0]); ++i)
        memcpy(objects[18].Data + zls_offsets[i], &before[i], 8u);
    }
    assert(get64(objects[18].Data + 0xa0u) == render.IspScissorBase);
    assert(get64(objects[18].Data + 0x88u) == render.Bg.ResourceSpec);
    assert(get64(objects[18].Data + 0x90u) == render.Bg.Usc);
    assert(get64(objects[18].Data + 0x170u) == (480ULL << 24));
    assert(get64(objects[18].Data + 0x1c0u) == 0x1100000000ULL);
    assert(get64(objects[19].Data + 0x120u) == 0x1100000000ULL);
    /* R163 (EXP883): TilingParameters size2/size3 are the macro-tile stride
     * and twice it (m1n1 render.py, EXP208 full-screen template), not a
     * packed x/y pair. 1280x720: 12x8 tiles per macro tile. */
    assert((get64(objects[19].Data + 0x3e0u) & 0xffffffffULL) == 96ULL);
    assert((get64(objects[19].Data + 0x3e4u) & 0xffffffffULL) == 192ULL);
    assert((get64(objects[18].Data + 0x1d0u) & 0xffffffffULL) ==
        render.FragmentHelper.Binary);
    assert(get64(objects[18].Data + 0x1d8u) ==
        render.FragmentHelper.Data);
    assert((get64(objects[18].Data + 0x408u) & 0xffffffffULL) ==
        render.FragmentHelper.Cfg);
    {
      APPLE_AGX_EXP208_JOB_PARAMETERS parameters = {0};
      APPLE_AGX_BACKEND_JOB_IMAGE job = {0};
      parameters.ArenaGpuAddress = 0x1503800000ULL;
      parameters.ArenaBytes = AppleAgxRenderTemplateBytes();
      parameters.TaEvent = 1u;
      parameters.D3Event = 2u;
      parameters.TaExpectedStamp = 3u;
      parameters.D3ExpectedStamp = 4u;
      parameters.TaExpectedDonePointer = 5u;
      parameters.D3ExpectedDonePointer = 6u;
      assert(AppleAgxG4StageJob(&parameters, objects,
          APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &job));
      assert(job.TaWorkAddresses[1] == objects[19].GpuVa);
      assert(job.D3WorkAddresses[1] == objects[18].GpuVa);
      assert(get64(objects[19].Data + 88u) == 0ULL);
      /* M2-c (EXP1241): a system-memory colour attachment is reached by GPU
       * VA only; the output object has no CPU bytes or physical address. */
      {
        APPLE_AGX_EXP208_RELOCATION_OBJECT va_only[
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
        APPLE_AGX_BACKEND_JOB_IMAGE va_job = {0};
        memcpy(va_only, objects, sizeof(va_only));
        va_only[40].Data = 0;
        va_only[40].PhysicalAddress = 0ULL;
        va_only[40].GpuVa = 0x11000e0000ULL;
        va_only[40].Size = 0x4000u;
        assert(AppleAgxG4StageJob(&parameters, va_only,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &va_job));
        assert(va_job.TaWorkAddresses[1] == va_only[19].GpuVa);
        assert(va_job.D3WorkAddresses[1] == va_only[18].GpuVa);
      }
    }
    free(arena);
  }
  ranges[7].Bytes = 0x1000;
  assert(!AppleAgxG4BindProcessObjects(&render, ranges, objects,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  puts("apple_agx_g4_builder_test: PASS");
  return 0;
}
