#include "render_admission.h"

C_ASSERT(sizeof(ADMISSION_PRESENT_BLT_COMMAND) == 168);
C_ASSERT(sizeof(RECT) == sizeof(APPLE_AGX_GDI_RECT));
C_ASSERT(sizeof(DXGK_PRESENTALLOCATIONINFO) == 32);
C_ASSERT(FIELD_OFFSET(DXGK_PRESENTALLOCATIONINFO, AllocationVirtualAddress) == 8);

static ADMISSION_OPEN_ALLOCATION *AdmissionPresentOpen(
    ADMISSION_DEVICE *Device, const DXGK_ALLOCATIONLIST *List,
    UINT Index, BOOLEAN Write, ADMISSION_PRESENT_OPEN_ENDPOINT *Evidence) {
  ADMISSION_OPEN_ALLOCATION *opened =
      (ADMISSION_OPEN_ALLOCATION *)List[Index].hDeviceSpecificAllocation;
  if (Evidence != NULL) {
    RtlZeroMemory(Evidence, sizeof(*Evidence));
    Evidence->Index = Index;
    Evidence->Handle = (unsigned long long)(ULONG_PTR)opened;
    Evidence->Segment = List[Index].SegmentId;
    Evidence->WriteOperation = List[Index].WriteOperation;
    Evidence->GpuVirtualAddress = List[Index].VirtualAddress;
  }
  if (opened == NULL) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_NULL_HANDLE;
    return NULL;
  }
  if (Evidence != NULL) Evidence->OpenedMagic = opened->Magic;
  if (opened->Magic != ADMISSION_OPEN_ALLOCATION_MAGIC) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_BAD_MAGIC;
    return NULL;
  }
  if (Evidence != NULL)
    Evidence->OpenedDevice = (unsigned long long)(ULONG_PTR)opened->Device;
  if (opened->Device != Device) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_FOREIGN_DEVICE;
    return NULL;
  }
  if (Evidence != NULL)
    Evidence->Allocation = (unsigned long long)(ULONG_PTR)opened->Allocation;
  if (opened->Allocation == NULL) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_NULL_ALLOCATION;
    return NULL;
  }
  if (Evidence != NULL) Evidence->AllocationMagic = opened->Allocation->Magic;
  if (opened->Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_BAD_ALLOCATION_MAGIC;
    return NULL;
  }
  if (Evidence != NULL)
    Evidence->DescriptionMagic = opened->Allocation->Description.Magic;
  if (!AdmissionAllocationDescriptionValid(&opened->Allocation->Description)) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_BAD_DESCRIPTION;
    return NULL;
  }
  if (Evidence != NULL) Evidence->ReadOnly = opened->ReadOnly ? 1u : 0u;
  if (Write && opened->ReadOnly) {
    if (Evidence != NULL) Evidence->Reason = ADMISSION_PRESENT_OPEN_READ_ONLY;
    return NULL;
  }
  return opened;
}

static VOID AdmissionPresentStagingSurfaces(
    const ADMISSION_ALLOCATION_DESCRIPTION *Source,
    const ADMISSION_ALLOCATION_DESCRIPTION *Destination, ULONG *Detail) {
  Detail[0] = Source->Type;
  Detail[1] = Source->Format;
  Detail[2] = Source->Width;
  Detail[3] = Source->Height;
  Detail[4] = Destination->Type;
  Detail[5] = Destination->Format;
  Detail[6] = Destination->Width;
  Detail[7] = Destination->Height;
}

/* *Refusal names the check that refused (ADMISSION_PRESENT_BLT_* or
 * ADMISSION_PRESENT_STAGING_BLT_*); Detail are the receipt's blt words.
 * *GdiTexture: the destination is a window's GDI texture (Wom1GdiAccel). */
