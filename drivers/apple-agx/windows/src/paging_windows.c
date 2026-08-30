#include "apple_agx_driver.h"

#define APPLE_AGX_PAGING_TAG 'pgAA'
#define APPLE_AGX_SOFTWARE_APERTURE_BYTES                                    \
  ((SIZE_T)APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT *                          \
   sizeof(APPLE_AGX_SOFTWARE_APERTURE_ENTRY))

static NTSTATUS AppleAgxPhysicalPagingStatus(
    APPLE_AGX_PHYSICAL_PAGING_RESULT Result) {
  switch (Result) {
  case AppleAgxPhysicalPagingOk:
    return STATUS_SUCCESS;
  case AppleAgxPhysicalPagingOutOfRange:
    return STATUS_INVALID_ADDRESS;
  case AppleAgxPhysicalPagingUnsupportedEndpoint:
    return STATUS_NOT_SUPPORTED;
  default:
    return STATUS_INVALID_PARAMETER;
  }
}

static NTSTATUS AppleAgxExecutePagingRecord(
    _Inout_ APPLE_AGX_ADAPTER *Adapter,
    _In_ const APPLE_AGX_PAGING_PRIVATE_RECORD *Record) {
  PVOID systemBase = NULL;
  ULONGLONG systemBytes = 0;
  BOOLEAN createdMapping = FALSE;
  APPLE_AGX_PHYSICAL_PAGING_RESULT result;

  if (Record == NULL || Record->Header.Magic != APPLE_AGX_PAGING_DMA_MAGIC ||
      Record->Header.Version != APPLE_AGX_PAGING_DMA_VERSION ||
      Record->Header.RecordBytes != sizeof(*Record) ||
      Record->Header.Reserved != 0)
    return STATUS_INVALID_PARAMETER;

  if (Record->SystemMdl != NULL) {
    createdMapping =
        (Record->SystemMdl->MdlFlags &
         (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) == 0;
    systemBase = MmGetSystemAddressForMdlSafe(
        Record->SystemMdl, NormalPagePriority | MdlMappingNoExecute);
    if (systemBase == NULL)
      return STATUS_INSUFFICIENT_RESOURCES;
    systemBytes = MmGetMdlByteCount(Record->SystemMdl);
  }

  result = AppleAgxPhysicalPagingExecute(
      &Record->Plan,
      (unsigned char *)Adapter->GdiMemoryPool.Object.CpuAddress,
      APPLE_AGX_GDI_VISIBLE_POOL_SIZE, (unsigned char *)systemBase,
      systemBytes);
  KeMemoryBarrier();
  if (createdMapping && systemBase != NULL)
    MmUnmapLockedPages(systemBase, Record->SystemMdl);
  return AppleAgxPhysicalPagingStatus(result);
}

static NTSTATUS AppleAgxSoftwareApertureStatus(
    APPLE_AGX_SOFTWARE_APERTURE_RESULT Result) {
  switch (Result) {
  case AppleAgxSoftwareApertureOk:
  case AppleAgxSoftwareApertureDummy:
    return STATUS_SUCCESS;
  case AppleAgxSoftwareApertureOutOfRange:
    return STATUS_INVALID_ADDRESS;
  case AppleAgxSoftwareApertureNotMapped:
    return STATUS_NOT_FOUND;
  case AppleAgxSoftwareApertureMisaligned:
    return STATUS_DATATYPE_MISALIGNMENT;
  default:
    return STATUS_INVALID_PARAMETER;
  }
}

_Use_decl_annotations_ NTSTATUS
AppleAgxWindowsPagingInitialize(APPLE_AGX_ADAPTER *Adapter) {
  APPLE_AGX_SOFTWARE_APERTURE_RESULT result;

  if (Adapter == NULL || !Adapter->DxgkInterfaceValid ||
      !Adapter->RenderResidency.Initialized ||
      !Adapter->VidMmMemory.UatReady ||
      Adapter->PagingMutexInitialized ||
      Adapter->SoftwareApertureEntries != NULL ||
      APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT == 0 ||
      APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT > MAXULONG ||
      APPLE_AGX_SOFTWARE_APERTURE_BYTES == 0)
    return STATUS_INVALID_DEVICE_STATE;

  Adapter->SoftwareApertureEntries = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, APPLE_AGX_SOFTWARE_APERTURE_BYTES,
      APPLE_AGX_PAGING_TAG);
  if (Adapter->SoftwareApertureEntries == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;

  result = AppleAgxSoftwareApertureInitialize(
      &Adapter->SoftwareAperture, Adapter->SoftwareApertureEntries,
      (APPLE_AGX_U32)APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT);
  if (result != AppleAgxSoftwareApertureOk) {
    ExFreePoolWithTag(Adapter->SoftwareApertureEntries,
                      APPLE_AGX_PAGING_TAG);
    Adapter->SoftwareApertureEntries = NULL;
    return AppleAgxSoftwareApertureStatus(result);
  }

  ExInitializeFastMutex(&Adapter->PagingMutex);
  Adapter->PagingMutexInitialized = TRUE;
  Adapter->VidMmMemory.ApertureGpuBase.QuadPart =
      (LONGLONG)APPLE_AGX_GDI_APERTURE_VA_BASE;
  Adapter->VidMmMemory.ApertureSize = APPLE_AGX_GDI_APERTURE_SIZE;
  Adapter->VidMmMemory.ApertureCommitLimit = APPLE_AGX_GDI_APERTURE_SIZE;
  Adapter->VidMmMemory.ApertureReady = TRUE;
  Adapter->VidMmMemory.PagingReady = TRUE;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS
AppleAgxWindowsPagingDestroy(APPLE_AGX_ADAPTER *Adapter) {
  if (Adapter == NULL || !Adapter->PagingMutexInitialized ||
      Adapter->SoftwareApertureEntries == NULL)
    return STATUS_INVALID_DEVICE_STATE;

  ExAcquireFastMutex(&Adapter->PagingMutex);
  RtlZeroMemory(Adapter->SoftwareApertureEntries,
                APPLE_AGX_SOFTWARE_APERTURE_BYTES);
  RtlZeroMemory(&Adapter->SoftwareAperture,
                sizeof(Adapter->SoftwareAperture));
  ExReleaseFastMutex(&Adapter->PagingMutex);

  ExFreePoolWithTag(Adapter->SoftwareApertureEntries, APPLE_AGX_PAGING_TAG);
  Adapter->SoftwareApertureEntries = NULL;
  Adapter->VidMmMemory.PagingReady = FALSE;
  Adapter->VidMmMemory.ApertureReady = FALSE;
  Adapter->VidMmMemory.ApertureGpuBase.QuadPart = 0;
  Adapter->VidMmMemory.ApertureSize = 0;
  Adapter->VidMmMemory.ApertureCommitLimit = 0;
  Adapter->PagingMutexInitialized = FALSE;
  return STATUS_SUCCESS;
}

static NTSTATUS AppleAgxValidateSoftwareApertureRange(
    const APPLE_AGX_ADAPTER *Adapter, UINT SegmentId, SIZE_T OffsetInPages,
    SIZE_T NumberOfPages, _Out_ APPLE_AGX_U32 *FirstPage,
    _Out_ APPLE_AGX_U32 *PageCount) {
  if (Adapter == NULL || FirstPage == NULL || PageCount == NULL ||
      SegmentId != APPLE_AGX_GDI_APERTURE_SEGMENT_ID ||
      !Adapter->VidMmMemory.ApertureReady ||
      !Adapter->PagingMutexInitialized || NumberOfPages == 0 ||
      OffsetInPages > MAXULONG || NumberOfPages > MAXULONG ||
      OffsetInPages >= APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT ||
      NumberOfPages >
          APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT - OffsetInPages)
    return STATUS_INVALID_PARAMETER;
  *FirstPage = (APPLE_AGX_U32)OffsetInPages;
  *PageCount = (APPLE_AGX_U32)NumberOfPages;
  return STATUS_SUCCESS;
}

static NTSTATUS AppleAgxCopyMdlPhysicalPages(
    PMDL Mdl, SIZE_T MdlOffset, APPLE_AGX_U32 PageCount,
    _Out_writes_(PageCount) ULONGLONG *PhysicalPages) {
  PPFN_NUMBER pageFrameNumbers;
  SIZE_T mdlPageCount;
  APPLE_AGX_U32 index;

  if (Mdl == NULL || PhysicalPages == NULL || PageCount == 0)
    return STATUS_INVALID_PARAMETER;
  mdlPageCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(
      MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
  if (MdlOffset > mdlPageCount || PageCount > mdlPageCount - MdlOffset)
    return STATUS_INVALID_PARAMETER;
  pageFrameNumbers = MmGetMdlPfnArray(Mdl);
  if (pageFrameNumbers == NULL)
    return STATUS_INVALID_PARAMETER;

  for (index = 0; index < PageCount; ++index) {
    PFN_NUMBER pageNumber = pageFrameNumbers[MdlOffset + index];
    if ((ULONGLONG)pageNumber == 0ULL ||
        (ULONGLONG)pageNumber > (MAXULONGLONG >> PAGE_SHIFT)) {
      RtlZeroMemory(PhysicalPages,
                    (SIZE_T)PageCount * sizeof(*PhysicalPages));
      return STATUS_INVALID_ADDRESS;
    }
    PhysicalPages[index] = (ULONGLONG)pageNumber << PAGE_SHIFT;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS AppleAgxMapAperture(
    APPLE_AGX_ADAPTER *Adapter,
    const DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_U32 firstPage;
  APPLE_AGX_U32 pageCount;
  ULONGLONG *physicalPages = NULL;
  SIZE_T physicalBytes;
  NTSTATUS status;
  APPLE_AGX_SOFTWARE_APERTURE_RESULT result;

  status = AppleAgxValidateSoftwareApertureRange(
      Adapter, BuildPagingBuffer->MapApertureSegment.SegmentId,
      BuildPagingBuffer->MapApertureSegment.OffsetInPages,
      BuildPagingBuffer->MapApertureSegment.NumberOfPages, &firstPage,
      &pageCount);
  if (!NT_SUCCESS(status))
    return status;
  if (BuildPagingBuffer->MapApertureSegment.pMdl == NULL ||
      (SIZE_T)pageCount > MAXSIZE_T / sizeof(*physicalPages))
    return STATUS_INVALID_PARAMETER;

  physicalBytes = (SIZE_T)pageCount * sizeof(*physicalPages);
  physicalPages = ExAllocatePool2(POOL_FLAG_NON_PAGED, physicalBytes,
                                  APPLE_AGX_PAGING_TAG);
  if (physicalPages == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;

  status = AppleAgxCopyMdlPhysicalPages(
      BuildPagingBuffer->MapApertureSegment.pMdl,
      BuildPagingBuffer->MapApertureSegment.MdlOffset, pageCount,
      physicalPages);
  if (NT_SUCCESS(status)) {
    ExAcquireFastMutex(&Adapter->PagingMutex);
    result = AppleAgxSoftwareApertureMap(
        &Adapter->SoftwareAperture, firstPage, physicalPages, pageCount);
    ExReleaseFastMutex(&Adapter->PagingMutex);
    status = AppleAgxSoftwareApertureStatus(result);
  }

  ExFreePoolWithTag(physicalPages, APPLE_AGX_PAGING_TAG);
  return status;
}

static NTSTATUS AppleAgxUnmapAperture(
    APPLE_AGX_ADAPTER *Adapter,
    const DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_U32 firstPage;
  APPLE_AGX_U32 pageCount;
  ULONGLONG dummyPage;
  NTSTATUS status;
  APPLE_AGX_SOFTWARE_APERTURE_RESULT result;

  status = AppleAgxValidateSoftwareApertureRange(
      Adapter, BuildPagingBuffer->UnmapApertureSegment.SegmentId,
      BuildPagingBuffer->UnmapApertureSegment.OffsetInPages,
      BuildPagingBuffer->UnmapApertureSegment.NumberOfPages, &firstPage,
      &pageCount);
  if (!NT_SUCCESS(status))
    return status;

  dummyPage =
      (ULONGLONG)BuildPagingBuffer->UnmapApertureSegment.DummyPage.QuadPart;
  ExAcquireFastMutex(&Adapter->PagingMutex);
  result = AppleAgxSoftwareApertureUnmap(
      &Adapter->SoftwareAperture, firstPage, pageCount, dummyPage);
  ExReleaseFastMutex(&Adapter->PagingMutex);
  return AppleAgxSoftwareApertureStatus(result);
}

static NTSTATUS AppleAgxEncodePagingRecord(
    _Inout_ DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer,
    _In_ const APPLE_AGX_PHYSICAL_PAGING_PLAN *Plan, _In_opt_ PMDL Mdl) {
  APPLE_AGX_PAGING_DMA_MARKER marker;
  APPLE_AGX_PAGING_PRIVATE_RECORD record;

  if (BuildPagingBuffer->pDmaBuffer == NULL ||
      BuildPagingBuffer->pDmaBufferPrivateData == NULL ||
      BuildPagingBuffer->DmaSize < sizeof(marker) ||
      BuildPagingBuffer->DmaBufferPrivateDataSize < sizeof(record))
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

  RtlZeroMemory(&marker, sizeof(marker));
  marker.Magic = APPLE_AGX_PAGING_DMA_MAGIC;
  marker.Version = APPLE_AGX_PAGING_DMA_VERSION;
  marker.RecordBytes = sizeof(record);
  RtlZeroMemory(&record, sizeof(record));
  record.Header = marker;
  record.Plan = *Plan;
  record.SystemMdl = Mdl;
  RtlCopyMemory(BuildPagingBuffer->pDmaBuffer, &marker, sizeof(marker));
  RtlCopyMemory(BuildPagingBuffer->pDmaBufferPrivateData, &record,
                sizeof(record));
  BuildPagingBuffer->pDmaBuffer =
      (PUCHAR)BuildPagingBuffer->pDmaBuffer + sizeof(marker);
  BuildPagingBuffer->DmaSize -= sizeof(marker);
  BuildPagingBuffer->pDmaBufferPrivateData =
      (PUCHAR)BuildPagingBuffer->pDmaBufferPrivateData + sizeof(record);
  BuildPagingBuffer->DmaBufferPrivateDataSize -= sizeof(record);
  return STATUS_SUCCESS;
}

static NTSTATUS AppleAgxBuildTransfer(
    _In_ APPLE_AGX_ADAPTER *Adapter,
    _Inout_ DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_PHYSICAL_PAGING_PLAN plan;
  APPLE_AGX_PHYSICAL_PAGING_RESULT result;
  PMDL mdl;
  ULONGLONG systemOffset;

  if (BuildPagingBuffer->Transfer.Flags.Reserved != 0 ||
      BuildPagingBuffer->Transfer.Flags.Swizzle ||
      BuildPagingBuffer->Transfer.Flags.Unswizzle ||
      BuildPagingBuffer->Transfer.TransferSize == 0 ||
      BuildPagingBuffer->Transfer.MdlOffset >
          (MAXULONGLONG >> PAGE_SHIFT))
    return STATUS_INVALID_PARAMETER;
  if (BuildPagingBuffer->Transfer.Source.SegmentId == 0)
    mdl = BuildPagingBuffer->Transfer.Source.pMdl;
  else if (BuildPagingBuffer->Transfer.Destination.SegmentId == 0)
    mdl = BuildPagingBuffer->Transfer.Destination.pMdl;
  else
    mdl = NULL;
  if (mdl == NULL)
    return STATUS_INVALID_PARAMETER;
  systemOffset = (ULONGLONG)BuildPagingBuffer->Transfer.MdlOffset << PAGE_SHIFT;
  result = AppleAgxPhysicalPagingPlanTransfer(
      BuildPagingBuffer->Transfer.Source.SegmentId,
      (ULONGLONG)BuildPagingBuffer->Transfer.Source.SegmentAddress.QuadPart,
      BuildPagingBuffer->Transfer.Destination.SegmentId,
      (ULONGLONG)BuildPagingBuffer->Transfer.Destination.SegmentAddress.QuadPart,
      Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
      APPLE_AGX_GDI_VISIBLE_POOL_SIZE,
      BuildPagingBuffer->Transfer.TransferOffset, systemOffset,
      BuildPagingBuffer->Transfer.TransferSize, &plan);
  if (result != AppleAgxPhysicalPagingOk)
    return AppleAgxPhysicalPagingStatus(result);
  return AppleAgxEncodePagingRecord(BuildPagingBuffer, &plan, mdl);
}

static NTSTATUS AppleAgxBuildFill(
    _In_ APPLE_AGX_ADAPTER *Adapter,
    _Inout_ DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_PHYSICAL_PAGING_PLAN plan;
  APPLE_AGX_PHYSICAL_PAGING_RESULT result = AppleAgxPhysicalPagingPlanFill(
      BuildPagingBuffer->Fill.Destination.SegmentId,
      (ULONGLONG)BuildPagingBuffer->Fill.Destination.SegmentAddress.QuadPart,
      Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
      APPLE_AGX_GDI_VISIBLE_POOL_SIZE, BuildPagingBuffer->Fill.FillSize,
      BuildPagingBuffer->Fill.FillPattern, &plan);
  if (result != AppleAgxPhysicalPagingOk)
    return AppleAgxPhysicalPagingStatus(result);
  return AppleAgxEncodePagingRecord(BuildPagingBuffer, &plan, NULL);
}

static NTSTATUS AppleAgxBuildDiscard(
    _In_ APPLE_AGX_ADAPTER *Adapter,
    _Inout_ DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_PHYSICAL_PAGING_PLAN plan;
  APPLE_AGX_PHYSICAL_PAGING_RESULT result;
  if (BuildPagingBuffer->DiscardContent.Flags.Reserved != 0)
    return STATUS_INVALID_PARAMETER;
  result = AppleAgxPhysicalPagingPlanDiscard(
      BuildPagingBuffer->DiscardContent.SegmentId,
      (ULONGLONG)BuildPagingBuffer->DiscardContent.SegmentAddress.QuadPart,
      Adapter->GdiMemoryPool.Object.GpuVirtualAddress,
      APPLE_AGX_GDI_VISIBLE_POOL_SIZE, &plan);
  if (result != AppleAgxPhysicalPagingOk)
    return AppleAgxPhysicalPagingStatus(result);
  return AppleAgxEncodePagingRecord(BuildPagingBuffer, &plan, NULL);
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiBuildPagingBuffer(
    HANDLE Adapter, DXGKARG_BUILDPAGINGBUFFER *BuildPagingBuffer) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  if (adapter == NULL || BuildPagingBuffer == NULL)
    return STATUS_INVALID_PARAMETER;
  switch (BuildPagingBuffer->Operation) {
  case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
    return AppleAgxMapAperture(adapter, BuildPagingBuffer);
  case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
    return AppleAgxUnmapAperture(adapter, BuildPagingBuffer);
  case DXGK_OPERATION_TRANSFER:
    return AppleAgxBuildTransfer(adapter, BuildPagingBuffer);
  case DXGK_OPERATION_FILL:
    return AppleAgxBuildFill(adapter, BuildPagingBuffer);
  case DXGK_OPERATION_DISCARD_CONTENT:
    return AppleAgxBuildDiscard(adapter, BuildPagingBuffer);
  default:
    return STATUS_NOT_SUPPORTED;
  }
}

_Use_decl_annotations_ NTSTATUS AppleAgxSubmitPagingCommand(
    APPLE_AGX_ADAPTER *Adapter,
    const DXGKARG_SUBMITCOMMAND *SubmitCommand) {
  const APPLE_AGX_PAGING_PRIVATE_RECORD *records;
  APPLE_AGX_SUBMISSION submission;
  SIZE_T recordBytes;
  UINT dmaBytes;
  UINT count;
  UINT index;

  if (Adapter == NULL || SubmitCommand == NULL ||
      !SubmitCommand->Flags.Paging ||
      !AppleAgxSchedulerValidateEngine(&Adapter->Scheduler,
                                       SubmitCommand->NodeOrdinal,
                                       SubmitCommand->EngineOrdinal) ||
      SubmitCommand->pDmaBufferPrivateData == NULL ||
      SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset >
          SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset ||
      SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset >
          SubmitCommand->DmaBufferPrivateDataSize)
    return STATUS_INVALID_PARAMETER;
  recordBytes =
      SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset -
      SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset;
  if (recordBytes == 0 ||
      recordBytes % sizeof(APPLE_AGX_PAGING_PRIVATE_RECORD) != 0)
    return STATUS_INVALID_PARAMETER;
  count = (UINT)(recordBytes / sizeof(APPLE_AGX_PAGING_PRIVATE_RECORD));
  if (SubmitCommand->DmaBufferSubmissionStartOffset >
          SubmitCommand->DmaBufferSubmissionEndOffset ||
      count > MAXULONG / sizeof(APPLE_AGX_PAGING_DMA_MARKER))
    return STATUS_INVALID_PARAMETER;
  dmaBytes = SubmitCommand->DmaBufferSubmissionEndOffset -
             SubmitCommand->DmaBufferSubmissionStartOffset;
  if (dmaBytes != count * sizeof(APPLE_AGX_PAGING_DMA_MARKER))
    return STATUS_INVALID_PARAMETER;
  records = (const APPLE_AGX_PAGING_PRIVATE_RECORD *)(
      (const UCHAR *)SubmitCommand->pDmaBufferPrivateData +
      SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset);
  for (index = 0; index < count; ++index) {
    if (records[index].Header.Magic != APPLE_AGX_PAGING_DMA_MAGIC ||
        records[index].Header.Version != APPLE_AGX_PAGING_DMA_VERSION ||
        records[index].Header.RecordBytes != sizeof(records[index]) ||
        records[index].Header.Reserved != 0)
      return STATUS_INVALID_PARAMETER;
  }
  if (!AppleAgxSubmissionDescribe(
          SubmitCommand->SubmissionFenceId, SubmitCommand->NodeOrdinal,
          SubmitCommand->EngineOrdinal, SubmitCommand->DmaBufferSegmentId,
          (APPLE_AGX_U64)SubmitCommand->DmaBufferPhysicalAddress.QuadPart,
          SubmitCommand->DmaBufferSize,
          SubmitCommand->DmaBufferSubmissionStartOffset,
          SubmitCommand->DmaBufferSubmissionEndOffset,
          APPLE_AGX_SUBMISSION_FLAG_PAGING, &submission))
    return STATUS_INVALID_PARAMETER;
  return AppleAgxQueueSubmission(
      Adapter, &submission, NULL, SubmitCommand->pDmaBufferPrivateData,
      SubmitCommand->DmaBufferPrivateDataSize,
      SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset,
      SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset,
      SubmitCommand->DmaBufferSubmissionStartOffset,
      SubmitCommand->DmaBufferSubmissionEndOffset);
}

_Use_decl_annotations_ NTSTATUS AppleAgxExecutePagingSubmission(
    APPLE_AGX_ADAPTER *Adapter, const APPLE_AGX_SUBMISSION_ENTRY *Entry) {
  const APPLE_AGX_PAGING_PRIVATE_RECORD *records;
  SIZE_T recordBytes;
  UINT count;
  UINT index;
  NTSTATUS status = STATUS_SUCCESS;

  if (Adapter == NULL || Entry == NULL ||
      Entry->Submission.Kind != AppleAgxSubmissionPaging ||
      Entry->PrivateDataToken == 0ULL ||
      Entry->PrivateDataStart > Entry->PrivateDataEnd ||
      Entry->PrivateDataEnd > Entry->PrivateDataBytes)
    return STATUS_INVALID_PARAMETER;
  recordBytes = Entry->PrivateDataEnd - Entry->PrivateDataStart;
  if (recordBytes == 0u ||
      recordBytes % sizeof(APPLE_AGX_PAGING_PRIVATE_RECORD) != 0u)
    return STATUS_INVALID_PARAMETER;
  records = (const APPLE_AGX_PAGING_PRIVATE_RECORD *)(
      (const UCHAR *)(ULONG_PTR)Entry->PrivateDataToken +
      Entry->PrivateDataStart);
  count = (UINT)(recordBytes / sizeof(*records));
  for (index = 0u; index < count; ++index) {
    status = AppleAgxExecutePagingRecord(Adapter, &records[index]);
    if (!NT_SUCCESS(status))
      break;
  }
  return status;
}
