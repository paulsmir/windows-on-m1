#include "agx_win32_submit.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "drm-uapi/asahi_drm.h"

static_assert(sizeof(struct drm_asahi_cmd_compute) == sizeof(APPLE_AGX_G4_NATIVE_COMPUTE),
              "one layout");
static_assert(sizeof(struct drm_asahi_cmd_render) == sizeof(APPLE_AGX_G4_NATIVE_RENDER),
              "one layout");
static_assert(sizeof(struct drm_asahi_attachment) == sizeof(APPLE_AGX_G4_ATTACHMENT),
              "one layout");
static_assert(offsetof(struct agx_win32_render, envelope.native) ==
                 sizeof(APPLE_AGX_G4_PRIVATE_HEADER_V3), "the command follows the header");

/* The barriers name an earlier command of the same submission or 0, everything
 * before it. With one command per submission only 0 is left, and "none" becomes
 * 0 because the KMD has no other order for this envelope. */
static bool
barrier_valid(uint16_t barrier)
{
   return barrier == 0 || barrier == DRM_ASAHI_BARRIER_NONE;
}

static uint64_t
timestamp_address(const struct agx_win32_vm *vm,
                  const struct agx_win32_object *objects, uint32_t object_count,
                  const struct drm_asahi_timestamp *timestamp)
{
   if (timestamp->handle > object_count || !objects[timestamp->handle - 1].bo)
      return 0;
   const struct agx_win32_object *object = &objects[timestamp->handle - 1];
   if (object->range < 8 || timestamp->offset > object->range - 8 ||
       timestamp->offset % 8)
      return 0;

   const uint64_t offset = object->offset + timestamp->offset;
   for (uint32_t i = 0; i < vm->count; ++i) {
      const struct agx_win32_binding *b = &vm->items[i];
      if (b->bo == object->bo && b->write && !b->single_page &&
          offset >= b->offset && offset - b->offset < b->size)
         return b->va + (offset - b->offset);
   }
   return 0;
}

int
agx_win32_compose_compute(const struct drm_asahi_submit *submit,
                          const struct agx_win32_vm *vm,
                          const struct agx_win32_object *objects,
                          uint32_t object_count, uint64_t slot_va,
                          APPLE_AGX_G4_COMPUTE_ENVELOPE *envelope)
{
   const uint8_t *commands = (const uint8_t *)(uintptr_t)submit->cmdbuf;
   struct drm_asahi_cmd_header header;
   struct drm_asahi_cmd_compute compute;

   if (submit->cmdbuf_size < sizeof(header))
      return EINVAL;
   memcpy(&header, commands, sizeof(header));
   if (header.cmd_type != DRM_ASAHI_CMD_COMPUTE)
      return EOPNOTSUPP;
   if (header.size != sizeof(compute) ||
       submit->cmdbuf_size != sizeof(header) + sizeof(compute) ||
       !barrier_valid(header.vdm_barrier) || !barrier_valid(header.cdm_barrier))
      return EINVAL;
   memcpy(&compute, commands + sizeof(header), sizeof(compute));
   if (compute.flags || compute.ts.start.handle)
      return EINVAL;

   /* A stream with links has no known length and Honeykrisp gives 64 KiB. */
   const uint32_t i = agx_win32_vm_find(vm, compute.cdm_ctrl_stream_base);
   if (i == vm->count || vm->items[i].va > compute.cdm_ctrl_stream_base)
      return EINVAL;
   const uint64_t mapped_end = vm->items[i].va + vm->items[i].size;
   if (compute.cdm_ctrl_stream_end > mapped_end)
      compute.cdm_ctrl_stream_end = mapped_end;
   if (!compute.sampler_count)
      compute.sampler_heap = 0;

   uint64_t timestamp = 0;
   if (compute.ts.end.handle) {
      timestamp = timestamp_address(vm, objects, object_count, &compute.ts.end);
      if (!timestamp)
         return EINVAL;
   }

   memset(envelope, 0, sizeof(*envelope));
   envelope->Native.Type = APPLE_AGX_G4_COMPUTE;
   envelope->Native.Size = sizeof(envelope->Compute);
   memcpy(&envelope->Compute, &compute, sizeof(compute));
   memset(&envelope->Compute.Timestamps, 0, sizeof(envelope->Compute.Timestamps));
   if (timestamp)
      AppleAgxG4TimestampPublish(&envelope->Compute.Timestamps, timestamp);

   const APPLE_AGX_G4_PROCESS_RANGE preemption = {
      .Va = slot_va + AGX_WIN32_SLOT_COMMAND, .Bytes = AGX_WIN32_SLOT_PREEMPT};
   return AppleAgxG4ComposeHeaderCompute(
             &envelope->Header, slot_va,
             sizeof(envelope->Native) + sizeof(envelope->Compute), &preemption)
             ? 0 : EINVAL;
}

/* The KMD's name for the size of a colour pixel, 0 when it has none. */
static uint32_t
color_class(uint32_t bytes)
{
   static const uint32_t classes[] = {
      APPLE_AGX_G4_COLOR_1BYTE, APPLE_AGX_G4_COLOR_2BYTE, APPLE_AGX_G4_COLOR_BGRA8,
      APPLE_AGX_G4_COLOR_8BYTE, APPLE_AGX_G4_COLOR_16BYTE};
   for (uint32_t i = 0; i < 5; ++i)
      if (bytes == 1u << i)
         return classes[i];
   return bytes ? 0 : APPLE_AGX_G4_COLOR_NONE;
}

