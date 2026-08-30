#include "apple_agx_driver.h"
#include "hv_guest_ipa_pa.h"
#include <intrin.h>

#pragma intrinsic(__hvc)

C_ASSERT(sizeof(struct hv_guest_ipa_pa_request) <=
         HV_GUEST_IPA_PA_STAGE2_LEAF_SIZE);

typedef struct _APPLE_AGX_WINDOWS_MEMORY_ALLOCATION {
  PDXGKRNL_INTERFACE Interface;
  HANDLE PhysicalMemoryObject;
  HANDLE AdapterMemoryObject;
  DXGK_ADL *Adl;
  PVOID MappedBase;
  SIZE_T MappedSize;
  struct hv_guest_ipa_pa_request *TranslationRequest;
  ULONGLONG TranslationRequestIpa;
  DXGK_MEMORY_CACHING_TYPE CacheType;
} APPLE_AGX_WINDOWS_MEMORY_ALLOCATION;

static BOOLEAN
AppleAgxWindowsMemoryCallbacksValid(_In_ PDXGKRNL_INTERFACE Interface) {
  return Interface != NULL && Interface->DeviceHandle != NULL &&
         Interface->DxgkCbCreatePhysicalMemoryObject != NULL &&
         Interface->DxgkCbDestroyPhysicalMemoryObject != NULL &&
         Interface->DxgkCbMapPhysicalMemory != NULL &&
         Interface->DxgkCbUnmapPhysicalMemory != NULL &&
         Interface->DxgkCbAllocateAdl != NULL &&
         Interface->DxgkCbFreeAdl != NULL;
}

static BOOLEAN AppleAgxWindowsTranslateContiguousAllocation(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *Allocation,
    _In_ ULONGLONG IpaBase, _In_ SIZE_T Bytes,
    _Inout_updates_bytes_(Bytes) PUCHAR CpuBase,
    _Out_ ULONGLONG *PhysicalBase) {
  struct hv_guest_ipa_pa_request *request;
  ULONGLONG requestIpa;
  ULONGLONG requestOffset;
  ULONGLONG pageCount;
  ULONGLONG pageIndex;
  ULONGLONG firstPhysical = 0;
  BOOLEAN success = FALSE;

  if (PhysicalBase != NULL)
    *PhysicalBase = 0;

  if (CpuBase == NULL || PhysicalBase == NULL || Bytes == 0 ||
      (Bytes & (PAGE_SIZE - 1u)) != 0 ||
      IpaBase > MAXULONGLONG - (ULONGLONG)Bytes ||
      IpaBase > MAXULONGLONG -
                    (HV_GUEST_IPA_PA_STAGE2_LEAF_SIZE - 1ULL))
    return FALSE;

  requestIpa =
      (IpaBase + HV_GUEST_IPA_PA_STAGE2_LEAF_SIZE - 1ULL) &
      ~(HV_GUEST_IPA_PA_STAGE2_LEAF_SIZE - 1ULL);
  requestOffset = requestIpa - IpaBase;
  if (requestOffset > (ULONGLONG)Bytes ||
      sizeof(*request) > (ULONGLONG)Bytes - requestOffset)
    return FALSE;

  request = (struct hv_guest_ipa_pa_request *)(CpuBase + requestOffset);
  Allocation->TranslationRequest = request;
  Allocation->TranslationRequestIpa = requestIpa;
  pageCount = (ULONGLONG)Bytes / PAGE_SIZE;
  for (pageIndex = 0; pageIndex < pageCount;) {
    ULONG batchCount = (ULONG)(pageCount - pageIndex);
    ULONG hvcStatus;
    ULONG index;

    if (batchCount > HV_GUEST_IPA_PA_MAX_PAGES)
      batchCount = HV_GUEST_IPA_PA_MAX_PAGES;
    RtlZeroMemory(request, sizeof(*request));
    request->version = HV_GUEST_IPA_PA_VERSION;
    request->operation = HV_GUEST_IPA_PA_TRANSLATE;
    request->count = batchCount;
    for (index = 0; index < batchCount; ++index)
      request->ipa[index] =
          IpaBase + (pageIndex + (ULONGLONG)index) * PAGE_SIZE;

    KeMemoryBarrier();
    hvcStatus = __hvc(HV_GUEST_IPA_PA_HVC_IMMEDIATE, requestIpa);
    KeMemoryBarrier();
    if (hvcStatus != HV_GUEST_IPA_PA_STATUS_SUCCESS ||
        request->status != HV_GUEST_IPA_PA_STATUS_SUCCESS)
      goto Done;

    for (index = 0; index < batchCount; ++index) {
      ULONGLONG physical = request->pa[index];
      ULONGLONG absolutePage = pageIndex + (ULONGLONG)index;

      if (physical == 0 || (physical & (PAGE_SIZE - 1ULL)) != 0)
        goto Done;
      if (absolutePage == 0) {
        firstPhysical = physical;
      } else if (firstPhysical >
                     MAXULONGLONG - absolutePage * PAGE_SIZE ||
                 physical != firstPhysical + absolutePage * PAGE_SIZE) {
        goto Done;
      }
    }
    pageIndex += batchCount;
  }

  if (firstPhysical == 0 ||
      firstPhysical >= APPLE_AGX_MEMORY_DEVICE_ADDRESS_LIMIT ||
      (ULONGLONG)Bytes >
          APPLE_AGX_MEMORY_DEVICE_ADDRESS_LIMIT - firstPhysical)
    goto Done;
  *PhysicalBase = firstPhysical;
  success = TRUE;

Done:
  RtlSecureZeroMemory(request, sizeof(*request));
  if (!success) {
    Allocation->TranslationRequest = NULL;
    Allocation->TranslationRequestIpa = 0;
  }
  return success;
}

