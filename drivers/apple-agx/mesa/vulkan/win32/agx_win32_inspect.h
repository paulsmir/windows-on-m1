/* A look at a job before Windows sees it: its command stream, the state and code
 * addresses of each launch or draw, and the texture and sampler states that the
 * preshaders load. In EXP3322 a preshader loaded a texture state from an offset
 * in a register that nothing had written, and the GPU never ended that job. The
 * parser of the KMD does not read the stream, so it cannot find this.
 *
 * A diagnostic: it reads every stream and disassembles every preshader. */
#ifndef AGX_WIN32_INSPECT_H
#define AGX_WIN32_INSPECT_H

#include "agx_win32_vm.h"

struct drm_asahi_cmd_render;

struct agx_win32_inspector {
   const struct agx_win32_vm *vm;
   /* The CPU's view of the start of a BO, NULL when there is none. */
   const void *(*view)(void *context, uint32_t bo);
   void *context;
   /* No earlier job can still write what this one reads. Else an address or a
    * word that makes no sense may be one that is not written yet. */
   bool settled;
};

/* 0; EINVAL for a job that could hang the GPU; EAGAIN when a part could not be
 * judged and the rest is sound. One line on stderr for the last two. Streams
 * that the GPU writes itself (a link with a return) cannot be judged, nor an
 * offset in a register that the preshader has: its value is known to the GPU
 * alone, and that is not worth a line. */
int agx_win32_inspect_compute(const struct agx_win32_inspector *inspector, uint64_t stream);
int agx_win32_inspect_render(const struct agx_win32_inspector *inspector,
                             const struct drm_asahi_cmd_render *render);

#endif
