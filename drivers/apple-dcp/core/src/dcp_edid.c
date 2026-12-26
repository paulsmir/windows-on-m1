/* SPDX-License-Identifier: MIT */
#include "dcp_edid.h"

#include <string.h>

static bool ChecksumOk(const uint8_t *block) {
  unsigned sum = 0, i;

  for (i = 0; i < DCP_EDID_BLOCK; i++)
    sum += block[i];
  return (sum & 0xffu) == 0;
}

static void AddSimple(DCP_EDID *edid, unsigned width, unsigned height,
                      unsigned rate) {
  DCP_EDID_SIMPLE *slot;

  if (edid->SimpleCount == DCP_EDID_MAX_SIMPLE) {
    edid->Truncated = true;
    return;
  }
  slot = &edid->Simple[edid->SimpleCount++];
  slot->Width = (uint16_t)width;
  slot->Height = (uint16_t)height;
  slot->Rate = (uint16_t)rate;
}

static void AddStandard(DCP_EDID *edid, const uint8_t *code) {
  unsigned width, height;

  if ((code[0] == 1 && code[1] == 1) || code[0] == 0)
    return;
  width = (code[0] + 31u) * 8u;
  switch (code[1] >> 6) {
  case 0: /* 1:1 before EDID 1.3 */
    height = edid->Version == 1 && edid->Revision < 3 ? width : width * 10u / 16u;
    break;
  case 1:
    height = width * 3u / 4u;
    break;
  case 2:
    height = width * 4u / 5u;
    break;
  default:
    height = width * 9u / 16u;
    break;
  }
  AddSimple(edid, width, height, 60u + (code[1] & 63u));
}

static void AddDetailed(DCP_EDID *edid, const uint8_t *p) {
  DCP_EDID_DETAILED t;

  memset(&t, 0, sizeof(t));
  t.PixelClock = DcpGet16(p) * 10000u;
  t.HActive = (uint16_t)(p[2] | (p[4] & 0xf0u) << 4);
  t.HBlank = (uint16_t)(p[3] | (p[4] & 0x0fu) << 8);
  t.VActive = (uint16_t)(p[5] | (p[7] & 0xf0u) << 4);
  t.VBlank = (uint16_t)(p[6] | (p[7] & 0x0fu) << 8);
  t.HFront = (uint16_t)(p[8] | (p[11] & 0xc0u) << 2);
  t.HSync = (uint16_t)(p[9] | (p[11] & 0x30u) << 4);
  t.VFront = (uint16_t)(p[10] >> 4 | (p[11] & 0x0cu) << 2);
  t.VSync = (uint16_t)((p[10] & 0x0fu) | (p[11] & 0x03u) << 4);
  t.Interlaced = (p[17] & 0x80u) != 0;
  if ((p[17] & 0x18u) == 0x18u) {
    t.VPositive = (p[17] & 4u) != 0;
    t.HPositive = (p[17] & 2u) != 0;
  }
  if (t.HActive == 0 || t.VActive == 0 || t.HFront + t.HSync > t.HBlank ||
      t.VFront + t.VSync > t.VBlank)
    return;
  if (edid->DetailedCount == DCP_EDID_MAX_DETAILED) {
    edid->Truncated = true;
    return;
  }
  edid->Detailed[edid->DetailedCount++] = t;
}

static void ParseDescriptor(DCP_EDID *edid, const uint8_t *p) {
  unsigned i;

  if (p[0] != 0 || p[1] != 0) {
    AddDetailed(edid, p);
    return;
  }
  switch (p[3]) {
  case 0xfc:
    for (i = 0; i < 13 && p[5 + i] != 0x0a; i++)
      edid->Name[i] = p[5 + i] >= 0x20 && p[5 + i] < 0x7f ? (char)p[5 + i] : '?';
    while (i > 0 && edid->Name[i - 1] == ' ')
      i--;
    memset(edid->Name + i, 0, sizeof(edid->Name) - i);
    break;
  case 0xfd: {
    /* Byte 4 adds 255 to rates that do not fit into one byte. */
    unsigned low = p[5] + ((p[4] & 3u) == 3u ? 255u : 0u);
    unsigned high = p[6] + ((p[4] & 2u) ? 255u : 0u);

    if (low == 0 || high < low || high > 255u)
      break; /* above 255 Hz is not representable here: no range */
    edid->MinVertical = (uint8_t)low;
    edid->MaxVertical = (uint8_t)high;
    edid->MaxPixelClock = p[9] * 10000000u;
    break;
  }
  case 0xfa:
    for (i = 0; i < 6; i++)
      AddStandard(edid, p + 5 + 2 * i);
    break;
  default:
    break;
  }
}

static const DCP_EDID_SIMPLE Established[] = {
    {720, 400, 70},  {720, 400, 88},   {640, 480, 60},  {640, 480, 67},
    {640, 480, 72},  {640, 480, 75},   {800, 600, 56},  {800, 600, 60},
    {800, 600, 72},  {800, 600, 75},   {832, 624, 75},  {0, 0, 0}, /* 1024i */
    {1024, 768, 60}, {1024, 768, 70},  {1024, 768, 75}, {1280, 1024, 75},
    {1152, 870, 75},
};

