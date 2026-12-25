#include "render_admission.h"

#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
#define ADMISSION_CORRELATE_PATCH_EXIT(Adapter, Arguments, Guard, Status)     \
  AdmissionRenderCorrelationPatchWindows(                                    \
      (Adapter), (Arguments) == NULL ? 0ULL :                                \
          (ULONGLONG)(ULONG_PTR)(Arguments)->hContext,                        \
      FALSE, (Guard), (Status))
#else
#define ADMISSION_CORRELATE_PATCH_EXIT(Adapter, Arguments, Guard, Status)     \
  ((void)0)
#endif

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AdmissionDdiPatch)
#endif

C_ASSERT(sizeof(DXGK_RENDERKM_COMMAND) == 80);
C_ASSERT((UINT)DXGK_GDIOP_COLORFILL == (UINT)AppleAgxGdiColorFill);
C_ASSERT(sizeof(RECT) == sizeof(APPLE_AGX_GDI_RECT));
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND,
                      Command.ColorFill.NumSubRects) == 28);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.ColorFill) +
             sizeof(DXGK_GDIARG_COLORFILL) ==
         48);

static VOID AdmissionGdiCopyRect(APPLE_AGX_GDI_RECT *Destination,
                                 const RECT *Source) {
  Destination->Left = (APPLE_AGX_U32)Source->left;
  Destination->Top = (APPLE_AGX_U32)Source->top;
  Destination->Right = (APPLE_AGX_U32)Source->right;
  Destination->Bottom = (APPLE_AGX_U32)Source->bottom;
}

static BOOLEAN AdmissionGdiOpenValid(
    const ADMISSION_RENDER_CONTEXT *Context,
    const DXGK_ALLOCATIONLIST *Allocations, UINT AllocationCount,
    UINT Index, BOOLEAN Write) {
  const ADMISSION_OPEN_ALLOCATION *opened;

  if (Context == NULL || Context->Object.Device == NULL ||
      Allocations == NULL || Index >= AllocationCount)
    return FALSE;
  opened = (const ADMISSION_OPEN_ALLOCATION *)
      Allocations[Index].hDeviceSpecificAllocation;
  return opened != NULL &&
         opened->Magic == ADMISSION_OPEN_ALLOCATION_MAGIC &&
         opened->Device != NULL &&
         &opened->Device->Object == Context->Object.Device &&
         opened->Allocation != NULL &&
         AdmissionAllocationDescriptionValid(
             &opened->Allocation->Description) &&
         (!Write || !opened->ReadOnly);
}

static NTSTATUS AdmissionGdiTranslatePatch(
    ADMISSION_CONTEXT *Adapter, const ADMISSION_RENDER_CONTEXT *Context,
    const DXGK_ALLOCATIONLIST *Allocations, UINT AllocationCount,
    const ADMISSION_GDI_PATCH *Patch,
    ADMISSION_LOCAL_MEMORY_VIEW *View) {
  const DXGK_ALLOCATIONLIST *allocation;
  const ADMISSION_OPEN_ALLOCATION *opened;
  ULONGLONG aligned_size;

  if (Adapter == NULL || Patch == NULL || View == NULL ||
      !AdmissionGdiOpenValid(Context, Allocations, AllocationCount,
                             Patch->AllocationIndex, TRUE))
    return STATUS_INVALID_PARAMETER;
  allocation = &Allocations[Patch->AllocationIndex];
  opened = (const ADMISSION_OPEN_ALLOCATION *)
      allocation->hDeviceSpecificAllocation;
  if (allocation->Reserved != 0u ||
      allocation->WriteOperation == 0u ||
      allocation->SegmentId != ADMISSION_MEMORY_LOCAL_SEGMENT ||
      allocation->PhysicalAddress.QuadPart <= 0 ||
      !AdmissionAllocationAlign64K(
          opened->Allocation->Description.Size, &aligned_size))
    return STATUS_INVALID_PARAMETER;
  return AdmissionMemoryRuntimeResolveLocal(
      Adapter, (ULONGLONG)allocation->PhysicalAddress.QuadPart,
      aligned_size, 0u, View);
}

#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
_Use_decl_annotations_ NTSTATUS AdmissionVisibleAgxResolveDestination(
    ADMISSION_CONTEXT *Adapter, const ADMISSION_RENDER_CONTEXT *Context,
    const DXGK_ALLOCATIONLIST *Allocations, UINT AllocationCount,
    UINT RenderAllocationIndex,
    const ADMISSION_LOCAL_MEMORY_VIEW *RenderDestination,
    ADMISSION_LOCAL_MEMORY_VIEW *VisibleDestination,
    ULONGLONG *AllocationToken) {
  UINT index;
  const DXGK_ALLOCATIONLIST *entry;
  ADMISSION_OPEN_ALLOCATION *opened;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  ADMISSION_LOCAL_MEMORY_VIEW view;
  ULONGLONG aligned_size;
  if (VisibleDestination != NULL)
    RtlZeroMemory(VisibleDestination, sizeof(*VisibleDestination));
  if (AllocationToken != NULL)
    *AllocationToken = 0ULL;
  if (Adapter == NULL || Context == NULL || Allocations == NULL ||
      RenderDestination == NULL || VisibleDestination == NULL ||
      AllocationToken == NULL ||
      !AdmissionVisibleAgxCompanionIndex(
          RenderAllocationIndex, AllocationCount, &index) ||
      !AdmissionGdiOpenValid(
          Context, Allocations, AllocationCount, index, TRUE))
    return STATUS_INVALID_PARAMETER;
  entry = &Allocations[index];
  opened = (ADMISSION_OPEN_ALLOCATION *)entry->hDeviceSpecificAllocation;
  description = &opened->Allocation->Description;
  if (entry->Reserved != 0u || entry->WriteOperation == 0u ||
      entry->SegmentId != ADMISSION_MEMORY_LOCAL_SEGMENT ||
      entry->PhysicalAddress.QuadPart <= 0 ||
      description->Width != APPLE_AGX_SCANOUT_J313_WIDTH ||
      description->Height != APPLE_AGX_SCANOUT_J313_HEIGHT ||
      description->Pitch != APPLE_AGX_SCANOUT_J313_STRIDE ||
      description->BytesPerPixel != 4u ||
      description->Size != APPLE_AGX_SCANOUT_J313_SURFACE_SIZE ||
      description->Format != (UINT)Adapter->CommittedFormat ||
      !AdmissionAllocationAlign64K(description->Size, &aligned_size) ||
      !NT_SUCCESS(AdmissionMemoryRuntimeResolveLocal(
          Adapter, (ULONGLONG)entry->PhysicalAddress.QuadPart,
          aligned_size, 0u, &view)) ||
      view.Bytes < APPLE_AGX_SCANOUT_J313_SURFACE_SIZE ||
      view.HostPhysicalAddress > MAXULONGLONG - view.Bytes ||
      RenderDestination->HostPhysicalAddress >
          MAXULONGLONG - RenderDestination->Bytes ||
      (view.HostPhysicalAddress <
           RenderDestination->HostPhysicalAddress + RenderDestination->Bytes &&
       RenderDestination->HostPhysicalAddress <
           view.HostPhysicalAddress + view.Bytes))
    return STATUS_INVALID_ADDRESS;
  view.Bytes = APPLE_AGX_SCANOUT_J313_SURFACE_SIZE;
  *VisibleDestination = view;
  *AllocationToken = (ULONGLONG)(ULONG_PTR)opened;
  return STATUS_SUCCESS;
}
#endif

