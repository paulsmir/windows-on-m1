/* SPDX-License-Identifier: MIT */
/*
 * What the DCP says about a connected display: the "TimingElements" and
 * "DisplayAttributes" properties, and the list of modes offered to the OS.
 *
 * Property names and meaning: Asahi Linux drivers/gpu/drm/apple/parser.c
 * (GPL-2.0-only OR MIT), checked against the same properties of a real
 * monitor as published by macOS.
 */
#ifndef DCP_MODES_H
#define DCP_MODES_H

#include "dcp_base.h"

#define DCP_MAX_COLORS 24u

#define DCP_ENCODING_RGB 0u
#define DCP_ENCODING_YUV420 1u
#define DCP_ENCODING_YUV444 2u
#define DCP_ENCODING_YUV422 3u

#define DCP_EOTF_SDR 0u
#define DCP_EOTF_PQ 2u

typedef struct DCP_COLOR {
  uint32_t Id;
  uint32_t Score;
  uint8_t Depth;
  uint8_t Encoding;
  uint8_t Eotf;
  uint8_t Colorimetry;
  uint8_t Range;
} DCP_COLOR;

typedef struct DCP_AXIS {
  uint32_t Active;
  uint32_t Total;
  uint32_t FrontPorch;
  uint32_t SyncWidth;
  bool SyncPositive;
} DCP_AXIS;

typedef struct DCP_TIMING {
  uint32_t Id;
  uint64_t Score;
  DCP_AXIS H;
  DCP_AXIS V;
  uint32_t Rate;    /* vertical, 16.16 Hz */
  uint32_t MinRate; /* variable refresh range, 16.16 Hz, or 0 */
  uint32_t MaxRate;
  bool Preferred;
  bool Interlaced;
  bool ColorsTruncated;
  uint32_t ColorCount;
  DCP_COLOR Colors[DCP_MAX_COLORS]; /* usable ones only */
} DCP_TIMING;

typedef struct DCP_TIMING_COUNTS {
  uint32_t Total;
  uint32_t Virtual;    /* scaler modes of the DCP, not signals */
  uint32_t Incomplete; /* a needed field is missing or out of range */
  uint32_t Dropped;    /* no space in the caller's array */
} DCP_TIMING_COUNTS;

/*
 * Reads a TimingElements property.  One bad element never costs the others;
 * only a broken frame of the whole property returns DcpInvalid.
 */
DCP_STATUS DcpParseTimings(const uint8_t *blob, size_t size, DCP_TIMING *list,
                           uint32_t capacity, uint32_t *count,
                           DCP_TIMING_COUNTS *counts);

typedef struct DCP_ATTRIBUTES {
  uint32_t WidthCm;
  uint32_t HeightCm;
  uint32_t NativeWidth;
  uint32_t NativeHeight;
} DCP_ATTRIBUTES;

/* Properties of an EPIC service: the same serialization. */
#define DCP_SERVICE_NAME 48u
typedef struct DCP_SERVICE_INFO {
  char Name[DCP_SERVICE_NAME];
  char Class[DCP_SERVICE_NAME];
  uint32_t Unit;
} DCP_SERVICE_INFO;

/* DcpInvalid if one of the three is missing or too long. */
DCP_STATUS DcpParseService(const uint8_t *blob, size_t size,
                           DCP_SERVICE_INFO *info);

/* Missing fields are 0. */
DCP_STATUS DcpParseAttributes(const uint8_t *blob, size_t size,
                              DCP_ATTRIBUTES *attributes);

uint64_t DcpPixelClock(const DCP_TIMING *timing); /* Hz */

/* Best colour mode with this depth and transfer curve: RGB, then 4:4:4, then
 * 4:2:2, then 4:2:0.  Inside a group the score decides, then full range
 * before limited: real monitors list both with one score.  NULL if none. */
const DCP_COLOR *DcpFindColor(const DCP_TIMING *timing, uint8_t depth,
                              uint8_t eotf);

/* Limits of the pipe and of the link, from the platform table and DPTX. */
typedef struct DCP_LIMITS {
  uint32_t MaxWidth;
  uint32_t MaxHeight;
  uint64_t MaxPixelClock;
  uint64_t MaxLinkBits; /* payload bits per second, 0 = not checked */
} DCP_LIMITS;

typedef struct DCP_MODE_LIST {
  uint32_t Count;
  uint32_t Preferred;   /* index into Index[], valid if Count > 0 */
  uint32_t OverLimit;   /* left out because of the limits */
  uint32_t NoColor;     /* left out: no 8 bit SDR colour mode */
  uint32_t Interlaced;  /* left out */
  uint32_t Duplicate;   /* left out: same size and rate, lower score */
} DCP_MODE_LIST;

/*
 * Chooses the modes to offer and sorts them: large before small, fast before
 * slow.  index has room for count entries and receives positions in timings.
 */
void DcpBuildModeList(const DCP_TIMING *timings, uint32_t count,
                      const DCP_LIMITS *limits, uint32_t *index,
                      DCP_MODE_LIST *list);

#endif
