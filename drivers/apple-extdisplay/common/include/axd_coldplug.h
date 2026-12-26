/* SPDX-License-Identifier: MIT */
/*
 * S1p-a (BROKER_EXT_ABI.md 8.2): the connector block of an external
 * instance filled once from the m1n1 boot-time cold-plug record
 * (struct tbx_coldplug_result, m1n1 src/tbx_coldplug.h v2), before any
 * alt-mode policy exists.  The block then says: connected, the trained
 * link, one mode (the one the cold plug set), preferred and active, no
 * hot-plug, no EDID.
 */
#ifndef AXD_COLDPLUG_H
#define AXD_COLDPLUG_H

#include <stdbool.h>
#include <stdint.h>

#include "axd_extconn.h"

/* The record fields this needs (names as in tbx_coldplug_result). */
typedef struct AXD_COLDPLUG_VIEW {
  uint32_t Stage;      /* 13 = DONE */
  uint32_t Port;
  uint32_t Pin;        /* ASCII 'C', 'D', 'E' */
  uint32_t Lanes;
  uint32_t RateMbps;   /* per lane: 1620, 2700, 5400, 8100 */
  int32_t TimingIndex; /* index in the coprocessor's timing list */
  uint32_t Width, Height;
  uint32_t Fps16_16;
  uint32_t ColourBpp;  /* DCP colour-mode bpp (wire = bpp * 3 / 4) */
} AXD_COLDPLUG_VIEW;

#define AXD_COLDPLUG_STAGE_DONE 13u

/* DPCD LINK_BW_SET code of a per-lane rate; 0 when unknown. */
uint32_t AxdColdplugRateCode(uint32_t rateMbps);

/* Refresh in mHz from the coprocessor's 16.16 Hz value, rounded. */
uint32_t AxdColdplugRefreshMilliHz(uint32_t fps16_16);

/* Fill hot-pluggable instance <c> (AxdExtConnInit done) from the record:
 * LinkPending, LinkUp with one preferred mode, ActiveMode 0 settled.
 * False (c unchanged) unless the record reached DONE with a valid mode. */
bool AxdExtConnFromColdplug(AXD_EXTCONN *c, const AXD_COLDPLUG_VIEW *v);

#endif
