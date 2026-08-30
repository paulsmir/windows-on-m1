#ifndef APPLE_AGX_GDI_SEMANTICS_H
#define APPLE_AGX_GDI_SEMANTICS_H

#include "apple_agx_state.h"

#define APPLE_AGX_GDI_CANONICAL_MAGIC 0x49444757u /* "WGDI" */
#define APPLE_AGX_GDI_CANONICAL_VERSION 1u
#define APPLE_AGX_GDI_CANONICAL_HEADER_BYTES 124u

/*
 * Canonical IR version 1 is little-endian and has no native-C padding:
 *
 *   0x00 magic, 0x04 version, 0x08 opcode, 0x0c access mask,
 *   0x10 primitive mask, 0x14 subrect count,
 *   0x18 source allocation, 0x1c destination allocation,
 *   0x20 temporary allocation, 0x24 gamma allocation,
 *   0x28 alpha allocation,
 *   0x2c source RECT, 0x3c destination RECT,
 *   0x4c ROP, 0x50 color, 0x54 color2, 0x58 gamma,
 *   0x5c source/alpha pitch, 0x60 destination pitch,
 *   0x64 and 0x68 signed destination-to-alpha offsets,
 *   0x6c constant alpha, 0x70 source-has-alpha,
 *   0x74 stretch mode, 0x78 transparent flags,
 *   0x7c inline destination subrectangles (16 bytes each).
 *
 * ROP3 is intentionally absent: every accepted version-1 operation requires
 * the normalized Rop3 field to be zero.  Unsupported ROP3 input produces no IR.
 */

typedef signed int APPLE_AGX_I32;

typedef enum _APPLE_AGX_GDI_SEMANTIC_OPCODE {
  AppleAgxGdiSemanticBitBlt = 1,
  AppleAgxGdiSemanticColorFill = 2,
  AppleAgxGdiSemanticAlphaBlend = 3,
  AppleAgxGdiSemanticStretchBlt = 4,
  AppleAgxGdiSemanticTransparentBlt = 6,
  AppleAgxGdiSemanticClearTypeBlend = 7,
} APPLE_AGX_GDI_SEMANTIC_OPCODE;

typedef enum _APPLE_AGX_GDI_BITBLT_ROP {
  AppleAgxGdiBitBltInvalid = 0,
  AppleAgxGdiBitBltSrcCopy = 1,
  AppleAgxGdiBitBltSrcInvert = 2,
  AppleAgxGdiBitBltSrcAnd = 3,
  AppleAgxGdiBitBltSrcOr = 4,
  AppleAgxGdiBitBltRop3 = 5,
} APPLE_AGX_GDI_BITBLT_ROP;

typedef enum _APPLE_AGX_GDI_COLORFILL_ROP {
  AppleAgxGdiColorFillInvalid = 0,
  AppleAgxGdiColorFillPatCopy = 1,
  AppleAgxGdiColorFillPatInvert = 2,
  AppleAgxGdiColorFillPdxn = 3,
  AppleAgxGdiColorFillDstInvert = 4,
  AppleAgxGdiColorFillPatAnd = 5,
  AppleAgxGdiColorFillPatOr = 6,
  AppleAgxGdiColorFillRop3 = 7,
} APPLE_AGX_GDI_COLORFILL_ROP;

typedef enum _APPLE_AGX_GDI_STRETCH_MODE {
  AppleAgxGdiStretchBlackOnWhite = 1,
  AppleAgxGdiStretchWhiteOnBlack = 2,
  AppleAgxGdiStretchColorOnColor = 3,
  AppleAgxGdiStretchHalftone = 4,
} APPLE_AGX_GDI_STRETCH_MODE;

typedef enum _APPLE_AGX_GDI_RESULT {
  AppleAgxGdiResultOk = 0,
  AppleAgxGdiResultInvalidArgument,
  AppleAgxGdiResultUnsupportedOperation,
  AppleAgxGdiResultMalformedRectangle,
  AppleAgxGdiResultInvalidSubRects,
  AppleAgxGdiResultMissingAllocation,
  AppleAgxGdiResultUnsupportedAliasing,
  AppleAgxGdiResultUnsupportedRop,
  AppleAgxGdiResultUnsupportedFlags,
  AppleAgxGdiResultInvalidScalar,
  AppleAgxGdiResultIrrelevantField,
  AppleAgxGdiResultInsufficientBuffer,
  AppleAgxGdiResultSizeOverflow,
} APPLE_AGX_GDI_RESULT;

