#include "apple_agx_driver.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AppleAgxDdiPatch)
#endif

/*
 * Bind the portable command-stream validator to the exact ARM64 layout from
 * the pinned WDDM 3.0 WDK.  A WDK update that changes any variable-command
 * offset must fail the build instead of silently weakening the bounds checks.
 */
C_ASSERT(sizeof(DXGK_RENDERKM_COMMAND) == 80);
C_ASSERT((UINT)DXGK_GDIOP_BITBLT == (UINT)AppleAgxGdiBitBlt);
C_ASSERT((UINT)DXGK_GDIOP_COLORFILL == (UINT)AppleAgxGdiColorFill);
C_ASSERT((UINT)DXGK_GDIOP_ALPHABLEND == (UINT)AppleAgxGdiAlphaBlend);
C_ASSERT((UINT)DXGK_GDIOP_STRETCHBLT == (UINT)AppleAgxGdiStretchBlt);
C_ASSERT((UINT)DXGK_GDIOP_ESCAPE == (UINT)AppleAgxGdiEscape);
C_ASSERT((UINT)DXGK_GDIOP_TRANSPARENTBLT ==
         (UINT)AppleAgxGdiTransparentBlt);
C_ASSERT((UINT)DXGK_GDIOP_CLEARTYPEBLEND ==
         (UINT)AppleAgxGdiClearTypeBlend);
C_ASSERT(sizeof(RECT) == sizeof(APPLE_AGX_GDI_RECT));
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.BitBlt.NumSubRects) == 48);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.ColorFill.NumSubRects) == 28);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.AlphaBlend.NumSubRects) == 48);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.StretchBlt.NumSubRects) == 48);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.TransparentBlt.NumSubRects) == 52);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.ClearTypeBlend.NumSubRects) == 56);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.BitBlt) +
             sizeof(DXGK_GDIARG_BITBLT) ==
         80);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.ColorFill) +
             sizeof(DXGK_GDIARG_COLORFILL) ==
         48);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.AlphaBlend) +
             sizeof(DXGK_GDIARG_ALPHABLEND) ==
         72);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.StretchBlt) +
             sizeof(DXGK_GDIARG_STRETCHBLT) ==
         72);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.TransparentBlt) +
             sizeof(DXGK_GDIARG_TRANSPARENTBLT) ==
         72);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.ClearTypeBlend) +
             sizeof(DXGK_GDIARG_CLEARTYPEBLEND) ==
         80);

static BOOLEAN AppleAgxAlignAllocation64K(_In_ ULONGLONG Size,
                                           _Out_ SIZE_T *AlignedSize);

static VOID AppleAgxGdiCopyRect(_Out_ APPLE_AGX_GDI_RECT *Destination,
                                _In_ const RECT *Source) {
  Destination->Left = (APPLE_AGX_U32)Source->left;
  Destination->Top = (APPLE_AGX_U32)Source->top;
  Destination->Right = (APPLE_AGX_U32)Source->right;
  Destination->Bottom = (APPLE_AGX_U32)Source->bottom;
}

static BOOLEAN AppleAgxGdiOpenedAllocationValid(
    _In_reads_(AllocationCount) const DXGK_ALLOCATIONLIST *Allocations,
    _In_ UINT AllocationCount, _In_ UINT Index, _In_ BOOLEAN Write) {
  const APPLE_AGX_OPEN_ALLOCATION *opened;

  if (Allocations == NULL || Index >= AllocationCount)
    return FALSE;
  opened = (const APPLE_AGX_OPEN_ALLOCATION *)
      Allocations[Index].hDeviceSpecificAllocation;
  return opened != NULL &&
         opened->Magic == APPLE_AGX_OPEN_ALLOCATION_MAGIC &&
         opened->Device != NULL && opened->Device->Magic == APPLE_AGX_DEVICE_MAGIC &&
         (!Write || !opened->ReadOnly);
}

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
_Use_decl_annotations_ BOOLEAN AppleAgxOneShotRenderValid(
    const APPLE_AGX_CONTEXT *Context, const DXGKARG_RENDER *Render) {
  const DXGK_RENDERKM_COMMAND *command;
  const APPLE_AGX_OPEN_ALLOCATION *opened;

  if (Context == NULL || !Context->OneShotTestContext ||
      Context->Device == NULL || Context->Device->Adapter == NULL ||
      Context->Device->Adapter->OneShotContext != Context || Render == NULL ||
      Render->MultipassOffset != 0u ||
      Render->CommandLength != APPLE_AGX_ONE_SHOT_COLORFILL_BYTES ||
      Render->AllocationListSize != 1u || Render->pAllocationList == NULL ||
      InterlockedCompareExchange(
          &Context->Device->Adapter->OneShotPhase,
          AppleAgxOneShotArmed, AppleAgxOneShotArmed) != AppleAgxOneShotArmed)
    return FALSE;
  command = (const DXGK_RENDERKM_COMMAND *)Render->pCommand;
  opened = (const APPLE_AGX_OPEN_ALLOCATION *)
      Render->pAllocationList[0].hDeviceSpecificAllocation;
  return command != NULL && command->OpCode == DXGK_GDIOP_COLORFILL &&
         command->CommandSize == APPLE_AGX_ONE_SHOT_COLORFILL_BYTES &&
         command->Command.ColorFill.DstRect.left == 0 &&
         command->Command.ColorFill.DstRect.top == 0 &&
         command->Command.ColorFill.DstRect.right ==
             APPLE_AGX_ONE_SHOT_SURFACE_WIDTH &&
         command->Command.ColorFill.DstRect.bottom ==
             APPLE_AGX_ONE_SHOT_SURFACE_HEIGHT &&
         command->Command.ColorFill.DstAllocationIndex == 0u &&
         command->Command.ColorFill.NumSubRects == 0u &&
         command->Command.ColorFill.pSubRects == NULL &&
         command->Command.ColorFill.Color == APPLE_AGX_ONE_SHOT_COLOR &&
         command->Command.ColorFill.Rop == DXGK_GDIROPCF_PATCOPY &&
         command->Command.ColorFill.Rop3 == 0u &&
         Render->pAllocationList[0].WriteOperation != 0u && opened != NULL &&
         opened->Magic == APPLE_AGX_OPEN_ALLOCATION_MAGIC &&
         opened->Device == Context->Device &&
         opened->Description.Type == D3DKMDT_GDISURFACE_TEXTURE &&
         opened->Description.Format == D3DDDIFMT_A8R8G8B8 &&
         opened->Description.Width == APPLE_AGX_ONE_SHOT_SURFACE_WIDTH &&
         opened->Description.Height == APPLE_AGX_ONE_SHOT_SURFACE_HEIGHT &&
         opened->Description.Pitch == APPLE_AGX_ONE_SHOT_SURFACE_PITCH &&
         opened->Description.BytesPerPixel == 4u &&
         opened->Description.Size == APPLE_AGX_ONE_SHOT_SURFACE_BYTES &&
         !opened->Description.CpuVisible;
}
#endif