static NTSTATUS AdmissionPresentBltBuild(
    ADMISSION_DEVICE *Device, HANDLE Context, DXGKARG_PRESENT *Present,
    ULONG *Refusal, ULONG *Detail, BOOLEAN *GdiTexture) {
  ADMISSION_PRESENT_BLT_INPUT input;
  ADMISSION_OPEN_ALLOCATION *source, *destination;
  ADMISSION_PRESENT_OPEN_ENDPOINT sourceEvidence, destinationEvidence;
  DXGK_ALLOCATIONLIST virtualList[3];
  const DXGK_ALLOCATIONLIST *allocationList;
  APPLE_AGX_DMA_SHADOW shadow;
  D3DDDI_PATCHLOCATIONLIST *patch;
  BOOLEAN virtualAddressing;
  UINT capacity, bytes, next;
  *Refusal = ADMISSION_PRESENT_STAGING_BLT_ARGUMENTS;
  virtualAddressing = Context != NULL &&
      ((ADMISSION_RENDER_CONTEXT *)Context)->Object.Magic ==
          ADMISSION_OBJECT_CONTEXT_MAGIC &&
      (((ADMISSION_RENDER_CONTEXT *)Context)->Object.Flags &
       ADMISSION_CONTEXT_VIRTUAL_ADDRESSING) != 0u;
  if (Device == NULL || Context == NULL || Present == NULL ||
      !AdmissionPresentBltFlags(Present->Flags.Value) || Present->pDmaBuffer == NULL ||
      Present->pDmaBufferPrivateData == NULL || Present->pAllocationList == NULL ||
      (!virtualAddressing &&
       (Present->pPatchLocationListOut == NULL ||
        Present->PatchLocationListOutSize < 2u)) ||
      Present->pPrivateDriverData != NULL || Present->PrivateDriverDataSize != 0u ||
      Present->pDstSubRects == NULL || Present->SubRectCnt == 0u ||
      Present->DmaBufferPrivateDataSize <=
          sizeof(APPLE_AGX_DMA_SHADOW_HEADER) + sizeof(APPLE_AGX_DMA_SHADOW_RECORD))
    return STATUS_INVALID_PARAMETER;
  allocationList = Present->pAllocationList;
  if (virtualAddressing) {
    if (Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].SegmentId != 0u ||
        Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].SegmentId != 0u ||
        Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].PhysicalAdapterIndex != 0u ||
        Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].PhysicalAdapterIndex != 0u)
      return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(virtualList, sizeof(virtualList));
    virtualList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation =
        Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
    virtualList[DXGK_PRESENT_SOURCE_INDEX].VirtualAddress =
        Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].AllocationVirtualAddress;
    virtualList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation =
        Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation;
    virtualList[DXGK_PRESENT_DESTINATION_INDEX].VirtualAddress =
        Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].AllocationVirtualAddress;
    virtualList[DXGK_PRESENT_DESTINATION_INDEX].WriteOperation = 1u;
    allocationList = virtualList;
  }
  source = AdmissionPresentOpen(Device, allocationList, 1u, FALSE,
                                &sourceEvidence);
  destination = AdmissionPresentOpen(Device, allocationList, 2u, TRUE,
                                     &destinationEvidence);
  if (source == NULL || destination == NULL) {
    AdmissionRecordPresentOpenFailure(Device, Context, Present,
                                      &sourceEvidence, &destinationEvidence);
    *Refusal = ADMISSION_PRESENT_STAGING_BLT_HANDLE;
    return STATUS_INVALID_HANDLE;
  }
  /* DxgkDdiPresent: this status answers a blt whose color conversion the
   * driver cannot do. */
  if (!AdmissionPresentColourReady(Present->Flags.Value,
          CONTAINING_RECORD(source->Allocation, ADMISSION_ALLOCATION_HANDLE,
                            Object)->SrgbEncoded)) {
    *Refusal = ADMISSION_PRESENT_BLT_NOT_ENCODED;
    return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
  }
  /* The copy reads and writes pictures of the described pitch. Any other
   * layout would come out as noise, so it is refused, not copied. */
  if (source->NativeLayout != 0u || destination->NativeLayout != 0u) {
    *Refusal = ADMISSION_PRESENT_STAGING_BLT_LAYOUT;
    return STATUS_INVALID_PARAMETER;
  }
  RtlZeroMemory(&input, sizeof(input));
  input.Command.SourceDescription = source->Allocation->Description;
  input.Command.DestinationDescription = destination->Allocation->Description;
  input.Command.ContextToken = (ULONGLONG)(ULONG_PTR)Context;
  if (virtualAddressing) {
    input.Command.Version = ADMISSION_PRESENT_BLT_GPUVA_VERSION;
    input.Command.SourceLocation =
        allocationList[DXGK_PRESENT_SOURCE_INDEX].VirtualAddress;
    input.Command.DestinationLocation =
        allocationList[DXGK_PRESENT_DESTINATION_INDEX].VirtualAddress;
  }
  /* Wom1GdiAccel: dxgkrnl blts a redirected present straight into the
   * window's texture (the surface DWM samples), with the window's rectangles.
   * GdiType is set only for a GDI surface: neither the shared primary nor a
   * texture of the UMD, which have the same description, change their path.
   * A blt within one surface is no such present. */
  if (virtualAddressing && source->Allocation != destination->Allocation &&
      CONTAINING_RECORD(destination->Allocation, ADMISSION_ALLOCATION_HANDLE,
                        Object)->GdiType ==
          ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE) {
    input.Command.Version = ADMISSION_PRESENT_BLT_GPUONLY_VERSION;
    *GdiTexture = TRUE;
  }
  input.SameAllocation = source->Allocation == destination->Allocation;
  RtlCopyMemory(&input.Command.SourceRect, &Present->SrcRect, sizeof(RECT));
  RtlCopyMemory(&input.Command.DestinationRect, &Present->DstRect,
                sizeof(RECT));
  input.Rects = (const APPLE_AGX_GDI_RECT *)Present->pDstSubRects;
  input.RectCount = Present->SubRectCnt;
  input.MultipassOffset = Present->MultipassOffset;
  AdmissionPresentStagingSurfaces(&input.Command.SourceDescription,
                                  &input.Command.DestinationDescription,
                                  Detail);
  Detail[8] = input.Command.SourceRect.Right;
  Detail[9] = input.Command.SourceRect.Bottom;
  Detail[10] = input.Command.DestinationRect.Right;
  Detail[11] = input.Command.DestinationRect.Bottom;
  Detail[12] = input.RectCount;
  *Refusal = ADMISSION_PRESENT_STAGING_BLT_SEGMENT;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  AdmissionDwmFrameRecordBlt(CONTAINING_RECORD(Device->Object.Adapter,
      ADMISSION_CONTEXT, ObjectAdapter), Context,
      (ULONGLONG)source->RuntimeAllocation,
      (ULONGLONG)destination->RuntimeAllocation,
      input.Command.SourceLocation, input.Command.DestinationLocation);