static NTSTATUS AppleAgxWindowsTranslateIpaBatch(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *Allocation,
    _In_reads_(PageCount) const ULONGLONG *IpaPages, _In_ ULONG PageCount,
    _Out_writes_(PageCount) ULONGLONG *PhysicalPages) {
  struct hv_guest_ipa_pa_request *request;
  ULONG hvcStatus;
  ULONG index;

  if (Allocation == NULL || Allocation->TranslationRequest == NULL ||
      Allocation->TranslationRequestIpa == 0 || IpaPages == NULL ||
      PhysicalPages == NULL || PageCount == 0 ||
      PageCount > HV_GUEST_IPA_PA_MAX_PAGES)
    return STATUS_INVALID_PARAMETER;
  request = Allocation->TranslationRequest;
  RtlZeroMemory(request, sizeof(*request));
  request->version = HV_GUEST_IPA_PA_VERSION;
  request->operation = HV_GUEST_IPA_PA_TRANSLATE;
  request->count = PageCount;
  for (index = 0; index < PageCount; ++index) {
    if (IpaPages[index] == 0 || (IpaPages[index] & (PAGE_SIZE - 1ULL)) != 0)
      goto Invalid;
    request->ipa[index] = IpaPages[index];
  }
  KeMemoryBarrier();
  hvcStatus = __hvc(HV_GUEST_IPA_PA_HVC_IMMEDIATE,
                    Allocation->TranslationRequestIpa);
  KeMemoryBarrier();
  if (hvcStatus != HV_GUEST_IPA_PA_STATUS_SUCCESS ||
      request->status != HV_GUEST_IPA_PA_STATUS_SUCCESS)
    goto HardwareFailure;
  for (index = 0; index < PageCount; ++index) {
    if (request->pa[index] == 0 ||
        (request->pa[index] & (PAGE_SIZE - 1ULL)) != 0 ||
        request->pa[index] >= APPLE_AGX_MEMORY_DEVICE_ADDRESS_LIMIT)
      goto HardwareFailure;
    PhysicalPages[index] = request->pa[index];
  }
  RtlSecureZeroMemory(request, sizeof(*request));
  return STATUS_SUCCESS;

Invalid:
  RtlSecureZeroMemory(request, sizeof(*request));
  return STATUS_INVALID_PARAMETER;
HardwareFailure:
  RtlSecureZeroMemory(request, sizeof(*request));
  RtlZeroMemory(PhysicalPages, PageCount * sizeof(*PhysicalPages));
  return STATUS_DEVICE_HARDWARE_ERROR;
}