static NTSTATUS AdmissionGdiPreparePacket(
    ADMISSION_CONTEXT *Adapter, ADMISSION_RENDER_CONTEXT *Context,
    ADMISSION_OPEN_ALLOCATION *Opened, const DXGKARG_PATCH *Args,
    APPLE_AGX_U32 PrivateBytesUsed,
    const ADMISSION_LOCAL_MEMORY_VIEW *Destination,
    const ADMISSION_LOCAL_MEMORY_VIEW *VisibleDestination,
    ULONGLONG VisibleAllocationToken) {
  ADMISSION_RENDER_PACKET_DESCRIPTION description;
  KIRQL old_irql;
  BOOLEAN accepted = FALSE;

  if (Adapter == NULL || Context == NULL || Opened == NULL ||
      Args == NULL || Destination == NULL ||
      Destination->CpuAddress == NULL ||
      Destination->GpuVirtualAddress == 0ULL ||
      Destination->HostPhysicalAddress == 0ULL ||
      Destination->Bytes == 0ULL || Destination->Bytes > MAXUINT32)
    return STATUS_INVALID_PARAMETER;

  RtlZeroMemory(&description, sizeof(description));
  description.Fence = Args->SubmissionFenceId;
  description.ContextToken = (ULONGLONG)(ULONG_PTR)Context;
  description.AllocationToken = (ULONGLONG)(ULONG_PTR)Opened;
  description.PrivateDataToken =
      (ULONGLONG)(ULONG_PTR)Args->pDmaBufferPrivateData;
  description.PrivateDataBytes = Args->DmaBufferPrivateDataSize;
  description.PrivateDataStart = 0u;
  description.PrivateDataEnd = PrivateBytesUsed;
  description.DmaStart = Args->DmaBufferSubmissionStartOffset;
  description.DmaEnd = Args->DmaBufferSubmissionEndOffset;
  description.DestinationCpuToken =
      (ULONGLONG)(ULONG_PTR)Destination->CpuAddress;
  description.DestinationGpuVa = Destination->GpuVirtualAddress;
  description.DestinationPhysical =
      Destination->HostPhysicalAddress;
  description.DestinationBytes = (UINT)Destination->Bytes;
  description.DestinationIndex = Args->pPatchLocationList[
      Args->PatchLocationListSubmissionStart].AllocationIndex;
  description.AllocationCount = Args->AllocationListSize;
  if (VisibleDestination != NULL) {
    if (VisibleDestination->CpuAddress == NULL ||
        VisibleDestination->GpuVirtualAddress == 0ULL ||
        VisibleDestination->HostPhysicalAddress == 0ULL ||
        VisibleDestination->Bytes == 0ULL ||
        VisibleDestination->Bytes > MAXUINT32 ||
        VisibleAllocationToken == 0ULL)
      return STATUS_INVALID_PARAMETER;
    description.VisibleDestinationCpuToken =
        (ULONGLONG)(ULONG_PTR)VisibleDestination->CpuAddress;
    description.VisibleDestinationGpuVa =
        VisibleDestination->GpuVirtualAddress;
    description.VisibleDestinationPhysical =
        VisibleDestination->HostPhysicalAddress;
    description.VisibleDestinationAllocationToken = VisibleAllocationToken;
    description.VisibleDestinationBytes = (UINT)VisibleDestination->Bytes;
  }

  KeAcquireSpinLock(&Adapter->SchedulerLock, &old_irql);
  /* Phase 5a: a pending G4 job owns the next slot use; preparing this
   * packet first would hold the slot while the scheduler's head fence
   * (older, pending) can never bind: busy until the queue drains. */
  if (AdmissionRenderPacketState(&Adapter->RenderPacket) ==
          AdmissionRenderPacketEmpty && Adapter->G4PendingCount == 0u) {
    if (Context->Object.FenceOutstanding == 0u &&
        AdmissionRenderPacketPrepare(
            &Adapter->RenderPacket, &description)) {
      Context->Object.FenceOutstanding = Args->SubmissionFenceId;
      AdmissionPrepatchedInitialize(&Context->PrepatchedRender);
      accepted = TRUE;
    }
  } else if (Context->Object.FenceOutstanding ==
                 Args->SubmissionFenceId &&
             AdmissionRenderPacketMatches(
                 &Adapter->RenderPacket, &description,
                 AdmissionRenderPacketPrepared)) {
    accepted = TRUE;
  }
  KeReleaseSpinLock(&Adapter->SchedulerLock, old_irql);
  return accepted ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
}