#endif
  if (!virtualAddressing && Present->pAllocationList[1].SegmentId != 0u &&
      !AdmissionPresentLocationEncode(Present->pAllocationList[1].SegmentId,
          (ULONGLONG)Present->pAllocationList[1].PhysicalAddress.QuadPart,
          &input.Command.SourceLocation))
    return STATUS_INVALID_ADDRESS;
  if (!virtualAddressing && Present->pAllocationList[2].SegmentId != 0u &&
      (Present->pAllocationList[2].SegmentId != 2u ||
       !AdmissionPresentLocationEncode(2u,
          (ULONGLONG)Present->pAllocationList[2].PhysicalAddress.QuadPart,
          &input.Command.DestinationLocation)))
    return STATUS_INVALID_ADDRESS;
  *Refusal = ADMISSION_PRESENT_STAGING_BLT_BUFFER;
  capacity = Present->DmaBufferPrivateDataSize -
      (UINT)sizeof(APPLE_AGX_DMA_SHADOW_HEADER) - (UINT)sizeof(APPLE_AGX_DMA_SHADOW_RECORD);
  if (capacity > Present->DmaSize)
    capacity = Present->DmaSize;
  /* G2 HW2b: one GPU present job takes at most APPLE_AGX_PRESENT_MAX_RECTS
   * sub-rects; more continue in the next multipass DMA buffer. */
  if (virtualAddressing &&
      capacity > sizeof(ADMISSION_PRESENT_BLT_COMMAND) +
                     APPLE_AGX_PRESENT_MAX_RECTS * sizeof(RECT))
    capacity = (UINT)(sizeof(ADMISSION_PRESENT_BLT_COMMAND) +
                      APPLE_AGX_PRESENT_MAX_RECTS * sizeof(RECT));
  if (capacity < sizeof(ADMISSION_PRESENT_BLT_COMMAND) + sizeof(RECT))
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
  /* DxgkDdiPresent: STATUS_GRAPHICS_CANNOTCOLORCONVERT is the answer to a blt
   * with a color conversion the device cannot do. The CPU converts nothing,
   * so on a context without GPU virtual addresses only equal pixels pass. */
  if (!virtualAddressing &&
      AdmissionPresentFormatPair(input.Command.SourceDescription.Format,
          input.Command.DestinationDescription.Format) !=
          ADMISSION_PRESENT_PAIR_COPY) {
    *Refusal = ADMISSION_PRESENT_BLT_BAD_FORMAT_PAIR;
    return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
  }
  if (!AdmissionPresentBltEncode(&input, Present->pDmaBuffer, capacity, &bytes, &next)) {
    *Refusal = AdmissionPresentBltRefusal(&input);
    return *Refusal == ADMISSION_PRESENT_BLT_BAD_FORMAT_PAIR
               ? STATUS_GRAPHICS_CANNOTCOLORCONVERT
               : STATUS_INVALID_PARAMETER;
  }
  AppleAgxDmaShadowInitialize(&shadow, Present->pDmaBufferPrivateData,
                             Present->DmaBufferPrivateDataSize);
  if (!AppleAgxDmaShadowAppend(&shadow, 0u, Present->pDmaBuffer, bytes))
    return STATUS_INVALID_USER_BUFFER;
  if (!virtualAddressing) {
    patch = Present->pPatchLocationListOut;
    RtlZeroMemory(patch, 2u * sizeof(*patch));
    patch[0].AllocationIndex = 1u;
    patch[0].SlotId = 0u;
    patch[0].PatchOffset = FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, SourceLocation);
    patch[1].AllocationIndex = 2u;
    patch[1].SlotId = 1u;
    patch[1].PatchOffset = FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, DestinationLocation);
    Present->pPatchLocationListOut += 2u;
    Present->PatchLocationListOutSize -= 2u;
  }
  Present->pDmaBuffer = (PUCHAR)Present->pDmaBuffer + bytes;
  Present->MultipassOffset = next;
  return next == input.RectCount
             ? STATUS_SUCCESS
             : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

