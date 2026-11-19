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
        .error_reg = 0x40, .error_addr_lo = 0x50, .error_addr_hi = 0x54, .error_flag = 0x80000000u,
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
        .error_reg = 0x40, .error_addr_lo = 0x50, .error_addr_hi = 0x54, .error_flag = 0x80000000u,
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
        .error_reg = 0x100, .error_addr_lo = 0x170, .error_addr_hi = 0x174, .error_flag = 0x80000000u,
    },
};

const struct aisp_dart_format *aisp_dart_format(enum aisp_dart_gen gen)
{
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
        if (formats[i].gen == gen)
            return &formats[i];
    return NULL;
}

uint32_t aisp_dart_service_errors(const struct aisp_dart_format *f, uint32_t n,
                                  uint32_t (*rd)(void *ctx, uint32_t inst, uint32_t off),
                                  void (*wr)(void *ctx, uint32_t inst, uint32_t off, uint32_t v), void *ctx,
                                  struct aisp_dart_fault *first)
{
    uint32_t faults = 0;
    if (!f || !rd || !wr || n > AISP_DART_MAX_INSTANCES || f->error_reg == 0)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t err = rd(ctx, i, f->error_reg);
        if (!(err & f->error_flag))
            continue;
        if (first && first->error == 0) {
            first->instance = i;
            first->error = err;
            first->addr_lo = rd(ctx, i, f->error_addr_lo);
            first->addr_hi = rd(ctx, i, f->error_addr_hi);
        }
        wr(ctx, i, f->error_reg, err);
        faults++;
    }
    return faults;
}

uint32_t aisp_dart_quiesce(const struct aisp_dart_format *f, uint32_t n,
                           uint32_t (*rd)(void *ctx, uint32_t inst, uint32_t off),
                           void (*wr)(void *ctx, uint32_t inst, uint32_t off, uint32_t v), void *ctx)
{
    uint32_t held = 0;
    if (!f || !rd || !wr || n > AISP_DART_MAX_INSTANCES || f->error_reg == 0)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        if (rd(ctx, i, f->error_reg) != 0)
            held++;
        wr(ctx, i, f->error_reg, 0xffffffffu);
    }
    return held;
}

void aisp_storm_init(struct aisp_storm *g)
{
    if (g) {
        g->window_us = 0;
        g->trip_us = 0;
        g->count = 0;
        g->tripped = false;
    }
}

bool aisp_storm_note(struct aisp_storm *g, uint64_t now_us, bool productive)
{
    if (!g || g->tripped || productive)
        return false;
    if (g->count == 0 || now_us - g->window_us >= AISP_STORM_WINDOW_US) {
        g->window_us = now_us;
        g->count = 0;
    }
    if (++g->count <= AISP_STORM_LIMIT)
        return false;
    g->tripped = true;
    g->trip_us = now_us;
    return true;
}