_Use_decl_annotations_ NTSTATUS AdmissionGdiAdoptPrepatchedPacket(
    ADMISSION_CONTEXT *Adapter, ADMISSION_RENDER_CONTEXT *Context,
    const DXGKARG_SUBMITCOMMAND *Args) {
  ADMISSION_PREPATCHED_RENDER pending;
  ADMISSION_RENDER_PACKET_DESCRIPTION description;
  APPLE_AGX_DMA_SHADOW shadow;
  KIRQL oldIrql;
  BOOLEAN pendingClaimed = FALSE;
  BOOLEAN accepted = FALSE;
#define PREPATCH_ADOPT_RETURN(guard, value)                                  \
  do {                                                                       \
    NTSTATUS adoptStatus = (value);                                          \
    if (pendingClaimed && Adapter != NULL && Context != NULL) {               \
      KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);                   \
      (void)AdmissionPrepatchedCancel(                                       \
          &Context->PrepatchedRender, (ULONGLONG)(ULONG_PTR)Context);         \
      KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);                    \
    }                                                                        \
    AdmissionPrepatchAdoptGuardWindows(Adapter, (guard), adoptStatus);       \
    return adoptStatus;                                                      \
  } while (0)

  if (Adapter == NULL || Context == NULL || Args == NULL)
    PREPATCH_ADOPT_RETURN(AdmissionPrepatchAdoptGuardArguments,
                          STATUS_INVALID_PARAMETER);
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  pending = Context->PrepatchedRender;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  pendingClaimed = pending.Active == 1u ? TRUE : FALSE;
  if (!pendingClaimed || pending.Description.AllocationToken == 0ULL ||
      pending.Description.PrivateDataToken !=
          (ULONGLONG)(ULONG_PTR)Args->pDmaBufferPrivateData ||
      pending.Description.DmaStart != Args->DmaBufferSubmissionStartOffset ||
      pending.Description.DmaEnd != Args->DmaBufferSubmissionEndOffset ||
      pending.Description.PrivateDataEnd > Args->DmaBufferPrivateDataSize)
    PREPATCH_ADOPT_RETURN(AdmissionPrepatchAdoptGuardPending,
                          STATUS_INVALID_HANDLE);
  if (!AppleAgxDmaShadowOpen(
          &shadow, Args->pDmaBufferPrivateData,
          Args->DmaBufferPrivateDataSize) ||
      AppleAgxDmaShadowIsSealed(shadow.Storage, shadow.BytesUsed) ||
      shadow.BytesUsed != pending.Description.PrivateDataEnd ||
      !AppleAgxDmaShadowMatchesWritableU64(
          shadow.Storage, shadow.BytesUsed, pending.Description.PatchOffset,
          pending.Description.DestinationGpuVa) ||
      !AppleAgxDmaShadowSeal(&shadow, Args->SubmissionFenceId))
    PREPATCH_ADOPT_RETURN(AdmissionPrepatchAdoptGuardShadow,
                          STATUS_INVALID_USER_BUFFER);
  RtlZeroMemory(&description, sizeof(description));
  KeAcquireSpinLock(&Adapter->SchedulerLock, &oldIrql);
  if (AdmissionRenderPacketState(&Adapter->RenderPacket) ==
          AdmissionRenderPacketEmpty &&
      Adapter->G4PendingCount == 0u &&
      Context->Object.FenceOutstanding == 0u &&
      AdmissionPrepatchedAdopt(
          &Context->PrepatchedRender, Args->SubmissionFenceId,
          (ULONGLONG)(ULONG_PTR)Context,
          (ULONGLONG)(ULONG_PTR)Args->pDmaBufferPrivateData,
          Args->DmaBufferSubmissionStartOffset,
          Args->DmaBufferSubmissionEndOffset, &description) &&
      AdmissionRenderPacketPrepare(&Adapter->RenderPacket, &description)) {
    Context->Object.FenceOutstanding = Args->SubmissionFenceId;
    accepted = TRUE;
  }
  if (!accepted)
    (void)AdmissionPrepatchedCancel(
        &Context->PrepatchedRender, (ULONGLONG)(ULONG_PTR)Context);
  pendingClaimed = FALSE;
  KeReleaseSpinLock(&Adapter->SchedulerLock, oldIrql);
  if (!accepted)
    PREPATCH_ADOPT_RETURN(AdmissionPrepatchAdoptGuardPrepare,
                          STATUS_DEVICE_BUSY);
  AdmissionGdiReceiptPatchWindows(
      Adapter, (ULONGLONG)(ULONG_PTR)Context, Args->SubmissionFenceId,
      description.DestinationGpuVa, description.DestinationPhysical,
      description.DestinationBytes);
  return STATUS_SUCCESS;
