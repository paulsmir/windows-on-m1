#include "apple_agx_gdi_semantics.h"

#include <assert.h>
#include <string.h>

static APPLE_AGX_U32 read_u32(const unsigned char *bytes) {
  return (APPLE_AGX_U32)bytes[0] | ((APPLE_AGX_U32)bytes[1] << 8) |
         ((APPLE_AGX_U32)bytes[2] << 16) |
         ((APPLE_AGX_U32)bytes[3] << 24);
}

static APPLE_AGX_GDI_NORMALIZED_COMMAND command_for(APPLE_AGX_U32 opcode) {
  static const APPLE_AGX_GDI_RECT sub_rect = {11, 21, 31, 41};
  APPLE_AGX_GDI_NORMALIZED_COMMAND command;

  memset(&command, 0, sizeof(command));
  command.Opcode = opcode;
  command.Destination = (APPLE_AGX_GDI_RECT){10, 20, 110, 220};
  command.DestinationAllocation = 2u;
  command.SubRectCount = 1u;
  command.SubRects = &sub_rect;

  switch (opcode) {
  case AppleAgxGdiSemanticBitBlt:
    command.Source = (APPLE_AGX_GDI_RECT){1, 2, 101, 202};
    command.SourceAllocation = 1u;
    command.Rop = AppleAgxGdiBitBltSrcCopy;
    command.SourcePitch = 512u;
    command.DestinationPitch = 512u;
    break;
  case AppleAgxGdiSemanticColorFill:
    command.Rop = AppleAgxGdiColorFillPatCopy;
    command.Color = 0xff336699u;
    break;
  case AppleAgxGdiSemanticAlphaBlend:
    command.Source = (APPLE_AGX_GDI_RECT){1, 2, 101, 202};
    command.SourceAllocation = 1u;
    command.SourcePitch = 512u;
    command.SourceConstantAlpha = 255u;
    command.SourceHasAlpha = 1u;
    break;
  case AppleAgxGdiSemanticStretchBlt:
    command.Source = (APPLE_AGX_GDI_RECT){1, 2, 51, 102};
    command.SourceAllocation = 1u;
    command.SourcePitch = 256u;
    command.StretchMode = AppleAgxGdiStretchColorOnColor;
    break;
  case AppleAgxGdiSemanticTransparentBlt:
    command.Source = (APPLE_AGX_GDI_RECT){1, 2, 101, 202};
    command.SourceAllocation = 1u;
    command.SourcePitch = 512u;
    command.Color = 0x00112233u;
    break;
  case AppleAgxGdiSemanticClearTypeBlend:
    command.TemporaryAllocation = 3u;
    command.GammaAllocation = 4u;
    command.AlphaAllocation = 5u;
    command.SourcePitch = 256u;
    command.DestinationToAlphaOffsetX = -3;
    command.DestinationToAlphaOffsetY = 7;
    command.Color = 0x00112233u;
    command.Color2 = 0x00445566u;
    command.Gamma = 1700u;
    break;
  default:
    break;
  }
  return command;
}

