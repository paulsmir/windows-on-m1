/* Kernel layer of the Windows Vulkan driver.
 *
 * Honeykrisp and libasahi talk to the GPU through the Asahi DRM UAPI
 * (include/drm-uapi/asahi_drm.h). On Windows that UAPI ends here, in user
 * mode. Two implementations are planned behind this one interface:
 *   agx_win32_kernel_stub.c  no GPU: host memory for BOs, host fences,
 *                            submission always fails;
 *   a WDDM one               D3DKMT thunks and the AppleAgx KMD envelopes
 *                            (not written yet).
 * File descriptors are tokens of this layer, never CRT descriptors. */
#ifndef AGX_WIN32_KERNEL_H
#define AGX_WIN32_KERNEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct util_sync_provider;

/* A device token, or -1 when there is no adapter this driver can use. */
int agx_win32_open(void);
void agx_win32_close(int fd);

/* 0, or -1 with errno set, as ioctl(). */
int agx_win32_ioctl(int fd, unsigned long cmd, void *arg);

int agx_win32_prime_fd_to_handle(int fd, int prime_fd, uint32_t *handle);
int agx_win32_prime_handle_to_fd(int fd, uint32_t handle, uint32_t flags,
                                 int *prime_fd);

int agx_win32_syncobj_create(int fd, uint32_t flags, uint32_t *handle);
int agx_win32_syncobj_destroy(int fd, uint32_t handle);
int agx_win32_syncobj_transfer(int fd, uint32_t dst, uint64_t dst_point,
                               uint32_t src, uint64_t src_point,
                               uint32_t flags);
int agx_win32_syncobj_timeline_signal(int fd, const uint32_t *handles,
                                      uint64_t *points, uint32_t count);
int agx_win32_syncobj_timeline_wait(int fd, uint32_t *handles,
                                    uint64_t *points, unsigned count,
                                    int64_t timeout_nsec, unsigned flags,
                                    uint32_t *first_signaled);
int agx_win32_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_fd);
struct util_sync_provider *agx_win32_sync_provider(int fd);

/* Hash of the loaded driver module's code, in place of the ELF build-id.
 * False when the module headers cannot be read. */
bool agx_win32_module_identity(uint8_t identity[32]);

#ifdef __cplusplus
}
#endif

#endif