static BOOLEAN AppleAgxGdiCommandPatchCount(
    _In_ APPLE_AGX_U32 Opcode, _Out_ APPLE_AGX_U32 *PatchCount) {
  if (PatchCount == NULL)
    return FALSE;
  *PatchCount = 0u;
  switch ((APPLE_AGX_GDI_OPCODE)Opcode) {
  case AppleAgxGdiBitBlt:
  case AppleAgxGdiAlphaBlend:
  case AppleAgxGdiStretchBlt:
  case AppleAgxGdiTransparentBlt:
    *PatchCount = 2u;
    return TRUE;
  case AppleAgxGdiColorFill:
    *PatchCount = 1u;
    return TRUE;
  case AppleAgxGdiEscape:
    *PatchCount = 0u;
    return TRUE;
  case AppleAgxGdiClearTypeBlend:
    *PatchCount = 4u;
    return TRUE;
  default:
    return FALSE;
  }
}

static BOOLEAN AppleAgxGdiDescribeWddmCommand(
    _In_ const DXGK_RENDERKM_COMMAND *Wddm,
    _In_reads_(AllocationCount) const DXGK_ALLOCATIONLIST *Allocations,
    _In_ UINT AllocationCount,
    _Out_ APPLE_AGX_GDI_COMMAND_DESCRIPTION *Description) {
  const RECT *subRects = NULL;

  if (Wddm == NULL || Description == NULL)
    return FALSE;
  RtlZeroMemory(Description, sizeof(*Description));
  Description->Command.Opcode = (APPLE_AGX_U32)Wddm->OpCode;

#define APPLE_AGX_BIND_SUBRECTS(arguments)                                   \
  do {                                                                       \
    Description->Command.SubRectCount = (arguments).NumSubRects;             \
    subRects = (arguments).pSubRects;                                        \
  } while (0)
#define APPLE_AGX_REQUIRE_ALLOCATION(index, write)                           \
  do {                                                                       \
    if (!AppleAgxGdiOpenedAllocationValid(Allocations, AllocationCount,      \
                                           (index), (write)))                 \
      return FALSE;                                                          \
  } while (0)

  switch (Wddm->OpCode) {
  case DXGK_GDIOP_BITBLT:
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.BitBlt.SrcAllocationIndex,
                                 FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.BitBlt.DstAllocationIndex,
                                 TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Source,
                        &Wddm->Command.BitBlt.SrcRect);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.BitBlt.DstRect);
    Description->Command.SourceAllocationIndex =
        Wddm->Command.BitBlt.SrcAllocationIndex;
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.BitBlt.DstAllocationIndex;
    Description->Command.Rop = Wddm->Command.BitBlt.Rop;
    Description->Command.Rop3 = Wddm->Command.BitBlt.Rop3;
    Description->Command.SourcePitch = Wddm->Command.BitBlt.SrcPitch;
    Description->Command.DestinationPitch = Wddm->Command.BitBlt.DstPitch;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.BitBlt);
    break;
  case DXGK_GDIOP_COLORFILL:
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.ColorFill.DstAllocationIndex,
                                 TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.ColorFill.DstRect);
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.ColorFill.DstAllocationIndex;
    Description->Command.Color = Wddm->Command.ColorFill.Color;
    Description->Command.Rop = Wddm->Command.ColorFill.Rop;
    Description->Command.Rop3 = Wddm->Command.ColorFill.Rop3;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.ColorFill);
    break;
  case DXGK_GDIOP_ALPHABLEND:
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.AlphaBlend.SrcAllocationIndex,
                                 FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.AlphaBlend.DstAllocationIndex,
                                 TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Source,
                        &Wddm->Command.AlphaBlend.SrcRect);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.AlphaBlend.DstRect);
    Description->Command.SourceAllocationIndex =
        Wddm->Command.AlphaBlend.SrcAllocationIndex;
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.AlphaBlend.DstAllocationIndex;
    Description->Command.SourceConstantAlpha =
        Wddm->Command.AlphaBlend.SourceConstantAlpha;
    Description->Command.SourceHasAlpha =
        Wddm->Command.AlphaBlend.SourceHasAlpha;
    Description->Command.SourcePitch = Wddm->Command.AlphaBlend.SrcPitch;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.AlphaBlend);
    break;
  case DXGK_GDIOP_STRETCHBLT:
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.StretchBlt.SrcAllocationIndex,
                                 FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(Wddm->Command.StretchBlt.DstAllocationIndex,
                                 TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Source,
                        &Wddm->Command.StretchBlt.SrcRect);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.StretchBlt.DstRect);
    Description->Command.SourceAllocationIndex =
        Wddm->Command.StretchBlt.SrcAllocationIndex;
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.StretchBlt.DstAllocationIndex;
    Description->Command.Flags = Wddm->Command.StretchBlt.Flags;
    Description->Command.SourcePitch = Wddm->Command.StretchBlt.SrcPitch;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.StretchBlt);
    break;
  case DXGK_GDIOP_ESCAPE:
    break;
  case DXGK_GDIOP_TRANSPARENTBLT:
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.TransparentBlt.SrcAllocationIndex, FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.TransparentBlt.DstAllocationIndex, TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Source,
                        &Wddm->Command.TransparentBlt.SrcRect);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.TransparentBlt.DstRect);
    Description->Command.SourceAllocationIndex =
        Wddm->Command.TransparentBlt.SrcAllocationIndex;
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.TransparentBlt.DstAllocationIndex;
    Description->Command.Color = Wddm->Command.TransparentBlt.Color;
    Description->Command.Flags = Wddm->Command.TransparentBlt.Flags.Value;
    Description->Command.SourcePitch =
        Wddm->Command.TransparentBlt.SrcPitch;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.TransparentBlt);
    break;
  case DXGK_GDIOP_CLEARTYPEBLEND:
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.ClearTypeBlend.TmpSurfAllocationIndex, FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.ClearTypeBlend.GammaSurfAllocationIndex, FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.ClearTypeBlend.AlphaSurfAllocationIndex, FALSE);
    APPLE_AGX_REQUIRE_ALLOCATION(
        Wddm->Command.ClearTypeBlend.DstAllocationIndex, TRUE);
    AppleAgxGdiCopyRect(&Description->Command.Destination,
                        &Wddm->Command.ClearTypeBlend.DstRect);
    Description->Command.TemporaryAllocationIndex =
        Wddm->Command.ClearTypeBlend.TmpSurfAllocationIndex;
    Description->Command.GammaAllocationIndex =
        Wddm->Command.ClearTypeBlend.GammaSurfAllocationIndex;
    Description->Command.AlphaAllocationIndex =
        Wddm->Command.ClearTypeBlend.AlphaSurfAllocationIndex;
    Description->Command.DestinationAllocationIndex =
        Wddm->Command.ClearTypeBlend.DstAllocationIndex;
    Description->Command.DestinationToAlphaOffsetX =
        (APPLE_AGX_U32)Wddm->Command.ClearTypeBlend.DstToAlphaOffsetX;
    Description->Command.DestinationToAlphaOffsetY =
        (APPLE_AGX_U32)Wddm->Command.ClearTypeBlend.DstToAlphaOffsetY;
    Description->Command.Color = Wddm->Command.ClearTypeBlend.Color;
    Description->Command.Color2 = Wddm->Command.ClearTypeBlend.Color2;
    Description->Command.Gamma = Wddm->Command.ClearTypeBlend.Gamma;
    Description->Command.SourcePitch =
        Wddm->Command.ClearTypeBlend.AlphaSurfPitch;
    APPLE_AGX_BIND_SUBRECTS(Wddm->Command.ClearTypeBlend);
    break;
  default:
    return FALSE;
  }

  if (Description->Command.SubRectCount != 0u) {
    const unsigned char *expected =
        (const unsigned char *)Wddm +
        (Wddm->CommandSize - Description->Command.SubRectCount *
                                 (UINT)sizeof(RECT));
    if ((const unsigned char *)subRects != expected)
      return FALSE;
    Description->SubRects = (const APPLE_AGX_GDI_RECT *)subRects;
  }
  return TRUE;

