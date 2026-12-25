/* SPDX-License-Identifier: MIT
 * EXP3286: small shader programs share a 64 KiB buffer (agx_win32_asahi_bo.c).
 *
 * Every program had a buffer of its own: 64 KiB for a median of 0.8 KiB, and
 * ~0.5 ms to allocate, map and make resident, 1,309 times in one game start.
 *
 * - The open buffer takes programs only until the next submission of the
 *   screen. A buffer the GPU may be using is never written again: no upload
 *   waits for a fence and no instruction cache holds old code of it.
 * - The buffer is made as before (executable, in the USC window). A program
 *   holds one reference to it, and so does every batch that uses the program:
 *   it is released with the last of them.
 * - Programs start at 128 bytes, the alignment inside a program
 *   (agx_compile.c AGX_CODE_ALIGN) and of Asahi's own program pool.
 * - A program above AGX_WIN32_SHADER_PACK_MAX keeps its own buffer and with
 *   it its 64 KiB alignment: the long kernels do not move.
 * - Only for a front end that serialises all use of the screen
 *   (ShaderPackSerial: D3D12, under its owner lock). OpenGL contexts of
 *   several threads share one screen; there one thread could submit the
 *   buffer while another still writes its program into it, and no lock inside
 *   the placement prevents that: each program keeps its own buffer.
 * APPLE_AGX_SHADER_PACK=0 gives every program its own buffer. */
#ifndef AGX_WIN32_SHADER_CODE_H
#define AGX_WIN32_SHADER_CODE_H

#include <stddef.h>

#define AGX_WIN32_SHADER_PACK_BYTES 65536u
#define AGX_WIN32_SHADER_PACK_MAX 8192u
#define AGX_WIN32_SHADER_PACK_ALIGN 128u

struct agx_bo;
struct agx_device;

/* An executable buffer with room for `bytes` at *offset, one reference for
 * the caller, or NULL as agx_bo_create. */
struct agx_bo *AgxWin32AsahiShaderCode(struct agx_device *, size_t bytes,
                                       const char *label, unsigned *offset);

#endif
