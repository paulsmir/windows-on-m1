/* A look at a compute job before Windows sees it: its command stream, the state
 * and code addresses of each launch, and the texture and sampler states that the
 * preshaders load. In EXP3322 a preshader loaded a texture state from an offset
 * in a register that nothing had written. The GPU never ended that job and the
 * KMD could not reset it. The parser of the KMD does not read the stream, so it
 * cannot find this. */
#ifndef AGX_WIN32_INSPECT_H
#define AGX_WIN32_INSPECT_H

#include "agx_win32_vm.h"

/* The CPU's view of the start of a BO, NULL when there is none. */
typedef const void *(*agx_win32_cpu_view)(void *context, uint32_t bo);

/* 0, or EINVAL with one line on stderr. Streams that the GPU writes itself (a
 * link with a return) are not followed. An offset in a register is compared with
 * the number of registers only: its value is known to the GPU alone. */
int agx_win32_inspect_compute(const struct agx_win32_vm *vm, agx_win32_cpu_view view,
                              void *context, uint64_t stream);

#endif
