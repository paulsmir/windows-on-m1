/* SPDX-License-Identifier: MIT */
#include "dcp_modes.h"

#include <string.h>

/* ---- binary OSSerialize reader ------------------------------------------- */

#define MAGIC 0xd3u

#define T_DICTIONARY 1u
#define T_ARRAY 2u
#define T_INTEGER 4u
#define T_STRING 9u
#define T_DATA 10u
#define T_BOOLEAN 11u

typedef struct READER {
  const uint8_t *Data;
  size_t Size;
  size_t At;
} READER;

typedef struct TAG {
  uint32_t Type;
  uint32_t Size;
} TAG;

static bool ReadTag(READER *r, TAG *tag) {
  size_t at = (r->At + 3u) & ~(size_t)3u;
  uint32_t word;

  if (at < r->At || at > r->Size || r->Size - at < 4)
    return false;
  word = DcpGet32(r->Data + at);
  if (word & 0x60000000u) /* padding bits */
    return false;
  tag->Size = word & 0xffffffu;
  tag->Type = (word >> 24) & 0x1fu;
  r->At = at + 4;
  return true;
}

static bool SkipBytes(READER *r, size_t size) {
  if (size > r->Size - r->At)
    return false;
  r->At += size;
  return true;
}

/* Skips the body of tag, however deeply nested, without recursion. */
static bool SkipBody(READER *r, TAG tag) {
  uint64_t left = 1;

  for (;;) {
    left--;
    switch (tag.Type) {
    case T_DICTIONARY:
      left += 2ull * tag.Size;
      break;
    case T_ARRAY:
      left += tag.Size;
      break;
    case T_INTEGER:
      if (!SkipBytes(r, 8))
        return false;
      break;
    case T_STRING:
    case T_DATA:
      if (!SkipBytes(r, tag.Size))
        return false;
      break;
    case T_BOOLEAN:
      break;
    default:
      return false;
    }
    if (left == 0)
      return true;
    /* Each object needs at least a tag: bounds the loop by the input size. */
    if (left > (r->Size - r->At) / 4u || !ReadTag(r, &tag))
      return false;
  }
}

typedef struct VALUE {
  TAG Tag;
  READER Body; /* positioned after the tag */
} VALUE;

/* Reads one value and moves past it. */
static bool ReadValue(READER *r, VALUE *value) {
  if (!ReadTag(r, &value->Tag))
    return false;
  value->Body = *r;
  return SkipBody(r, value->Tag);
}

static bool ReadPair(READER *r, VALUE *key, VALUE *value) {
  return ReadValue(r, key) && key->Tag.Type == T_STRING && ReadValue(r, value);
}

static bool KeyIs(const VALUE *key, const char *name) {
  size_t length = strlen(name);

  return key->Tag.Size == length &&
         memcmp(key->Body.Data + key->Body.At, name, length) == 0;
}

static bool GetU32(const VALUE *value, uint32_t *out) {
  uint64_t raw;

  if (value->Tag.Type != T_INTEGER)
    return false;
  raw = DcpGet64(value->Body.Data + value->Body.At);
  if (raw > 0xffffffffu)
    return false;
  *out = (uint32_t)raw;
  return true;
}

static bool GetU8(const VALUE *value, uint8_t *out) {
  uint32_t raw;

  if (!GetU32(value, &raw) || raw > 0xffu)
    return false;
  *out = (uint8_t)raw;
  return true;
}

static bool GetBool(const VALUE *value, bool *out) {
  if (value->Tag.Type != T_BOOLEAN)
    return false;
  *out = value->Tag.Size != 0;
  return true;
}

static bool Begin(READER *r, const uint8_t *blob, size_t size, uint32_t type,
                  TAG *root) {
  r->Data = blob;
  r->Size = size;
  r->At = 4;
  return size >= 8 && DcpGet32(blob) == MAGIC && ReadTag(r, root) &&
         root->Type == type;
}

/* ---- service announcement ------------------------------------------------ */

static bool GetString(const VALUE *value, char out[DCP_SERVICE_NAME]) {
  if (value->Tag.Type != T_STRING || value->Tag.Size >= DCP_SERVICE_NAME)
    return false;
  memcpy(out, value->Body.Data + value->Body.At, value->Tag.Size);
  out[value->Tag.Size] = '\0';
  return true;
}

