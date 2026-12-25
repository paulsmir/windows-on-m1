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

#define AGX_WIN32_PAGE 0x4000u

struct agx_win32_device;
struct agx_win32_alloc;

struct agx_win32_info {
   uint32_t cores_per_cluster, core_mask;
   bool soft_faults;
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
   AGX_WIN32_VA_COUNT,
};
extern const struct agx_win32_va_range agx_win32_va_ranges[AGX_WIN32_VA_COUNT];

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

   /* The one fence of the device, from the first queue until close. Its value
    * only grows and starts at 0. */
   int (*queue_open)(struct agx_win32_device *device);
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

#endif
