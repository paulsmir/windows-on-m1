/* One compute command of the Asahi UAPI as the envelope of our KMD, and the
 * list of mappings the KMD has to prove before it runs. No kernel calls. */
#ifndef AGX_WIN32_SUBMIT_H
#define AGX_WIN32_SUBMIT_H

#include <stdint.h>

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

/* 0; EOPNOTSUPP for a render; EINVAL for anything the KMD would not run. */
int agx_win32_compose_compute(const struct drm_asahi_submit *submit,
                              const struct agx_win32_vm *vm,
                              const struct agx_win32_object *objects,
                              uint32_t object_count, uint64_t slot_va,
                              APPLE_AGX_G4_COMPUTE_ENVELOPE *envelope);

/* A run of bindings, from *index on, that shows one BO in order from offset 0.
 * Returns its size and moves *index behind it. */
uint64_t agx_win32_vm_run(const struct agx_win32_vm *vm, uint32_t *index,
                          bool *write);

#endif