static void test_six_operations_have_exact_canonical_receipts(void) {
  static const struct {
    APPLE_AGX_U32 Opcode;
    APPLE_AGX_U32 Access;
    APPLE_AGX_U32 Primitives;
  } cases[] = {
      {AppleAgxGdiSemanticBitBlt,
       APPLE_AGX_GDI_ACCESS_SOURCE_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
           APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ},
      {AppleAgxGdiSemanticColorFill,
       APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE},
      {AppleAgxGdiSemanticAlphaBlend,
       APPLE_AGX_GDI_ACCESS_SOURCE_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
           APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
           APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
           APPLE_AGX_GDI_PRIMITIVE_SOURCE_ALPHA_BLEND},
      {AppleAgxGdiSemanticStretchBlt,
       APPLE_AGX_GDI_ACCESS_SOURCE_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
           APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
           APPLE_AGX_GDI_PRIMITIVE_NEAREST_SAMPLE},
      {AppleAgxGdiSemanticTransparentBlt,
       APPLE_AGX_GDI_ACCESS_SOURCE_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
           APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
           APPLE_AGX_GDI_PRIMITIVE_COLOR_KEY},
      {AppleAgxGdiSemanticClearTypeBlend,
       APPLE_AGX_GDI_ACCESS_DESTINATION_READ |
           APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE |
           APPLE_AGX_GDI_ACCESS_TEMPORARY_READ |
           APPLE_AGX_GDI_ACCESS_GAMMA_READ |
           APPLE_AGX_GDI_ACCESS_ALPHA_READ,
       APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
           APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
           APPLE_AGX_GDI_PRIMITIVE_CLEARTYPE |
           APPLE_AGX_GDI_PRIMITIVE_AUXILIARY_SURFACES},
  };
  unsigned char bytes[256];
  APPLE_AGX_U32 index;

  for (index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
    APPLE_AGX_GDI_NORMALIZED_COMMAND command = command_for(cases[index].Opcode);
    APPLE_AGX_GDI_CANONICAL_RECEIPT receipt;
    APPLE_AGX_U32 written = 0u;

    memset(bytes, 0xa5, sizeof(bytes));
    memset(&receipt, 0xa5, sizeof(receipt));
    assert(AppleAgxGdiCanonicalize(&command, bytes, sizeof(bytes), &written,
                                   &receipt) == AppleAgxGdiResultOk);
    assert(written == 140u);
    assert(receipt.ByteCount == 140u);
    assert(receipt.Opcode == cases[index].Opcode);
    assert(receipt.AccessMask == cases[index].Access);
    assert(receipt.RequiredPrimitiveMask == cases[index].Primitives);
    assert(receipt.Digest != 0u);
    assert(read_u32(bytes) == 0x49444757u); /* "WGDI" */
    assert(read_u32(bytes + 4) == 1u);
    assert(read_u32(bytes + 8) == cases[index].Opcode);
    assert(read_u32(bytes + 12) == cases[index].Access);
    assert(read_u32(bytes + 16) == cases[index].Primitives);
    assert(read_u32(bytes + 20) == 1u);
  }
}

static void assert_rejected_atomically(
    APPLE_AGX_GDI_NORMALIZED_COMMAND *command, APPLE_AGX_GDI_RESULT expected) {
  unsigned char bytes[256];
  unsigned char before[256];
  APPLE_AGX_GDI_CANONICAL_RECEIPT receipt;
  APPLE_AGX_GDI_CANONICAL_RECEIPT receipt_before;
  APPLE_AGX_U32 written = 0xa55aa55au;

  memset(bytes, 0x5a, sizeof(bytes));
  memcpy(before, bytes, sizeof(bytes));
  memset(&receipt, 0x3c, sizeof(receipt));
  receipt_before = receipt;
  assert(AppleAgxGdiCanonicalize(command, bytes, sizeof(bytes), &written,
                                 &receipt) == expected);
  assert(memcmp(bytes, before, sizeof(bytes)) == 0);
  assert(written == 0xa55aa55au);
  assert(memcmp(&receipt, &receipt_before, sizeof(receipt)) == 0);
}

static void test_boolean_rops_require_destination_read_access(void) {
  static const APPLE_AGX_U32 bitblt_rops[] = {
      AppleAgxGdiBitBltSrcCopy, AppleAgxGdiBitBltSrcInvert,
      AppleAgxGdiBitBltSrcAnd, AppleAgxGdiBitBltSrcOr};
  static const APPLE_AGX_U32 colorfill_rops[] = {
      AppleAgxGdiColorFillPatCopy, AppleAgxGdiColorFillPatInvert,
      AppleAgxGdiColorFillPdxn, AppleAgxGdiColorFillDstInvert,
      AppleAgxGdiColorFillPatAnd, AppleAgxGdiColorFillPatOr};
  unsigned char bytes[256];
  APPLE_AGX_U32 index;

  for (index = 0u; index < sizeof(bitblt_rops) / sizeof(bitblt_rops[0]);
       ++index) {
    APPLE_AGX_GDI_NORMALIZED_COMMAND command =
        command_for(AppleAgxGdiSemanticBitBlt);
    APPLE_AGX_GDI_CANONICAL_RECEIPT receipt;
    APPLE_AGX_U32 written;
    command.Rop = bitblt_rops[index];
    assert(AppleAgxGdiCanonicalize(&command, bytes, sizeof(bytes), &written,
                                   &receipt) == AppleAgxGdiResultOk);
    assert(receipt.AccessMask ==
           (APPLE_AGX_GDI_ACCESS_SOURCE_READ |
            APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE |
            (index == 0u ? 0u : APPLE_AGX_GDI_ACCESS_DESTINATION_READ)));
    assert(receipt.RequiredPrimitiveMask ==
           (APPLE_AGX_GDI_PRIMITIVE_DESTINATION_WRITE |
            APPLE_AGX_GDI_PRIMITIVE_SOURCE_READ |
            (index == 0u
                 ? 0u
                 : APPLE_AGX_GDI_PRIMITIVE_DESTINATION_READ |
                       APPLE_AGX_GDI_PRIMITIVE_BOOLEAN_ROP)));
  }

  for (index = 0u; index < sizeof(colorfill_rops) / sizeof(colorfill_rops[0]);
       ++index) {
    APPLE_AGX_GDI_NORMALIZED_COMMAND command =
        command_for(AppleAgxGdiSemanticColorFill);
    APPLE_AGX_GDI_CANONICAL_RECEIPT receipt;
    APPLE_AGX_U32 written;
    command.Rop = colorfill_rops[index];
    assert(AppleAgxGdiCanonicalize(&command, bytes, sizeof(bytes), &written,
                                   &receipt) == AppleAgxGdiResultOk);
    assert(receipt.AccessMask ==
           (APPLE_AGX_GDI_ACCESS_DESTINATION_WRITE |
            (index == 0u ? 0u : APPLE_AGX_GDI_ACCESS_DESTINATION_READ)));
  }
}

