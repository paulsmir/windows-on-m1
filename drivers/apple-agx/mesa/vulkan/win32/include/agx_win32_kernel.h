/* Kernel layer of the Windows Vulkan driver.
 *
 * Honeykrisp and libasahi talk to the GPU through the Asahi DRM UAPI
 * (include/drm-uapi/asahi_drm.h). On Windows that UAPI ends here, in user
 * mode: agx_win32_kernel.c checks the calls and gives them to a backend, which
 * the environment variable AGX_VK_DEVICE selects:
 *   stub   no GPU: host memory for BOs;
 *   wddm   BOs and GPU mappings of the AppleAgx adapter, over D3DKMT.
 * Without the variable there is no device. AGX_VK_SUBMIT=compute lets compute
 * commands through: with wddm to the GPU, with stub to the checks of the KMD
 * only. AGX_VK_SUBMIT=render lets renders through too. AGX_VK_SUBMIT=check
 * stops before the last step, and fails. Every other submission fails.
 * File descriptors are tokens of this layer, never CRT descriptors. */
#ifndef AGX_WIN32_KERNEL_H
#define AGX_WIN32_KERNEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The 4 GiB window the KMD executes shaders in. Its last 32 MiB belong to the
 * KMD (APPLE_AGX_G4_PRIVATE_VA_BYTES), and offset 0 means "no program". */
#define AGX_WIN32_USC_BASE        0x1100000000ull
#define AGX_WIN32_USC_PRIVATE_TOP 0x02000000ull
#define AGX_WIN32_USC_FIRST       0x10000ull

/* One difference from the UAPI. A render needs DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS
 * right before it: every colour target, then depth, then a separate stencil
 * buffer, each as the whole image plane, or one writable page when there is
 * nothing. In drm_asahi_attachment, `flags` is the bytes of a pixel of a colour
 * target and 0 for the others. The KMD wants to know that of the first one. */

struct util_sync_provider;

/* A device token, or -1 when there is no adapter this driver can use. */
int agx_win32_open(void);
void agx_win32_close(int fd);

/* 0, or -1 with errno set, as ioctl(). */
int agx_win32_ioctl(int fd, unsigned long cmd, void *arg);

/* An earlier call or the GPU failed with an unknown result. */
bool agx_win32_lost(int fd);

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