DCP_STATUS DcpParseService(const uint8_t *blob, size_t size,
                           DCP_SERVICE_INFO *info) {
  READER r;
  TAG root;
  unsigned seen = 0;
  uint32_t i;

  memset(info, 0, sizeof(*info));
  if (!Begin(&r, blob, size, T_DICTIONARY, &root))
    return DcpInvalid;
  for (i = 0; i < root.Size; i++) {
    VALUE key, item;

    if (!ReadPair(&r, &key, &item))
      return DcpInvalid;
    if (KeyIs(&key, "EPICName"))
      seen |= GetString(&item, info->Name) ? 1u : 0u;
    else if (KeyIs(&key, "EPICProviderClass"))
      seen |= GetString(&item, info->Class) ? 2u : 0u;
    else if (KeyIs(&key, "EPICUnit"))
      seen |= GetU32(&item, &info->Unit) ? 4u : 0u;
  }
  return seen == 7u ? DcpOk : DcpInvalid;
}

/* ---- timing elements ----------------------------------------------------- */

/*
 * The parsers below return false for "this element is not usable".  The frame
 * was already checked by ReadValue, so the caller can go on with the next one.
 */
static bool ParseAxis(const VALUE *value, DCP_AXIS *axis, uint32_t *rate) {
  READER r = value->Body;
  unsigned seen = 0;
  uint32_t i, polarity;

  if (value->Tag.Type != T_DICTIONARY)
    return false;
  for (i = 0; i < value->Tag.Size; i++) {
    VALUE key, item;

    if (!ReadPair(&r, &key, &item))
      return false;
    if (KeyIs(&key, "Active"))
      seen |= GetU32(&item, &axis->Active) ? 1u : 0u;
    else if (KeyIs(&key, "Total"))
      seen |= GetU32(&item, &axis->Total) ? 2u : 0u;
    else if (KeyIs(&key, "FrontPorch"))
      seen |= GetU32(&item, &axis->FrontPorch) ? 4u : 0u;
    else if (KeyIs(&key, "SyncWidth"))
      seen |= GetU32(&item, &axis->SyncWidth) ? 8u : 0u;
    else if (KeyIs(&key, "PreciseSyncRate"))
      seen |= GetU32(&item, rate) ? 16u : 0u;
    else if (KeyIs(&key, "SyncPolarity"))
      axis->SyncPositive = GetU32(&item, &polarity) && polarity != 0;
  }
  return seen == 31u && axis->Active != 0 && axis->Active <= 0xffffu &&
         axis->Total <= 0xffffu && axis->Active < axis->Total &&
         axis->FrontPorch <= axis->Total - axis->Active &&
         axis->SyncWidth <= axis->Total - axis->Active - axis->FrontPorch;
}

static bool ParseColor(const VALUE *value, DCP_COLOR *color) {
  READER r = value->Body;
  unsigned seen = 0;
  bool isVirtual = true;
  uint32_t i;

  memset(color, 0, sizeof(*color));
  if (value->Tag.Type != T_DICTIONARY)
    return false;
  for (i = 0; i < value->Tag.Size; i++) {
    VALUE key, item;

    if (!ReadPair(&r, &key, &item))
      return false;
    if (KeyIs(&key, "ID"))
      seen |= GetU32(&item, &color->Id) ? 1u : 0u;
    else if (KeyIs(&key, "Score"))
      seen |= GetU32(&item, &color->Score) ? 2u : 0u;
    else if (KeyIs(&key, "Depth"))
      seen |= GetU8(&item, &color->Depth) ? 4u : 0u;
    else if (KeyIs(&key, "PixelEncoding"))
      seen |= GetU8(&item, &color->Encoding) ? 8u : 0u;
    else if (KeyIs(&key, "EOTF"))
      seen |= GetU8(&item, &color->Eotf) ? 16u : 0u;
    else if (KeyIs(&key, "Colorimetry"))
      seen |= GetU8(&item, &color->Colorimetry) ? 32u : 0u;
    else if (KeyIs(&key, "DynamicRange"))
      seen |= GetU8(&item, &color->Range) ? 64u : 0u;
    else if (KeyIs(&key, "IsVirtual"))
      seen |= GetBool(&item, &isVirtual) ? 128u : 0u;
  }
  return seen == 255u && !isVirtual && color->Depth >= 6 && color->Depth <= 16;
}

static void ParseColors(const VALUE *value, DCP_TIMING *timing) {
  READER r = value->Body;
  uint32_t i;

  timing->ColorCount = 0;
  timing->ColorsTruncated = false;
  if (value->Tag.Type != T_ARRAY)
    return;
  for (i = 0; i < value->Tag.Size; i++) {
    VALUE item;
    DCP_COLOR color;

    if (!ReadValue(&r, &item))
      return;
    if (!ParseColor(&item, &color))
      continue;
    if (timing->ColorCount == DCP_MAX_COLORS) {
      timing->ColorsTruncated = true;
      return;
    }
    timing->Colors[timing->ColorCount++] = color;
  }
}