static VOID AppleAgxWindowsMemoryCleanup(
    _Inout_ APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *Allocation) {
  if (Allocation->MappedBase != NULL) {
    DXGKARGCB_UNMAP_PHYSICAL_MEMORY unmapArgs;
    RtlZeroMemory(&unmapArgs, sizeof(unmapArgs));
    unmapArgs.hPhysicalMemoryObject = Allocation->PhysicalMemoryObject;
    unmapArgs.pBaseAddress = Allocation->MappedBase;
    unmapArgs.Size = Allocation->MappedSize;
    Allocation->Interface->DxgkCbUnmapPhysicalMemory(&unmapArgs);
    Allocation->MappedBase = NULL;
    Allocation->MappedSize = 0;
  }
  if (Allocation->Adl != NULL) {
    DXGKARGCB_FREE_ADL freeAdlArgs;
    RtlZeroMemory(&freeAdlArgs, sizeof(freeAdlArgs));
    freeAdlArgs.hAdapterMemoryObject = Allocation->AdapterMemoryObject;
    freeAdlArgs.pAdl = Allocation->Adl;
    Allocation->Interface->DxgkCbFreeAdl(&freeAdlArgs);
    Allocation->Adl = NULL;
  }
  if (Allocation->PhysicalMemoryObject != NULL) {
    DXGKARGCB_DESTROY_PHYSICAL_MEMORY_OBJECT destroyArgs;
    RtlZeroMemory(&destroyArgs, sizeof(destroyArgs));
    destroyArgs.hPhysicalMemoryObject = Allocation->PhysicalMemoryObject;
    destroyArgs.hAdapterMemoryObject = Allocation->AdapterMemoryObject;
    Allocation->Interface->DxgkCbDestroyPhysicalMemoryObject(&destroyArgs);
    Allocation->PhysicalMemoryObject = NULL;
    Allocation->AdapterMemoryObject = NULL;
  }
}