#undef APPLE_AGX_BIND_SUBRECTS
#undef APPLE_AGX_REQUIRE_ALLOCATION
}

static VOID AppleAgxGdiWritePatch(
    _Out_ D3DDDI_PATCHLOCATIONLIST *Patch, _In_ UINT AllocationIndex,
    _In_ UINT SlotId, _In_ UINT PatchOffset, _In_ UINT SplitOffset) {
  RtlZeroMemory(Patch, sizeof(*Patch));
  Patch->AllocationIndex = AllocationIndex;
  Patch->SlotId = SlotId;
  Patch->PatchOffset = PatchOffset;
  Patch->SplitOffset = SplitOffset;
}

static VOID AppleAgxGdiWriteCommandPatches(
    _In_ const APPLE_AGX_GDI_DMA_COMMAND *Command, _In_ UINT DmaOffset,
    _Out_writes_(PatchCount) D3DDDI_PATCHLOCATIONLIST *Patches,
    _In_ UINT PatchCount) {
  UINT index = 0;

  UNREFERENCED_PARAMETER(PatchCount);

#define APPLE_AGX_WRITE_PATCH(allocation, slot, field)                        \
  AppleAgxGdiWritePatch(                                                      \
      &Patches[index++], (allocation), (slot),                                \
      DmaOffset + FIELD_OFFSET(APPLE_AGX_GDI_DMA_COMMAND, field), DmaOffset)

  switch ((APPLE_AGX_GDI_OPCODE)Command->Opcode) {
  case AppleAgxGdiBitBlt:
  case AppleAgxGdiAlphaBlend:
  case AppleAgxGdiStretchBlt:
  case AppleAgxGdiTransparentBlt:
    APPLE_AGX_WRITE_PATCH(Command->SourceAllocationIndex, 1u,
                          SourceGpuAddress);
    APPLE_AGX_WRITE_PATCH(Command->DestinationAllocationIndex, 2u,
                          DestinationGpuAddress);
    break;
  case AppleAgxGdiColorFill:
    APPLE_AGX_WRITE_PATCH(Command->DestinationAllocationIndex, 2u,
                          DestinationGpuAddress);
    break;
  case AppleAgxGdiEscape:
    break;
  case AppleAgxGdiClearTypeBlend:
    APPLE_AGX_WRITE_PATCH(Command->TemporaryAllocationIndex, 3u,
                          TemporaryGpuAddress);
    APPLE_AGX_WRITE_PATCH(Command->GammaAllocationIndex, 4u,
                          GammaGpuAddress);
    APPLE_AGX_WRITE_PATCH(Command->AlphaAllocationIndex, 5u,
                          AlphaGpuAddress);
    APPLE_AGX_WRITE_PATCH(Command->DestinationAllocationIndex, 2u,
                          DestinationGpuAddress);
    break;
  default:
    break;
  }
  NT_ASSERT(index == PatchCount);
#undef APPLE_AGX_WRITE_PATCH
}