_Use_decl_annotations_ NTSTATUS AdmissionPresentBlt(
    ADMISSION_DEVICE *Device, HANDLE Context, DXGKARG_PRESENT *Present) {
  ULONG refusal = 0u;
  ULONG detail[ADMISSION_PRESENT_STAGING_LAST_WORDS - 2u] = {0};
  BOOLEAN gdiTexture = FALSE;
  const UINT passStart = Present != NULL ? Present->MultipassOffset : 0u;
  NTSTATUS status = AdmissionPresentBltBuild(Device, Context, Present,
                                             &refusal, detail, &gdiTexture);
  /* A pass that filled its DMA buffer continues; it refused nothing. */
  const BOOLEAN built = NT_SUCCESS(status) ||
      (status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && Present != NULL &&
       Present->MultipassOffset != passStart);
  if (Device != NULL && Device->Object.Adapter != NULL &&
      (!built || detail[4] == ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING))
    AdmissionNotePresentStaging(
        CONTAINING_RECORD(Device->Object.Adapter, ADMISSION_CONTEXT,
                          ObjectAdapter),
        built ? AdmissionPresentStagingBltBuilt
              : AdmissionPresentStagingBltRefused,
        refusal, status, detail, RTL_NUMBER_OF(detail));
  if (gdiTexture)
    AdmissionNoteGdiSurface(
        CONTAINING_RECORD(Device->Object.Adapter, ADMISSION_CONTEXT,
                          ObjectAdapter),
        built ? AdmissionGdiPresentBuilt : AdmissionGdiPresentRefused,
        detail[4], refusal, 0ULL, status, detail, RTL_NUMBER_OF(detail));
  return status;
}

static BOOLEAN AdmissionPresentPrivateView(PVOID Data, UINT Bytes,
    APPLE_AGX_DMA_SHADOW *Shadow, APPLE_AGX_DMA_SHADOW_VIEW *View,
    ADMISSION_PRESENT_BLT_COMMAND *Command, ULONG *Stage) {
  UINT extent;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateMissing;
  if (Data == NULL)
    return FALSE;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateShadow;
  if (!AppleAgxDmaShadowOpen(Shadow, Data, Bytes))
    return FALSE;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateExtent;
  if (!AppleAgxDmaShadowExtent(Data, Shadow->BytesUsed, &extent))
    return FALSE;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateRecord;
  if (!AppleAgxDmaShadowFind(Data, Shadow->BytesUsed, 0u, extent, View))
    return FALSE;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateCommand;
  if (!AdmissionPresentBltValidate(View->Bytes, View->DmaBytes, 0, Command))
    return FALSE;
  if (Stage != NULL)
    *Stage = AdmissionPresentPrivateValid;
  return TRUE;
}

_Use_decl_annotations_ BOOLEAN AdmissionPresentIsBltPrivate(PVOID Data, UINT Bytes) {
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_PRESENT_BLT_COMMAND command;
  return AdmissionPresentPrivateView(Data, Bytes, &shadow, &view, &command, NULL);
}

_Use_decl_annotations_ ULONG AdmissionPresentPrivateStage(
    PVOID Data, UINT Bytes, ADMISSION_PRESENT_BLT_COMMAND *Command) {
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_PRESENT_BLT_COMMAND local;
  ULONG stage = AdmissionPresentPrivateMissing;
  RtlZeroMemory(&local, sizeof(local));
  (void)AdmissionPresentPrivateView(Data, Bytes, &shadow, &view, &local, &stage);
  if (Command != NULL)
    *Command = local;
  return stage;
}