#define APPLE_AGX_GDI_ACCESS_SOURCE_READ (1u << 0)
#define APPLE_AGX_GDI_ACCESS_DESTINATION_READ (1u << 1)
#define APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE (1u << 2)
#define APPLE_AGX_GDI_ACCESS_TEMPORARY_READ (1u << 3)
#define APPLE_AGX_GDI_ACCESS_GAMMA_READ (1u << 4)
#define APPLE_AGX_GDI_ACCESS_ALPHA_READ (1u << 5)

#define APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE (1u << 0)
#define APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ (1u << 1)
#define APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ (1u << 2)
#define APPLE_AGX_GDI_PRIMITIVE_NEAREST_SAMPLE (1u << 3)
#define APPLE_AGX_GDI_PRIMITIVE_BOOLEAN_ROP (1u << 4)
#define APPLE_AGX_GDI_PRIMITIVE_SOURCE_ALPHA_BLEND (1u << 5)
#define APPLE_AGX_GDI_PRIMITIVE_COLOR_KEY (1u << 6)
#define APPLE_AGX_GDI_PRIMITIVE_CLEARTYPE (1u << 7)
#define APPLE_AGX_GDI_PRIMITIVE_AUXILIARY_SURFACES (1u << 8)

typedef struct _APPLE_AGX_GDI_RECT {
  APPLE_AGX_I32 Left;
  APPLE_AGX_I32 Top;
  APPLE_AGX_I32 Right;
  APPLE_AGX_I32 Bottom;
} APPLE_AGX_GDI_RECT;

typedef struct _APPLE_AGX_GDI_NORMALIZED_COMMAND {
  APPLE_AGX_U32 Opcode;
  APPLE_AGX_GDI_RECT Source;
  APPLE_AGX_GDI_RECT Destination;
  const APPLE_AGX_GDI_RECT *SubRects;
  APPLE_AGX_U32 SubRectCount;
  APPLE_AGX_U32 SourceAllocation;
  APPLE_AGX_U32 DestinationAllocation;
  APPLE_AGX_U32 TemporaryAllocation;
  APPLE_AGX_U32 GammaAllocation;
  APPLE_AGX_U32 AlphaAllocation;
  APPLE_AGX_U32 Rop;
  APPLE_AGX_U32 Rop3;
  APPLE_AGX_U32 Color;
  APPLE_AGX_U32 Color2;
  APPLE_AGX_U32 Gamma;
  APPLE_AGX_U32 SourcePitch;
  APPLE_AGX_U32 DestinationPitch;
  APPLE_AGX_I32 DestinationToAlphaOffsetX;
  APPLE_AGX_I32 DestinationToAlphaOffsetY;
  APPLE_AGX_U32 SourceConstantAlpha;
  APPLE_AGX_U32 SourceHasAlpha;
  APPLE_AGX_U32 StretchMode;
  APPLE_AGX_U32 TransparentFlags;
} APPLE_AGX_GDI_NORMALIZED_COMMAND;

typedef struct _APPLE_AGX_GDI_CANONICAL_RECEIPT {
  APPLE_AGX_U64 Digest;
  APPLE_AGX_U32 ByteCount;
  APPLE_AGX_U32 Opcode;
  APPLE_AGX_U32 AccessMask;
  APPLE_AGX_U32 RequiredPrimitiveMask;
} APPLE_AGX_GDI_CANONICAL_RECEIPT;

/*
 * On failure IrBytes, BytesWritten, and Receipt are unchanged.  On success the
 * byte stream is the immutable canonical IR; this module exposes no mutator.
 */
APPLE_AGX_GDI_RESULT AppleAgxGdiCanonicalize(
    const APPLE_AGX_GDI_NORMALIZED_COMMAND *Command,
    unsigned char *IrBytes, APPLE_AGX_U32 IrCapacity,
    APPLE_AGX_U32 *BytesWritten,
    APPLE_AGX_GDI_CANONICAL_RECEIPT *Receipt);

#endif /* APPLE_AGX_GDI_SEMANTICS_H */