#undef PREPATCH_ADOPT_RETURN
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiRenderKm(
    HANDLE Context, DXGKARG_RENDER *Args) {
  ADMISSION_RENDER_CONTEXT *context = (ADMISSION_RENDER_CONTEXT *)Context;
  const DXGK_RENDERKM_COMMAND *command;
  const RECT *expected_sub_rects;
  const ADMISSION_OPEN_ALLOCATION *opened;
  APPLE_AGX_U32 command_count = 0u;
  APPLE_AGX_U32 required_bytes = 0u;
  ADMISSION_GDI_COLOR_FILL_INPUT input;
  ADMISSION_GDI_PREPARED prepared;
  APPLE_AGX_DMA_SHADOW shadow;
  D3DDDI_PATCHLOCATIONLIST *location;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  ADMISSION_CONTEXT *adapter;
#endif

  if (context == NULL ||
      context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      context->Object.Device == NULL ||
      context->Object.Device->Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      (context->Object.Flags & ADMISSION_CONTEXT_GDI) == 0u ||
      !context->SchedulerContext.Active || Args == NULL ||
      Args->pCommand == NULL || Args->CommandLength < 48u ||
      Args->pDmaBuffer == NULL || Args->DmaSize == 0u ||
      Args->pDmaBufferPrivateData == NULL ||
      Args->DmaBufferPrivateDataSize != ADMISSION_GDI_DMA_PRIVATE_SIZE ||
      Args->pAllocationList == NULL || Args->AllocationListSize == 0u ||
      Args->pPatchLocationListOut == NULL ||
      Args->PatchLocationListOutSize <
          ADMISSION_GDI_COLOR_FILL_PATCH_COUNT ||
      Args->pPatchLocationListIn != NULL ||
      Args->PatchLocationListInSize != 0u ||
      Args->MultipassOffset != 0u)
    return STATUS_INVALID_PARAMETER;

  command = (const DXGK_RENDERKM_COMMAND *)Args->pCommand;
  if (command->OpCode != DXGK_GDIOP_COLORFILL ||
      command->CommandSize != Args->CommandLength ||
      !AppleAgxGdiValidateCommandStream(
          (const unsigned char *)Args->pCommand, Args->CommandLength,
          &command_count) ||
      command_count != 1u ||
      command->Command.ColorFill.Rop != DXGK_GDIROPCF_PATCOPY ||
      command->Command.ColorFill.Rop3 != 0u ||
      command->Command.ColorFill.NumSubRects >
          (MAXUINT - 48u) / sizeof(RECT) ||
      command->CommandSize !=
          48u + command->Command.ColorFill.NumSubRects * sizeof(RECT) ||
      !AppleAgxGdiDmaRecordBytes(
          command->Command.ColorFill.NumSubRects, &required_bytes) ||
      !AdmissionGdiOpenValid(
          context, Args->pAllocationList, Args->AllocationListSize,
          command->Command.ColorFill.DstAllocationIndex, TRUE))
    return STATUS_NOT_SUPPORTED;

  expected_sub_rects =
      command->Command.ColorFill.NumSubRects == 0u
          ? NULL
          : (const RECT *)((const UCHAR *)command + 48u);
  if (command->Command.ColorFill.pSubRects != expected_sub_rects)
    return STATUS_INVALID_USER_BUFFER;
  opened = (const ADMISSION_OPEN_ALLOCATION *)
      Args->pAllocationList[
          command->Command.ColorFill.DstAllocationIndex]
          .hDeviceSpecificAllocation;

  if (!AppleAgxDmaShadowIsVirgin(
          Args->pDmaBufferPrivateData,
          Args->DmaBufferPrivateDataSize))
    return STATUS_INVALID_USER_BUFFER;
  if (required_bytes > Args->DmaSize)
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

  RtlZeroMemory(&input, sizeof(input));
  AdmissionGdiCopyRect(&input.Destination,
                       &command->Command.ColorFill.DstRect);
  input.DestinationAllocationIndex =
      command->Command.ColorFill.DstAllocationIndex;
  input.AllocationCount = Args->AllocationListSize;
  input.DestinationWritable = 1u;
  input.Color = command->Command.ColorFill.Color;
  input.DestinationPitch =
      opened->Allocation->Description.Pitch;
  input.Rop = (UINT)AppleAgxGdiColorFillPatCopy;
  input.Rop3 = 0u;
  input.SubRectCount = command->Command.ColorFill.NumSubRects;
  input.SubRects = (const APPLE_AGX_GDI_RECT *)expected_sub_rects;
  if (!AdmissionGdiPrepareColorFill(
          &input, 0u, (unsigned char *)Args->pDmaBuffer,
          Args->DmaSize, &prepared)) {
    return STATUS_INVALID_USER_BUFFER;
  }
  AppleAgxDmaShadowInitialize(
      &shadow, Args->pDmaBufferPrivateData,
      Args->DmaBufferPrivateDataSize);
  if (!AppleAgxDmaShadowAppend(
          &shadow, prepared.DmaOffset, Args->pDmaBuffer,
          prepared.DmaBytes)) {
    RtlZeroMemory(Args->pDmaBufferPrivateData,
                  Args->DmaBufferPrivateDataSize);
    return STATUS_INVALID_USER_BUFFER;
  }

  location = Args->pPatchLocationListOut;
  RtlZeroMemory(location, sizeof(*location));
  location->AllocationIndex =
      prepared.Patches[0].AllocationIndex;
  location->SlotId = prepared.Patches[0].SlotId;
  location->AllocationOffset = 0u;
  location->PatchOffset = prepared.Patches[0].PatchOffset;
  location->SplitOffset = prepared.Patches[0].SplitOffset;
  Args->pDmaBuffer =
      (PUCHAR)Args->pDmaBuffer + prepared.DmaBytes;
  Args->pPatchLocationListOut = location + 1;
  --Args->PatchLocationListOutSize;
  Args->MultipassOffset = Args->CommandLength;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  adapter = CONTAINING_RECORD(context->Object.Device->Adapter,
                              ADMISSION_CONTEXT, ObjectAdapter);
  AdmissionGdiReceiptBeginWindows(adapter,
      (ULONGLONG)(ULONG_PTR)context, (ULONG)command->OpCode,
      command->Command.ColorFill.Color,
      command->Command.ColorFill.NumSubRects, prepared.DmaBytes);
#endif
  return STATUS_SUCCESS;
}