int
agx_win32_read_render(const struct drm_asahi_submit *submit,
                      const struct agx_win32_vm *vm,
                      const struct agx_win32_object *objects,
                      uint32_t object_count, struct agx_win32_render *out)
{
   const uint8_t *commands = (const uint8_t *)(uintptr_t)submit->cmdbuf;
   uint32_t left = submit->cmdbuf_size;
   uint8_t *native = out->envelope.native;
   struct drm_asahi_cmd_header header;
   struct drm_asahi_cmd_render render;

   memset(out, 0, sizeof(*out));
   if (left < sizeof(header))
      return EINVAL;
   memcpy(&header, commands, sizeof(header));
   commands += sizeof(header);
   left -= sizeof(header);
   const uint32_t count = header.size / sizeof(struct drm_asahi_attachment);
   if (header.cmd_type != DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS || !count ||
       count > APPLE_AGX_G4_MAX_ATTACHMENTS ||
       header.size != count * sizeof(struct drm_asahi_attachment) || left < header.size ||
       header.vdm_barrier != DRM_ASAHI_BARRIER_NONE ||
       header.cdm_barrier != DRM_ASAHI_BARRIER_NONE)
      return EINVAL;
   memcpy(native, &header, sizeof(header));
   native += sizeof(header);
   for (uint32_t i = 0; i < count; ++i) {
      struct drm_asahi_attachment attachment;
      memcpy(&attachment, commands, sizeof(attachment));
      const uint32_t name = color_class(attachment.flags);
      if (!name || attachment.pad)
         return EINVAL;
      if (!i)
         out->color_class = name;
      attachment.flags = 0;
      memcpy(native, &attachment, sizeof(attachment));
      native += sizeof(attachment);
      commands += sizeof(attachment);
   }
   left -= header.size;

   if (left != sizeof(header) + sizeof(render))
      return EINVAL;
   memcpy(&header, commands, sizeof(header));
   memcpy(&render, commands + sizeof(header), sizeof(render));
   if (header.cmd_type != DRM_ASAHI_CMD_RENDER || header.size != sizeof(render) ||
       !barrier_valid(header.vdm_barrier) || !barrier_valid(header.cdm_barrier) ||
       render.ts_vtx.start.handle || render.ts_vtx.end.handle || render.ts_frag.start.handle)
      return EINVAL;
   if (render.layers > 1) {
      fprintf(stderr, "agx_win32: a render with %u layers; the KMD runs one\n", render.layers);
      return EOPNOTSUPP;
   }
   header.vdm_barrier = header.cdm_barrier = 0;

   /* The builder of the KMD knows only this order of the vertex work. */
   render.flags |= DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING;
   /* Honeykrisp gives the size also when there is nothing to load or store. */
   if (!render.depth.base && !render.stencil.base)
      render.zls_ctrl = render.isp_zls_pixels = 0;
   if (!render.sampler_count)
      render.sampler_heap = 0;

   uint64_t timestamp = 0;
   if (render.ts_frag.end.handle) {
      timestamp = timestamp_address(vm, objects, object_count, &render.ts_frag.end);
      if (!timestamp)
         return EINVAL;
   }
   memcpy(&out->render, &render, sizeof(render));
   memset(&out->render.TimestampsVertex, 0, sizeof(out->render.TimestampsVertex));
   memset(&out->render.TimestampsFragment, 0, sizeof(out->render.TimestampsFragment));
   if (timestamp)
      AppleAgxG4TimestampPublish(&out->render.TimestampsFragment, timestamp);

   /* The KMD would not even lend a scene for these. */
   unsigned scene[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
   if (!AppleAgxG4ProcessRequiredBytes(&out->render, scene) ||
       (render.samples != 1 && render.samples != 2 && render.samples != 4))
      return EINVAL;

   memcpy(native, &header, sizeof(header));
   memcpy(native + sizeof(header), &out->render, sizeof(out->render));
   out->native_size =
      (uint32_t)(native + sizeof(header) + sizeof(render) - out->envelope.native);
   return 0;
}

int
agx_win32_compose_render(struct agx_win32_render *render, uint64_t slot_va,
                         const struct agx_win32_scene *scene)
{
   return AppleAgxG4ComposeHeaderV3(&render->envelope.header, &render->render, slot_va,
                                    render->native_size, render->color_class, scene->ranges,
                                    &scene->lease)
             ? 0 : EINVAL;
}

uint64_t
agx_win32_vm_run(const struct agx_win32_vm *vm, uint32_t *index, bool *write)
{
   const struct agx_win32_binding *first = &vm->items[*index];
   uint64_t size = 0;

   *write = true;
   while (*index < vm->count) {
      const struct agx_win32_binding *b = &vm->items[*index];
      if (b->bo != first->bo || b->single_page || b->offset != size ||
          b->va != first->va + size)
         break;
      size += b->size;
      *write &= b->write;
      ++*index;
   }
   return size;
}

bool
agx_win32_needs_free_depth(const struct agx_win32_render *render)
{
   const APPLE_AGX_G4_NATIVE_RENDER *r = &render->render;
   if (!r->Depth.Base && !r->Stencil.Base)
      return false;
   return r->IspZlsPixels != ((r->WidthPx - 1u) | (r->HeightPx - 1u) << 15) ||
          (!r->Depth.Base && render->color_class == APPLE_AGX_G4_COLOR_NONE);
}
