/* What a memory backend of the kernel layer provides. agx_win32_kernel.c
 * checks every request and serializes the calls of one device, so a backend
 * sees only valid arguments: sizes and offsets in 16 KiB pages, addresses
 * inside agx_win32_va_ranges. Functions return 0 or a positive errno; EIO means
 * that the state is unknown, and the kernel layer then stops the device. */
#ifndef AGX_WIN32_BACKEND_H
#define AGX_WIN32_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apple_agx_g4_submit.h"

#define AGX_WIN32_PAGE 0x4000u

struct agx_win32_device;
struct agx_win32_alloc;

struct agx_win32_info {
   uint32_t cores_per_cluster, core_mask;
   bool soft_faults;
   bool submit; /* submit() may be called: AGX_VK_SUBMIT */
   bool render; /* and with renders */
   bool free_depth; /* AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH */
   uint64_t max_bo_size;
};

struct agx_win32_va_range {
   uint64_t base, size; /* 64 KiB units */
};

/* The addresses libasahi uses (agx_open_device). One GPU address space belongs
 * to the whole process on Windows, so they are reserved before the first
 * mapping. The order is the order of reservation. */
enum {
   AGX_WIN32_VA_LOW,    /* zero page and scratch page at 2^32 */
   AGX_WIN32_VA_PRINTF, /* 2^36 */
   AGX_WIN32_VA_SHADER, /* the USC window without its private top */
   AGX_WIN32_VA_USER,   /* the user heap and its read-only shadow */
   AGX_WIN32_VA_QUEUE,  /* the commands of this layer; BOs cannot be bound here */
   AGX_WIN32_VA_COUNT,
};
extern const struct agx_win32_va_range agx_win32_va_ranges[AGX_WIN32_VA_COUNT];

/* An allocation that the job may use, mapped whole and in order at va. */
struct agx_win32_extent {
   struct agx_win32_alloc *alloc;
   uint64_t va, size; /* 64 KiB units */
   bool write;
   uint64_t *token; /* kept between jobs, 0 at first */
};

struct agx_win32_job {
   uint64_t command_va;
   uint32_t command_size;
   const void *private_data;
   uint32_t private_size;
   struct agx_win32_extent *extents;
   uint32_t extent_count;
};

/* Memory of the KMD that the firmware needs while it runs one render. */
struct agx_win32_scene {
   APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
   APPLE_AGX_G4_PRIVATE_LEASE lease; /* never SceneId 0 */
};

struct agx_win32_backend {
   int (*open)(struct agx_win32_device **device, struct agx_win32_info *info);
   void (*close)(struct agx_win32_device *device);

   /* A resident, CPU-visible, zeroed allocation. */
   int (*alloc)(struct agx_win32_device *device, uint64_t size,
                struct agx_win32_alloc **alloc);
   int (*free)(struct agx_win32_device *device, struct agx_win32_alloc *alloc);
   /* The same address until free. */
   int (*cpu_map)(struct agx_win32_device *device,
                  struct agx_win32_alloc *alloc, void **address);

   /* EBUSY: another device of this process has the address space. */
   int (*reserve)(struct agx_win32_device *device);
   int (*release)(struct agx_win32_device *device);
   /* Return when the page tables are written. map replaces older mappings. */
   int (*map)(struct agx_win32_device *device, struct agx_win32_alloc *alloc,
              uint64_t va, uint64_t offset, uint64_t size, bool write,
              bool execute);
   int (*unmap)(struct agx_win32_device *device, uint64_t va, uint64_t size);

   /* The one fence of the device, from the first queue until queue_close. Its
    * value only grows and starts at 0. With info.submit also the context. */
   int (*queue_open)(struct agx_win32_device *device);
   /* Waits a limited time for the jobs. Before release. */
   void (*queue_close)(struct agx_win32_device *device);
   /* Are the extents of the job in the page tables the GPU walks? Before the
    * two calls below; ENOMEM when they are not. */
   int (*prove)(struct agx_win32_device *device, const struct agx_win32_job *job);
   /* ENOMEM, EBUSY: possible again when older scenes are given back. */
   int (*scene_acquire)(struct agx_win32_device *device,
                        const APPLE_AGX_G4_NATIVE_RENDER *render,
                        struct agx_win32_scene *scene);
   /* Only after the job that used it, or without one. 0 or EIO. */
   int (*scene_release)(struct agx_win32_device *device,
                        const APPLE_AGX_G4_PRIVATE_LEASE *lease);
   /* Jobs run in the order of the calls; *value is what the fence has after
    * this one. EIO: the job may run. Every other error: it was not submitted. */
   int (*submit)(struct agx_win32_device *device, const struct agx_win32_job *job,
                 uint64_t *value);
   /* Blocks until the fence has the value. EIO also when that takes longer than
    * any job may run. */
   int (*fence_finish)(struct agx_win32_device *device, uint64_t value);
   /* May be called at any time, on any thread; 0 without a queue. */
   int (*fence_done)(struct agx_win32_device *device, uint64_t *value);
   /* Sets the event (a HANDLE) once the fence has the value; does not block. */
   int (*fence_wait)(struct agx_win32_device *device, uint64_t value, void *event);
   /* From the CPU. Only tests do this. */
   int (*fence_signal)(struct agx_win32_device *device, uint64_t value);
   /* EIO when Windows has stopped the device. */
   int (*check)(struct agx_win32_device *device);
};

extern const struct agx_win32_backend agx_win32_backend_stub;
extern const struct agx_win32_backend agx_win32_backend_wddm;

/* For tests: the fence functions of a live token. */
int agx_win32_fence_signal(int fd, uint64_t value);

/* The backend AGX_VK_DEVICE names ("stub" or "wddm"), or NULL. */
const struct agx_win32_backend *agx_win32_backend_select(void);

/* AGX_VK_SUBMIT: "compute" lets compute jobs leave this layer, "render" also
 * renders. "check" does the same except for the last call: the job is judged and
 * then refused. */
enum agx_win32_submit_mode {
   AGX_WIN32_SUBMIT_NONE,
   AGX_WIN32_SUBMIT_CHECK,
   AGX_WIN32_SUBMIT_COMPUTE,
   AGX_WIN32_SUBMIT_RENDER,
};
enum agx_win32_submit_mode agx_win32_backend_submit_mode(void);
/* AGX_VK_INSPECT=1: every job goes through agx_win32_inspect.h first. */
bool agx_win32_backend_inspects(void);
/* The only sign that a check came to its end: the bench script looks for it. */
#define AGX_WIN32_CHECKED "the KMD would run this job, AGX_VK_SUBMIT=check does not send it"

#endif
