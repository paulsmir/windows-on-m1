/* The libdrm entry points Honeykrisp and libasahi call, for Windows.
 * Types and the "no DRM device" stubs come from Mesa's util/libdrm.h; the
 * calls below go to the kernel layer (agx_win32_kernel.h). */
#ifndef AGX_WIN32_XF86DRM_H
#define AGX_WIN32_XF86DRM_H

#include "util/libdrm.h"
#include "drm-uapi/drm.h"
#include "agx_win32_kernel.h"

/* drm.h spells these with the POSIX open() flags */
#undef DRM_CLOEXEC
#undef DRM_RDWR
#define DRM_CLOEXEC 0
#define DRM_RDWR 0

#define drmIoctl                 agx_win32_ioctl
#define drmPrimeFDToHandle       agx_win32_prime_fd_to_handle
#define drmPrimeHandleToFD       agx_win32_prime_handle_to_fd
#define drmSyncobjCreate         agx_win32_syncobj_create
#define drmSyncobjDestroy        agx_win32_syncobj_destroy
#define drmSyncobjTransfer       agx_win32_syncobj_transfer
#define drmSyncobjTimelineSignal agx_win32_syncobj_timeline_signal
#define drmSyncobjTimelineWait   agx_win32_syncobj_timeline_wait
#define drmSyncobjExportSyncFile agx_win32_syncobj_export_sync_file

#endif
