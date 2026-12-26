/* SPDX-License-Identifier: MIT */
/*
 * Fixed-width integers for kernel-mode builds.  The compiler's own stdint.h
 * includes vcruntime.h, which contradicts the C runtime headers of the kernel
 * kit, and the kit has no stdint.h.  Only the Windows project sees this folder.
 */
#ifndef APPLE_TYPEC_CRT_STDINT_H
#define APPLE_TYPEC_CRT_STDINT_H

#include <crtdefs.h> /* uintptr_t, size_t */

typedef signed char int8_t;
typedef short int16_t;
typedef int int32_t;
typedef __int64 int64_t;
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned __int64 uint64_t;

#define UINT8_MAX 0xffu
#define UINT16_MAX 0xffffu
#define UINT32_MAX 0xffffffffu
#define UINT64_MAX 0xffffffffffffffffui64
#define INT32_MAX 0x7fffffff
#define UINT64_C(x) x##ui64

#endif