_IRQL_requires_max_(APC_LEVEL) static unsigned char AppleAgxWindowsAllocateContiguous(
    void *Context, unsigned long long Bytes, void **CpuBase,
    unsigned long long *DeviceBase, void **AllocationHandle) {
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *allocator = Context;
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation;
  DXGKARGCB_CREATE_PHYSICAL_MEMORY_OBJECT createArgs;
  DXGKARGCB_ALLOCATE_ADL adlArgs;
  DXGKARGCB_MAP_PHYSICAL_MEMORY mapArgs;
  unsigned long long requiredPages;
  unsigned long long basePage;
  unsigned long long physicalBase;
  NTSTATUS status;

  if (allocator == NULL || CpuBase == NULL || DeviceBase == NULL ||
      AllocationHandle == NULL || Bytes == 0ULL ||
      (unsigned long long)(SIZE_T)Bytes != Bytes ||
      !AppleAgxWindowsMemoryCallbacksValid(allocator->Interface))
    return 0u;

  *CpuBase = NULL;
  *DeviceBase = 0ULL;
  *AllocationHandle = NULL;
  allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation),
                               APPLE_AGX_POOL_TAG);
  if (allocation == NULL)
    return 0u;
  RtlZeroMemory(allocation, sizeof(*allocation));
  allocation->Interface = allocator->Interface;

  RtlZeroMemory(&createArgs, sizeof(createArgs));
  createArgs.hAdapter = allocator->Interface->DeviceHandle;
  createArgs.Size = (SIZE_T)Bytes;
  createArgs.Context = (ULONG_PTR)allocation;
  createArgs.Type = DXGK_PHYSICAL_MEMORY_TYPE_CONTIGUOUS_MEMORY;
  createArgs.CacheType = DXGK_MEMORY_CACHING_TYPE_NON_CACHED;
  createArgs.ContiguousMemory.LowestAcceptableAddress.QuadPart = 0;
  createArgs.ContiguousMemory.HighestAcceptableAddress.QuadPart =
      APPLE_AGX_MEMORY_DEVICE_ADDRESS_LIMIT - 1ULL;
  createArgs.ContiguousMemory.BoundaryAddressMultiple.QuadPart = 0;
  status = allocator->Interface->DxgkCbCreatePhysicalMemoryObject(&createArgs);
  if (!NT_SUCCESS(status) || createArgs.hPhysicalMemoryObject == NULL ||
      createArgs.hAdapterMemoryObject == NULL)
    goto Fail;
  allocation->PhysicalMemoryObject = createArgs.hPhysicalMemoryObject;
  allocation->AdapterMemoryObject = createArgs.hAdapterMemoryObject;
  allocation->CacheType = createArgs.CacheType;

  RtlZeroMemory(&adlArgs, sizeof(adlArgs));
  adlArgs.hAdapterMemoryObject = allocation->AdapterMemoryObject;
  adlArgs.Offset = 0;
  adlArgs.Size = (SIZE_T)Bytes;
  adlArgs.Flags.RequireContiguous = 1;
  status = allocator->Interface->DxgkCbAllocateAdl(&adlArgs);
  if (!NT_SUCCESS(status) || adlArgs.pAdl == NULL ||
      !adlArgs.pAdl->Flags.Contiguous)
    goto Fail;
  allocation->Adl = adlArgs.pAdl;

  requiredPages = (Bytes + (unsigned long long)PAGE_SIZE - 1ULL) / PAGE_SIZE;
  if ((unsigned long long)allocation->Adl->PageCount < requiredPages)
    goto Fail;
  basePage = (unsigned long long)allocation->Adl->BasePageNumber;
  if (basePage >= APPLE_AGX_MEMORY_DEVICE_ADDRESS_LIMIT / PAGE_SIZE)
    goto Fail;

  RtlZeroMemory(&mapArgs, sizeof(mapArgs));
  mapArgs.hPhysicalMemoryObject = allocation->PhysicalMemoryObject;
  mapArgs.AccessMode = DXGK_ACCESS_MODE_KERNEL_MODE;
  mapArgs.Offset = 0;
  mapArgs.Size = (SIZE_T)Bytes;
  status = allocator->Interface->DxgkCbMapPhysicalMemory(&mapArgs);
  if (!NT_SUCCESS(status) || mapArgs.pMappedAddress == NULL ||
      mapArgs.Offset > mapArgs.Size ||
      (SIZE_T)Bytes > mapArgs.Size - mapArgs.Offset)
    goto Fail;
  allocation->MappedBase = mapArgs.pMappedAddress;
  allocation->MappedSize = mapArgs.Size;

  if (!AppleAgxWindowsTranslateContiguousAllocation(
          allocation, basePage * PAGE_SIZE, (SIZE_T)Bytes,
          (PUCHAR)mapArgs.pMappedAddress + mapArgs.Offset, &physicalBase))
    goto Fail;

  *CpuBase = (PUCHAR)mapArgs.pMappedAddress + mapArgs.Offset;
  *DeviceBase = physicalBase;
  *AllocationHandle = allocation;
  return 1u;

Fail:
  AppleAgxWindowsMemoryCleanup(allocation);
  ExFreePoolWithTag(allocation, APPLE_AGX_POOL_TAG);
  return 0u;
}