/*
 * Apply one WDDM patch through the single checked Segment-2 -> AGX-VA
 * translation used by both RenderKm's mandatory initial patch and a later
 * DxgkDdiPatch relocation.  RenderKm may see SegmentId zero for an allocation
 * that is not resident yet; in that one case it leaves the encoded placeholder
 * untouched while still emitting the patch-list entry.
 */
static NTSTATUS AppleAgxGdiApplyPatchLocation(
    _In_ APPLE_AGX_ADAPTER *Adapter, _Inout_updates_bytes_(DmaBufferSize)
        unsigned char *DmaBuffer,
    _In_ UINT DmaBufferSize,
    _In_reads_(AllocationCount) const DXGK_ALLOCATIONLIST *Allocations,
    _In_ UINT AllocationCount,
    _In_ const D3DDDI_PATCHLOCATIONLIST *Location,
    _In_ UINT SubmissionStart, _In_ UINT SubmissionEnd,
    _In_ BOOLEAN AllowNonResident) {
  const DXGK_ALLOCATIONLIST *allocation;
  const APPLE_AGX_OPEN_ALLOCATION *opened;
  ULONGLONG address;
  SIZE_T alignedSize;
  APPLE_AGX_LOCAL_SEGMENT_ADDRESS_RESULT addressResult;

  if (Adapter == NULL || DmaBuffer == NULL || DmaBufferSize == 0u ||
      Allocations == NULL || AllocationCount == 0u || Location == NULL ||
      SubmissionStart > SubmissionEnd || SubmissionEnd > DmaBufferSize ||
      Location->AllocationIndex >= AllocationCount ||
      Location->SlotId == 0u || Location->SlotId > 5u ||
      Location->Reserved != 0u || Location->DriverId != 0u ||
      Location->PatchOffset < SubmissionStart ||
      Location->PatchOffset > SubmissionEnd ||
      sizeof(address) > SubmissionEnd - Location->PatchOffset ||
      Location->SplitOffset < SubmissionStart ||
      Location->SplitOffset > SubmissionEnd)
    return STATUS_INVALID_PARAMETER;

  allocation = &Allocations[Location->AllocationIndex];
  if (!AppleAgxGdiOpenedAllocationValid(
          Allocations, AllocationCount, Location->AllocationIndex,
          allocation->WriteOperation != 0u ? TRUE : FALSE))
    return STATUS_INVALID_PARAMETER;
  if (allocation->SegmentId == 0u && AllowNonResident)
    return STATUS_SUCCESS;
  if (allocation->SegmentId != APPLE_AGX_GDI_LOCAL_SEGMENT_ID ||
      allocation->PhysicalAddress.QuadPart == 0 ||
      !Adapter->GdiMemoryPool.Active)
    return STATUS_INVALID_PARAMETER;

  opened = (const APPLE_AGX_OPEN_ALLOCATION *)
      allocation->hDeviceSpecificAllocation;
  if (!AppleAgxAlignAllocation64K(opened->Description.Size, &alignedSize))
    return STATUS_INVALID_PARAMETER;
  addressResult = AppleAgxLocalSegmentAddressToGpuVa(
      APPLE_AGX_GDI_LOCAL_SEGMENT_ID, allocation->SegmentId,
      Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
      APPLE_AGX_GDI_VISIBLE_POOL_SIZE,
      Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
      (ULONGLONG)allocation->PhysicalAddress.QuadPart, alignedSize,
      Location->AllocationOffset, &address);
  if (addressResult != AppleAgxLocalSegmentAddressOk)
    return STATUS_INVALID_PARAMETER;
  RtlCopyMemory(DmaBuffer + Location->PatchOffset, &address, sizeof(address));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiRenderKm(
    HANDLE Context, DXGKARG_RENDER *Render) {
  APPLE_AGX_CONTEXT *context = (APPLE_AGX_CONTEXT *)Context;
  const unsigned char *commands;
  unsigned char *dma;
  D3DDDI_PATCHLOCATIONLIST *patches;
  UINT sourceOffset;
  UINT dmaUsed = 0;
  UINT patchesUsed = 0;
  APPLE_AGX_U32 dmaBaseOffset;
  APPLE_AGX_U32 commandCount;
  APPLE_AGX_DMA_SHADOW shadow;

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (!AppleAgxOneShotRenderValid(context, Render))
    return STATUS_ACCESS_DENIED;
#endif

  if (context == NULL || context->Magic != APPLE_AGX_CONTEXT_MAGIC ||
      context->Device == NULL ||
      context->Device->Magic != APPLE_AGX_DEVICE_MAGIC || Render == NULL ||
      Render->pCommand == NULL || Render->CommandLength == 0u ||
      Render->pDmaBuffer == NULL || Render->DmaSize == 0u ||
      Render->pDmaBufferPrivateData == NULL ||
      Render->DmaBufferPrivateDataSize != APPLE_AGX_GDI_DMA_PRIVATE_SIZE ||
      Render->pAllocationList == NULL || Render->AllocationListSize == 0u ||
      Render->MultipassOffset > Render->CommandLength)
    return STATUS_INVALID_PARAMETER;
  if (APPLE_AGX_EXP208_SUPPORTED_GDI_PRIMITIVE_MASK == 0u)
    return STATUS_NOT_SUPPORTED;
  if (!AppleAgxDmaShadowOpen(&shadow, Render->pDmaBufferPrivateData,
                             Render->DmaBufferPrivateDataSize)) {
    if (!AppleAgxDmaShadowIsVirgin(Render->pDmaBufferPrivateData,
                                   Render->DmaBufferPrivateDataSize))
      return STATUS_INVALID_USER_BUFFER;
    AppleAgxDmaShadowInitialize(&shadow, Render->pDmaBufferPrivateData,
                                Render->DmaBufferPrivateDataSize);
  }
  if (shadow.BytesUsed == 0u ||
      !AppleAgxDmaShadowExtent(shadow.Storage, shadow.BytesUsed,
                               &dmaBaseOffset) ||
      dmaBaseOffset > APPLE_AGX_ADMISSION_DMA_BUFFER_SIZE ||
      Render->DmaSize > APPLE_AGX_ADMISSION_DMA_BUFFER_SIZE - dmaBaseOffset)
    return STATUS_INVALID_PARAMETER;
  commands = (const unsigned char *)Render->pCommand;
  if (!AppleAgxGdiValidateCommandStream(commands, Render->CommandLength,
                                         &commandCount) ||
      commandCount == 0u)
    return STATUS_INVALID_USER_BUFFER;

  dma = (unsigned char *)Render->pDmaBuffer;
  patches = Render->pPatchLocationListOut;
  sourceOffset = Render->MultipassOffset;
  while (sourceOffset < Render->CommandLength) {
    const DXGK_RENDERKM_COMMAND *command =
        (const DXGK_RENDERKM_COMMAND *)(commands + sourceOffset);
    APPLE_AGX_GDI_COMMAND_DESCRIPTION description;
    APPLE_AGX_U32 recordBytes;
    APPLE_AGX_U32 patchCount;

    if (!AppleAgxGdiDescribeWddmCommand(
            command, Render->pAllocationList, Render->AllocationListSize,
            &description) ||
        !AppleAgxGdiDmaRecordBytes(description.Command.SubRectCount,
                                   &recordBytes) ||
        !AppleAgxGdiCommandPatchCount(description.Command.Opcode,
                                      &patchCount))
      return STATUS_INVALID_PARAMETER;
    if (recordBytes > Render->DmaSize - dmaUsed ||
        patchCount > Render->PatchLocationListOutSize - patchesUsed) {
      Render->pDmaBuffer = dma + dmaUsed;
      if (patches != NULL)
        Render->pPatchLocationListOut = patches + patchesUsed;
      Render->MultipassOffset = sourceOffset;
      return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    if (patchCount != 0u && patches == NULL)
      return STATUS_INVALID_PARAMETER;
    if (!AppleAgxGdiEncodeDmaCommand(&description, dma + dmaUsed,
                                     Render->DmaSize - dmaUsed,
                                     &recordBytes))
      return STATUS_INVALID_USER_BUFFER;
    if (patchCount != 0u)
      AppleAgxGdiWriteCommandPatches(
          (const APPLE_AGX_GDI_DMA_COMMAND *)(dma + dmaUsed),
          dmaBaseOffset + dmaUsed,
          patches + patchesUsed, patchCount);
    if (patchCount != 0u) {
      APPLE_AGX_ADAPTER *adapter = context->Device->Adapter;
      APPLE_AGX_U32 patchIndex;

      if (adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;
      for (patchIndex = 0u; patchIndex < patchCount; ++patchIndex) {
        D3DDDI_PATCHLOCATIONLIST initialLocation =
            patches[patchesUsed + patchIndex];
        NTSTATUS patchStatus;

        if (initialLocation.PatchOffset < dmaBaseOffset)
          return STATUS_INVALID_PARAMETER;
        initialLocation.PatchOffset -= dmaBaseOffset;
        patchStatus = AppleAgxGdiApplyPatchLocation(
            adapter, dma, Render->DmaSize, Render->pAllocationList,
            Render->AllocationListSize, &initialLocation, dmaUsed,
            dmaUsed + recordBytes, TRUE);
        if (!NT_SUCCESS(patchStatus))
          return patchStatus;
      }
    }
    if (!AppleAgxDmaShadowAppend(&shadow, dmaBaseOffset + dmaUsed,
                                 dma + dmaUsed, recordBytes))
      return STATUS_INVALID_USER_BUFFER;
    dmaUsed += recordBytes;
    patchesUsed += patchCount;
    sourceOffset += command->CommandSize;
  }

  Render->pDmaBuffer = dma + dmaUsed;
  if (patches != NULL)
    Render->pPatchLocationListOut = patches + patchesUsed;
  Render->MultipassOffset = sourceOffset;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (InterlockedCompareExchange(
          &context->Device->Adapter->OneShotPhase,
          AppleAgxOneShotRenderAccepted, AppleAgxOneShotArmed) !=
      AppleAgxOneShotArmed)
    return STATUS_ACCESS_DENIED;
  context->OneShotAllocation = (APPLE_AGX_OPEN_ALLOCATION *)
      Render->pAllocationList[0].hDeviceSpecificAllocation;
  context->OneShotRuntimeAllocation =
      context->OneShotAllocation->RuntimeAllocation;
  DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_INFO_LEVEL,
             "AppleAgxOneShot: RenderAccepted experiment=%lu\n",
             APPLE_AGX_ONE_SHOT_EXPERIMENT_ID);
#endif
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiPatch(
    HANDLE Adapter, const DXGKARG_PATCH *Patch) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_DMA_SHADOW shadow;
  BOOLEAN sealedRetry;
  UINT patchIndex;
  UINT patchEnd;

  PAGED_CODE();
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  {
    APPLE_AGX_CONTEXT *context;
    LONG previousFence;
    LONG previousPhase;

    if (adapter == NULL || Patch == NULL || Patch->hContext == NULL ||
        Patch->hContext != adapter->OneShotContext ||
        !((APPLE_AGX_CONTEXT *)Patch->hContext)->OneShotTestContext ||
        Patch->SubmissionFenceId == 0u || Patch->AllocationListSize != 1u ||
        Patch->pAllocationList == NULL ||
        Patch->PatchLocationListSubmissionLength != 1u)
      return STATUS_ACCESS_DENIED;
    context = (APPLE_AGX_CONTEXT *)Patch->hContext;
    if (context->OneShotAllocation == NULL ||
        Patch->pAllocationList[0].hDeviceSpecificAllocation !=
            context->OneShotAllocation ||
        context->OneShotAllocation->RuntimeAllocation !=
            context->OneShotRuntimeAllocation)
      return STATUS_ACCESS_DENIED;

    /*
     * Pin the exact dxgkrnl fence and allocation identity before any fallible
     * translation.  A Patch retry may resume only this same transaction.
     */
    previousFence = InterlockedCompareExchange(
        (volatile LONG *)&adapter->OneShotFence,
        (LONG)Patch->SubmissionFenceId, 0);
    if (previousFence != 0 &&
        (ULONG)previousFence != Patch->SubmissionFenceId)
      return STATUS_ACCESS_DENIED;
    previousPhase = InterlockedCompareExchange(
        &adapter->OneShotPhase, AppleAgxOneShotPatchInProgress,
        AppleAgxOneShotRenderAccepted);
    if (previousPhase != AppleAgxOneShotRenderAccepted &&
        previousPhase != AppleAgxOneShotPatchInProgress &&
        previousPhase != AppleAgxOneShotPatched)
      return STATUS_ACCESS_DENIED;
    adapter->OneShotNodeOrdinal = APPLE_AGX_ONE_SHOT_NODE_ORDINAL;
    adapter->OneShotEngineOrdinal = 0u;
  }
#endif
  if (adapter == NULL || Patch == NULL || Patch->pDmaBuffer == NULL ||
      Patch->DmaBufferSize == 0u || Patch->pAllocationList == NULL ||
      Patch->pDmaBufferPrivateData == NULL ||
      Patch->DmaBufferPrivateDataSize != APPLE_AGX_GDI_DMA_PRIVATE_SIZE ||
      Patch->AllocationListSize == 0u || Patch->pPatchLocationList == NULL ||
      Patch->PatchLocationListSubmissionStart > Patch->PatchLocationListSize ||
      Patch->PatchLocationListSubmissionLength >
          Patch->PatchLocationListSize -
              Patch->PatchLocationListSubmissionStart ||
      Patch->DmaBufferSubmissionStartOffset > Patch->DmaBufferSize ||
      Patch->DmaBufferSubmissionEndOffset > Patch->DmaBufferSize ||
      Patch->DmaBufferSubmissionStartOffset >
          Patch->DmaBufferSubmissionEndOffset ||
      Patch->DmaBufferPrivateDataSubmissionStartOffset != 0u ||
      Patch->DmaBufferPrivateDataSubmissionEndOffset >
          Patch->DmaBufferPrivateDataSize ||
      Patch->DmaBufferPrivateDataSubmissionStartOffset >
          Patch->DmaBufferPrivateDataSubmissionEndOffset ||
      Patch->EngineOrdinal != 0u || Patch->SubmissionFenceId == 0u)
    return STATUS_INVALID_PARAMETER;
  if (!AppleAgxDmaShadowOpen(&shadow, Patch->pDmaBufferPrivateData,
                             Patch->DmaBufferPrivateDataSize))
    return STATUS_INVALID_PARAMETER;
  if (Patch->DmaBufferPrivateDataSubmissionEndOffset < shadow.BytesUsed ||
      !AppleAgxDmaShadowCoversSubmission(
          shadow.Storage, shadow.BytesUsed,
          Patch->DmaBufferSubmissionStartOffset,
          Patch->DmaBufferSubmissionEndOffset))
    return STATUS_INVALID_PARAMETER;
  sealedRetry = AppleAgxDmaShadowIsSealed(shadow.Storage, shadow.BytesUsed)
                    ? TRUE
                    : FALSE;
  if (sealedRetry && !AppleAgxDmaShadowIsSealedForFence(
                         shadow.Storage, shadow.BytesUsed,
                         Patch->SubmissionFenceId))
    return STATUS_INVALID_DEVICE_STATE;

  patchEnd = Patch->PatchLocationListSubmissionStart +
             Patch->PatchLocationListSubmissionLength;
  for (patchIndex = Patch->PatchLocationListSubmissionStart;
       patchIndex < patchEnd; ++patchIndex) {
    const D3DDDI_PATCHLOCATIONLIST *location =
        &Patch->pPatchLocationList[patchIndex];
    NTSTATUS patchStatus = AppleAgxGdiApplyPatchLocation(
        adapter, (unsigned char *)Patch->pDmaBuffer, Patch->DmaBufferSize,
        Patch->pAllocationList, Patch->AllocationListSize, location,
        Patch->DmaBufferSubmissionStartOffset,
        Patch->DmaBufferSubmissionEndOffset, FALSE);
    if (!NT_SUCCESS(patchStatus))
      return patchStatus;
    {
      ULONGLONG address;
      RtlCopyMemory(&address,
                    (const unsigned char *)Patch->pDmaBuffer +
                        location->PatchOffset,
                    sizeof(address));
      if ((!sealedRetry &&
           !AppleAgxDmaShadowPatchU64(
               shadow.Storage, shadow.BytesUsed, location->PatchOffset,
               (APPLE_AGX_U64)address)) ||
          (sealedRetry &&
           !AppleAgxDmaShadowMatchesU64(
               shadow.Storage, shadow.BytesUsed, location->PatchOffset,
               (APPLE_AGX_U64)address)))
        return STATUS_INVALID_PARAMETER;
    }
  }
  /*
   * Patch is the final fallible writer of the private DMA copy.  Persist the
   * ownership boundary before SubmitCommand can retain this dxgkrnl-owned,
   * nonpaged buffer.  A sealed shadow remains readable but cannot be patched
   * or extended by a later transaction.
   */
  if (!sealedRetry &&
      !AppleAgxDmaShadowSeal(&shadow, Patch->SubmissionFenceId))
    return STATUS_INVALID_DEVICE_STATE;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  {
    LONG previousPhase = InterlockedCompareExchange(
        &adapter->OneShotPhase, AppleAgxOneShotPatched,
        AppleAgxOneShotPatchInProgress);
    if (previousPhase == AppleAgxOneShotPatchInProgress) {
      DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_INFO_LEVEL,
                 "AppleAgxOneShot: Patched fence=%lu\n",
                 Patch->SubmissionFenceId);
    } else if (previousPhase != AppleAgxOneShotPatched ||
               adapter->OneShotFence != Patch->SubmissionFenceId) {
      return STATUS_ACCESS_DENIED;
    }
  }
#endif
  return STATUS_SUCCESS;
}

static BOOLEAN AppleAgxGdiFormatBytesPerPixel(_In_ D3DDDIFORMAT Format,
                                               _Out_ PULONG BytesPerPixel) {
  if (BytesPerPixel == NULL)
    return FALSE;
  *BytesPerPixel = 0;

  switch (Format) {
  case D3DDDIFMT_A8B8G8R8:
  case D3DDDIFMT_X8B8G8R8:
  case D3DDDIFMT_A8R8G8B8:
  case D3DDDIFMT_X8R8G8B8:
    *BytesPerPixel = 4;
    return TRUE;
  case D3DDDIFMT_A8:
    *BytesPerPixel = 1;
    return TRUE;
  default:
    return FALSE;
  }
}

static BOOLEAN AppleAgxGdiSurfaceTypeSupported(
    _In_ D3DKMDT_GDISURFACETYPE Type, _In_ D3DDDIFORMAT Format,
    _Out_ PBOOLEAN CpuVisible) {
  if (CpuVisible == NULL)
    return FALSE;

  *CpuVisible = FALSE;
  switch (Type) {
  case D3DKMDT_GDISURFACE_TEXTURE:
  case D3DKMDT_GDISURFACE_STAGING:
    break;
  case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
  case D3DKMDT_GDISURFACE_EXISTINGSYSMEM:
    *CpuVisible = TRUE;
    break;
  case D3DKMDT_GDISURFACE_LOOKUPTABLE:
    return Format == D3DDDIFMT_A8;
  default:
    return FALSE;
  }

  if (Format == D3DDDIFMT_A8)
    return Type == D3DKMDT_GDISURFACE_STAGING ||
           Type == D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE;
  return TRUE;
}

BOOLEAN AppleAgxGdiAllocationDescriptionValid(
    _In_ const APPLE_AGX_GDI_ALLOCATION_PRIVATE *Description) {
  APPLE_AGX_GDI_SURFACE surface;
  ULONG bytesPerPixel;
  BOOLEAN cpuVisible;

  if (Description == NULL ||
      Description->Magic != APPLE_AGX_GDI_ALLOCATION_MAGIC ||
      Description->Version != APPLE_AGX_GDI_ALLOCATION_VERSION ||
      !AppleAgxGdiFormatBytesPerPixel(Description->Format, &bytesPerPixel) ||
      !AppleAgxGdiSurfaceTypeSupported(Description->Type,
                                       Description->Format, &cpuVisible) ||
      !AppleAgxGdiDescribeSurface(Description->Width, Description->Height,
                                  bytesPerPixel, 4, &surface))
    return FALSE;

  return Description->Pitch == surface.Pitch &&
         Description->BytesPerPixel == surface.BytesPerPixel &&
         Description->Size == surface.Size &&
         Description->CpuVisible == cpuVisible;
}

#define APPLE_AGX_GDI_LOCAL_SEGMENT_SET                                     \
  (1u << (APPLE_AGX_GDI_LOCAL_SEGMENT_ID - 1u))

static BOOLEAN AppleAgxAlignAllocation64K(_In_ ULONGLONG Size,
                                           _Out_ SIZE_T *AlignedSize) {
  const ULONGLONG mask = APPLE_AGX_WDDM_PAGE_SIZE_64K - 1ULL;
  ULONGLONG aligned;

  if (AlignedSize == NULL)
    return FALSE;
  *AlignedSize = 0;

  if (Size == 0ULL || Size > MAXSIZE_T || Size > MAXULONGLONG - mask)
    return FALSE;
  aligned = (Size + mask) & ~mask;
  if (aligned > MAXSIZE_T)
    return FALSE;
  *AlignedSize = (SIZE_T)aligned;
  return TRUE;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiGetStandardAllocationDriverData(
    HANDLE Adapter,
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *StandardAllocation) {
  D3DKMDT_GDISURFACEDATA *surfaceData;
  APPLE_AGX_GDI_ALLOCATION_PRIVATE description;
  APPLE_AGX_GDI_SURFACE surface;
  ULONG bytesPerPixel;
  UINT suppliedAllocationBytes;
  BOOLEAN cpuVisible;

  if (Adapter == NULL || StandardAllocation == NULL ||
      StandardAllocation->StandardAllocationType !=
          D3DKMDT_STANDARDALLOCATION_GDISURFACE ||
      StandardAllocation->PhysicalAdapterIndex != 0)
    return STATUS_INVALID_PARAMETER;

  surfaceData = StandardAllocation->pCreateGdiSurfaceData;
  if (surfaceData == NULL || surfaceData->Flags.Value != 0 ||
      !AppleAgxGdiFormatBytesPerPixel(surfaceData->Format, &bytesPerPixel) ||
      !AppleAgxGdiSurfaceTypeSupported(surfaceData->Type,
                                       surfaceData->Format, &cpuVisible) ||
      !AppleAgxGdiDescribeSurface(surfaceData->Width, surfaceData->Height,
                                  bytesPerPixel, 4, &surface))
    return STATUS_INVALID_PARAMETER;

  suppliedAllocationBytes =
      StandardAllocation->AllocationPrivateDriverDataSize;
  StandardAllocation->AllocationPrivateDriverDataSize = sizeof(description);
  StandardAllocation->ResourcePrivateDriverDataSize = 0;
  surfaceData->Pitch = surface.Pitch;

  if (StandardAllocation->pResourcePrivateDriverData != NULL)
    return STATUS_INVALID_PARAMETER;
  if (StandardAllocation->pAllocationPrivateDriverData == NULL)
    return STATUS_SUCCESS;
  if (suppliedAllocationBytes < sizeof(description))
    return STATUS_BUFFER_TOO_SMALL;

  RtlZeroMemory(&description, sizeof(description));
  description.Magic = APPLE_AGX_GDI_ALLOCATION_MAGIC;
  description.Version = APPLE_AGX_GDI_ALLOCATION_VERSION;
  description.Type = surfaceData->Type;
  description.Format = surfaceData->Format;
  description.Width = surface.Width;
  description.Height = surface.Height;
  description.Pitch = surface.Pitch;
  description.BytesPerPixel = surface.BytesPerPixel;
  description.Size = surface.Size;
  description.CpuVisible = cpuVisible;
  RtlCopyMemory(StandardAllocation->pAllocationPrivateDriverData,
                &description, sizeof(description));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCreateAllocation(
    HANDLE Adapter, DXGKARG_CREATEALLOCATION *CreateAllocation) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  DXGK_ALLOCATIONINFO *AllocationInfo;
  const APPLE_AGX_GDI_ALLOCATION_PRIVATE *description;
  APPLE_AGX_GDI_ALLOCATION *allocation;
  SIZE_T alignedSize;

  if (adapter == NULL || CreateAllocation == NULL ||
      CreateAllocation->NumAllocations != 1 ||
      CreateAllocation->pAllocationInfo == NULL ||
      CreateAllocation->PrivateDriverDataSize != 0 ||
      CreateAllocation->pPrivateDriverData != NULL ||
      CreateAllocation->Flags.Resource || CreateAllocation->hResource != NULL)
    return STATUS_INVALID_PARAMETER;

  AllocationInfo = &CreateAllocation->pAllocationInfo[0];
  if (AllocationInfo->pPrivateDriverData == NULL ||
      AllocationInfo->PrivateDriverDataSize !=
          sizeof(APPLE_AGX_GDI_ALLOCATION_PRIVATE))
    return STATUS_INVALID_PARAMETER;
  description = (const APPLE_AGX_GDI_ALLOCATION_PRIVATE *)
      AllocationInfo->pPrivateDriverData;
  if (!AppleAgxGdiAllocationDescriptionValid(description) ||
      !AppleAgxAlignAllocation64K(description->Size, &alignedSize))
    return STATUS_INVALID_PARAMETER;

  /*
   * Do not hand VidMm an allocation until the segment it names, the paging
   * operations for that segment, and the Apple UAT mapping all exist.  This
   * keeps the partially constructed GDI path truthful and hardware inert.
   */
  if (!adapter->GdiMemoryReady)
    return STATUS_NOT_SUPPORTED;

  allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation),
                               APPLE_AGX_POOL_TAG);
  if (allocation == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(allocation, sizeof(*allocation));
  allocation->Magic = APPLE_AGX_GDI_ALLOCATION_HANDLE_MAGIC;
  allocation->Description = *description;

  AllocationInfo->Alignment = (UINT)APPLE_AGX_WDDM_PAGE_SIZE_64K;
  AllocationInfo->Size = alignedSize;
  AllocationInfo->PitchAlignedSize = alignedSize;
  AllocationInfo->HintedBank.Value = 0;
  AllocationInfo->PreferredSegment.Value = 0;
  AllocationInfo->PreferredSegment.SegmentId0 =
      APPLE_AGX_GDI_LOCAL_SEGMENT_ID;
  AllocationInfo->SupportedReadSegmentSet = APPLE_AGX_GDI_LOCAL_SEGMENT_SET;
  AllocationInfo->SupportedWriteSegmentSet = APPLE_AGX_GDI_LOCAL_SEGMENT_SET;
  AllocationInfo->EvictionSegmentSet = 0;
  AllocationInfo->hAllocation = allocation;
  AllocationInfo->FlagsWddm2.Value = 0;
  AllocationInfo->FlagsWddm2.AccessedPhysically = 1;
  AllocationInfo->pAllocationUsageHint = NULL;
  AllocationInfo->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  AllocationInfo->Flags2.Value = 0;
  AllocationInfo->PhysicalAdapterIndex = 0;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiDestroyAllocation(
    HANDLE Adapter, const DXGKARG_DESTROYALLOCATION *DestroyAllocation) {
  UINT index;

  if (Adapter == NULL || DestroyAllocation == NULL ||
      DestroyAllocation->hResource != NULL ||
      DestroyAllocation->NumAllocations == 0 ||
      DestroyAllocation->pAllocationList == NULL)
    return STATUS_INVALID_PARAMETER;

  for (index = 0; index < DestroyAllocation->NumAllocations; ++index) {
    APPLE_AGX_GDI_ALLOCATION *allocation =
        (APPLE_AGX_GDI_ALLOCATION *)DestroyAllocation->pAllocationList[index];
    if (allocation == NULL ||
        allocation->Magic != APPLE_AGX_GDI_ALLOCATION_HANDLE_MAGIC)
      return STATUS_INVALID_PARAMETER;
  }
  for (index = 0; index < DestroyAllocation->NumAllocations; ++index) {
    APPLE_AGX_GDI_ALLOCATION *allocation =
        (APPLE_AGX_GDI_ALLOCATION *)DestroyAllocation->pAllocationList[index];
    allocation->Magic = 0;
    ExFreePoolWithTag(allocation, APPLE_AGX_POOL_TAG);
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiDescribeAllocation(
    HANDLE Adapter, DXGKARG_DESCRIBEALLOCATION *DescribeAllocation) {
  APPLE_AGX_GDI_ALLOCATION *allocation;

  if (Adapter == NULL || DescribeAllocation == NULL)
    return STATUS_INVALID_PARAMETER;
  allocation = (APPLE_AGX_GDI_ALLOCATION *)DescribeAllocation->hAllocation;
  if (allocation == NULL ||
      allocation->Magic != APPLE_AGX_GDI_ALLOCATION_HANDLE_MAGIC ||
      !AppleAgxGdiAllocationDescriptionValid(&allocation->Description))
    return STATUS_INVALID_PARAMETER;

  DescribeAllocation->Width = allocation->Description.Width;
  DescribeAllocation->Height = allocation->Description.Height;
  DescribeAllocation->Format = allocation->Description.Format;
  RtlZeroMemory(&DescribeAllocation->MultisampleMethod,
                sizeof(DescribeAllocation->MultisampleMethod));
  DescribeAllocation->RefreshRate.Numerator = 0;
  DescribeAllocation->RefreshRate.Denominator = 1;
  DescribeAllocation->PrivateDriverFormatAttribute = 0;
  DescribeAllocation->Flags.Value = 0;
  DescribeAllocation->Rotation = D3DDDI_ROTATION_IDENTITY;
  return STATUS_SUCCESS;
}
