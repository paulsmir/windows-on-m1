/* The mmap subset libasahi uses on BO handles; see agx_win32_kernel.h. */
#ifndef AGX_WIN32_SYS_MMAN_H
#define AGX_WIN32_SYS_MMAN_H

#include <stddef.h>
#include <stdint.h>

#define PROT_NONE     0x0
#define PROT_READ     0x1
#define PROT_WRITE    0x2
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED    ((void *)(intptr_t)-1)

#ifdef __cplusplus
extern "C" {
#endif
void *agx_win32_mmap(void *addr, size_t size, int prot, int flags, int fd,
                     uint64_t offset);
int agx_win32_munmap(void *addr, size_t size);
#ifdef __cplusplus
}
#endif

#define mmap   agx_win32_mmap
#define munmap agx_win32_munmap

#endif
