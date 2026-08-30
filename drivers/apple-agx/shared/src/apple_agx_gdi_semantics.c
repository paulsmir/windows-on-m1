#include "apple_agx_gdi_semantics.h"

#define APPLE_AGX_GDI_NULL ((void *)0)
#define APPLE_AGX_GDI_U32_MAX 0xffffffffu

static APPLE_AGX_BOOL AppleAgxGdiRectEmpty(
    const APPLE_AGX_GDI_RECT *Rect) {
  return Rect->Left == 0 && Rect->Top == 0 && Rect->Right == 0 &&
                 Rect->Bottom == 0
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxGdiRectValid(
    const APPLE_AGX_GDI_RECT *Rect) {
  return Rect->Left < Rect->Right && Rect->Top < Rect->Bottom
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxGdiRectContains(
    const APPLE_AGX_GDI_RECT *Outer, const APPLE_AGX_GDI_RECT *Inner) {
  return AppleAgxGdiRectValid(Inner) && Inner->Left >= Outer->Left &&
                 Inner->Top >= Outer->Top && Inner->Right <= Outer->Right &&
                 Inner->Bottom <= Outer->Bottom
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxGdiRectsSameExtent(
    const APPLE_AGX_GDI_RECT *A, const APPLE_AGX_GDI_RECT *B) {
  signed long long a_width = (signed long long)A->Right - A->Left;
  signed long long a_height = (signed long long)A->Bottom - A->Top;
  signed long long b_width = (signed long long)B->Right - B->Left;
  signed long long b_height = (signed long long)B->Bottom - B->Top;
  return a_width == b_width && a_height == b_height ? APPLE_AGX_TRUE
                                                     : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxGdiAuxiliaryAllocationsZero(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command) {
  return Command->TemporaryAllocation == 0u &&
                 Command->GammaAllocation == 0u &&
                 Command->AlphaAllocation == 0u
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxGdiCommonScalarTailZero(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command) {
  return Command->Color2 == 0u && Command->Gamma == 0u &&
                 Command->DestinationToAlphaOffsetX == 0 &&
                 Command->DestinationToAlphaOffsetY == 0 &&
                 Command->SourceConstantAlpha == 0u &&
                 Command->SourceHasAlpha == 0u
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_GDI_RESULT AppleAgxGdiValidateSourceDestination(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command,
    APPLE_AGX_BOOL RequireSameExtent) {
  if (!AppleAgxGdiRectValid(&Command->Source))
    return AppleAgxGdiResultMalformedRectangle;
  if (Command->SourceAllocation == 0u)
    return AppleAgxGdiResultMissingAllocation;
  if (Command->SourceAllocation == Command->DestinationAllocation)
    return AppleAgxGdiResultUnsupportedAliasing;
  if (Command->SourcePitch == 0u)
    return AppleAgxGdiResultInvalidScalar;
  if (RequireSameExtent &&
      !AppleAgxGdiRectsSameExtent(&Command->Source,
                                  &Command->Destination))
    return AppleAgxGdiResultMalformedRectangle;
  return AppleAgxGdiResultOk;
}

static APPLE_AGX_GDI_RESULT AppleAgxGdiValidateOperation(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command,
    APPLE_AGX_U32 *AccessMask, APPLE_AGX_U32 *PrimitiveMask) {
  APPLE_AGX_GDI_RESULT result;

  switch ((APPLE_AGX_GDI_SEMANTIC_OPCODE)Command->Opcode) {
  case AppleAgxGdiSemanticBitBlt:
    result = AppleAgxGdiValidateSourceDestination(Command, APPLE_AGX_TRUE);
    if (result != AppleAgxGdiResultOk)
      return result;
    if (Command->Rop < AppleAgxGdiBitBltSrcCopy ||
        Command->Rop > AppleAgxGdiBitBltSrcOr || Command->Rop3 != 0u)
      return AppleAgxGdiResultUnsupportedRop;
    if (Command->DestinationPitch == 0u)
      return AppleAgxGdiResultInvalidScalar;
    if (!AppleAgxGdiAuxiliaryAllocationsZero(Command) ||
        Command->Color != 0u || !AppleAgxGdiCommonScalarTailZero(Command) ||
        Command->StretchMode != 0u || Command->TransparentFlags != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_SOURCE_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
                     APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ;
    if (Command->Rop != AppleAgxGdiBitBltSrcCopy) {
      *AccessMask |= APPLE_AGX_GDI_ACCESS_DESTINATION_READ;
      *PrimitiveMask |= APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
                        APPLE_AGX_GDI_PRIMITIVE_BOOLEAN_ROP;
    }
    return AppleAgxGdiResultOk;

  case AppleAgxGdiSemanticColorFill:
    if (Command->Rop < AppleAgxGdiColorFillPatCopy ||
        Command->Rop > AppleAgxGdiColorFillPatOr || Command->Rop3 != 0u)
      return AppleAgxGdiResultUnsupportedRop;
    if (Command->SourceAllocation != 0u ||
        !AppleAgxGdiAuxiliaryAllocationsZero(Command) ||
        !AppleAgxGdiRectEmpty(&Command->Source) ||
        Command->SourcePitch != 0u || Command->DestinationPitch != 0u ||
        !AppleAgxGdiCommonScalarTailZero(Command) ||
        Command->StretchMode != 0u || Command->TransparentFlags != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE;
    if (Command->Rop != AppleAgxGdiColorFillPatCopy)
      *AccessMask |= APPLE_AGX_GDI_ACCESS_DESTINATION_READ;
    if (Command->Rop != AppleAgxGdiColorFillPatCopy)
      *PrimitiveMask |= APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
                        APPLE_AGX_GDI_PRIMITIVE_BOOLEAN_ROP;
    return AppleAgxGdiResultOk;

  case AppleAgxGdiSemanticAlphaBlend:
    result = AppleAgxGdiValidateSourceDestination(Command, APPLE_AGX_TRUE);
    if (result != AppleAgxGdiResultOk)
      return result;
    if (Command->SourceConstantAlpha > 255u || Command->SourceHasAlpha > 1u)
      return AppleAgxGdiResultInvalidScalar;
    if (!AppleAgxGdiAuxiliaryAllocationsZero(Command) || Command->Rop != 0u ||
        Command->Rop3 != 0u || Command->Color != 0u ||
        Command->Color2 != 0u || Command->Gamma != 0u ||
        Command->DestinationPitch != 0u ||
        Command->DestinationToAlphaOffsetX != 0 ||
        Command->DestinationToAlphaOffsetY != 0 ||
        Command->StretchMode != 0u || Command->TransparentFlags != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_SOURCE_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
                     APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
                     APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
                     APPLE_AGX_GDI_PRIMITIVE_SOURCE_ALPHA_BLEND;
    return AppleAgxGdiResultOk;

  case AppleAgxGdiSemanticStretchBlt:
    result = AppleAgxGdiValidateSourceDestination(Command, APPLE_AGX_FALSE);
    if (result != AppleAgxGdiResultOk)
      return result;
    if (Command->StretchMode != AppleAgxGdiStretchColorOnColor)
      return AppleAgxGdiResultUnsupportedFlags;
    if (!AppleAgxGdiAuxiliaryAllocationsZero(Command) || Command->Rop != 0u ||
        Command->Rop3 != 0u || Command->Color != 0u ||
        !AppleAgxGdiCommonScalarTailZero(Command) ||
        Command->DestinationPitch != 0u || Command->TransparentFlags != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_SOURCE_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
                     APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
                     APPLE_AGX_GDI_PRIMITIVE_NEAREST_SAMPLE;
    return AppleAgxGdiResultOk;

  case AppleAgxGdiSemanticTransparentBlt:
    result = AppleAgxGdiValidateSourceDestination(Command, APPLE_AGX_TRUE);
    if (result != AppleAgxGdiResultOk)
      return result;
    if (Command->TransparentFlags != 0u)
      return AppleAgxGdiResultUnsupportedFlags;
    if (!AppleAgxGdiAuxiliaryAllocationsZero(Command) || Command->Rop != 0u ||
        Command->Rop3 != 0u || Command->Color2 != 0u ||
        Command->Gamma != 0u || Command->DestinationPitch != 0u ||
        Command->DestinationToAlphaOffsetX != 0 ||
        Command->DestinationToAlphaOffsetY != 0 ||
        Command->SourceConstantAlpha != 0u || Command->SourceHasAlpha != 0u ||
        Command->StretchMode != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_SOURCE_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
                     APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
                     APPLE_AGX_GDI_PRIMITIVE_COLOR_KEY;
    return AppleAgxGdiResultOk;

  case AppleAgxGdiSemanticClearTypeBlend:
    if (Command->TemporaryAllocation == 0u ||
        Command->GammaAllocation == 0u || Command->AlphaAllocation == 0u)
      return AppleAgxGdiResultMissingAllocation;
    if (Command->TemporaryAllocation == Command->GammaAllocation ||
        Command->TemporaryAllocation == Command->AlphaAllocation ||
        Command->TemporaryAllocation == Command->DestinationAllocation ||
        Command->GammaAllocation == Command->AlphaAllocation ||
        Command->GammaAllocation == Command->DestinationAllocation ||
        Command->AlphaAllocation == Command->DestinationAllocation)
      return AppleAgxGdiResultUnsupportedAliasing;
    if (Command->SourcePitch == 0u)
      return AppleAgxGdiResultInvalidScalar;
    if (Command->SourceAllocation != 0u ||
        !AppleAgxGdiRectEmpty(&Command->Source) || Command->Rop != 0u ||
        Command->Rop3 != 0u || Command->DestinationPitch != 0u ||
        Command->SourceConstantAlpha != 0u || Command->SourceHasAlpha != 0u ||
        Command->StretchMode != 0u || Command->TransparentFlags != 0u)
      return AppleAgxGdiResultIrrelevantField;
    *AccessMask = APPLE_AGX_GDI_ACCESS_DESTINATION_READ |
                  APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE |
                  APPLE_AGX_GDI_ACCESS_TEMPORARY_READ |
                  APPLE_AGX_GDI_ACCESS_GAMMA_READ |
                  APPLE_AGX_GDI_ACCESS_ALPHA_READ;
    *PrimitiveMask = APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
                     APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
                     APPLE_AGX_GDI_PRIMITIVE_CLEARTYPE |
                     APPLE_AGX_GDI_PRIMITIVE_AUXILIARY_SURFACES;
    return AppleAgxGdiResultOk;

  default:
    return AppleAgxGdiResultUnsupportedOperation;
  }
}

static void AppleAgxGdiPutU32(unsigned char *Bytes, APPLE_AGX_U32 Value) {
  Bytes[0] = (unsigned char)(Value & 0xffu);
  Bytes[1] = (unsigned char)((Value >> 8) & 0xffu);
  Bytes[2] = (unsigned char)((Value >> 16) & 0xffu);
  Bytes[3] = (unsigned char)((Value >> 24) & 0xffu);
}

static void AppleAgxGdiPutRect(unsigned char *Bytes,
                               const APPLE_AGX_GDI_RECT *Rect) {
  AppleAgxGdiPutU32(Bytes, (APPLE_AGX_U32)Rect->Left);
  AppleAgxGdiPutU32(Bytes + 4u, (APPLE_AGX_U32)Rect->Top);
  AppleAgxGdiPutU32(Bytes + 8u, (APPLE_AGX_U32)Rect->Right);
  AppleAgxGdiPutU32(Bytes + 12u, (APPLE_AGX_U32)Rect->Bottom);
}

static APPLE_AGX_U64 AppleAgxGdiDigest(const unsigned char *Bytes,
                                       APPLE_AGX_U32 ByteCount) {
  APPLE_AGX_U64 digest = 14695981039346656037ULL;
  APPLE_AGX_U32 index;
  for (index = 0u; index < ByteCount; ++index) {
    digest ^= Bytes[index];
    digest *= 1099511628211ULL;
  }
  return digest;
}

APPLE_AGX_GDI_RESULT AppleAgxGdiCanonicalize(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command,
    unsigned char *IrBytes, APPLE_AGX_U32 IrCapacity,
    APPLE_AGX_U32 *BytesWritten,
    APPLE_AGX_GDI_CANONICAL_RECEIPT *Receipt) {
  APPLE_AGX_GDI_CANONICAL_RECEIPT candidate;
  APPLE_AGX_U32 accessMask = 0u;
  APPLE_AGX_U32 primitiveMask = 0u;
  APPLE_AGX_U32 requiredBytes;
  APPLE_AGX_U32 index;
  APPLE_AGX_U32 offset;
  APPLE_AGX_GDI_RESULT result;

  if (Command == APPLE_AGX_GDI_NULL || IrBytes == APPLE_AGX_GDI_NULL ||
      BytesWritten == APPLE_AGX_GDI_NULL || Receipt == APPLE_AGX_GDI_NULL)
    return AppleAgxGdiResultInvalidArgument;
  if (!AppleAgxGdiRectValid(&Command->Destination))
    return AppleAgxGdiResultMalformedRectangle;
  if (Command->DestinationAllocation == 0u)
    return AppleAgxGdiResultMissingAllocation;
  if (Command->SubRectCount == 0u || Command->SubRects == APPLE_AGX_GDI_NULL)
    return AppleAgxGdiResultInvalidSubRects;
  if (Command->SubRectCount >
      (APPLE_AGX_GDI_U32_MAX - APPLE_AGX_GDI_CANONICAL_HEADER_BYTES) / 16u)
    return AppleAgxGdiResultSizeOverflow;
  requiredBytes = APPLE_AGX_GDI_CANONICAL_HEADER_BYTES +
                  Command->SubRectCount * 16u;
  if (IrCapacity < requiredBytes)
    return AppleAgxGdiResultInsufficientBuffer;
  for (index = 0u; index < Command->SubRectCount; ++index) {
    if (!AppleAgxGdiRectContains(&Command->Destination,
                                 &Command->SubRects[index]))
      return AppleAgxGdiResultInvalidSubRects;
  }

  result = AppleAgxGdiValidateOperation(Command, &accessMask, &primitiveMask);
  if (result != AppleAgxGdiResultOk)
    return result;

  offset = 0u;
#define APPLE_AGX_GDI_EMIT_U32(Value)                                       \
  do {                                                                       \
    AppleAgxGdiPutU32(IrBytes + offset, (APPLE_AGX_U32)(Value));             \
    offset += 4u;                                                            \
  } while (0)
#define APPLE_AGX_GDI_EMIT_RECT(Rect)                                       \
  do {                                                                       \
    AppleAgxGdiPutRect(IrBytes + offset, &(Rect));                           \
    offset += 16u;                                                           \
  } while (0)

  APPLE_AGX_GDI_EMIT_U32(APPLE_AGX_GDI_CANONICAL_MAGIC);
  APPLE_AGX_GDI_EMIT_U32(APPLE_AGX_GDI_CANONICAL_VERSION);
  APPLE_AGX_GDI_EMIT_U32(Command->Opcode);
  APPLE_AGX_GDI_EMIT_U32(accessMask);
  APPLE_AGX_GDI_EMIT_U32(primitiveMask);
  APPLE_AGX_GDI_EMIT_U32(Command->SubRectCount);
  APPLE_AGX_GDI_EMIT_U32(Command->SourceAllocation);
  APPLE_AGX_GDI_EMIT_U32(Command->DestinationAllocation);
  APPLE_AGX_GDI_EMIT_U32(Command->TemporaryAllocation);
  APPLE_AGX_GDI_EMIT_U32(Command->GammaAllocation);
  APPLE_AGX_GDI_EMIT_U32(Command->AlphaAllocation);
  APPLE_AGX_GDI_EMIT_RECT(Command->Source);
  APPLE_AGX_GDI_EMIT_RECT(Command->Destination);
  APPLE_AGX_GDI_EMIT_U32(Command->Rop);
  APPLE_AGX_GDI_EMIT_U32(Command->Color);
  APPLE_AGX_GDI_EMIT_U32(Command->Color2);
  APPLE_AGX_GDI_EMIT_U32(Command->Gamma);
  APPLE_AGX_GDI_EMIT_U32(Command->SourcePitch);
  APPLE_AGX_GDI_EMIT_U32(Command->DestinationPitch);
  APPLE_AGX_GDI_EMIT_U32(Command->DestinationToAlphaOffsetX);
  APPLE_AGX_GDI_EMIT_U32(Command->DestinationToAlphaOffsetY);
  APPLE_AGX_GDI_EMIT_U32(Command->SourceConstantAlpha);
  APPLE_AGX_GDI_EMIT_U32(Command->SourceHasAlpha);
  APPLE_AGX_GDI_EMIT_U32(Command->StretchMode);
  APPLE_AGX_GDI_EMIT_U32(Command->TransparentFlags);
  for (index = 0u; index < Command->SubRectCount; ++index)
    APPLE_AGX_GDI_EMIT_RECT(Command->SubRects[index]);

#undef APPLE_AGX_GDI_EMIT_RECT
#undef APPLE_AGX_GDI_EMIT_U32

  candidate.Digest = AppleAgxGdiDigest(IrBytes, requiredBytes);
  candidate.ByteCount = requiredBytes;
  candidate.Opcode = Command->Opcode;
  candidate.AccessMask = accessMask;
  candidate.RequiredPrimitiveMask = primitiveMask;
  *BytesWritten = requiredBytes;
  *Receipt = candidate;
  return AppleAgxGdiResultOk;
}
