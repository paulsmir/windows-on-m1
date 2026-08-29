#include "apple_agx_driver.h"

#define APPLE_AGX_RESIDENCY_TAG 'srAA'

static VOID AppleAgxFreeResidencyInventory(
    _Inout_ APPLE_AGX_ADAPTER *Adapter) {
  if (Adapter->RenderUatMappings != NULL)
    ExFreePoolWithTag(Adapter->RenderUatMappings, APPLE_AGX_RESIDENCY_TAG);
  if (Adapter->RenderUatPages != NULL)
    ExFreePoolWithTag(Adapter->RenderUatPages, APPLE_AGX_RESIDENCY_TAG);
  if (Adapter->RenderUatMemoryObjects != NULL)
    ExFreePoolWithTag(Adapter->RenderUatMemoryObjects,
                      APPLE_AGX_RESIDENCY_TAG);
  Adapter->RenderUatMappings = NULL;
  Adapter->RenderUatPages = NULL;
  Adapter->RenderUatMemoryObjects = NULL;
}

static NTSTATUS AppleAgxAllocateResidencyInventory(
    _Inout_ APPLE_AGX_ADAPTER *Adapter) {
  SIZE_T objectBytes = sizeof(*Adapter->RenderUatMemoryObjects) *
                       APPLE_AGX_RENDER_UAT_PAGE_CAPACITY;
  SIZE_T pageBytes = sizeof(*Adapter->RenderUatPages) *
                     APPLE_AGX_RENDER_UAT_PAGE_CAPACITY;
  SIZE_T mappingBytes = sizeof(*Adapter->RenderUatMappings) *
                        APPLE_AGX_RENDER_UAT_MAPPING_CAPACITY;

  if (Adapter->RenderUatMemoryObjects != NULL ||
      Adapter->RenderUatPages != NULL || Adapter->RenderUatMappings != NULL)
    return STATUS_INVALID_DEVICE_STATE;
  Adapter->RenderUatMemoryObjects = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, objectBytes, APPLE_AGX_RESIDENCY_TAG);
  Adapter->RenderUatPages = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, pageBytes, APPLE_AGX_RESIDENCY_TAG);
  Adapter->RenderUatMappings = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, mappingBytes, APPLE_AGX_RESIDENCY_TAG);
  if (Adapter->RenderUatMemoryObjects == NULL ||
      Adapter->RenderUatPages == NULL || Adapter->RenderUatMappings == NULL) {
    AppleAgxFreeResidencyInventory(Adapter);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory(Adapter->RenderUatMemoryObjects, objectBytes);
  RtlZeroMemory(Adapter->RenderUatPages, pageBytes);
  RtlZeroMemory(Adapter->RenderUatMappings, mappingBytes);
  return STATUS_SUCCESS;
}

static BOOLEAN AppleAgxAligned64K(ULONGLONG Value) {
  return Value != 0ULL &&
         (Value & (APPLE_AGX_WDDM_PAGE_SIZE_64K - 1ULL)) == 0ULL;
}

static BOOLEAN AppleAgxAligned4K(ULONGLONG Value) {
  return Value != 0ULL && (Value & (PAGE_SIZE - 1ULL)) == 0ULL;
}

static BOOLEAN AppleAgxVidMmMemoryContractReady(
    _In_ const APPLE_AGX_ADAPTER *Adapter) {
  const APPLE_AGX_VIDMM_MEMORY_STATE *state;

  if (Adapter == NULL || !Adapter->GdiMemoryReady)
    return FALSE;
  state = &Adapter->VidMmMemory;
  return state->ApertureReady && state->PagingReady && state->UatReady &&
         AppleAgxAligned4K((ULONGLONG)state->ApertureGpuBase.QuadPart) &&
         AppleAgxAligned4K((ULONGLONG)state->ApertureSize) &&
         state->ApertureCommitLimit <= state->ApertureSize &&
         Adapter->GdiMemoryPool.Active &&
         AppleAgxAligned64K(Adapter->GdiMemoryPool.Object.GpuVirtualAddress) &&
         AppleAgxAligned64K(Adapter->GdiMemoryPool.Object.Length);
}