static NTSTATUS AdmissionPatchPaging(
    ADMISSION_CONTEXT *Adapter, const DXGKARG_PATCH *Args) {
  const ADMISSION_PAGING_RECORD *records;
  const UCHAR *markers;
  ADMISSION_RENDER_CONTEXT *context;
  UINT privateBytes;
  UINT dmaBytes;
  UINT count;
  UINT index;

  if (!Adapter->Started || Args->Flags.Value != 1u ||
      Args->EngineOrdinal != 0u || Args->SubmissionFenceId == 0u ||
      Args->pDmaBuffer == NULL || Args->pDmaBufferPrivateData == NULL ||
      Args->pAllocationList != NULL || Args->AllocationListSize != 0u ||
      Args->pPatchLocationList != NULL || Args->PatchLocationListSize != 0u ||
      Args->PatchLocationListSubmissionStart != 0u ||
      Args->PatchLocationListSubmissionLength != 0u ||
      Args->DmaBufferSubmissionStartOffset >=
          Args->DmaBufferSubmissionEndOffset ||
      Args->DmaBufferSubmissionEndOffset > Args->DmaBufferSize ||
      Args->DmaBufferPrivateDataSubmissionStartOffset >=
          Args->DmaBufferPrivateDataSubmissionEndOffset ||
      Args->DmaBufferPrivateDataSubmissionEndOffset >
          Args->DmaBufferPrivateDataSize ||
      Args->DmaBufferSubmissionStartOffset % sizeof(ADMISSION_PAGING_MARKER) != 0u ||
      Args->DmaBufferPrivateDataSubmissionStartOffset %
          sizeof(ADMISSION_PAGING_RECORD) != 0u ||
      ((ULONG_PTR)Args->pDmaBufferPrivateData & (sizeof(void *) - 1u)) != 0u)
    return STATUS_INVALID_PARAMETER;
  /* Paging during power transitions may have no context. A supplied context
     must belong to this adapter, but is not required to be a GDI context. */
  context = (ADMISSION_RENDER_CONTEXT *)Args->hContext;
  if (context != NULL &&
      (context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
       context->Object.Device == NULL ||
       context->Object.Device->Adapter != &Adapter->ObjectAdapter))
    return STATUS_INVALID_HANDLE;
  privateBytes = Args->DmaBufferPrivateDataSubmissionEndOffset -
                 Args->DmaBufferPrivateDataSubmissionStartOffset;
  dmaBytes = Args->DmaBufferSubmissionEndOffset -
             Args->DmaBufferSubmissionStartOffset;
  if (privateBytes % sizeof(ADMISSION_PAGING_RECORD) != 0u)
    return STATUS_INVALID_PARAMETER;
  count = (UINT)(privateBytes / sizeof(ADMISSION_PAGING_RECORD));
  records = (const ADMISSION_PAGING_RECORD *)(
      (const UCHAR *)Args->pDmaBufferPrivateData +
      Args->DmaBufferPrivateDataSubmissionStartOffset);
  if (!AdmissionPagingRecordsValid(records, count,
                                   ADMISSION_MAX_PAGING_RECORDS, dmaBytes))
    return STATUS_INVALID_PARAMETER;
  markers = (const UCHAR *)Args->pDmaBuffer +
            Args->DmaBufferSubmissionStartOffset;
  for (index = 0u; index < count; ++index) {
    if (RtlCompareMemory(markers + index * sizeof(ADMISSION_PAGING_MARKER),
                         &records[index].Header,
                         sizeof(ADMISSION_PAGING_MARKER)) !=
        sizeof(ADMISSION_PAGING_MARKER))
      return STATUS_INVALID_PARAMETER;
  }
  /* BuildPagingBuffer already resolved the plan. These markers contain no
     relocatable GPU addresses; the existing Submit/worker owns execution. */
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiPatch(
    HANDLE Adapter, const DXGKARG_PATCH *Args) {
  ADMISSION_CONTEXT *adapter = (ADMISSION_CONTEXT *)Adapter;
  ADMISSION_RENDER_CONTEXT *context;
  APPLE_AGX_DMA_SHADOW shadow;
  APPLE_AGX_DMA_SHADOW_VIEW view;
  ADMISSION_GDI_PREPARED prepared;
  ADMISSION_GDI_PATCH patch;
  const D3DDDI_PATCHLOCATIONLIST *location;
  ADMISSION_OPEN_ALLOCATION *opened;
  BOOLEAN sealed;
  BOOLEAN dynamicDma = FALSE;
  ADMISSION_LOCAL_MEMORY_VIEW destination;
  const ADMISSION_LOCAL_MEMORY_VIEW *visibleDestinationForPacket = NULL;
  ULONGLONG visibleAllocationTokenForPacket = 0ULL;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  ADMISSION_LOCAL_MEMORY_VIEW visibleDestination;
  ULONGLONG visibleAllocationToken = 0ULL;
#endif

#define PATCH_RENDER_RETURN(guard, value)                                    \
  do {                                                                       \
    NTSTATUS patchStatus = (value);                                          \
    ADMISSION_CORRELATE_PATCH_EXIT(                                           \
        adapter, Args, (guard), patchStatus);                                 \
    AdmissionPatchRenderGuardWindows(adapter, (guard), patchStatus);         \
    return patchStatus;                                                      \
  } while (0)

  PAGED_CODE();
  if (adapter != NULL && Args != NULL && Args->Flags.Paging)
    return AdmissionPatchPaging(adapter, Args);
  if (adapter != NULL && Args != NULL &&
      AdmissionPresentIsBltPrivate(Args->pDmaBufferPrivateData, Args->DmaBufferPrivateDataSize))
    return AdmissionPresentPatch(adapter, Args);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  AdmissionRenderCorrelationPatchWindows(
      adapter, Args == NULL ? 0ULL :
                   (ULONGLONG)(ULONG_PTR)Args->hContext,
      TRUE, MAXULONG, STATUS_PENDING);
#endif
  if (adapter == NULL || Args == NULL || Args->hContext == NULL ||
      Args->pDmaBuffer == NULL || Args->DmaBufferSize == 0u ||
      Args->pDmaBufferPrivateData == NULL ||
      Args->DmaBufferPrivateDataSize != ADMISSION_GDI_DMA_PRIVATE_SIZE ||
      Args->pAllocationList == NULL || Args->AllocationListSize == 0u ||
      Args->pPatchLocationList == NULL ||
      Args->PatchLocationListSubmissionLength !=
          ADMISSION_GDI_COLOR_FILL_PATCH_COUNT ||
      Args->PatchLocationListSubmissionStart >=
          Args->PatchLocationListSize ||
      Args->DmaBufferSubmissionStartOffset >=
          Args->DmaBufferSubmissionEndOffset ||
      Args->DmaBufferSubmissionEndOffset > Args->DmaBufferSize ||
      Args->DmaBufferPrivateDataSubmissionStartOffset != 0u ||
      Args->DmaBufferPrivateDataSubmissionEndOffset >
          Args->DmaBufferPrivateDataSize ||
      Args->Flags.Value != 0u || Args->EngineOrdinal != 0u ||
      Args->SubmissionFenceId == 0u)
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardArguments,
                        STATUS_INVALID_PARAMETER);
  context = (ADMISSION_RENDER_CONTEXT *)Args->hContext;
  if (context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      context->Object.Device == NULL ||
      context->Object.Device->Adapter != &adapter->ObjectAdapter ||
      (context->Object.Flags & ADMISSION_CONTEXT_SYSTEM) != 0u ||
      !context->SchedulerContext.Active)
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardContext,
                        STATUS_INVALID_HANDLE);
  if (!AppleAgxDmaShadowOpen(
          &shadow, Args->pDmaBufferPrivateData,
          Args->DmaBufferPrivateDataSize) ||
      !AdmissionNonPagingPrivateRangeCovers(
          shadow.BytesUsed,
          Args->DmaBufferPrivateDataSubmissionStartOffset,
          Args->DmaBufferPrivateDataSubmissionEndOffset,
          Args->DmaBufferPrivateDataSize) ||
      !AppleAgxDmaShadowFind(
          shadow.Storage, shadow.BytesUsed,
          Args->DmaBufferSubmissionStartOffset,
          Args->DmaBufferSubmissionEndOffset -
              Args->DmaBufferSubmissionStartOffset,
          &view))
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardShadow,
                        STATUS_INVALID_USER_BUFFER);
  if (!AdmissionGdiDescribePreparedRecord(
          view.Bytes, view.DmaBytes, view.DmaOffset, &prepared)) {
    if (!AdmissionDynamicDmaDescribePreparedRecord(
            view.Bytes, view.DmaBytes, view.DmaOffset, &prepared))
      PATCH_RENDER_RETURN(AdmissionPatchRenderGuardShadow,
                          STATUS_INVALID_USER_BUFFER);
    dynamicDma = TRUE;
  }

  location =
      &Args->pPatchLocationList[
          Args->PatchLocationListSubmissionStart];
  patch.AllocationIndex = location->AllocationIndex;
  patch.SlotId = location->SlotId;
  patch.PatchOffset = location->PatchOffset;
  patch.SplitOffset = location->SplitOffset;
  if (location->Reserved != 0u || location->DriverId != 0u ||
      location->AllocationOffset != 0u ||
      !AdmissionGdiPatchAuthorized(
          &prepared, &patch,
          Args->DmaBufferSubmissionStartOffset,
          Args->DmaBufferSubmissionEndOffset) ||
      Args->DmaBufferSize < sizeof(destination.GpuVirtualAddress) ||
      patch.PatchOffset >
          Args->DmaBufferSize - sizeof(destination.GpuVirtualAddress))
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardLocation,
                        STATUS_INVALID_PARAMETER);
  if (!NT_SUCCESS(AdmissionGdiTranslatePatch(
          adapter, context, Args->pAllocationList,
          Args->AllocationListSize, &patch, &destination)))
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardTranslate,
                        STATUS_INVALID_ADDRESS);
  if (dynamicDma) {
    ADMISSION_DYNAMIC_DMA_VIEW nativeView;
    if (AdmissionDynamicDmaOpen(view.Bytes, view.DmaBytes, &nativeView) != AdmissionDynamicDmaSuccess)
      PATCH_RENDER_RETURN(AdmissionPatchRenderGuardTranslate, STATUS_INVALID_USER_BUFFER);
    if (APPLE_AGX_WIN32_COMMAND_IS_NATIVE(nativeView.Bindings->CommandVersion)) {
      if (!nativeView.Bindings->DestinationBytes ||
          nativeView.Bindings->DestinationBytes > destination.Bytes)
        PATCH_RENDER_RETURN(AdmissionPatchRenderGuardTranslate, STATUS_INVALID_ADDRESS);
      destination.Bytes = nativeView.Bindings->DestinationBytes;
    }
  }
  opened = (ADMISSION_OPEN_ALLOCATION *)
      Args->pAllocationList[patch.AllocationIndex]
          .hDeviceSpecificAllocation;