_Use_decl_annotations_ NTSTATUS AdmissionPresentPatch(
    ADMISSION_CONTEXT *Context, const DXGKARG_PATCH *Args) {
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_PRESENT_BLT_COMMAND command;
  ADMISSION_RENDER_CONTEXT *render;
  ADMISSION_DEVICE *device;
  ADMISSION_OPEN_ALLOCATION *opened;
  const D3DDDI_PATCHLOCATIONLIST *patch;
  ULONGLONG locations[2];
  UINT index, offset;
  if (Context == NULL || Args == NULL || Args->hContext == NULL ||
      Args->Flags.Value != 2u || Args->EngineOrdinal != 0u ||
      Args->pDmaBuffer == NULL || Args->pAllocationList == NULL ||
      Args->AllocationListSize < 3u || Args->pPatchLocationList == NULL ||
      Args->PatchLocationListSubmissionLength != 2u ||
      Args->PatchLocationListSubmissionStart > Args->PatchLocationListSize ||
      2u > Args->PatchLocationListSize - Args->PatchLocationListSubmissionStart ||
      !AdmissionPresentPrivateView(Args->pDmaBufferPrivateData,
          Args->DmaBufferPrivateDataSize, &shadow, &view, &command, NULL) ||
      command.Version != ADMISSION_PRESENT_BLT_VERSION ||
      command.ContextToken != (ULONGLONG)(ULONG_PTR)Args->hContext ||
      Args->DmaBufferSubmissionStartOffset != 0u ||
      Args->DmaBufferSubmissionEndOffset != view.DmaBytes ||
      view.DmaBytes > Args->DmaBufferSize ||
      !AdmissionNonPagingPrivateRangeCovers(shadow.BytesUsed,
          Args->DmaBufferPrivateDataSubmissionStartOffset,
          Args->DmaBufferPrivateDataSubmissionEndOffset,
          Args->DmaBufferPrivateDataSize))
    return STATUS_INVALID_PARAMETER;
  render = (ADMISSION_RENDER_CONTEXT *)Args->hContext;
  if (render->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      render->Object.Device == NULL || render->Object.Device->Adapter != &Context->ObjectAdapter)
    return STATUS_INVALID_HANDLE;
  device = CONTAINING_RECORD(render->Object.Device, ADMISSION_DEVICE, Object);
  for (index = 0u; index < 2u; ++index) {
    patch = &Args->pPatchLocationList[Args->PatchLocationListSubmissionStart + index];
    offset = index == 0u ? FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, SourceLocation) :
                           FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, DestinationLocation);
    opened = AdmissionPresentOpen(device, Args->pAllocationList, index + 1u,
                                  index != 0u, NULL);
    if (opened == NULL || patch->AllocationIndex != index + 1u || patch->SlotId != index ||
        patch->AllocationOffset != 0u || patch->PatchOffset != offset || patch->SplitOffset != 0u ||
        RtlCompareMemory(&opened->Allocation->Description,
            index == 0u ? &command.SourceDescription : &command.DestinationDescription,
            sizeof(ADMISSION_ALLOCATION_DESCRIPTION)) != sizeof(ADMISSION_ALLOCATION_DESCRIPTION) ||
        (index == 1u && Args->pAllocationList[2].SegmentId != 2u) ||
        !AdmissionPresentLocationEncode(Args->pAllocationList[index + 1u].SegmentId,
            (ULONGLONG)Args->pAllocationList[index + 1u].PhysicalAddress.QuadPart, &locations[index]))
      return STATUS_INVALID_PARAMETER;
  }
  /* Validate the entire pair before updating either endpoint. The private
   * shadow stays patchable; Submit takes its own immutable command snapshot. */
  for (index = 0u; index < 2u; ++index) {
    offset = index == 0u ? FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, SourceLocation) :
                           FIELD_OFFSET(ADMISSION_PRESENT_BLT_COMMAND, DestinationLocation);
    if (!AppleAgxDmaShadowPatchU64(shadow.Storage, shadow.BytesUsed, offset, locations[index]))
      return STATUS_INVALID_USER_BUFFER;
    RtlCopyMemory((PUCHAR)Args->pDmaBuffer + offset, &locations[index], sizeof(locations[index]));
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionPresentSubmitTraced(
    ADMISSION_CONTEXT *Context, const DXGKARG_SUBMITCOMMAND *Args,
    BOOLEAN Trace) {
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_PRESENT_BLT_COMMAND command;
  ADMISSION_RENDER_CONTEXT *render;
  ULONG guard = AdmissionPresentSubmitAccepted;
#if !defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  (void)Trace;
#endif
#define PRESENT_GUARD(condition, value)                                      \
  do {                                                                       \
    if (condition) {                                                         \
      guard = (value);                                                       \
      AdmissionSubmitTraceValueWindows(Context, Trace,                       \
          AdmissionSubmitTracePresentGuard, guard);                          \
      return STATUS_INVALID_PARAMETER;                                       \
    }                                                                        \
  } while (0)
  if (Context == NULL || Args == NULL)
    return STATUS_INVALID_PARAMETER;
  PRESENT_GUARD(!Context->Started, AdmissionPresentSubmitNotStarted);
  PRESENT_GUARD(Args->hContext == NULL, AdmissionPresentSubmitContextMissing);
  PRESENT_GUARD((Args->Flags.Value & ~0x82u) != 0u,
                AdmissionPresentSubmitFlags);
  PRESENT_GUARD(!Args->Flags.Present, AdmissionPresentSubmitPresentFlag);
  PRESENT_GUARD(Args->SubmissionFenceId == 0u, AdmissionPresentSubmitFence);
  PRESENT_GUARD(Args->NodeOrdinal != 0u, AdmissionPresentSubmitNode);
  PRESENT_GUARD(Args->EngineOrdinal != 0u, AdmissionPresentSubmitEngine);
  PRESENT_GUARD(!AdmissionPresentPrivateView(Args->pDmaBufferPrivateData,
      Args->DmaBufferPrivateDataSize, &shadow, &view, &command, NULL),
      AdmissionPresentSubmitPrivate);
  PRESENT_GUARD(!AdmissionPresentBltValidate(view.Bytes, view.DmaBytes, 1,
      &command), AdmissionPresentSubmitResidency);
  PRESENT_GUARD(command.ContextToken != (ULONGLONG)(ULONG_PTR)Args->hContext,
                AdmissionPresentSubmitContextToken);
  PRESENT_GUARD(Args->DmaBufferSubmissionStartOffset != 0u,
                AdmissionPresentSubmitDmaStart);
  PRESENT_GUARD(Args->DmaBufferSubmissionEndOffset != view.DmaBytes,
                AdmissionPresentSubmitDmaEnd);
  PRESENT_GUARD(view.DmaBytes > Args->DmaBufferSize,
                AdmissionPresentSubmitDmaSize);
  PRESENT_GUARD(Args->DmaBufferPrivateDataSubmissionStartOffset != 0u,
                AdmissionPresentSubmitPrivateStart);
  PRESENT_GUARD(Args->DmaBufferPrivateDataSubmissionEndOffset != 0u &&
      Args->DmaBufferPrivateDataSubmissionEndOffset < shadow.BytesUsed,
                AdmissionPresentSubmitPrivateEndLow);
  PRESENT_GUARD(Args->DmaBufferPrivateDataSubmissionEndOffset >
      Args->DmaBufferPrivateDataSize, AdmissionPresentSubmitPrivateEndHigh);
  render = (ADMISSION_RENDER_CONTEXT *)Args->hContext;
  if (render->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC) {
    guard = AdmissionPresentSubmitObject;
    goto InvalidHandle;
  }
  if (render->Object.Device == NULL) {
    guard = AdmissionPresentSubmitDevice;
    goto InvalidHandle;
  }
  if (render->Object.Device->Adapter != &Context->ObjectAdapter) {
    guard = AdmissionPresentSubmitAdapter;
    goto InvalidHandle;
  }
  if (!render->SchedulerContext.Active) {
    guard = AdmissionPresentSubmitInactive;
    goto InvalidHandle;
  }
  /* Binding is deliberately at Submit: legal prepatch can skip Patch. */
  AdmissionSubmitTraceValueWindows(Context, Trace,
      AdmissionSubmitTracePresentGuard, AdmissionPresentSubmitAccepted);
  return AdmissionPagingSubmitPresent(Context, Args, view.Bytes, view.DmaBytes);
InvalidHandle:
  AdmissionSubmitTraceValueWindows(Context, Trace,
      AdmissionSubmitTracePresentGuard, guard);
  return STATUS_INVALID_HANDLE;
#undef PRESENT_GUARD
}