_IRQL_requires_max_(APC_LEVEL) static unsigned char AppleAgxWindowsFreeContiguous(
    void *Context, void *AllocationHandle) {
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *allocator = Context;
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation = AllocationHandle;
  if (allocator == NULL || allocation == NULL ||
      allocation->Interface != allocator->Interface ||
      !AppleAgxWindowsMemoryCallbacksValid(allocator->Interface))
    return 0u;
  AppleAgxWindowsMemoryCleanup(allocation);
  ExFreePoolWithTag(allocation, APPLE_AGX_POOL_TAG);
  return 1u;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsMemoryInitialize(
    PDXGKRNL_INTERFACE DxgkInterface,
    APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator, APPLE_AGX_MEMORY_IO *Io) {
  if (Allocator == NULL || Io == NULL ||
      !AppleAgxWindowsMemoryCallbacksValid(DxgkInterface))
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(Allocator, sizeof(*Allocator));
  RtlZeroMemory(Io, sizeof(*Io));
  Allocator->Interface = DxgkInterface;
  ExInitializeFastMutex(&Allocator->TranslationMutex);
  Allocator->TranslationAllocation = NULL;
  Io->Context = Allocator;
  Io->AllocateContiguous = AppleAgxWindowsAllocateContiguous;
  Io->FreeContiguous = AppleAgxWindowsFreeContiguous;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ BOOLEAN AppleAgxWindowsMemoryObjectIsNonCached(
    const APPLE_AGX_MEMORY_OBJECT *Object) {
  const APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation;
  SIZE_T offset;
  if (Object == NULL || Object->AllocationHandle == NULL ||
      Object->AllocationCpuBase == NULL || Object->CpuAddress == NULL ||
      Object->AllocationLength == 0ULL || Object->Length == 0ULL)
    return FALSE;
  allocation =
      (const APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *)Object->AllocationHandle;
  if (allocation->PhysicalMemoryObject == NULL ||
      allocation->AdapterMemoryObject == NULL || allocation->Adl == NULL ||
      allocation->MappedBase != Object->AllocationCpuBase ||
      allocation->MappedSize < Object->AllocationLength ||
      (PUCHAR)Object->CpuAddress < (PUCHAR)allocation->MappedBase)
    return FALSE;
  offset = (SIZE_T)((PUCHAR)Object->CpuAddress -
                    (PUCHAR)allocation->MappedBase);
  return offset <= allocation->MappedSize &&
         Object->Length <= allocation->MappedSize - offset &&
         allocation->CacheType == DXGK_MEMORY_CACHING_TYPE_NON_CACHED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBindTranslationScratch(
    APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator, PVOID AllocationHandle) {
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation = AllocationHandle;
  NTSTATUS status = STATUS_SUCCESS;

  if (Allocator == NULL || allocation == NULL ||
      allocation->Interface != Allocator->Interface ||
      allocation->TranslationRequest == NULL ||
      allocation->TranslationRequestIpa == 0)
    return STATUS_INVALID_PARAMETER;
  ExAcquireFastMutex(&Allocator->TranslationMutex);
  if (Allocator->TranslationAllocation != NULL)
    status = STATUS_DEVICE_BUSY;
  else
    Allocator->TranslationAllocation = allocation;
  ExReleaseFastMutex(&Allocator->TranslationMutex);
  return status;
}

_Use_decl_annotations_ VOID AppleAgxWindowsUnbindTranslationScratch(
    APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator, PVOID AllocationHandle) {
  if (Allocator == NULL)
    return;
  ExAcquireFastMutex(&Allocator->TranslationMutex);
  if (Allocator->TranslationAllocation == AllocationHandle)
    Allocator->TranslationAllocation = NULL;
  ExReleaseFastMutex(&Allocator->TranslationMutex);
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsTranslateAdlPages(
    APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator, const DXGK_ADL *Adl,
    SIZE_T AdlOffset, SIZE_T PageCount, ULONGLONG *PhysicalPages) {
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation;
  ULONGLONG ipaPages[HV_GUEST_IPA_PA_MAX_PAGES];
  SIZE_T translated = 0;
  NTSTATUS status = STATUS_SUCCESS;

  if (Allocator == NULL || Adl == NULL || PhysicalPages == NULL ||
      PageCount == 0 || AdlOffset > Adl->PageCount ||
      PageCount > (SIZE_T)Adl->PageCount - AdlOffset ||
      (!Adl->Flags.Contiguous && Adl->Pages == NULL))
    return STATUS_INVALID_PARAMETER;

  ExAcquireFastMutex(&Allocator->TranslationMutex);
  allocation = Allocator->TranslationAllocation;
  if (allocation == NULL) {
    status = STATUS_DEVICE_NOT_READY;
    goto Done;
  }
  while (translated < PageCount) {
    ULONG batchCount = (ULONG)(PageCount - translated);
    ULONG index;
    if (batchCount > HV_GUEST_IPA_PA_MAX_PAGES)
      batchCount = HV_GUEST_IPA_PA_MAX_PAGES;
    for (index = 0; index < batchCount; ++index) {
      SIZE_T pageIndex = AdlOffset + translated + index;
      DXGK_PAGE_NUMBER pageNumber;
      if (Adl->Flags.Contiguous) {
        if ((SIZE_T)Adl->BasePageNumber > (SIZE_T)-1 - pageIndex) {
          status = STATUS_INTEGER_OVERFLOW;
          goto Done;
        }
        pageNumber = Adl->BasePageNumber + pageIndex;
      } else {
        pageNumber = Adl->Pages[AdlOffset + index + translated];
      }
      if ((ULONGLONG)pageNumber > (MAXULONGLONG >> PAGE_SHIFT)) {
        status = STATUS_INTEGER_OVERFLOW;
        goto Done;
      }
      ipaPages[index] = (ULONGLONG)pageNumber << PAGE_SHIFT;
    }
    status = AppleAgxWindowsTranslateIpaBatch(
        allocation, ipaPages, batchCount, PhysicalPages + translated);
    if (!NT_SUCCESS(status))
      goto Done;
    translated += batchCount;
  }

Done:
  RtlSecureZeroMemory(ipaPages, sizeof(ipaPages));
  if (!NT_SUCCESS(status))
    RtlZeroMemory(PhysicalPages, PageCount * sizeof(*PhysicalPages));
  ExReleaseFastMutex(&Allocator->TranslationMutex);
  return status;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsTranslateMdlPages(
    APPLE_AGX_WINDOWS_MEMORY_ALLOCATOR *Allocator, PMDL Mdl,
    SIZE_T MdlOffset, SIZE_T PageCount, ULONGLONG *PhysicalPages) {
  APPLE_AGX_WINDOWS_MEMORY_ALLOCATION *allocation;
  PPFN_NUMBER pageFrameNumbers;
  SIZE_T mdlPageCount;
  ULONGLONG ipaPages[HV_GUEST_IPA_PA_MAX_PAGES];
  SIZE_T translated = 0;
  NTSTATUS status = STATUS_SUCCESS;

  if (Allocator == NULL || Mdl == NULL || PhysicalPages == NULL ||
      PageCount == 0)
    return STATUS_INVALID_PARAMETER;
  mdlPageCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(
      MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
  if (MdlOffset > mdlPageCount || PageCount > mdlPageCount - MdlOffset)
    return STATUS_INVALID_PARAMETER;
  pageFrameNumbers = MmGetMdlPfnArray(Mdl);
  if (pageFrameNumbers == NULL)
    return STATUS_INVALID_PARAMETER;

  ExAcquireFastMutex(&Allocator->TranslationMutex);
  allocation = Allocator->TranslationAllocation;
  if (allocation == NULL) {
    status = STATUS_DEVICE_NOT_READY;
    goto Done;
  }
  while (translated < PageCount) {
    ULONG batchCount = (ULONG)(PageCount - translated);
    ULONG index;
    if (batchCount > HV_GUEST_IPA_PA_MAX_PAGES)
      batchCount = HV_GUEST_IPA_PA_MAX_PAGES;
    for (index = 0; index < batchCount; ++index) {
      PFN_NUMBER pageNumber =
          pageFrameNumbers[MdlOffset + translated + index];
      if ((ULONGLONG)pageNumber > (MAXULONGLONG >> PAGE_SHIFT)) {
        status = STATUS_INTEGER_OVERFLOW;
        goto Done;
      }
      ipaPages[index] = (ULONGLONG)pageNumber << PAGE_SHIFT;
    }
    status = AppleAgxWindowsTranslateIpaBatch(
        allocation, ipaPages, batchCount, PhysicalPages + translated);
    if (!NT_SUCCESS(status))
      goto Done;
    translated += batchCount;
  }

Done:
  RtlSecureZeroMemory(ipaPages, sizeof(ipaPages));
  if (!NT_SUCCESS(status))
    RtlZeroMemory(PhysicalPages, PageCount * sizeof(*PhysicalPages));
  ExReleaseFastMutex(&Allocator->TranslationMutex);
  return status;
}
