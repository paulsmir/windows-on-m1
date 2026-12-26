/* SPDX-License-Identifier: MIT */
/*
 * EDID reader: identity, size, colour and audio of a monitor, plus its timings
 * for cross-checking.  The DCP's own list decides which modes exist (it knows
 * the link); the EDID decides what Windows is told about the monitor.
 *
 * Field layout: VESA E-EDID 1.4 and CTA-861.  Other extension blocks
 * (DisplayID among them) are counted, not read.
 */
#ifndef DCP_EDID_H
#define DCP_EDID_H

#include "dcp_base.h"

#define DCP_EDID_BLOCK 128u
#define DCP_EDID_MAX_DETAILED 16u
#define DCP_EDID_MAX_SIMPLE 40u
#define DCP_EDID_MAX_VICS 64u
#define DCP_EDID_MAX_AUDIO 16u

typedef struct DCP_EDID_DETAILED {
  uint32_t PixelClock; /* Hz */
  uint16_t HActive, HBlank, HFront, HSync;
  uint16_t VActive, VBlank, VFront, VSync;
  bool Interlaced;
  bool HPositive; /* meaningful for digital separate sync only */
  bool VPositive;
} DCP_EDID_DETAILED;

/* From the established and standard timing codes. */
typedef struct DCP_EDID_SIMPLE {
  uint16_t Width;
  uint16_t Height;
  uint16_t Rate; /* Hz, nominal */
} DCP_EDID_SIMPLE;

typedef struct DCP_EDID_AUDIO {
  uint8_t Format; /* CTA-861 code, 1 = linear PCM */
  uint8_t Channels;
  uint8_t Rates;  /* bit 0 = 32 kHz ... bit 6 = 192 kHz */
  uint8_t Detail; /* PCM: bit 0 = 16, 1 = 20, 2 = 24 bit */
} DCP_EDID_AUDIO;

typedef struct DCP_EDID {
  char Manufacturer[4];
  uint16_t Product;
  uint32_t Serial;
  uint8_t Week;
  uint16_t Year;
  uint8_t Version;
  uint8_t Revision;
  bool Digital;
  uint8_t Depth; /* bits per colour, 0 = not stated */
  uint8_t WidthCm;
  uint8_t HeightCm;
  uint16_t Gamma100; /* 220 = 2.2, 0 = not stated */
  uint16_t Chroma[8]; /* red, green, blue, white: x, y in 1/1024 */
  char Name[14];
  uint8_t MinVertical, MaxVertical; /* Hz, 0 = no range descriptor */
  uint32_t MaxPixelClock;           /* Hz */

  uint32_t DetailedCount; /* [0] is the preferred timing */
  DCP_EDID_DETAILED Detailed[DCP_EDID_MAX_DETAILED];
  uint32_t SimpleCount;
  DCP_EDID_SIMPLE Simple[DCP_EDID_MAX_SIMPLE];

  bool HasCta;
  bool BasicAudio;
  uint32_t VicCount;
  uint8_t Vics[DCP_EDID_MAX_VICS];
  uint32_t AudioCount;
  DCP_EDID_AUDIO Audio[DCP_EDID_MAX_AUDIO];
  uint8_t Speakers;
  bool HasHdr;
  uint8_t HdrCurves; /* bit 0 SDR, 1 HDR gamma, 2 PQ, 3 HLG */
  uint16_t Colorimetry;

  uint32_t BadExtensions;     /* wrong checksum or damaged: ignored */
  uint32_t UnknownExtensions; /* type not read here */
  bool Truncated;             /* fewer blocks than announced, or list full */
} DCP_EDID;

/* DcpInvalid only if the base block is unusable. */
DCP_STATUS DcpParseEdid(const uint8_t *data, size_t size, DCP_EDID *edid);

/* Vertical rate of a detailed timing, 16.16 Hz.  0 if it is malformed. */
uint32_t DcpEdidRate(const DCP_EDID_DETAILED *timing);

#endif