_Use_decl_annotations_ NTSTATUS AdmissionPresentSubmit(
    ADMISSION_CONTEXT *Context, const DXGKARG_SUBMITCOMMAND *Args) {
  return AdmissionPresentSubmitTraced(Context, Args, FALSE);
}

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
/* The submission's fence completes in scheduler order without any work. */
static NTSTATUS AdmissionPresentSubmitEmpty(
    ADMISSION_CONTEXT *Adapter, const DXGKARG_SUBMITCOMMANDVIRTUAL *Args) {
  DXGKARG_SUBMITCOMMAND submit;
  RtlZeroMemory(&submit, sizeof(submit));
  submit.hContext = Args->hContext;
  submit.Flags.Value = Args->Flags.Value;
  submit.NodeOrdinal = Args->NodeOrdinal;
  submit.EngineOrdinal = Args->EngineOrdinal;
  submit.SubmissionFenceId = Args->SubmissionFenceId;
  submit.DmaBufferSize = Args->DmaBufferSize;
  return AdmissionCpuQueueSubmit(Adapter, &submit, ADMISSION_CPU_PACKET_NOP,
                                 NULL, 0u);
}

/* A skipped picture is harmless once; a window whose every picture is skipped
 * is frozen, and only a run of them shows it. Per destination (address and
 * submitting context) the pictures skipped since the last one that was copied.
 * Detail words 8-11 of the skipped copy: this destination's run, the longest
 * run since the driver was loaded, the destination address. */
#define ADMISSION_PRESENT_SKIP_RUNS 8u
static struct {
  ULONGLONG Destination, Context;
  ULONG Run, Used;
} AdmissionPresentSkipRuns[ADMISSION_PRESENT_SKIP_RUNS];
static ULONG AdmissionPresentSkipLongest, AdmissionPresentSkipClock;
static volatile LONG AdmissionPresentSkipActive;
static KSPIN_LOCK AdmissionPresentSkipLock; /* zero is initialized */

static VOID AdmissionPresentNoteRun(const ADMISSION_PRESENT_BLT_COMMAND *Command,
                                    BOOLEAN Skipped, ULONG *Detail) {
  KIRQL irql;
  ULONG index, slot = 0u;
  /* Nothing was skipped lately: the ordinary present pays one read. */
  if (!Skipped && !InterlockedCompareExchange(&AdmissionPresentSkipActive, 0, 0))
    return;
  KeAcquireSpinLock(&AdmissionPresentSkipLock, &irql);
  for (index = 0u; index < ADMISSION_PRESENT_SKIP_RUNS; ++index) {
    if (AdmissionPresentSkipRuns[index].Run != 0u &&
        AdmissionPresentSkipRuns[index].Destination == Command->DestinationLocation &&
        AdmissionPresentSkipRuns[index].Context == Command->ContextToken) {
      slot = index;
      break;
    }
    if (AdmissionPresentSkipRuns[index].Run == 0u ||
        (AdmissionPresentSkipRuns[slot].Run != 0u &&
         AdmissionPresentSkipRuns[index].Used < AdmissionPresentSkipRuns[slot].Used))
      slot = index;
  }
  if (index == ADMISSION_PRESENT_SKIP_RUNS && Skipped) {
    if (AdmissionPresentSkipRuns[slot].Run == 0u)
      InterlockedIncrement(&AdmissionPresentSkipActive);
    AdmissionPresentSkipRuns[slot].Destination = Command->DestinationLocation;
    AdmissionPresentSkipRuns[slot].Context = Command->ContextToken;
    AdmissionPresentSkipRuns[slot].Run = 0u;
  }
  if (Skipped) {
    ++AdmissionPresentSkipRuns[slot].Run;
    AdmissionPresentSkipRuns[slot].Used = ++AdmissionPresentSkipClock;
    if (AdmissionPresentSkipRuns[slot].Run > AdmissionPresentSkipLongest)
      AdmissionPresentSkipLongest = AdmissionPresentSkipRuns[slot].Run;
    Detail[8] = AdmissionPresentSkipRuns[slot].Run;
    Detail[9] = AdmissionPresentSkipLongest;
    Detail[10] = (ULONG)Command->DestinationLocation;
    Detail[11] = (ULONG)(Command->DestinationLocation >> 32);
  } else if (index != ADMISSION_PRESENT_SKIP_RUNS) {
    AdmissionPresentSkipRuns[slot].Run = 0u;
    InterlockedDecrement(&AdmissionPresentSkipActive);
  }
  KeReleaseSpinLock(&AdmissionPresentSkipLock, irql);
}

