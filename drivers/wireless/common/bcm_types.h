/* SPDX-License-Identifier: MIT */
/* Fixed-width integer types for the OS-independent wireless code: <stdint.h> on hosts,
 * explicit typedefs in WDK kernel mode (the VC runtime stdint.h does not build under
 * /kernel). */
#ifndef BCM_TYPES_H
#define BCM_TYPES_H

#include <stddef.h>
#if defined(_KERNEL_MODE)
typedef unsigned __int8 uint8_t;
typedef unsigned __int16 uint16_t;
typedef unsigned __int32 uint32_t;
typedef unsigned __int64 uint64_t;
typedef __int8 int8_t;
typedef __int16 int16_t;
typedef __int32 int32_t;
typedef __int64 int64_t;
#else
#include <stdint.h>
#endif

#endif
