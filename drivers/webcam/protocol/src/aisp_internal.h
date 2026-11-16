#ifndef AISP_INTERNAL_H
#define AISP_INTERNAL_H

#include "aisp_types.h"

void aisp_put32(uint8_t *p, uint32_t v);
void aisp_put64(uint8_t *p, uint64_t v);
uint32_t aisp_get32(const uint8_t *p);
uint64_t aisp_get64(const uint8_t *p);

#endif