_Use_decl_annotations_ NTSTATUS AdmissionPresentSubmitVirtual(
    ADMISSION_CONTEXT *Adapter, ADMISSION_RENDER_CONTEXT *Context,
    const DXGKARG_SUBMITCOMMANDVIRTUAL *Args) {
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_PRESENT_BLT_COMMAND command;
  DXGKARG_SUBMITCOMMAND submit;
  NTSTATUS gpu = STATUS_NOT_SUPPORTED;
  ULONG path = 1u, detail[12] = {0};
  BOOLEAN staging, gpu_only, converted;
  if (Adapter == NULL || Context == NULL || Args == NULL ||
      (Context->Object.Flags & ADMISSION_CONTEXT_VIRTUAL_ADDRESSING) == 0u ||
      Context->GpuvaG3Process == NULL || Context->GpuvaG3Poisoned ||
      (Args->Flags.Value & ~0x82u) != 0u || !Args->Flags.Present ||
      Args->DmaBufferUmdPrivateDataSize != 0u ||
      Args->DmaBufferVirtualAddress < 0x4000ULL ||
      Args->DmaBufferVirtualAddress >= (1ULL << 39) ||
      !AdmissionPresentPrivateView(Args->pDmaBufferPrivateData,
          Args->DmaBufferPrivateDataSize, &shadow, &view, &command, NULL) ||
      (command.Version != ADMISSION_PRESENT_BLT_GPUVA_VERSION &&
       command.Version != ADMISSION_PRESENT_BLT_GPUONLY_VERSION))
    return STATUS_INVALID_PARAMETER;
  gpu_only = command.Version == ADMISSION_PRESENT_BLT_GPUONLY_VERSION;
  converted = AdmissionPresentPair(&command) != ADMISSION_PRESENT_PAIR_COPY;
  /* G2 HW2b: the GPU runs the blt in the presenting process's VM when it
   * can. A virtual submission carries the whole DMA buffer (no submission
   * offsets). */
  if (AdmissionPresentBltValidate(view.Bytes, view.DmaBytes, 1, &command))
    gpu = AdmissionGpuvaG3SubmitPresentCompute(Adapter, Context,
        Args, &command, (const APPLE_AGX_GDI_RECT *)(
            (const unsigned char *)view.Bytes + sizeof(command)),
        command.RectCount, &path);
  staging = AdmissionAllocationPresentStaging(&command.DestinationDescription)
                ? TRUE : FALSE;
  /* No GPU job for a staging surface (it is not mapped for the GPU, the queue
   * is full, a job is late) or for a conversion: not a case for the CPU path.
   * That path is refused while the context has work in flight, and a refused
   * present or a faulted copy costs the application its device. The present
   * completes without a copy; the window shows its last frame once more. The
   * same for a window's GDI texture, whose present has no CPU form at all. */
  if (gpu == STATUS_NOT_SUPPORTED && (staging || gpu_only || converted)) {
    gpu = AdmissionPresentSubmitEmpty(Adapter, Args);
    AdmissionPresentStagingSurfaces(&command.SourceDescription,
                                    &command.DestinationDescription, detail);
    if (NT_SUCCESS(gpu)) AdmissionPresentNoteRun(&command, TRUE, detail);
    if (gpu_only) {
      AdmissionNoteGdiSurface(Adapter,
          NT_SUCCESS(gpu) ? AdmissionGdiPresentSkipped
                          : AdmissionGdiPresentFailed,
          command.DestinationDescription.Type, path, 0ULL, gpu, detail,
          RTL_NUMBER_OF(detail));
      return gpu;
    }
    AdmissionNotePresentStaging(Adapter,
        NT_SUCCESS(gpu) ? AdmissionPresentStagingSkipped
                        : AdmissionPresentStagingCopyFailed,
        path, gpu, detail, RTL_NUMBER_OF(detail));
    return gpu;
  }
  if (gpu != STATUS_NOT_SUPPORTED) {
    if (NT_SUCCESS(gpu)) AdmissionPresentNoteRun(&command, FALSE, NULL);
    if (gpu_only) {
      AdmissionPresentStagingSurfaces(&command.SourceDescription,
                                      &command.DestinationDescription, detail);
      AdmissionNoteGdiSurface(Adapter,
          NT_SUCCESS(gpu) ? AdmissionGdiPresentQueued
                          : AdmissionGdiPresentFailed,
          command.DestinationDescription.Type, path, 0ULL, gpu, detail,
          RTL_NUMBER_OF(detail));
      if (NT_SUCCESS(gpu) && converted)
        AdmissionNoteGdiSurface(Adapter, AdmissionGdiPresentConverted,
            command.DestinationDescription.Type, 0u, 0ULL, gpu, NULL, 0u);
    } else if (staging && NT_SUCCESS(gpu)) {
      AdmissionNotePresentStaging(Adapter, AdmissionPresentStagingGpuQueued,
                                  0u, gpu, NULL, 0u);
      if (converted)
        AdmissionNotePresentStaging(Adapter,
            AdmissionPresentStagingGpuConverted, 0u, gpu, NULL, 0u);
    } else if (staging) {
      AdmissionPresentStagingSurfaces(&command.SourceDescription,
                                      &command.DestinationDescription, detail);
      AdmissionNotePresentStaging(Adapter, AdmissionPresentStagingCopyFailed,
                                  path, gpu, detail, RTL_NUMBER_OF(detail));
    }
    return gpu;
  }
  RtlZeroMemory(&submit, sizeof(submit));
  submit.hContext = Args->hContext;
  submit.Flags.Value = Args->Flags.Value;
  submit.NodeOrdinal = Args->NodeOrdinal;
  submit.EngineOrdinal = Args->EngineOrdinal;
  submit.SubmissionFenceId = Args->SubmissionFenceId;
  submit.pDmaBufferPrivateData = Args->pDmaBufferPrivateData;
  submit.DmaBufferPrivateDataSize = Args->DmaBufferPrivateDataSize;
  submit.DmaBufferSize = Args->DmaBufferSize;
  submit.DmaBufferSubmissionEndOffset = view.DmaBytes;
  submit.DmaBufferPrivateDataSubmissionEndOffset = shadow.BytesUsed;
  gpu = AdmissionPresentSubmit(Adapter, &submit);
  /* Equal pixels to another surface keep the CPU copy where the GPU has none
   * (overlapping surfaces, no arena yet). It needs an idle context: with work
   * in flight the queue answers STATUS_DEVICE_BUSY and has stored nothing.
   * That is one picture, not the application's device. */
  if (gpu == STATUS_DEVICE_BUSY && !Adapter->PresentSkipOff) {
    gpu = AdmissionPresentSubmitEmpty(Adapter, Args);
    AdmissionPresentStagingSurfaces(&command.SourceDescription,
                                    &command.DestinationDescription, detail);
    if (NT_SUCCESS(gpu)) AdmissionPresentNoteRun(&command, TRUE, detail);
    AdmissionNotePresentStaging(Adapter,
        NT_SUCCESS(gpu) ? AdmissionPresentStagingSkipped
                        : AdmissionPresentStagingCopyFailed,
        path, gpu, detail, RTL_NUMBER_OF(detail));
  }
  return gpu;
}