#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  if (!NT_SUCCESS(AdmissionVisibleAgxResolveDestination(
          adapter, context, Args->pAllocationList, Args->AllocationListSize,
          patch.AllocationIndex,
          &destination, &visibleDestination,
          &visibleAllocationToken)))
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardTranslate,
                        STATUS_INVALID_ADDRESS);
  visibleDestinationForPacket = &visibleDestination;
  visibleAllocationTokenForPacket = visibleAllocationToken;
#endif

  sealed = AppleAgxDmaShadowIsSealed(
               shadow.Storage, shadow.BytesUsed)
               ? TRUE
               : FALSE;
  if (sealed) {
    if (!AppleAgxDmaShadowIsSealedForFence(
            shadow.Storage, shadow.BytesUsed,
            Args->SubmissionFenceId) ||
        !AppleAgxDmaShadowMatchesU64(
            shadow.Storage, shadow.BytesUsed,
            patch.PatchOffset, destination.GpuVirtualAddress))
      PATCH_RENDER_RETURN(AdmissionPatchRenderGuardSeal,
                          STATUS_INVALID_DEVICE_STATE);
  } else {
    if ((dynamicDma
             ? AdmissionDynamicDmaPatchDestination(
                   (PVOID)view.Bytes, view.DmaBytes,
                   destination.GpuVirtualAddress) !=
                   AdmissionDynamicDmaSuccess
             : !AppleAgxDmaShadowPatchU64(
                   shadow.Storage, shadow.BytesUsed,
                   patch.PatchOffset, destination.GpuVirtualAddress)) ||
        !AppleAgxDmaShadowSeal(&shadow, Args->SubmissionFenceId))
      PATCH_RENDER_RETURN(AdmissionPatchRenderGuardSeal,
                          STATUS_INVALID_DEVICE_STATE);
  }
  if (dynamicDma) {
    if (AdmissionDynamicDmaPatchDestination(
            (PUCHAR)Args->pDmaBuffer +
                Args->DmaBufferSubmissionStartOffset,
            Args->DmaBufferSubmissionEndOffset -
                Args->DmaBufferSubmissionStartOffset,
            destination.GpuVirtualAddress) != AdmissionDynamicDmaSuccess)
      PATCH_RENDER_RETURN(AdmissionPatchRenderGuardSeal,
                          STATUS_INVALID_DEVICE_STATE);
  } else {
    RtlCopyMemory(
        (PUCHAR)Args->pDmaBuffer + patch.PatchOffset,
        &destination.GpuVirtualAddress,
        sizeof(destination.GpuVirtualAddress));
  }
  if (!NT_SUCCESS(AdmissionGdiPreparePacket(
          adapter, context, opened, Args, shadow.BytesUsed,
          &destination, visibleDestinationForPacket,
          visibleAllocationTokenForPacket)))
    PATCH_RENDER_RETURN(AdmissionPatchRenderGuardPrepare,
                        STATUS_DEVICE_BUSY);
  AdmissionGdiReceiptPatchWindows(adapter,
      (ULONGLONG)(ULONG_PTR)context, Args->SubmissionFenceId,
      destination.GpuVirtualAddress, destination.HostPhysicalAddress,
      (ULONG)destination.Bytes);
  PATCH_RENDER_RETURN(AdmissionPatchRenderGuardAccepted, STATUS_SUCCESS);
#undef PATCH_RENDER_RETURN
}

#undef ADMISSION_CORRELATE_PATCH_EXIT

/* ---- GDI hardware acceleration: DxgkDdiRenderGdi ------------------------- */

#define ADMISSION_GDI_SAME(Theirs, Ours)                                      \
  C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command.Theirs) ==             \
           FIELD_OFFSET(APPLE_AGX_GDI_CMD, u.Ours))
C_ASSERT(sizeof(DXGK_RENDERKM_COMMAND) == sizeof(APPLE_AGX_GDI_CMD));
C_ASSERT(sizeof(RECT) == sizeof(APPLE_AGX_GDI_JOB_RECT));
C_ASSERT(FIELD_OFFSET(RECT, bottom) ==
         FIELD_OFFSET(APPLE_AGX_GDI_JOB_RECT, Bottom));