static void ParseBase(const uint8_t *p, DCP_EDID *edid) {
  static const uint8_t lowShift[8] = {6, 4, 2, 0, 6, 4, 2, 0};
  static const uint8_t depths[8] = {0, 6, 8, 10, 12, 14, 16, 0};
  uint16_t vendor = (uint16_t)(p[8] << 8 | p[9]);
  unsigned i;

  edid->Manufacturer[0] = (char)('@' + (vendor >> 10 & 31));
  edid->Manufacturer[1] = (char)('@' + (vendor >> 5 & 31));
  edid->Manufacturer[2] = (char)('@' + (vendor & 31));
  edid->Product = DcpGet16(p + 10);
  edid->Serial = DcpGet32(p + 12);
  edid->Week = p[16];
  edid->Year = (uint16_t)(1990 + p[17]);
  edid->Version = p[18];
  edid->Revision = p[19];
  edid->Digital = (p[20] & 0x80u) != 0;
  if (edid->Digital && edid->Version == 1 && edid->Revision >= 4)
    edid->Depth = depths[p[20] >> 4 & 7];
  if (p[21] != 0 && p[22] != 0) {
    edid->WidthCm = p[21];
    edid->HeightCm = p[22];
  }
  edid->Gamma100 = p[23] == 0xff ? 0 : (uint16_t)(p[23] + 100u);
  for (i = 0; i < 8; i++)
    edid->Chroma[i] =
        (uint16_t)(p[27 + i] << 2 | (p[25 + i / 4] >> lowShift[i] & 3));
  for (i = 0; i < sizeof(Established) / sizeof(Established[0]); i++)
    if ((p[35 + i / 8] >> (7 - i % 8) & 1) && Established[i].Width)
      AddSimple(edid, Established[i].Width, Established[i].Height,
                Established[i].Rate);
  for (i = 0; i < 8; i++)
    AddStandard(edid, p + 38 + 2 * i);
  for (i = 0; i < 4; i++)
    ParseDescriptor(edid, p + 54 + 18 * i);
}

static void ParseCtaExtended(DCP_EDID *edid, const uint8_t *p, unsigned size) {
  if (size == 0)
    return;
  switch (p[0]) {
  case 5:
    if (size >= 3)
      edid->Colorimetry = DcpGet16(p + 1);
    break;
  case 6:
    if (size >= 2) {
      edid->HasHdr = true;
      edid->HdrCurves = p[1] & 0x0fu;
    }
    break;
  default:
    break;
  }
}

static bool ParseCta(const uint8_t *p, DCP_EDID *edid) {
  unsigned end = p[2], at = 4, i;

  /* 0 means no detailed timings and no data blocks. */
  if (end != 0 && (end < 4 || end > 127))
    return false;
  edid->HasCta = true;
  if (p[1] >= 2 && (p[3] & 0x40u))
    edid->BasicAudio = true;
  if (p[1] >= 3) {
    while (at < end) {
      unsigned type = p[at] >> 5, size = p[at] & 31u;
      const uint8_t *data = p + at + 1;

      if (size > end - at - 1)
        return false;
      switch (type) {
      case 1:
        for (i = 0; i + 3 <= size; i += 3) {
          DCP_EDID_AUDIO *audio;

          if (edid->AudioCount == DCP_EDID_MAX_AUDIO) {
            edid->Truncated = true;
            break;
          }
          audio = &edid->Audio[edid->AudioCount++];
          audio->Format = data[i] >> 3 & 15;
          audio->Channels = (uint8_t)((data[i] & 7u) + 1u);
          audio->Rates = data[i + 1] & 0x7fu;
          audio->Detail = data[i + 2];
        }
        break;
      case 2:
        for (i = 0; i < size; i++) {
          /* 129..192 are codes 1..64 with the "native" bit. */
          uint8_t vic = data[i] >= 129 && data[i] <= 192
                            ? (uint8_t)(data[i] & 0x7fu)
                            : data[i];

          if (vic == 0 || vic == 128 || vic >= 254)
            continue;
          if (edid->VicCount == DCP_EDID_MAX_VICS) {
            edid->Truncated = true;
            break;
          }
          edid->Vics[edid->VicCount++] = vic;
        }
        break;
      case 4:
        if (size >= 1)
          edid->Speakers = data[0];
        break;
      case 7:
        ParseCtaExtended(edid, data, size);
        break;
      default:
        break;
      }
      at += size + 1;
    }
  }
  if (end != 0)
    for (at = end; at + 18 <= 127 && (p[at] != 0 || p[at + 1] != 0); at += 18)
      AddDetailed(edid, p + at);
  return true;
}

DCP_STATUS DcpParseEdid(const uint8_t *data, size_t size, DCP_EDID *edid) {
  static const uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
  unsigned i, blocks;

  memset(edid, 0, sizeof(*edid));
  if (size < DCP_EDID_BLOCK || memcmp(data, magic, sizeof(magic)) != 0 ||
      !ChecksumOk(data) || data[18] != 1)
    return DcpInvalid;
  ParseBase(data, edid);
  blocks = data[126];
  for (i = 1; i <= blocks; i++) {
    const uint8_t *block = data + (size_t)i * DCP_EDID_BLOCK;

    if (size < ((size_t)i + 1) * DCP_EDID_BLOCK) {
      edid->Truncated = true;
      break;
    }
    if (!ChecksumOk(block))
      edid->BadExtensions++;
    else if (block[0] != 2)
      edid->UnknownExtensions++;
    else if (!ParseCta(block, edid))
      edid->BadExtensions++;
  }
  return DcpOk;
}

uint32_t DcpEdidRate(const DCP_EDID_DETAILED *timing) {
  uint64_t pixels = (uint64_t)(timing->HActive + timing->HBlank) *
                    (uint64_t)(timing->VActive + timing->VBlank);
  uint64_t rate;

  if (pixels == 0)
    return 0;
  rate = (((uint64_t)timing->PixelClock << 16) + pixels / 2) / pixels;
  return rate > 0xffffffffu ? 0 : (uint32_t)rate;
}