typedef enum ELEMENT {
  ElementGood,
  ElementVirtual,
  ElementIncomplete,
} ELEMENT;

static ELEMENT ParseTiming(const VALUE *value, DCP_TIMING *timing) {
  READER r = value->Body;
  unsigned seen = 0;
  bool isVirtual = false;
  uint32_t i, score = 0, ignored = 0;

  memset(timing, 0, sizeof(*timing));
  if (value->Tag.Type != T_DICTIONARY)
    return ElementIncomplete;
  for (i = 0; i < value->Tag.Size; i++) {
    VALUE key, item;

    if (!ReadPair(&r, &key, &item))
      return ElementIncomplete;
    if (KeyIs(&key, "ID"))
      seen |= GetU32(&item, &timing->Id) ? 1u : 0u;
    else if (KeyIs(&key, "HorizontalAttributes"))
      seen |= ParseAxis(&item, &timing->H, &ignored) ? 2u : 0u;
    else if (KeyIs(&key, "VerticalAttributes"))
      seen |= ParseAxis(&item, &timing->V, &timing->Rate) ? 4u : 0u;
    else if (KeyIs(&key, "IsVirtual"))
      seen |= GetBool(&item, &isVirtual) ? 8u : 0u;
    else if (KeyIs(&key, "Score"))
      seen |= GetU32(&item, &score) ? 16u : 0u;
    else if (KeyIs(&key, "ColorModes"))
      ParseColors(&item, timing);
    else if (KeyIs(&key, "IsPreferred"))
      (void)GetBool(&item, &timing->Preferred);
    else if (KeyIs(&key, "IsInterlaced"))
      (void)GetBool(&item, &timing->Interlaced);
    else if (KeyIs(&key, "MinimumVariableRefreshRate"))
      (void)GetU32(&item, &timing->MinRate);
    else if (KeyIs(&key, "MaximumVariableRefreshRate"))
      (void)GetU32(&item, &timing->MaxRate);
  }
  /* Virtual elements often have no score, so ask this first. */
  if (isVirtual)
    return ElementVirtual;
  if (seen != 31u || timing->Rate == 0)
    return ElementIncomplete;
  if (timing->MinRate == 0 || timing->MaxRate < timing->MinRate)
    timing->MinRate = timing->MaxRate = 0;
  timing->Score = score | (timing->Preferred ? 1ull << 32 : 0);
  return ElementGood;
}

DCP_STATUS DcpParseTimings(const uint8_t *blob, size_t size, DCP_TIMING *list,
                           uint32_t capacity, uint32_t *count,
                           DCP_TIMING_COUNTS *counts) {
  READER r;
  TAG root;
  uint32_t i;

  *count = 0;
  memset(counts, 0, sizeof(*counts));
  if (!Begin(&r, blob, size, T_ARRAY, &root))
    return DcpInvalid;
  for (i = 0; i < root.Size; i++) {
    VALUE item;

    if (!ReadValue(&r, &item)) {
      *count = 0;
      return DcpInvalid;
    }
    counts->Total++;
    if (*count == capacity) {
      counts->Dropped++;
      continue;
    }
    switch (ParseTiming(&item, &list[*count])) {
    case ElementGood:
      (*count)++;
      break;
    case ElementVirtual:
      counts->Virtual++;
      break;
    default:
      counts->Incomplete++;
      break;
    }
  }
  return DcpOk;
}

DCP_STATUS DcpParseAttributes(const uint8_t *blob, size_t size,
                              DCP_ATTRIBUTES *attributes) {
  READER r;
  TAG root;
  uint32_t i;

  memset(attributes, 0, sizeof(*attributes));
  if (!Begin(&r, blob, size, T_DICTIONARY, &root))
    return DcpInvalid;
  for (i = 0; i < root.Size; i++) {
    VALUE key, item;

    if (!ReadPair(&r, &key, &item)) {
      memset(attributes, 0, sizeof(*attributes));
      return DcpInvalid;
    }
    if (KeyIs(&key, "MaxHorizontalImageSize"))
      (void)GetU32(&item, &attributes->WidthCm);
    else if (KeyIs(&key, "MaxVerticalImageSize"))
      (void)GetU32(&item, &attributes->HeightCm);
    else if (KeyIs(&key, "NativeFormatHorizontalPixels"))
      (void)GetU32(&item, &attributes->NativeWidth);
    else if (KeyIs(&key, "NativeFormatVerticalPixels"))
      (void)GetU32(&item, &attributes->NativeHeight);
  }
  return DcpOk;
}

