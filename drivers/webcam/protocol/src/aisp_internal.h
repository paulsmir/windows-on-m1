#ifndef AISP_INTERNAL_H
#define AISP_INTERNAL_H

#include "aisp_types.h"

/* Little-endian field access; static inline so that single files of the
 * shared layer (aisp_icfg.c, aisp_fwabi.c) build alone in platform firmware. */
static inline void aisp_put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static inline void aisp_put64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static inline uint32_t aisp_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t aisp_get64(const uint8_t *p)
{
    return (uint64_t)aisp_get32(p) | ((uint64_t)aisp_get32(p + 4) << 32);
}

#endif
