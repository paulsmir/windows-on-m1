/* DART formats (m1n1 src/dart.c dart_t8020 / dart_t6000 / dart_t8110).  The
 * only place that names a DART generation; SoC tables point here. */
#include "apple_isp.h"

#include <stddef.h>

#define SP_END_ALL (0xfffull << 40) /* DART_PTE_SP_END = 0xfff, SP_START = 0 */

static const struct aisp_dart_format formats[] = {
    { /* t8020 */
        .gen = AISP_DART_GEN1,
        .pte_flags = SP_END_ALL | 0x2 /* DISABLE_SP */ | AISP_DART_PTE_VALID,
        .offset_mask = 0x000000ffffffc000ull, .offset_lsb = 14, /* GENMASK(39, 14) */
        .tcr_off = 0x100, .tcr_enable = 0x80,
        .ttbr_off = 0x200, .ttbr_valid = 0x80000000u, .ttbr_addr_mask = 0x7fffffffu,
        .ttbr_addr_lsb = 0, .ttbr_shift = 12, .ttbr_count = 4,
        .lock_reg = 0x60, .lock_bit = 0x8000,
        .streams_reg = 0xfc,
        .inval_select_reg = 0x34, .inval_cmd_reg = 0x20, .inval_cmd = 0x100000, .inval_busy = 0x4,
    },
    { /* t6000 */
        .gen = AISP_DART_GEN1_WIDE,
        .pte_flags = SP_END_ALL | AISP_DART_PTE_VALID,
        .offset_mask = 0x000000fffffffc00ull, .offset_lsb = 10, /* GENMASK(39, 10) */
        .tcr_off = 0x100, .tcr_enable = 0x80,
        .ttbr_off = 0x200, .ttbr_valid = 0x80000000u, .ttbr_addr_mask = 0x7fffffffu,
        .ttbr_addr_lsb = 0, .ttbr_shift = 12, .ttbr_count = 4,
        .lock_reg = 0x60, .lock_bit = 0x8000,
        .streams_reg = 0xfc,
        .inval_select_reg = 0x34, .inval_cmd_reg = 0x20, .inval_cmd = 0x100000, .inval_busy = 0x4,
    },
    { /* t8110 */
        .gen = AISP_DART_GEN2,
        .pte_flags = SP_END_ALL | AISP_DART_PTE_VALID,
        .offset_mask = 0x000000fffffffc00ull, .offset_lsb = 10,
        .tcr_off = 0x1000, .tcr_enable = 0x1,
        .ttbr_off = 0x1400, .ttbr_valid = 0x1, .ttbr_addr_mask = 0x3ffffffcu, /* GENMASK(29, 2) */
        .ttbr_addr_lsb = 2, .ttbr_shift = 14, .ttbr_count = 1,
        .lock_reg = 0x200, .lock_bit = 0x1,
        .streams_reg = 0xc00,
        .inval_select_reg = 0, .inval_cmd_reg = 0x80, .inval_cmd = 0x100, /* OP_FLUSH_SID */
        .inval_busy = 0x80000000u,
    },
};

const struct aisp_dart_format *aisp_dart_format(enum aisp_dart_gen gen)
{
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
        if (formats[i].gen == gen)
            return &formats[i];
    return NULL;
}