static void test_unsupported_variants_are_truthfully_classified(void) {
  APPLE_AGX_GDI_NORMALIZED_COMMAND command;

  command = command_for(AppleAgxGdiSemanticBitBlt);
  command.Rop = AppleAgxGdiBitBltRop3;
  command.Rop3 = 0xccu;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedRop);

  command = command_for(AppleAgxGdiSemanticColorFill);
  command.Rop = AppleAgxGdiColorFillRop3;
  command.Rop3 = 0xf0u;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedRop);

  command = command_for(AppleAgxGdiSemanticStretchBlt);
  command.StretchMode = AppleAgxGdiStretchBlackOnWhite;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedFlags);
  command.StretchMode = AppleAgxGdiStretchWhiteOnBlack;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedFlags);
  command.StretchMode = AppleAgxGdiStretchHalftone;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedFlags);

  command = command_for(AppleAgxGdiSemanticTransparentBlt);
  command.TransparentFlags = 1u;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedFlags);
  command.TransparentFlags = 0x80000000u;
  assert_rejected_atomically(&command, AppleAgxGdiResultUnsupportedFlags);

  command = command_for(5u); /* DXGK_GDIOP_ESCAPE */
  assert_rejected_atomically(&command,
                             AppleAgxGdiResultUnsupportedOperation);
  command = command_for(8u);
  assert_rejected_atomically(&command,
                             AppleAgxGdiResultUnsupportedOperation);
}

static void test_geometry_allocations_and_scalars_fail_closed(void) {
  APPLE_AGX_GDI_NORMALIZED_COMMAND command;

  command = command_for(AppleAgxGdiSemanticBitBlt);
  command.Destination.Right = command.Destination.Left;
  assert_rejected_atomically(&command, AppleAgxGdiResultMalformedRectangle);
  command = command_for(AppleAgxGdiSemanticBitBlt);
  command.Source.Right += 1;
  assert_rejected_atomically(&command, AppleAgxGdiResultMalformedRectangle);
  command = command_for(AppleAgxGdiSemanticBitBlt);
  command.SourceAllocation = command.DestinationAllocation;
  assert_rejected_atomically(&command,
                             AppleAgxGdiResultUnsupportedAliasing);

  command = command_for(AppleAgxGdiSemanticAlphaBlend);
  command.SourceConstantAlpha = 256u;
  assert_rejected_atomically(&command, AppleAgxGdiResultInvalidScalar);
  command = command_for(AppleAgxGdiSemanticAlphaBlend);
  command.SourceHasAlpha = 2u;
  assert_rejected_atomically(&command, AppleAgxGdiResultInvalidScalar);

  command = command_for(AppleAgxGdiSemanticClearTypeBlend);
  command.GammaAllocation = command.AlphaAllocation;
  assert_rejected_atomically(&command,
                             AppleAgxGdiResultUnsupportedAliasing);
  command = command_for(AppleAgxGdiSemanticClearTypeBlend);
  command.SourcePitch = 0u;
  assert_rejected_atomically(&command, AppleAgxGdiResultInvalidScalar);
}

