#include "agx_win32_submit.h"

#include <errno.h>
#include <string.h>

#include "drm-uapi/asahi_drm.h"

static_assert(sizeof(struct drm_asahi_cmd_compute) == sizeof(APPLE_AGX_G4_NATIVE_COMPUTE),
              "one layout");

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
