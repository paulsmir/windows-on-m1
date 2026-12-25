/* The DRM syncobjs of one device token.
 *
 * The GPU has one fence: a monitored fence that counts the submissions of the
 * token's one context, in order. A sync object is a list of points, and a
 * point is either reached or waits for a value of that fence. So a transfer or
 * a wait never needs another kernel object, and a binary object can be reset,
 * which a monitored fence cannot. */
#ifndef AGX_WIN32_SYNC_H
#define AGX_WIN32_SYNC_H

#include <stdbool.h>
#include <stdint.h>

struct agx_win32_backend;
struct agx_win32_device;
struct agx_win32_syncs;

struct agx_win32_syncs *
agx_win32_syncs_create(const struct agx_win32_backend *backend,
                       struct agx_win32_device *device);
void agx_win32_syncs_destroy(struct agx_win32_syncs *syncs);

/* A stopped device: its outcome is unknown, so every wait ends with EIO. */
void agx_win32_syncs_stop(struct agx_win32_syncs *syncs);
bool agx_win32_syncs_stopped(struct agx_win32_syncs *syncs);

/* Point 0 is the state of a binary object. Both return 0 or an errno.
 * submitted: EINVAL when nothing will ever signal the point yet.
 * attach: the point is reached when the GPU fence has the value. */
int agx_win32_syncs_submitted(struct agx_win32_syncs *syncs, uint32_t handle,
                              uint64_t point);
/* EINVAL unless the next attach of the point can succeed. */
int agx_win32_syncs_attachable(struct agx_win32_syncs *syncs, uint32_t handle,
                               uint64_t point);
int agx_win32_syncs_attach(struct agx_win32_syncs *syncs, uint32_t handle,
                           uint64_t point, uint64_t value);

/* Of a live token, or NULL (agx_win32_kernel.c). */
struct agx_win32_syncs *agx_win32_syncs_get(int fd);

#endif