static VOID AppleAgxDescribePhysicalSegment(
    _In_ const APPLE_AGX_PHYSICAL_SEGMENT *Segment,
    _Out_ DXGK_SEGMENTDESCRIPTOR4 *Descriptor) {
  RtlZeroMemory(Descriptor, sizeof(*Descriptor));
  Descriptor->Flags.Aperture = Segment->Aperture != APPLE_AGX_FALSE;
  Descriptor->Flags.Use64KBPages = Segment->Use64KPages != APPLE_AGX_FALSE;
  Descriptor->Flags.CpuVisible = Segment->CpuVisible != APPLE_AGX_FALSE;
  Descriptor->Flags.PopulatedFromSystemMemory =
      Segment->PopulatedFromSystemMemory != APPLE_AGX_FALSE;
  Descriptor->BaseAddress.QuadPart = (LONGLONG)Segment->Base;
  Descriptor->Size = (SIZE_T)Segment->Size;
  Descriptor->CommitLimit = (SIZE_T)Segment->CommitLimit;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsGdiMemoryPoolCreate(
    APPLE_AGX_ADAPTER *Adapter, SIZE_T Bytes) {
  NTSTATUS status;
#if !defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)
  APPLE_AGX_RESIDENCY_STATUS residencyStatus;
#endif

  if (Adapter == NULL || !Adapter->DxgkInterfaceValid || Bytes == 0 ||
      Adapter->GdiMemoryPool.Active)
    return STATUS_INVALID_PARAMETER;
  status = AppleAgxWindowsMemoryInitialize(
      &Adapter->DxgkInterface, &Adapter->GdiMemoryAllocator,
      &Adapter->GdiMemoryIo);
  if (!NT_SUCCESS(status))
    return status;
  if (!AppleAgxGdiMemoryPoolCreate(&Adapter->GdiMemoryIo, (ULONGLONG)Bytes,
                                   &Adapter->GdiMemoryPool)) {
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  status = AppleAgxWindowsBindTranslationScratch(
      &Adapter->GdiMemoryAllocator,
      Adapter->GdiMemoryPool.Object.AllocationHandle);
  if (!NT_SUCCESS(status)) {
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return status;
  }

  /*
   * The last 8 MiB are never advertised to VidMm.  They hold the exact,
   * validated EXP208 G13/V13_5 TA+3D graph inside the same contiguous object
   * and therefore inside the already-published render UAT mapping.
   */
  if (AppleAgxRenderTemplateBytes() >
          APPLE_AGX_GDI_POOL_SIZE -
              APPLE_AGX_RENDER_TEMPLATE_POOL_OFFSET ||
      AppleAgxMemoryMarkCpuWritten(&Adapter->GdiMemoryPool.Object) !=
          AppleAgxMemoryResultOk ||
      !AppleAgxRenderTemplateMaterialize(
          (PUCHAR)Adapter->GdiMemoryPool.Object.CpuAddress +
              APPLE_AGX_RENDER_TEMPLATE_POOL_OFFSET,
          APPLE_AGX_GDI_POOL_SIZE -
              APPLE_AGX_RENDER_TEMPLATE_POOL_OFFSET,
          &Adapter->RenderTemplateRoots) ||
      AppleAgxMemoryMarkPrepared(&Adapter->GdiMemoryPool.Object) !=
          AppleAgxMemoryResultOk) {
    RtlZeroMemory(&Adapter->RenderTemplateRoots,
                  sizeof(Adapter->RenderTemplateRoots));
    Adapter->RenderTemplateReady = FALSE;
    AppleAgxWindowsUnbindTranslationScratch(
        &Adapter->GdiMemoryAllocator,
        Adapter->GdiMemoryPool.Object.AllocationHandle);
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return STATUS_INVALID_IMAGE_FORMAT;
  }
  Adapter->RenderTemplateReady = TRUE;

#if !defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)
  status = AppleAgxAllocateResidencyInventory(Adapter);
  if (!NT_SUCCESS(status)) {
    AppleAgxWindowsUnbindTranslationScratch(
        &Adapter->GdiMemoryAllocator,
        Adapter->GdiMemoryPool.Object.AllocationHandle);
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return status;
  }
  if (!AppleAgxResidencyContextCreate(
          &Adapter->RenderResidency, APPLE_AGX_RENDER_CONTEXT_ID,
          &Adapter->GdiMemoryIo, Adapter->RenderUatMemoryObjects,
          APPLE_AGX_RENDER_UAT_PAGE_CAPACITY, Adapter->RenderUatPages,
          APPLE_AGX_RENDER_UAT_PAGE_CAPACITY,
          Adapter->RenderUatMappings,
          APPLE_AGX_RENDER_UAT_MAPPING_CAPACITY, &residencyStatus)) {
    AppleAgxFreeResidencyInventory(Adapter);
    AppleAgxWindowsUnbindTranslationScratch(
        &Adapter->GdiMemoryAllocator,
        Adapter->GdiMemoryPool.Object.AllocationHandle);
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  if (!AppleAgxResidencyMap64K(
          &Adapter->GdiMemoryPool.Object, Adapter->RenderResidency.Context,
          &Adapter->RenderResidency.Roots,
          APPLE_AGX_RESIDENCY_GEM_VA_BASE,
          &Adapter->RenderResidency.Allocator,
          &Adapter->RenderResidency.Inventory, &residencyStatus)) {
    (void)AppleAgxResidencyContextDestroy(&Adapter->RenderResidency,
                                          &residencyStatus);
    AppleAgxFreeResidencyInventory(Adapter);
    AppleAgxWindowsUnbindTranslationScratch(
        &Adapter->GdiMemoryAllocator,
        Adapter->GdiMemoryPool.Object.AllocationHandle);
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return STATUS_INSUFFICIENT_RESOURCES;
  }
#endif

  RtlZeroMemory(&Adapter->VidMmMemory, sizeof(Adapter->VidMmMemory));
#if !defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)
  Adapter->VidMmMemory.UatReady = TRUE;
  status = AppleAgxWindowsPagingInitialize(Adapter);
  if (!NT_SUCCESS(status)) {
    (void)AppleAgxResidencyUnmap64K(
        &Adapter->GdiMemoryPool.Object, &Adapter->RenderResidency.Roots,
        &Adapter->RenderResidency.Allocator,
        &Adapter->RenderResidency.Inventory, &residencyStatus);
    (void)AppleAgxResidencyContextDestroy(&Adapter->RenderResidency,
                                          &residencyStatus);
    AppleAgxFreeResidencyInventory(Adapter);
    AppleAgxWindowsUnbindTranslationScratch(
        &Adapter->GdiMemoryAllocator,
        Adapter->GdiMemoryPool.Object.AllocationHandle);
    (void)AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                       &Adapter->GdiMemoryPool);
    RtlZeroMemory(&Adapter->VidMmMemory, sizeof(Adapter->VidMmMemory));
    RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
    RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                  sizeof(Adapter->GdiMemoryAllocator));
    return status;
  }
#endif
  Adapter->GdiMemoryReady = TRUE;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsGdiMemoryPoolDestroy(
    APPLE_AGX_ADAPTER *Adapter) {
#if !defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)
  APPLE_AGX_RESIDENCY_STATUS residencyStatus;
#endif

  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  Adapter->RenderTemplateReady = FALSE;
  RtlZeroMemory(&Adapter->RenderTemplateRoots,
                sizeof(Adapter->RenderTemplateRoots));
  Adapter->GdiMemoryReady = FALSE;
#if !defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)
  if (Adapter->PagingMutexInitialized) {
    NTSTATUS pagingStatus = AppleAgxWindowsPagingDestroy(Adapter);
    if (!NT_SUCCESS(pagingStatus))
      return pagingStatus;
  }
  if (Adapter->RenderResidency.Initialized) {
    if (Adapter->GdiMemoryPool.Object.State == AppleAgxMemoryGpuMapped ||
        Adapter->GdiMemoryPool.Object.State == AppleAgxMemoryCompleted) {
      if (!AppleAgxResidencyUnmap64K(
              &Adapter->GdiMemoryPool.Object,
              &Adapter->RenderResidency.Roots,
              &Adapter->RenderResidency.Allocator,
              &Adapter->RenderResidency.Inventory, &residencyStatus))
        return STATUS_DEVICE_BUSY;
    }
    if (!AppleAgxResidencyContextDestroy(&Adapter->RenderResidency,
                                         &residencyStatus))
      return STATUS_DEVICE_BUSY;
  }
  AppleAgxFreeResidencyInventory(Adapter);
#endif
  AppleAgxWindowsUnbindTranslationScratch(
      &Adapter->GdiMemoryAllocator,
      Adapter->GdiMemoryPool.Object.AllocationHandle);
  if (!AppleAgxGdiMemoryPoolDestroy(&Adapter->GdiMemoryIo,
                                    &Adapter->GdiMemoryPool))
    return STATUS_DEVICE_BUSY;
  RtlZeroMemory(&Adapter->VidMmMemory, sizeof(Adapter->VidMmMemory));
  RtlZeroMemory(&Adapter->GdiMemoryIo, sizeof(Adapter->GdiMemoryIo));
  RtlZeroMemory(&Adapter->GdiMemoryAllocator,
                sizeof(Adapter->GdiMemoryAllocator));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQuerySegment4(
    APPLE_AGX_ADAPTER *Adapter,
    const DXGKARG_QUERYADAPTERINFO *QueryAdapterInfo) {
  const DXGK_QUERYSEGMENTIN4 *input;
  DXGK_QUERYSEGMENTOUT4 *output;
  DXGK_SEGMENTDESCRIPTOR4 *apertureSegment;
  DXGK_SEGMENTDESCRIPTOR4 *localSegment;
  APPLE_AGX_PHYSICAL_TOPOLOGY topology;

  if (Adapter == NULL || QueryAdapterInfo == NULL ||
      QueryAdapterInfo->pInputData == NULL ||
      QueryAdapterInfo->InputDataSize < sizeof(DXGK_QUERYSEGMENTIN4) ||
      QueryAdapterInfo->pOutputData == NULL ||
      QueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4))
    return STATUS_INVALID_PARAMETER;

  input = (const DXGK_QUERYSEGMENTIN4 *)QueryAdapterInfo->pInputData;
  output = (DXGK_QUERYSEGMENTOUT4 *)QueryAdapterInfo->pOutputData;
  if (input->PhysicalAdapterIndex != 0)
    return STATUS_INVALID_PARAMETER;
  if (!AppleAgxVidMmMemoryContractReady(Adapter))
    return STATUS_NOT_SUPPORTED;
  if (AppleAgxPhysicalTopologyDescribe(
          (ULONGLONG)Adapter->VidMmMemory.ApertureGpuBase.QuadPart,
          Adapter->VidMmMemory.ApertureSize,
          Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
          APPLE_AGX_GDI_VISIBLE_POOL_SIZE,
          &topology) != AppleAgxPhysicalTopologyOk)
    return STATUS_INVALID_DEVICE_STATE;

  if (output->NbSegment == 0 || output->pSegmentDescriptor == NULL) {
    output->NbSegment = topology.SegmentCount;
    return STATUS_SUCCESS;
  }
  if (output->NbSegment < APPLE_AGX_GDI_SEGMENT_COUNT ||
      output->SegmentDescriptorStride < sizeof(DXGK_SEGMENTDESCRIPTOR4)) {
    output->NbSegment = APPLE_AGX_GDI_SEGMENT_COUNT;
    return STATUS_BUFFER_TOO_SMALL;
  }

  apertureSegment =
      (DXGK_SEGMENTDESCRIPTOR4 *)output->pSegmentDescriptor;
  localSegment = (DXGK_SEGMENTDESCRIPTOR4 *)(
      (PUCHAR)output->pSegmentDescriptor + output->SegmentDescriptorStride);
  AppleAgxDescribePhysicalSegment(&topology.Aperture, apertureSegment);
  AppleAgxDescribePhysicalSegment(&topology.Local, localSegment);
  output->NbSegment = topology.SegmentCount;
  output->PagingBufferSegmentId = topology.PagingBufferSegmentId;
  output->PagingBufferSize = (UINT)topology.PagingBufferSize;
  output->PagingBufferPrivateDataSize = PAGE_SIZE;
  return STATUS_SUCCESS;
}
