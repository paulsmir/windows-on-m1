/* One command of the Asahi UAPI as the envelope of our KMD, and the list of
 * mappings the KMD has to prove before it runs. No kernel calls. */
#ifndef AGX_WIN32_SUBMIT_H
#define AGX_WIN32_SUBMIT_H

#include <stdint.h>

#include "agx_win32_backend.h"
#include "agx_win32_vm.h"
#include "apple_agx_g4_submit.h"

struct drm_asahi_submit;

/* Commands wait in a ring of slots: the native command, which the KMD reads,
 * then the preemption buffer, which the firmware writes. */
#define AGX_WIN32_SLOTS          32u
#define AGX_WIN32_SLOT_COMMAND   0x10000u
#define AGX_WIN32_SLOT_PREEMPT   0x10000u
#define AGX_WIN32_SLOT_SIZE      (AGX_WIN32_SLOT_COMMAND + AGX_WIN32_SLOT_PREEMPT)
/* What the KMD asks for at least (APPLE_AGX_G13_COMPUTE_PREEMPT_BYTES; the
 * projection script compares the two). */
#define AGX_WIN32_PREEMPT_BYTES  0x7fa0u

/* DRM_IOCTL_ASAHI_GEM_BIND_OBJECT: a timestamp buffer. */
struct agx_win32_object {
   uint32_t bo; /* 0: free */
   uint64_t offset, range;
};

/* The envelope of a render: a list of attachments, then the render. */
#define AGX_WIN32_RENDER_BYTES                                                 \
   (2 * sizeof(APPLE_AGX_G4_NATIVE_HEADER) +                                   \
    APPLE_AGX_G4_MAX_ATTACHMENTS * sizeof(APPLE_AGX_G4_ATTACHMENT) +           \
    sizeof(APPLE_AGX_G4_NATIVE_RENDER))
struct agx_win32_render {
   struct {
      APPLE_AGX_G4_PRIVATE_HEADER_V3 header;
      uint8_t native[AGX_WIN32_RENDER_BYTES];
   } envelope;
   uint32_t native_size;
   uint32_t color_class;
   APPLE_AGX_G4_NATIVE_RENDER render; /* a copy of the one in the envelope */
};

/* Only a KMD with AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH builds this render. */
bool agx_win32_needs_free_depth(const struct agx_win32_render *render);

/* 0; EOPNOTSUPP for a render; EINVAL for anything the KMD would not run. */
int agx_win32_compose_compute(const struct drm_asahi_submit *submit,
                              const struct agx_win32_vm *vm,
                              const struct agx_win32_object *objects,
                              uint32_t object_count, uint64_t slot_va,
                              APPLE_AGX_G4_COMPUTE_ENVELOPE *envelope);

/* Everything but the header, which names the scene. 0; EOPNOTSUPP for more than
 * one layer; EINVAL. What only the KMD's own code knows is left to the judge. */
int agx_win32_read_render(const struct drm_asahi_submit *submit,
                          const struct agx_win32_vm *vm,
                          const struct agx_win32_object *objects,
                          uint32_t object_count, struct agx_win32_render *render);
/* 0 or EINVAL. */
int agx_win32_compose_render(struct agx_win32_render *render, uint64_t slot_va,
                             const struct agx_win32_scene *scene);

/* A run of bindings, from *index on, that shows one BO in order from offset 0.
 * Returns its size and moves *index behind it. */
uint64_t agx_win32_vm_run(const struct agx_win32_vm *vm, uint32_t *index,
                          bool *write);

#endif
