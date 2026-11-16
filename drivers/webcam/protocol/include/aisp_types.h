/* Fixed-width types for the shared ISP layer.  The WDK kernel CRT has no
 * <stdint.h>/<stdbool.h>; the host build uses the standard headers. */
#ifndef AISP_TYPES_H
#define AISP_TYPES_H

#include <stddef.h>

#if defined(_KERNEL_MODE)
typedef unsigned __int8 uint8_t;
typedef unsigned __int16 uint16_t;
typedef unsigned __int32 uint32_t;
typedef unsigned __int64 uint64_t;
typedef __int32 int32_t;
typedef __int64 int64_t;
#ifndef __cplusplus
#define bool _Bool
#define true 1
#define false 0
#endif
#else
#include <stdbool.h>
#include <stdint.h>
#endif

#endif