/* ---- choosing modes ------------------------------------------------------ */

uint64_t DcpPixelClock(const DCP_TIMING *timing) {
  /* 16 + 16 bits times 32 bits: fits. */
  return ((uint64_t)timing->H.Total * timing->V.Total * timing->Rate) >> 16;
}

static unsigned EncodingRank(uint8_t encoding) {
  switch (encoding) {
  case DCP_ENCODING_RGB:
    return 4;
  case DCP_ENCODING_YUV444:
    return 3;
  case DCP_ENCODING_YUV422:
    return 2;
  case DCP_ENCODING_YUV420:
    return 1;
  default:
    return 0; /* Dolby Vision and tunnel formats: never chosen */
  }
}

const DCP_COLOR *DcpFindColor(const DCP_TIMING *timing, uint8_t depth,
                              uint8_t eotf) {
  const DCP_COLOR *best = NULL;
  uint32_t i;

  /* Order: encoding, score, then full range (0) before limited (1). */
  for (i = 0; i < timing->ColorCount; i++) {
    const DCP_COLOR *color = &timing->Colors[i];
    unsigned rank = EncodingRank(color->Encoding);

    if (color->Depth != depth || color->Eotf != eotf || rank == 0)
      continue;
    if (best == NULL || rank > EncodingRank(best->Encoding) ||
        (rank == EncodingRank(best->Encoding) &&
         (color->Score > best->Score ||
          (color->Score == best->Score && color->Range < best->Range))))
      best = color;
  }
  return best;
}

static uint64_t BitsPerPixelTimesTwo(const DCP_COLOR *color) {
  switch (color->Encoding) {
  case DCP_ENCODING_YUV422:
    return 4ull * color->Depth;
  case DCP_ENCODING_YUV420:
    return 3ull * color->Depth;
  default:
    return 6ull * color->Depth;
  }
}

static bool Before(const DCP_TIMING *a, const DCP_TIMING *b) {
  uint64_t areaA = (uint64_t)a->H.Active * a->V.Active;
  uint64_t areaB = (uint64_t)b->H.Active * b->V.Active;

  if (areaA != areaB)
    return areaA > areaB;
  if (a->H.Active != b->H.Active)
    return a->H.Active > b->H.Active;
  return a->Rate > b->Rate;
}

void DcpBuildModeList(const DCP_TIMING *timings, uint32_t count,
                      const DCP_LIMITS *limits, uint32_t *index,
                      DCP_MODE_LIST *list) {
  uint32_t i, j;

  memset(list, 0, sizeof(*list));
  for (i = 0; i < count; i++) {
    const DCP_TIMING *t = &timings[i];
    const DCP_COLOR *color;
    uint64_t clock = DcpPixelClock(t);
    bool duplicate = false;

    if (t->Interlaced) {
      list->Interlaced++;
      continue;
    }
    color = DcpFindColor(t, 8, DCP_EOTF_SDR);
    if (color == NULL) {
      list->NoColor++;
      continue;
    }
    if (t->H.Active > limits->MaxWidth || t->V.Active > limits->MaxHeight ||
        clock > limits->MaxPixelClock ||
        (limits->MaxLinkBits != 0 &&
         clock > limits->MaxLinkBits * 2u / BitsPerPixelTimesTwo(color))) {
      list->OverLimit++;
      continue;
    }
    for (j = 0; j < list->Count; j++) {
      const DCP_TIMING *other = &timings[index[j]];

      if (other->H.Active == t->H.Active && other->V.Active == t->V.Active &&
          other->Rate == t->Rate) {
        if (t->Score > other->Score)
          index[j] = i;
        duplicate = true;
        break;
      }
    }
    if (duplicate) {
      list->Duplicate++;
      continue;
    }
    index[list->Count++] = i;
  }

  for (i = 1; i < list->Count; i++) {
    uint32_t item = index[i];

    for (j = i; j > 0 && Before(&timings[item], &timings[index[j - 1]]); j--)
      index[j] = index[j - 1];
    index[j] = item;
  }
  for (i = 1; i < list->Count; i++)
    if (timings[index[i]].Score > timings[index[list->Preferred]].Score)
      list->Preferred = i;
}