/* The CPU copy proves every page of both surfaces before it writes one, so a
 * refused copy left the destination as it was. An unmapped page or no memory
 * for the snapshot is this picture's problem: the fence completes, as for a
 * blt the GPU cannot reach. Reported as a DMA page fault it would put the
 * device in error. Every other failure stays one. */
_Use_decl_annotations_ NTSTATUS AdmissionPresentCopyOutcome(
    ADMISSION_CONTEXT *Context, const VOID *Command, UINT Bytes,
    ULONGLONG BytesCopied, NTSTATUS Status) {
  ADMISSION_PRESENT_BLT_COMMAND command;
  ULONG detail[12] = {0};
  if (NT_SUCCESS(Status)) {
    if (InterlockedCompareExchange(&AdmissionPresentSkipActive, 0, 0) &&
        AdmissionPresentBltValidate(Command, Bytes, 1, &command))
      AdmissionPresentNoteRun(&command, FALSE, NULL);
    return Status;
  }
  if (Context->PresentSkipOff || BytesCopied != 0ULL ||
      (Context->PresentCopyFaultVa == 0ULL &&
       Status != STATUS_INSUFFICIENT_RESOURCES) ||
      !AdmissionPresentBltValidate(Command, Bytes, 1, &command) ||
      command.Version != ADMISSION_PRESENT_BLT_GPUVA_VERSION)
    return Status;
  AdmissionPresentStagingSurfaces(&command.SourceDescription,
                                  &command.DestinationDescription, detail);
  AdmissionPresentNoteRun(&command, TRUE, detail);
  AdmissionNotePresentStaging(Context, AdmissionPresentStagingSkipped,
      ADMISSION_PRESENT_STAGING_CPU_COPY, Status, detail,
      RTL_NUMBER_OF(detail));
  return STATUS_SUCCESS;
}
#endif