static void test_subrect_size_and_irrelevant_fields_are_checked(void) {
  static const APPLE_AGX_GDI_RECT outside = {9, 21, 31, 41};
  APPLE_AGX_GDI_NORMALIZED_COMMAND command;
  unsigned char bytes[256];
  unsigned char before[256];
  APPLE_AGX_GDI_CANONICAL_RECEIPT receipt;
  APPLE_AGX_GDI_CANONICAL_RECEIPT receipt_before;
  APPLE_AGX_U32 written = 0x12345678u;

  command = command_for(AppleAgxGdiSemanticColorFill);
  command.SubRectCount = 0u;
  command.SubRects = NULL;
  assert_rejected_atomically(&command, AppleAgxGdiResultInvalidSubRects);
  command = command_for(AppleAgxGdiSemanticColorFill);
  command.SubRects = &outside;
  assert_rejected_atomically(&command, AppleAgxGdiResultInvalidSubRects);
  command = command_for(AppleAgxGdiSemanticColorFill);
  command.SourceAllocation = 9u;
  assert_rejected_atomically(&command, AppleAgxGdiResultIrrelevantField);

  command = command_for(AppleAgxGdiSemanticColorFill);
  memset(bytes, 0x6d, sizeof(bytes));
  memcpy(before, bytes, sizeof(bytes));
  memset(&receipt, 0x71, sizeof(receipt));
  receipt_before = receipt;
  assert(AppleAgxGdiCanonicalize(&command, bytes, 139u, &written, &receipt) ==
         AppleAgxGdiResultInsufficientBuffer);
  assert(memcmp(bytes, before, sizeof(bytes)) == 0);
  assert(written == 0x12345678u);
  assert(memcmp(&receipt, &receipt_before, sizeof(receipt)) == 0);

  command.SubRectCount = 0xffffffffu;
  command.SubRects = &outside;
  assert_rejected_atomically(&command, AppleAgxGdiResultSizeOverflow);
}

static void test_canonical_identity_changes_only_with_semantics(void) {
  APPLE_AGX_GDI_NORMALIZED_COMMAND first =
      command_for(AppleAgxGdiSemanticColorFill);
  APPLE_AGX_GDI_NORMALIZED_COMMAND same = first;
  APPLE_AGX_GDI_NORMALIZED_COMMAND changed = first;
  APPLE_AGX_GDI_CANONICAL_RECEIPT first_receipt;
  APPLE_AGX_GDI_CANONICAL_RECEIPT same_receipt;
  APPLE_AGX_GDI_CANONICAL_RECEIPT changed_receipt;
  APPLE_AGX_U32 first_written;
  APPLE_AGX_U32 same_written;
  APPLE_AGX_U32 changed_written;
  unsigned char first_bytes[256];
  unsigned char same_bytes[256];
  unsigned char changed_bytes[256];

  changed.Color ^= 1u;
  assert(AppleAgxGdiCanonicalize(&first, first_bytes, sizeof(first_bytes),
                                 &first_written, &first_receipt) ==
         AppleAgxGdiResultOk);
  assert(AppleAgxGdiCanonicalize(&same, same_bytes, sizeof(same_bytes),
                                 &same_written, &same_receipt) ==
         AppleAgxGdiResultOk);
  assert(AppleAgxGdiCanonicalize(&changed, changed_bytes,
                                 sizeof(changed_bytes), &changed_written,
                                 &changed_receipt) == AppleAgxGdiResultOk);
  assert(first_written == same_written);
  assert(memcmp(first_bytes, same_bytes, first_written) == 0);
  assert(first_receipt.Digest == same_receipt.Digest);
  assert(first_written == changed_written);
  assert(memcmp(first_bytes, changed_bytes, first_written) != 0);
  assert(first_receipt.Digest != changed_receipt.Digest);
  assert(read_u32(first_bytes + 124u) == 11u);
  assert(read_u32(first_bytes + 128u) == 21u);
  assert(read_u32(first_bytes + 132u) == 31u);
  assert(read_u32(first_bytes + 136u) == 41u);
}

int main(void) {
  test_six_operations_have_exact_canonical_receipts();
  test_boolean_rops_require_destination_read_access();
  test_unsupported_variants_are_truthfully_classified();
  test_geometry_allocations_and_scalars_fail_closed();
  test_subrect_size_and_irrelevant_fields_are_checked();
  test_canonical_identity_changes_only_with_semantics();
  return 0;
}