C_ASSERT((UINT)DXGK_GDIOP_BITBLT == (UINT)APPLE_AGX_GDI_OP_BITBLT);
C_ASSERT((UINT)DXGK_GDIOP_COLORFILL == (UINT)APPLE_AGX_GDI_OP_COLORFILL);
C_ASSERT((UINT)DXGK_GDIOP_ALPHABLEND == (UINT)APPLE_AGX_GDI_OP_ALPHABLEND);
C_ASSERT((UINT)DXGK_GDIOP_STRETCHBLT == (UINT)APPLE_AGX_GDI_OP_STRETCHBLT);
C_ASSERT((UINT)DXGK_GDIOP_ESCAPE == (UINT)APPLE_AGX_GDI_OP_ESCAPE);
C_ASSERT((UINT)DXGK_GDIOP_TRANSPARENTBLT ==
         (UINT)APPLE_AGX_GDI_OP_TRANSPARENTBLT);
C_ASSERT((UINT)DXGK_GDIOP_CLEARTYPEBLEND == (UINT)APPLE_AGX_GDI_OP_CLEARTYPE);
C_ASSERT((UINT)DXGK_GDIROP_ROP3 == 5u && (UINT)DXGK_GDIROPCF_ROP3 == 7u);
ADMISSION_GDI_SAME(BitBlt.SrcRect, BitBlt.Src);
ADMISSION_GDI_SAME(BitBlt.DstRect, BitBlt.Dst);
ADMISSION_GDI_SAME(BitBlt.SrcAllocationIndex, BitBlt.SrcIndex);
ADMISSION_GDI_SAME(BitBlt.DstAllocationIndex, BitBlt.DstIndex);
ADMISSION_GDI_SAME(BitBlt.NumSubRects, BitBlt.NumSubRects);
ADMISSION_GDI_SAME(BitBlt.pSubRects, BitBlt.SubRects);
ADMISSION_GDI_SAME(BitBlt.Rop, BitBlt.Rop);
ADMISSION_GDI_SAME(BitBlt.Rop3, BitBlt.Rop3);
ADMISSION_GDI_SAME(BitBlt.SrcPitch, BitBlt.SrcPitch);
ADMISSION_GDI_SAME(BitBlt.DstPitch, BitBlt.DstPitch);
ADMISSION_GDI_SAME(ColorFill.DstRect, ColorFill.Dst);
ADMISSION_GDI_SAME(ColorFill.DstAllocationIndex, ColorFill.DstIndex);
ADMISSION_GDI_SAME(ColorFill.NumSubRects, ColorFill.NumSubRects);
ADMISSION_GDI_SAME(ColorFill.pSubRects, ColorFill.SubRects);
ADMISSION_GDI_SAME(ColorFill.Color, ColorFill.Color);
ADMISSION_GDI_SAME(ColorFill.Rop, ColorFill.Rop);
ADMISSION_GDI_SAME(ColorFill.Rop3, ColorFill.Rop3);
ADMISSION_GDI_SAME(AlphaBlend.SrcRect, AlphaBlend.Src);
ADMISSION_GDI_SAME(AlphaBlend.DstRect, AlphaBlend.Dst);
ADMISSION_GDI_SAME(AlphaBlend.SrcAllocationIndex, AlphaBlend.SrcIndex);
ADMISSION_GDI_SAME(AlphaBlend.DstAllocationIndex, AlphaBlend.DstIndex);
ADMISSION_GDI_SAME(AlphaBlend.NumSubRects, AlphaBlend.NumSubRects);
ADMISSION_GDI_SAME(AlphaBlend.pSubRects, AlphaBlend.SubRects);
ADMISSION_GDI_SAME(AlphaBlend.SourceConstantAlpha, AlphaBlend.SourceConstantAlpha);
ADMISSION_GDI_SAME(AlphaBlend.SourceHasAlpha, AlphaBlend.SourceHasAlpha);
ADMISSION_GDI_SAME(AlphaBlend.SrcPitch, AlphaBlend.SrcPitch);
ADMISSION_GDI_SAME(StretchBlt.SrcRect, StretchBlt.Src);
ADMISSION_GDI_SAME(StretchBlt.DstRect, StretchBlt.Dst);
ADMISSION_GDI_SAME(StretchBlt.DstAllocationIndex, StretchBlt.DstIndex);
ADMISSION_GDI_SAME(StretchBlt.SrcAllocationIndex, StretchBlt.SrcIndex);
ADMISSION_GDI_SAME(StretchBlt.NumSubRects, StretchBlt.NumSubRects);
ADMISSION_GDI_SAME(StretchBlt.pSubRects, StretchBlt.SubRects);
ADMISSION_GDI_SAME(StretchBlt.Flags, StretchBlt.Flags);
ADMISSION_GDI_SAME(StretchBlt.SrcPitch, StretchBlt.SrcPitch);
ADMISSION_GDI_SAME(TransparentBlt.SrcRect, TransparentBlt.Src);
ADMISSION_GDI_SAME(TransparentBlt.DstRect, TransparentBlt.Dst);
ADMISSION_GDI_SAME(TransparentBlt.SrcAllocationIndex, TransparentBlt.SrcIndex);
ADMISSION_GDI_SAME(TransparentBlt.DstAllocationIndex, TransparentBlt.DstIndex);
ADMISSION_GDI_SAME(TransparentBlt.Color, TransparentBlt.Color);
ADMISSION_GDI_SAME(TransparentBlt.NumSubRects, TransparentBlt.NumSubRects);
ADMISSION_GDI_SAME(TransparentBlt.pSubRects, TransparentBlt.SubRects);
ADMISSION_GDI_SAME(TransparentBlt.Flags, TransparentBlt.Flags);
ADMISSION_GDI_SAME(TransparentBlt.SrcPitch, TransparentBlt.SrcPitch);
ADMISSION_GDI_SAME(ClearTypeBlend.DstRect, ClearType.Dst);
ADMISSION_GDI_SAME(ClearTypeBlend.GammaSurfAllocationIndex, ClearType.GammaIndex);
ADMISSION_GDI_SAME(ClearTypeBlend.AlphaSurfAllocationIndex, ClearType.AlphaIndex);
ADMISSION_GDI_SAME(ClearTypeBlend.DstAllocationIndex, ClearType.DstIndex);
ADMISSION_GDI_SAME(ClearTypeBlend.DstToAlphaOffsetX, ClearType.DstToAlphaOffsetX);
ADMISSION_GDI_SAME(ClearTypeBlend.DstToAlphaOffsetY, ClearType.DstToAlphaOffsetY);
ADMISSION_GDI_SAME(ClearTypeBlend.Color, ClearType.Color);
ADMISSION_GDI_SAME(ClearTypeBlend.Gamma, ClearType.Gamma);
ADMISSION_GDI_SAME(ClearTypeBlend.NumSubRects, ClearType.NumSubRects);
ADMISSION_GDI_SAME(ClearTypeBlend.pSubRects, ClearType.SubRects);
ADMISSION_GDI_SAME(ClearTypeBlend.AlphaSurfPitch, ClearType.AlphaPitch);
ADMISSION_GDI_SAME(ClearTypeBlend.Color2, ClearType.Color2);

