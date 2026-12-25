/* Forced into every unit of the Windows Vulkan build (build-honeykrisp.ps1),
 * after the shared uatomic_clang_compat.h. */
#ifndef AGX_WIN32_COMPAT_H
#define AGX_WIN32_COMPAT_H

/* clang-cl implements the attribute, but Mesa's configure asks for it with the
 * MSVC spelling rules and does not find it. The CPU/GPU shared structs of
 * libagx and poly depend on it; their static asserts check the result. */
#define HAVE_FUNC_ATTRIBUTE_PACKED 1

#ifndef __ASSEMBLER__
#include <malloc.h> /* alloca */
#include <stddef.h>
typedef ptrdiff_t ssize_t;
/* glibc's sys/types.h name, used by headers shared with OpenCL C */
typedef unsigned int uint;
#endif

#endif