typedef struct _ADMISSION_GDI_LOOKUP {
  const ADMISSION_RENDER_CONTEXT *Context;
  const DXGK_ALLOCATIONLIST *Allocations;
  UINT Count;
} ADMISSION_GDI_LOOKUP;

static int AdmissionGdiLookupSurface(void *Opaque, unsigned int Index,
                                     int Write,
                                     APPLE_AGX_GDI_SURFACE_VIEW *View) {
  const ADMISSION_GDI_LOOKUP *lookup = (const ADMISSION_GDI_LOOKUP *)Opaque;
  const ADMISSION_OPEN_ALLOCATION *opened;
  const ADMISSION_ALLOCATION_DESCRIPTION *surface;
  if (!AdmissionGdiOpenValid(lookup->Context, lookup->Allocations,
                             lookup->Count, Index, Write ? TRUE : FALSE))
    return 0;
  opened = (const ADMISSION_OPEN_ALLOCATION *)
      lookup->Allocations[Index].hDeviceSpecificAllocation;
  if (opened->NativeLayout != 0u) return 0; /* GDI surfaces are linear */
  surface = &opened->Allocation->Description;
  View->Va = (ULONGLONG)lookup->Allocations[Index].VirtualAddress;
  View->Bytes = surface->Size;
  View->Pitch = surface->Pitch;
  View->Width = surface->Width;
  View->Height = surface->Height;
  View->BytesPerPixel = surface->BytesPerPixel;
  View->CommandPitch =
      surface->Type == (UINT)D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ||
      surface->Type == (UINT)D3DKMDT_GDISURFACE_EXISTINGSYSMEM ? 1u : 0u;
  return 1;
}

/* Returns only the two statuses the DDI has: success, or "DMA buffer full"
 * after progress. Any other one stops Windows, so what cannot be drawn is
 * skipped and counted (Wom1GdiJobs). The DMA buffer itself holds a marker;
 * the job goes by value into the private data. */
_Use_decl_annotations_ NTSTATUS AdmissionDdiRenderGdi(
    HANDLE Context, DXGKARG_RENDERGDI *Args) {
  ADMISSION_RENDER_CONTEXT *context = (ADMISSION_RENDER_CONTEXT *)Context;
  ADMISSION_CONTEXT *adapter;
  ADMISSION_GDI_SUBMISSION *submission;
  ADMISSION_GDI_LOOKUP lookup;
  APPLE_AGX_GDI_TRANSLATION result;
  UINT cursor;
  int finished = 1;
  if (context == NULL ||
      context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      context->Object.Device == NULL ||
      context->Object.Device->Adapter == NULL || Args == NULL)
    return STATUS_SUCCESS;
  adapter = CONTAINING_RECORD(context->Object.Device->Adapter,
                              ADMISSION_CONTEXT, ObjectAdapter);
  InterlockedIncrement(&adapter->GdiJobs[AdmissionGdiJobRenders]);
  if (Args->pDmaBuffer == NULL || Args->DmaSize < 16u ||
      Args->pDmaBufferPrivateData == NULL ||
      Args->DmaBufferPrivateDataSize < sizeof(*submission)) {
    InterlockedIncrement(&adapter->GdiJobs[AdmissionGdiJobRefused]);
    return STATUS_SUCCESS;
  }
  submission = (ADMISSION_GDI_SUBMISSION *)Args->pDmaBufferPrivateData;
  submission->Magic = ADMISSION_GDI_SUBMISSION_MAGIC;
  submission->Bytes = sizeof(*submission);
  submission->ContextToken = (ULONGLONG)(ULONG_PTR)context;
  submission->Job.Magic = APPLE_AGX_GDI_JOB_MAGIC;
  submission->Job.OpCount = 0u;
  if (adapter->GdiAccel != 0u && Args->pCommand != NULL &&
      ((ULONG_PTR)Args->pCommand & 7u) == 0u) {
    lookup.Context = context;
    lookup.Allocations = Args->pAllocationList;
    lookup.Count = Args->AllocationListSize;
    cursor = Args->MultipassOffset;
    finished = AppleAgxGdiTranslate(Args->pCommand, Args->CommandLength,
        AdmissionGdiLookupSurface, &lookup, &cursor, &submission->Job, &result);
    if (!finished && cursor == Args->MultipassOffset)
      finished = 1; /* never ask for the same pass again */
    Args->MultipassOffset = cursor;
    if (result.Refused != 0u) {
      InterlockedExchangeAdd(&adapter->GdiJobs[AdmissionGdiJobRefused],
                             (LONG)result.Refused);
      InterlockedExchange(&adapter->GdiJobs[AdmissionGdiJobRefusedWhy],
          (LONG)(result.RefusedReason | (result.RefusedOpCode << 16)));
    }
    if (result.Overlapped != 0u)
      InterlockedExchangeAdd(&adapter->GdiJobs[AdmissionGdiJobOverlapped],
                             (LONG)result.Overlapped);
    InterlockedOr(&adapter->GdiJobs[AdmissionGdiJobOperations],
                  (LONG)result.OpcodeMask);
  }
  ((ULONGLONG *)Args->pDmaBuffer)[0] = ADMISSION_GDI_SUBMISSION_MAGIC;
  ((ULONGLONG *)Args->pDmaBuffer)[1] = submission->Job.OpCount;
  Args->pDmaBuffer = (PUCHAR)Args->pDmaBuffer + 16u;
  Args->pDmaBufferPrivateData = submission + 1;
  if (finished) return STATUS_SUCCESS;
  InterlockedIncrement(&adapter->GdiJobs[AdmissionGdiJobPasses]);
  return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}
