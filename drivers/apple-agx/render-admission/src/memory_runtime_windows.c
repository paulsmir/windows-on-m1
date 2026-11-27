#include "render_admission.h"

#define ADMISSION_MEMORY_RUNTIME_TAG 'uRGA'
#define ADMISSION_LOCAL_GPU_VA 0x1500000000ULL
/* M2-f2c: the reserve's size comes from the broker receipt (ABI v3);
 * segment 2, the private span and the backend arena are laid out in it. */
#define ADMISSION_PRIVATE_BYTES APPLE_AGX_LOCAL_RESERVE_PRIVATE_BYTES
#define ADMISSION_BACKEND_BYTES APPLE_AGX_LOCAL_RESERVE_BACKEND_BYTES
#define ADMISSION_APERTURE_GPU_VA 0x1600000000ULL
/* B23 (D1c): the bytes of the local reserve that get UAT leaves in the
 * legacy context 63. Under G3 no job runs in context 63 (every builder takes
 * the process's leased slot, the render template is selected to slot 1 at
 * start and never retargeted to 63), so no part of the reserve -- VidMm
 * segment 2 of every process, the private pool, the backend arena with the
 * firmware queue objects -- is mapped there, and neither are the
 * backend-arena shader aliases. The VA assignment (0x1500000000.., the
 * backend arena GPU address the template relocations name) and the
 * published TTBR pair stay. Builds whose template jobs run in context 63
 * keep the full window. */
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#define ADMISSION_CONTEXT63_WINDOW_BYTES(Length) 0ULL
#else
#define ADMISSION_CONTEXT63_WINDOW_BYTES(Length) (Length)
#endif
#define ADMISSION_APERTURE_BYTES 0x10000000ULL
#define ADMISSION_UAT_PAGE_CAPACITY 64u
#define ADMISSION_UAT_MAPPING_CAPACITY 8u
#define ADMISSION_APERTURE_PAGE_COUNT \
  (ADMISSION_APERTURE_BYTES / PAGE_SIZE)

typedef struct _ADMISSION_UAT_WINDOWS_IO {
  PDXGKRNL_INTERFACE Interface;
  volatile unsigned char *MappedBase;
  NTSTATUS LastStatus;
} ADMISSION_UAT_WINDOWS_IO;

typedef struct _ADMISSION_MEMORY_RUNTIME {
  ADMISSION_PHYSICAL_OWNER PhysicalOwner;
  APPLE_AGX_MEMORY_IO MemoryIo;
  APPLE_AGX_MEMORY_OBJECT LocalObject;
  APPLE_AGX_RESIDENCY_CONTEXT Residency;
  APPLE_AGX_MEMORY_OBJECT *UatObjects;
  APPLE_AGX_UAT_PAGE *UatPages;
  APPLE_AGX_UAT_MAPPING *UatMappings;
  APPLE_AGX_SOFTWARE_APERTURE_ENTRY *ApertureEntries;
  ADMISSION_UAT_WINDOWS_IO Publication;
  APPLE_AGX_UAT_PUBLICATION_IO PublicationIo;
  APPLE_AGX_UAT_PUBLICATION_STATE Published;
  FAST_MUTEX PagingLock;
  BOOLEAN PhysicalReady;
  BOOLEAN LocalReady;
  BOOLEAN ResidencyReady;
  BOOLEAN MappingReady;
  /* B23 (D1c): LocalObject bytes mapped in context 63 (unmapped likewise). */
  ULONGLONG LocalWindowBytes;
  BOOLEAN PublicationReady;
} ADMISSION_MEMORY_RUNTIME;

static VOID AdmissionMemoryRecordStart(
    _Inout_ ADMISSION_CONTEXT *Context,
    _In_ ADMISSION_MEMORY_START_STAGE Stage, _In_ NTSTATUS Status) {
  if (Context == NULL)
    return;
  InterlockedExchange(&Context->MemoryStartStage, (LONG)Stage);
  InterlockedExchange(&Context->MemoryStartStatus, (LONG)Status);
#if defined(APPLE_AGX_RENDER_MEMORY_QUALIFICATION)
  if (Context->BrokerBase != NULL && Stage != AdmissionMemoryStartNone) {
    volatile ULONGLONG *requestSequence =
        (volatile ULONGLONG *)(Context->BrokerBase +
            J313_AGX_G2_POWER_REG_REQUEST_SEQUENCE);
    volatile ULONG *command =
        (volatile ULONG *)(Context->BrokerBase +
            J313_AGX_G2_POWER_REG_COMMAND);
    ULONGLONG sequence = 0x409000000ULL + (ULONGLONG)Stage * 2ULL +
                         (Status == STATUS_PENDING ? 0ULL : 1ULL);
    WRITE_REGISTER_ULONG64(requestSequence, sequence);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG(command, J313_AGX_G2_POWER_CMD_QUERY);
    KeMemoryBarrier();
  }
#endif
}

static unsigned char AdmissionMemoryAllocateContiguous(
    void *Opaque, unsigned long long Bytes, void **CpuBase,
    unsigned long long *DeviceBase, void **AllocationHandle) {
  ADMISSION_MEMORY_RUNTIME *runtime = (ADMISSION_MEMORY_RUNTIME *)Opaque;
  ADMISSION_PHYSICAL_ALLOCATION *allocation = NULL;
  NTSTATUS status;
  if (runtime == NULL || CpuBase == NULL || DeviceBase == NULL ||
      AllocationHandle == NULL || Bytes == 0ULL || Bytes > MAXSIZE_T)
    return 0u;
  *CpuBase = NULL;
  *DeviceBase = 0ULL;
  *AllocationHandle = NULL;
  status = AdmissionPhysicalAllocate(&runtime->PhysicalOwner, (SIZE_T)Bytes,
                                     &allocation);
  if (!NT_SUCCESS(status))
    return 0u;
  *CpuBase = allocation->CpuBase;
  *DeviceBase = allocation->HostPhysicalBase;
  *AllocationHandle = allocation;
  return 1u;
}

static unsigned char AdmissionMemoryFreeContiguous(
    void *Opaque, void *AllocationHandle) {
  ADMISSION_MEMORY_RUNTIME *runtime = (ADMISSION_MEMORY_RUNTIME *)Opaque;
  if (runtime == NULL || AllocationHandle == NULL)
    return 0u;
  return NT_SUCCESS(AdmissionPhysicalFree(
             &runtime->PhysicalOwner,
             (ADMISSION_PHYSICAL_ALLOCATION *)AllocationHandle))
             ? 1u
             : 0u;
}

static unsigned char AdmissionUatMap(
    void *Opaque, unsigned long long PhysicalAddress, unsigned int Length,
    volatile unsigned char **VirtualAddress) {
  ADMISSION_UAT_WINDOWS_IO *io = (ADMISSION_UAT_WINDOWS_IO *)Opaque;
  PHYSICAL_ADDRESS address;
  PVOID mapped = NULL;
  if (io == NULL || io->Interface == NULL ||
      io->Interface->DeviceHandle == NULL ||
      io->Interface->DxgkCbMapMemory == NULL || VirtualAddress == NULL ||
      io->MappedBase != NULL ||
      PhysicalAddress != J313_AGX_ABI_ADMISSION_GPU_BASE ||
      Length != (unsigned int)J313_AGX_ABI_ADMISSION_GPU_SIZE)
    return 0u;
  address.QuadPart = (LONGLONG)PhysicalAddress;
  io->LastStatus = io->Interface->DxgkCbMapMemory(
      io->Interface->DeviceHandle, address, Length, FALSE, FALSE,
      MmNonCached, &mapped);
  if (!NT_SUCCESS(io->LastStatus) || mapped == NULL)
    return 0u;
  io->MappedBase = (volatile unsigned char *)mapped;
  *VirtualAddress = io->MappedBase;
  return 1u;
}

static void AdmissionUatBarrier(void *Opaque) {
  UNREFERENCED_PARAMETER(Opaque);
  KeMemoryBarrier();
}

static unsigned char AdmissionUatUnmap(
    void *Opaque, volatile unsigned char *VirtualAddress) {
  ADMISSION_UAT_WINDOWS_IO *io = (ADMISSION_UAT_WINDOWS_IO *)Opaque;
  if (io == NULL || io->Interface == NULL ||
      io->Interface->DeviceHandle == NULL ||
      io->Interface->DxgkCbUnmapMemory == NULL || io->MappedBase == NULL ||
      VirtualAddress != io->MappedBase)
    return 0u;
  io->LastStatus = io->Interface->DxgkCbUnmapMemory(
      io->Interface->DeviceHandle, (PVOID)VirtualAddress);
  if (!NT_SUCCESS(io->LastStatus))
    return 0u;
  io->MappedBase = NULL;
  return 1u;
}

static BOOLEAN AdmissionGpuRegionAssigned(
    _In_ const DXGK_DEVICE_INFO *DeviceInformation) {
  PCM_RESOURCE_LIST resources;
  ULONG fullIndex;
  if (DeviceInformation == NULL)
    return FALSE;
  resources = DeviceInformation->TranslatedResourceList;
  if (resources == NULL)
    return FALSE;
  for (fullIndex = 0u; fullIndex < resources->Count; ++fullIndex) {
    PCM_FULL_RESOURCE_DESCRIPTOR full =
        &resources->List[fullIndex];
    ULONG partialIndex;
    for (partialIndex = 0u;
         partialIndex < full->PartialResourceList.Count; ++partialIndex) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR descriptor =
          &full->PartialResourceList.PartialDescriptors[partialIndex];
      if (descriptor->Type == CmResourceTypeMemory &&
          (ULONGLONG)descriptor->u.Memory.Start.QuadPart ==
              J313_AGX_ABI_ADMISSION_GPU_BASE &&
          descriptor->u.Memory.Length ==
              (ULONG)J313_AGX_ABI_ADMISSION_GPU_SIZE)
        return TRUE;
    }
  }
  return FALSE;
}

static VOID AdmissionMemoryFreeInventories(
    _Inout_ ADMISSION_MEMORY_RUNTIME *Runtime) {
  if (Runtime->ApertureEntries != NULL)
    ExFreePoolWithTag(Runtime->ApertureEntries,
                      ADMISSION_MEMORY_RUNTIME_TAG);
  if (Runtime->UatMappings != NULL)
    ExFreePoolWithTag(Runtime->UatMappings, ADMISSION_MEMORY_RUNTIME_TAG);
  if (Runtime->UatPages != NULL)
    ExFreePoolWithTag(Runtime->UatPages, ADMISSION_MEMORY_RUNTIME_TAG);
  if (Runtime->UatObjects != NULL)
    ExFreePoolWithTag(Runtime->UatObjects, ADMISSION_MEMORY_RUNTIME_TAG);
  Runtime->ApertureEntries = NULL;
  Runtime->UatMappings = NULL;
  Runtime->UatPages = NULL;
  Runtime->UatObjects = NULL;
}

static NTSTATUS AdmissionMemoryRuntimeDestroy(
    _Inout_ ADMISSION_MEMORY_RUNTIME *Runtime) {
  APPLE_AGX_RESIDENCY_STATUS residencyStatus;
  if (Runtime->PublicationReady) {
    if (AppleAgxUatUnpublishJ313(
            &Runtime->PublicationIo, &Runtime->Published) !=
        AppleAgxUatPublicationResultOk)
      return STATUS_DEVICE_BUSY;
    Runtime->PublicationReady = FALSE;
  }
  if (Runtime->MappingReady) {
    if (!AppleAgxResidencyUnmap64KWindow(
            &Runtime->LocalObject, &Runtime->Residency.Roots,
            Runtime->LocalWindowBytes, &Runtime->Residency.Allocator,
            &Runtime->Residency.Inventory, &residencyStatus))
      return STATUS_DEVICE_BUSY;
    Runtime->MappingReady = FALSE;
  }
  if (Runtime->ResidencyReady) {
    /* Fixed backend/shader aliases share this owner but are not part of the
     * LocalObject mapping. Remove every remaining alias before table release. */
    APPLE_AGX_UAT_INVENTORY *inventory = &Runtime->Residency.Inventory;
    while (inventory->MappingCount != 0u) {
      const APPLE_AGX_UAT_MAPPING *mapping =
          &inventory->Mappings[inventory->MappingCount - 1u];
      if (AppleAgxUatUnmap(mapping->Context, &Runtime->Residency.Roots,
              mapping->VirtualAddress, mapping->Length,
              &Runtime->Residency.Allocator, inventory) != AppleAgxUatResultOk)
        return STATUS_DEVICE_BUSY;
    }
    if (!AppleAgxResidencyContextDestroy(&Runtime->Residency,
                                         &residencyStatus))
      return STATUS_DEVICE_BUSY;
    Runtime->ResidencyReady = FALSE;
  }
  if (Runtime->LocalReady) {
    if (AppleAgxMemoryRelease(&Runtime->MemoryIo,
                              &Runtime->LocalObject) !=
        AppleAgxMemoryResultOk)
      return STATUS_DEVICE_BUSY;
    Runtime->LocalReady = FALSE;
  }
  AdmissionMemoryFreeInventories(Runtime);
  if (Runtime->PhysicalReady) {
    NTSTATUS status =
        AdmissionPhysicalOwnerDestroy(&Runtime->PhysicalOwner);
    if (!NT_SUCCESS(status))
      return status;
    Runtime->PhysicalReady = FALSE;
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeStart(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_MEMORY_RUNTIME *runtime;
  APPLE_AGX_RESIDENCY_STATUS residencyStatus;
  APPLE_AGX_CONFIG_SNAPSHOT snapshot;
  APPLE_AGX_UAT_TTBR_PAIR pair;
  NTSTATUS status;
  APPLE_AGX_MEMORY_RESULT memoryResult = AppleAgxMemoryResultOk;
  ADMISSION_PHYSICAL_ALLOCATION *localBorrowed = NULL;
  ULONGLONG requestedBytes = 0ULL;

  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartEntered,
                             STATUS_PENDING);
  if (Context == NULL || !Context->InterfaceValid ||
      Context->MemoryRuntime != NULL ||
      !AdmissionGpuRegionAssigned(&Context->DeviceInformation) ||
      Context->Interface.DxgkCbMapMemory == NULL ||
      Context->Interface.DxgkCbUnmapMemory == NULL) {
    AdmissionMemoryRecordStart(Context, AdmissionMemoryStartEntered,
                               STATUS_INVALID_DEVICE_STATE);
    AdmissionRecordMemoryStartFailure(
        Context, AdmissionMemoryStartEntered, STATUS_INVALID_DEVICE_STATE,
        0ULL, 0u, 0, 0u, STATUS_SUCCESS, 0ULL);
    return STATUS_INVALID_DEVICE_STATE;
  }
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartInventories,
                             STATUS_PENDING);
  runtime = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*runtime),
                            ADMISSION_MEMORY_RUNTIME_TAG);
  if (runtime == NULL)
  {
    AdmissionMemoryRecordStart(Context, AdmissionMemoryStartInventories,
                               STATUS_INSUFFICIENT_RESOURCES);
    AdmissionRecordMemoryStartFailure(
        Context, AdmissionMemoryStartInventories,
        STATUS_INSUFFICIENT_RESOURCES, sizeof(*runtime), 0u, 0,
        0u, STATUS_SUCCESS, 0ULL);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory(runtime, sizeof(*runtime));
  ExInitializeFastMutex(&runtime->PagingLock);
  Context->MemoryRuntime = runtime;

  runtime->UatObjects = ExAllocatePool2(
      POOL_FLAG_NON_PAGED,
      sizeof(*runtime->UatObjects) * ADMISSION_UAT_PAGE_CAPACITY,
      ADMISSION_MEMORY_RUNTIME_TAG);
  runtime->UatPages = ExAllocatePool2(
      POOL_FLAG_NON_PAGED,
      sizeof(*runtime->UatPages) * ADMISSION_UAT_PAGE_CAPACITY,
      ADMISSION_MEMORY_RUNTIME_TAG);
  runtime->UatMappings = ExAllocatePool2(
      POOL_FLAG_NON_PAGED,
      sizeof(*runtime->UatMappings) * ADMISSION_UAT_MAPPING_CAPACITY,
      ADMISSION_MEMORY_RUNTIME_TAG);
  runtime->ApertureEntries = ExAllocatePool2(
      POOL_FLAG_NON_PAGED,
      sizeof(*runtime->ApertureEntries) * ADMISSION_APERTURE_PAGE_COUNT,
      ADMISSION_MEMORY_RUNTIME_TAG);
  if (runtime->UatObjects == NULL || runtime->UatPages == NULL ||
      runtime->UatMappings == NULL || runtime->ApertureEntries == NULL) {
    status = STATUS_INSUFFICIENT_RESOURCES;
    goto Fail;
  }
  RtlZeroMemory(runtime->UatObjects,
                sizeof(*runtime->UatObjects) * ADMISSION_UAT_PAGE_CAPACITY);
  RtlZeroMemory(runtime->UatPages,
                sizeof(*runtime->UatPages) * ADMISSION_UAT_PAGE_CAPACITY);
  RtlZeroMemory(runtime->UatMappings,
                sizeof(*runtime->UatMappings) *
                    ADMISSION_UAT_MAPPING_CAPACITY);

  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartPhysicalOwner,
                             STATUS_PENDING);
  status = AdmissionPhysicalOwnerInitialize(
      &Context->Interface, Context->PhysicalDeviceObject,
      &runtime->PhysicalOwner);
  if (!NT_SUCCESS(status))
    goto Fail;
  runtime->PhysicalReady = TRUE;
  runtime->MemoryIo.Context = runtime;
  runtime->MemoryIo.AllocateContiguous =
      AdmissionMemoryAllocateContiguous;
  runtime->MemoryIo.FreeContiguous = AdmissionMemoryFreeContiguous;

  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartLocalObject,
                             STATUS_PENDING);
  requestedBytes = APPLE_AGX_LOCAL_RESERVE_MAX_BYTES;
  status = AdmissionPhysicalBorrowLocal(
      &runtime->PhysicalOwner, &Context->DeviceInformation, &localBorrowed,
      &Context->LocalReserveReceipt);
  if (!NT_SUCCESS(status)) {
    goto Fail;
  }
  runtime->LocalObject.AllocationCpuBase = localBorrowed->CpuBase;
  runtime->LocalObject.CpuAddress = localBorrowed->CpuBase;
  runtime->LocalObject.AllocationHandle = localBorrowed;
  runtime->LocalObject.AllocationDeviceBase = localBorrowed->HostPhysicalBase;
  runtime->LocalObject.DeviceAddress = localBorrowed->HostPhysicalBase;
  requestedBytes = (ULONGLONG)localBorrowed->Size;
  runtime->LocalObject.AllocationLength = requestedBytes;
  runtime->LocalObject.Length = requestedBytes;
  runtime->LocalObject.State = AppleAgxMemoryCpuOwned;
  runtime->LocalReady = TRUE;
  /* Firmware reserves the pages but does not guarantee their contents.
   * Clear the entire borrowed slab before any UAT or VidMm page-table use. */
  if (runtime->LocalObject.CpuAddress == NULL ||
      !AppleAgxLocalReserveBytesValid(runtime->LocalObject.Length)) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Fail;
  }
  RtlZeroMemory(runtime->LocalObject.CpuAddress,
                (SIZE_T)runtime->LocalObject.Length);
  memoryResult = AppleAgxMemoryMarkCpuWritten(&runtime->LocalObject);
  if (memoryResult != AppleAgxMemoryResultOk) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Fail;
  }
  memoryResult = AppleAgxMemoryMarkPrepared(&runtime->LocalObject);
  if (memoryResult != AppleAgxMemoryResultOk) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Fail;
  }
  status = AdmissionRecordLocalReserve(Context, localBorrowed);
  if (!NT_SUCCESS(status))
    goto Fail;
  requestedBytes = 0ULL;
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartResidency,
                             STATUS_PENDING);
  if (!AppleAgxResidencyContextCreate(
          &runtime->Residency, ADMISSION_MEMORY_UAT_CONTEXT,
          &runtime->MemoryIo, runtime->UatObjects,
          ADMISSION_UAT_PAGE_CAPACITY, runtime->UatPages,
          ADMISSION_UAT_PAGE_CAPACITY, runtime->UatMappings,
          ADMISSION_UAT_MAPPING_CAPACITY, &residencyStatus)) {
    status = STATUS_INSUFFICIENT_RESOURCES;
    goto Fail;
  }
  runtime->ResidencyReady = TRUE;
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartMapping,
                             STATUS_PENDING);
  runtime->LocalWindowBytes =
      ADMISSION_CONTEXT63_WINDOW_BYTES(runtime->LocalObject.Length);
  if (!AppleAgxResidencyMap64KWindow(
          &runtime->LocalObject, ADMISSION_MEMORY_UAT_CONTEXT,
          &runtime->Residency.Roots, ADMISSION_LOCAL_GPU_VA,
          runtime->LocalWindowBytes,
          &runtime->Residency.Allocator, &runtime->Residency.Inventory,
          &residencyStatus)) {
    status = STATUS_INVALID_ADDRESS;
    goto Fail;
  }
  /* Own the completed mapping immediately so failures in later alias setup
   * still unmap the memory object before freeing its backing. */
  runtime->MappingReady = TRUE;
#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* B23 (D1c): context-63 jobs only (see ADMISSION_CONTEXT63_WINDOW_BYTES). */
  {
    static const ULONGLONG fixedGpuVa[
        APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_COUNT] = {
        0x1100020000ULL, 0x1100010000ULL};
    static const ULONG fixedBytes[
        APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_COUNT] = {
        0x40000u, 0x4000u};
    const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *layouts =
        AppleAgxRenderTemplateObjectLayouts();
    ULONG fixedIndex;
    if (layouts == NULL) {
      status = STATUS_INVALID_IMAGE_FORMAT;
      goto Fail;
    }
    for (fixedIndex = 0u;
         fixedIndex < APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_COUNT;
         ++fixedIndex) {
      const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *fixedInput =
          &layouts[APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT +
                   fixedIndex];
      ULONGLONG fixedPhysical;
      if (fixedInput->OriginalGpuVa != fixedGpuVa[fixedIndex] ||
          fixedInput->Size != fixedBytes[fixedIndex] ||
          fixedInput->ArenaOffset > ADMISSION_BACKEND_BYTES ||
          fixedInput->Size >
              ADMISSION_BACKEND_BYTES - fixedInput->ArenaOffset ||
          runtime->LocalObject.DeviceAddress >
              MAXULONGLONG -
                  AppleAgxLocalReserveBackendOffset(
                      runtime->LocalObject.Length) -
                  fixedInput->ArenaOffset) {
        status = STATUS_INVALID_IMAGE_FORMAT;
        goto Fail;
      }
      fixedPhysical = runtime->LocalObject.DeviceAddress +
                      AppleAgxLocalReserveBackendOffset(
                          runtime->LocalObject.Length) +
                      fixedInput->ArenaOffset;
      if (AppleAgxUatMap(
              ADMISSION_MEMORY_UAT_CONTEXT, &runtime->Residency.Roots,
              fixedGpuVa[fixedIndex], fixedPhysical, fixedBytes[fixedIndex],
              AppleAgxUatGpuPipelineShared, &runtime->Residency.Allocator,
              &runtime->Residency.Inventory) != AppleAgxUatResultOk) {
        status = STATUS_INVALID_ADDRESS;
        goto Fail;
      }
    }
    {
      APPLE_AGX_U32 aliasCount = 0u;
      const ADMISSION_DYNAMIC_OVERLAY_ALIAS *aliases =
          AdmissionDynamicOverlayShaderAliases(&aliasCount);
      ULONG aliasIndex;
      if (aliases == NULL ||
          aliasCount != ADMISSION_DYNAMIC_OVERLAY_SHADER_ALIAS_COUNT) {
        status = STATUS_INVALID_IMAGE_FORMAT;
        goto Fail;
      }
      for (aliasIndex = 0u; aliasIndex < aliasCount; ++aliasIndex) {
        const ADMISSION_DYNAMIC_OVERLAY_ALIAS *alias = &aliases[aliasIndex];
        const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *fixedInput;
        ULONGLONG aliasPhysical;
        if (alias->ObjectIndex >= APPLE_AGX_RENDER_TEMPLATE_OBJECT_COUNT ||
            alias->Reserved != 0u || alias->Bytes != 0x4000u ||
            (alias->ObjectOffset & 0x3fffu) != 0u ||
            (alias->GpuVirtualAddress & 0x3fffu) != 0u) {
          status = STATUS_INVALID_IMAGE_FORMAT;
          goto Fail;
        }
        fixedInput = &layouts[alias->ObjectIndex];
        if (alias->ObjectOffset > fixedInput->Size ||
            alias->Bytes > fixedInput->Size - alias->ObjectOffset ||
            fixedInput->ArenaOffset > ADMISSION_BACKEND_BYTES ||
            alias->ObjectOffset >
                ADMISSION_BACKEND_BYTES - fixedInput->ArenaOffset ||
            alias->Bytes > ADMISSION_BACKEND_BYTES -
                               fixedInput->ArenaOffset -
                               alias->ObjectOffset ||
            runtime->LocalObject.DeviceAddress >
                MAXULONGLONG -
                    AppleAgxLocalReserveBackendOffset(
                        runtime->LocalObject.Length) -
                    fixedInput->ArenaOffset - alias->ObjectOffset) {
          status = STATUS_INVALID_IMAGE_FORMAT;
          goto Fail;
        }
        aliasPhysical = runtime->LocalObject.DeviceAddress +
                        AppleAgxLocalReserveBackendOffset(
                            runtime->LocalObject.Length) +
                        fixedInput->ArenaOffset + alias->ObjectOffset;
        if (AppleAgxUatMap(
                ADMISSION_MEMORY_UAT_CONTEXT, &runtime->Residency.Roots,
                alias->GpuVirtualAddress, aliasPhysical, alias->Bytes,
                AppleAgxUatGpuPipelineShared,
                &runtime->Residency.Allocator,
                &runtime->Residency.Inventory) != AppleAgxUatResultOk) {
          status = STATUS_INVALID_ADDRESS;
          goto Fail;
        }
      }
    }
  }
#endif
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartTtbr,
                             STATUS_PENDING);
  if (AppleAgxUatEncodeTtbrPair(
          ADMISSION_MEMORY_UAT_CONTEXT, &runtime->Residency.Roots,
          &pair) != AppleAgxUatResultOk) {
    status = STATUS_INVALID_ADDRESS;
    goto Fail;
  }
  runtime->Publication.Interface = &Context->Interface;
  runtime->PublicationIo.Context = &runtime->Publication;
  runtime->PublicationIo.Map = AdmissionUatMap;
  runtime->PublicationIo.Barrier = AdmissionUatBarrier;
  runtime->PublicationIo.Unmap = AdmissionUatUnmap;
  RtlZeroMemory(&snapshot, sizeof(snapshot));
  snapshot.GpuRegionBase = J313_AGX_ABI_ADMISSION_GPU_BASE;
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartPublication,
                             STATUS_PENDING);
  if (AppleAgxUatPublishJ313Context(
          &snapshot, ADMISSION_MEMORY_UAT_CONTEXT, &pair,
          &runtime->PublicationIo, &runtime->Published) !=
          AppleAgxUatPublicationResultOk ||
      runtime->Published.Context != ADMISSION_MEMORY_UAT_CONTEXT ||
      runtime->Published.PublishedTtbr0 != pair.Ttbr0 ||
      runtime->Published.PublishedTtbr1 != pair.Ttbr1) {
    status = STATUS_DEVICE_HARDWARE_ERROR;
    goto Fail;
  }
  runtime->PublicationReady = TRUE;
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartContract,
                             STATUS_PENDING);
  if (!AdmissionMemoryInitialize(
          &Context->Memory, runtime->ApertureEntries,
          (APPLE_AGX_U32)ADMISSION_APERTURE_PAGE_COUNT,
          ADMISSION_APERTURE_GPU_VA, ADMISSION_APERTURE_BYTES,
          ADMISSION_LOCAL_GPU_VA, runtime->LocalObject.Length) ||
      !AdmissionMemoryPartitionLocal(
          &Context->Memory,
          AppleAgxLocalReserveSegmentBytes(runtime->LocalObject.Length),
          ADMISSION_PRIVATE_BYTES, ADMISSION_BACKEND_BYTES) ||
      !AdmissionMemoryMarkUatReady(
          &Context->Memory, ADMISSION_MEMORY_UAT_CONTEXT,
          APPLE_AGX_UAT_PAGE_SIZE_16K, ADMISSION_LOCAL_GPU_VA,
          runtime->LocalObject.Length)) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Fail;
  }
  AdmissionMemoryRecordStart(Context, AdmissionMemoryStartComplete,
                             STATUS_SUCCESS);
  return STATUS_SUCCESS;

Fail:
  AdmissionRecordMemoryStartFailure(
      Context, (ULONG)Context->MemoryStartStage, status, requestedBytes,
      (ULONG)memoryResult, runtime->PhysicalReady ?
          runtime->PhysicalOwner.AllocationCount : 0,
      runtime->PhysicalOwner.LastAllocateStep,
      runtime->PhysicalOwner.LastAllocateStatus,
      runtime->PhysicalOwner.LastAllocateBytes);
  if (!NT_SUCCESS(AdmissionMemoryRuntimeDestroy(runtime))) {
    AdmissionMemoryRecordStart(
        Context, (ADMISSION_MEMORY_START_STAGE)Context->MemoryStartStage,
        STATUS_DEVICE_BUSY);
    return STATUS_DEVICE_BUSY;
  }
  ExFreePoolWithTag(runtime, ADMISSION_MEMORY_RUNTIME_TAG);
  Context->MemoryRuntime = NULL;
  RtlZeroMemory(&Context->Memory, sizeof(Context->Memory));
  AdmissionMemoryRecordStart(
      Context, (ADMISSION_MEMORY_START_STAGE)Context->MemoryStartStage,
      status);
  return status;
}

static ADMISSION_MEMORY_RUNTIME *AdmissionMemoryGetRuntime(
    _In_ ADMISSION_CONTEXT *Context) {
  ADMISSION_MEMORY_RUNTIME *runtime;
  if (Context == NULL || Context->MemoryRuntime == NULL ||
      Context->Memory.Initialized != APPLE_AGX_TRUE ||
      Context->Memory.UatReady != APPLE_AGX_TRUE)
    return NULL;
  runtime = (ADMISSION_MEMORY_RUNTIME *)Context->MemoryRuntime;
  return runtime->PhysicalReady && runtime->LocalReady &&
                 runtime->ResidencyReady && runtime->MappingReady &&
                 runtime->PublicationReady
             ? runtime
             : NULL;
}

/* Kernel-only view of the pool excluded from every ordinary segment view.
 * GPUVA is process-specific and is assigned only by the reservation callback. */
_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimePrivateView(
    ADMISSION_CONTEXT *Context, ADMISSION_BACKEND_MEMORY_VIEW *View) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  ADMISSION_PHYSICAL_ALLOCATION *allocation;
  ULONGLONG offset, bytes, allocation_offset;
  if (View == NULL) return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(View, sizeof(*View));
  if (runtime == NULL || runtime->LocalObject.AllocationHandle == NULL ||
      runtime->LocalObject.CpuAddress == NULL ||
      runtime->LocalObject.AllocationCpuBase == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  offset = Context->Memory.PrivateOffset;
  bytes = Context->Memory.PrivateBytes;
  if (!bytes || offset != Context->Memory.LocalAllocationBytes ||
      offset > runtime->LocalObject.Length ||
      bytes > runtime->LocalObject.Length - offset ||
      offset + bytes != Context->Memory.BackendOffset ||
      runtime->LocalObject.DeviceAddress > MAXULONGLONG - offset ||
      (PUCHAR)runtime->LocalObject.CpuAddress <
          (PUCHAR)runtime->LocalObject.AllocationCpuBase)
    return STATUS_INVALID_ADDRESS;
  allocation = runtime->LocalObject.AllocationHandle;
  allocation_offset = (ULONGLONG)((PUCHAR)runtime->LocalObject.CpuAddress -
      (PUCHAR)runtime->LocalObject.AllocationCpuBase);
  if (allocation_offset > allocation->Size ||
      offset > allocation->Size - allocation_offset ||
      bytes > allocation->Size - allocation_offset - offset ||
      allocation->GuestIpaBase > MAXULONGLONG - allocation_offset - offset)
    return STATUS_INVALID_ADDRESS;
  View->CpuAddress = (PUCHAR)runtime->LocalObject.CpuAddress + offset;
  View->GuestIpaAddress = allocation->GuestIpaBase + allocation_offset + offset;
  View->HostPhysicalAddress = runtime->LocalObject.DeviceAddress + offset;
  View->Bytes = bytes;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeBackendView(
    ADMISSION_CONTEXT *Context,
    ADMISSION_BACKEND_MEMORY_VIEW *View) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  ADMISSION_PHYSICAL_ALLOCATION *allocation;
  ULONGLONG gpu_address = 0ULL;
  ULONGLONG bytes = 0ULL;
  ULONGLONG offset;

  if (View == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(View, sizeof(*View));
  if (runtime == NULL ||
      !AdmissionMemoryBackendRange(
          &Context->Memory, &gpu_address, &bytes))
    return STATUS_INVALID_DEVICE_STATE;
  offset = Context->Memory.BackendOffset;
  if (runtime->LocalObject.CpuAddress == NULL ||
      runtime->LocalObject.AllocationHandle == NULL ||
      runtime->LocalObject.AllocationCpuBase == NULL ||
      runtime->LocalObject.DeviceAddress == 0ULL ||
      runtime->LocalObject.GpuVirtualAddress == 0ULL ||
      offset > runtime->LocalObject.Length ||
      bytes > runtime->LocalObject.Length - offset ||
      runtime->LocalObject.DeviceAddress > MAXULONGLONG - offset ||
      runtime->LocalObject.GpuVirtualAddress > MAXULONGLONG - offset ||
      runtime->LocalObject.GpuVirtualAddress + offset != gpu_address)
    return STATUS_INVALID_ADDRESS;
  allocation = (ADMISSION_PHYSICAL_ALLOCATION *)
      runtime->LocalObject.AllocationHandle;
  if ((PUCHAR)runtime->LocalObject.CpuAddress <
          (PUCHAR)runtime->LocalObject.AllocationCpuBase ||
      allocation->GuestIpaBase > MAXULONGLONG -
          ((ULONGLONG)((PUCHAR)runtime->LocalObject.CpuAddress -
                       (PUCHAR)runtime->LocalObject.AllocationCpuBase) + offset))
    return STATUS_INTEGER_OVERFLOW;
  View->CpuAddress =
      (PUCHAR)runtime->LocalObject.CpuAddress + offset;
  View->GuestIpaAddress = allocation->GuestIpaBase +
      (ULONGLONG)((PUCHAR)runtime->LocalObject.CpuAddress -
                  (PUCHAR)runtime->LocalObject.AllocationCpuBase) + offset;
  View->HostPhysicalAddress =
      runtime->LocalObject.DeviceAddress + offset;
  View->GpuVirtualAddress = gpu_address;
  View->Bytes = bytes;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeResolveLocal(
    ADMISSION_CONTEXT *Context,
    ULONGLONG AllocationSegmentAddress,
    ULONGLONG AllocationSize,
    ULONGLONG AllocationOffset,
    ADMISSION_LOCAL_MEMORY_VIEW *View) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);

  if (View == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(View, sizeof(*View));
  if (runtime == NULL ||
      !AdmissionMemoryResolveLocalView(
          &Context->Memory, AllocationSegmentAddress, AllocationSize,
          AllocationOffset, runtime->LocalObject.CpuAddress,
          runtime->LocalObject.DeviceAddress, View))
    return STATUS_INVALID_ADDRESS;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeReadResident(
    ADMISSION_CONTEXT *Context, ULONG SegmentId,
    ULONGLONG AllocationSegmentAddress, ULONGLONG AllocationSize,
    ULONGLONG AllocationOffset, PVOID Destination, ULONG Bytes) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  NTSTATUS status = STATUS_SUCCESS;
  ULONGLONG apertureOffset = 0ULL;
  ULONGLONG copied = 0ULL;

  if (runtime == NULL || Destination == NULL || Bytes == 0u ||
      (SegmentId != ADMISSION_MEMORY_APERTURE_SEGMENT &&
       SegmentId != ADMISSION_MEMORY_LOCAL_SEGMENT))
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (AllocationOffset > AllocationSize ||
      Bytes > AllocationSize - AllocationOffset)
    return STATUS_INVALID_ADDRESS;
  if (SegmentId == ADMISSION_MEMORY_APERTURE_SEGMENT) {
    if (AllocationSegmentAddress < Context->Memory.Topology.Aperture.Base)
      return STATUS_INVALID_ADDRESS;
    apertureOffset =
        AllocationSegmentAddress - Context->Memory.Topology.Aperture.Base;
    if (apertureOffset > Context->Memory.Topology.Aperture.Size ||
        AllocationSize >
            Context->Memory.Topology.Aperture.Size - apertureOffset)
      return STATUS_INVALID_ADDRESS;
  }

  ExAcquireFastMutex(&runtime->PagingLock);
  if (SegmentId == ADMISSION_MEMORY_LOCAL_SEGMENT) {
    ADMISSION_LOCAL_MEMORY_VIEW view;
    status = AdmissionMemoryRuntimeResolveLocal(
        Context, AllocationSegmentAddress, AllocationSize,
        AllocationOffset, &view);
    if (NT_SUCCESS(status)) {
      if (view.CpuAddress == NULL || Bytes > view.Bytes)
        status = STATUS_INVALID_ADDRESS;
      else
        RtlCopyMemory(Destination, view.CpuAddress, Bytes);
    }
  } else {
    while (copied < Bytes) {
      ULONGLONG position = apertureOffset + AllocationOffset + copied;
      ULONGLONG physical;
      ULONG chunk;
      SIZE_T actual = 0u;
      MM_COPY_ADDRESS source;
      if (AppleAgxSoftwareApertureResolve(
              &Context->Memory.Aperture, position, &physical) !=
          AppleAgxSoftwareApertureOk) {
        status = STATUS_INVALID_ADDRESS;
        break;
      }
      chunk = (ULONG)PAGE_SIZE - (ULONG)(position & (PAGE_SIZE - 1ULL));
      if (chunk > Bytes - (ULONG)copied)
        chunk = Bytes - (ULONG)copied;
      source.PhysicalAddress.QuadPart = (LONGLONG)physical;
      status = MmCopyMemory(
          (PUCHAR)Destination + (SIZE_T)copied, source, chunk,
          MM_COPY_MEMORY_PHYSICAL, &actual);
      if (!NT_SUCCESS(status) || actual != chunk) {
        if (NT_SUCCESS(status))
          status = STATUS_PARTIAL_COPY;
        break;
      }
      copied += chunk;
    }
  }
  KeMemoryBarrier();
  ExReleaseFastMutex(&runtime->PagingLock);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeBorrowIo(
    ADMISSION_CONTEXT *Context, APPLE_AGX_MEMORY_IO *Io) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  if (Io == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(Io, sizeof(*Io));
  if (runtime == NULL || runtime->MemoryIo.Context != runtime ||
      runtime->MemoryIo.AllocateContiguous == NULL ||
      runtime->MemoryIo.FreeContiguous == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  *Io = runtime->MemoryIo;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ BOOLEAN AdmissionMemoryRuntimeContextPublished(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  return runtime != NULL && runtime->PublicationReady &&
                 runtime->Published.Active != 0u &&
                 runtime->Published.Context == ADMISSION_MEMORY_UAT_CONTEXT &&
                 runtime->Published.PublishedTtbr0 != 0ULL &&
                 runtime->Published.PublishedTtbr1 != 0ULL
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeLocalView(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_MEMORY_VIEW *View) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  ADMISSION_PHYSICAL_ALLOCATION *allocation;
  ULONGLONG offset;
  if (View == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(View, sizeof(*View));
  if (runtime == NULL || runtime->LocalObject.AllocationHandle == NULL ||
      runtime->LocalObject.CpuAddress == NULL ||
      runtime->LocalObject.DeviceAddress == 0ULL ||
      runtime->LocalObject.GpuVirtualAddress != ADMISSION_LOCAL_GPU_VA ||
      !AppleAgxLocalReserveBytesValid(runtime->LocalObject.Length) ||
      Context->Memory.LocalAllocationBytes !=
          AppleAgxLocalReserveSegmentBytes(runtime->LocalObject.Length) ||
      runtime->LocalObject.AllocationCpuBase == NULL ||
      Context->Memory.BackendOffset !=
          Context->Memory.LocalAllocationBytes + ADMISSION_PRIVATE_BYTES ||
      Context->Memory.LocalAllocationBytes > Context->Memory.BackendOffset ||
      Context->Memory.PrivateOffset != Context->Memory.LocalAllocationBytes ||
      Context->Memory.PrivateBytes != Context->Memory.BackendOffset -
                                          Context->Memory.LocalAllocationBytes)
    return STATUS_INVALID_DEVICE_STATE;
  allocation = (ADMISSION_PHYSICAL_ALLOCATION *)
      runtime->LocalObject.AllocationHandle;
  if (allocation->Size < runtime->LocalObject.Length)
    return STATUS_INVALID_DEVICE_STATE;
  if (allocation->BorrowedFirmwareReserve) {
    if (!AppleAgxLocalReserveMatchesResource(
            &Context->LocalReserveReceipt, allocation->GuestIpaBase,
            allocation->Size) ||
        allocation->HostPhysicalBase != Context->LocalReserveReceipt.HostPa)
      return STATUS_INVALID_DEVICE_STATE;
  } else if (allocation->Adl == NULL ||
             !allocation->Adl->Flags.Contiguous) {
    return STATUS_INVALID_DEVICE_STATE;
  }
  if ((PUCHAR)runtime->LocalObject.CpuAddress <
      (PUCHAR)runtime->LocalObject.AllocationCpuBase)
    return STATUS_INVALID_ADDRESS;
  offset = (ULONGLONG)((PUCHAR)runtime->LocalObject.CpuAddress -
                       (PUCHAR)runtime->LocalObject.AllocationCpuBase);
  if (offset > allocation->Size ||
      runtime->LocalObject.Length > allocation->Size - offset ||
      allocation->GuestIpaBase > MAXULONGLONG - offset ||
      allocation->HostPhysicalBase > MAXULONGLONG - offset ||
      allocation->GuestIpaBase + offset >
          MAXULONGLONG - runtime->LocalObject.Length ||
      allocation->HostPhysicalBase + offset >
          MAXULONGLONG - runtime->LocalObject.Length)
    return STATUS_INTEGER_OVERFLOW;
  if (runtime->LocalObject.DeviceAddress !=
      allocation->HostPhysicalBase + offset)
    return STATUS_INVALID_ADDRESS;
  View->CpuAddress = runtime->LocalObject.CpuAddress;
  View->GuestIpaAddress = allocation->GuestIpaBase + offset;
  View->HostPhysicalAddress = runtime->LocalObject.DeviceAddress;
  View->GpuVirtualAddress = runtime->LocalObject.GpuVirtualAddress;
  View->Bytes = Context->Memory.LocalAllocationBytes;
  View->PoolBytes = 0; /* This CPU-local view is not a DCP registration. */
  return STATUS_SUCCESS;
}

/* CUR-1 v2: the driver-owned scan-out scratch at the top of the
 * DCP-registered range (render_memory.h).  *View describes the scratch
 * region; PoolOffset of scratch i is View->GpuVirtualAddress-relative
 * offset Offset + i * STEP inside the pool. */
_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeScanoutScratch(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_MEMORY_VIEW *View,
    ULONGLONG *PoolOffset) {
  ADMISSION_SCANOUT_MEMORY_VIEW local;
  ULONGLONG offset;
  NTSTATUS status;
  if (View == NULL || PoolOffset == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(View, sizeof(*View));
  *PoolOffset = 0ULL;
  status = AdmissionMemoryRuntimeScanoutView(Context, &local);
  if (!NT_SUCCESS(status))
    return status;
  offset = AdmissionMemoryVidMmLocalBytes(&Context->Memory);
  if (offset == 0ULL || (offset & (ADMISSION_SCANOUT_SCRATCH_STEP - 1ULL)) != 0ULL ||
      local.Bytes != Context->Memory.LocalAllocationBytes ||
      offset + ADMISSION_SCANOUT_SCRATCH_BYTES != local.Bytes)
    return STATUS_INVALID_DEVICE_STATE;
  View->CpuAddress = (PUCHAR)local.CpuAddress + offset;
  View->GuestIpaAddress = local.GuestIpaAddress + offset;
  View->HostPhysicalAddress = local.HostPhysicalAddress + offset;
  View->GpuVirtualAddress = local.GpuVirtualAddress + offset;
  View->Bytes = ADMISSION_SCANOUT_SCRATCH_BYTES;
  View->PoolBytes = local.PoolBytes;
  *PoolOffset = offset;
  return STATUS_SUCCESS;
}

/* CUR-1 v2: pool = VidMm segment 2 + the scan-out scratch, the scratch is
 * two 64 KiB steps, and the smallest segment keeps room for VidMm. */
C_ASSERT(ADMISSION_SCANOUT_SCRATCH_BYTES == 2ULL * ADMISSION_SCANOUT_SCRATCH_STEP);
C_ASSERT(ADMISSION_SCANOUT_SCRATCH_STEP >= ADMISSION_MPO_SCRATCH_BYTES);
C_ASSERT(APPLE_AGX_LOCAL_RESERVE_MIN_SEGMENT_BYTES > ADMISSION_SCANOUT_SCRATCH_BYTES);

/* EXP953: VidMm may place a primary anywhere in the local allocation range;
 * the DCP-registered scanout pool must cover exactly that range (M2-f2c: the
 * receipt-sized segment 2, at most the J313 maximum). */
C_ASSERT(APPLE_AGX_SCANOUT_J313_POOL_MAX_SIZE ==
         APPLE_AGX_LOCAL_RESERVE_MAX_BYTES - ADMISSION_PRIVATE_BYTES -
             ADMISSION_BACKEND_BYTES);

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeScanoutView(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_MEMORY_VIEW *View) {
  NTSTATUS status = AdmissionMemoryRuntimeLocalView(Context, View);
  if (!NT_SUCCESS(status)) return status;
  if (View->Bytes < APPLE_AGX_SCANOUT_J313_SURFACE_SIZE ||
      View->Bytes > APPLE_AGX_SCANOUT_J313_POOL_MAX_SIZE ||
      (View->Bytes & (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) != 0ULL) {
    RtlZeroMemory(View, sizeof(*View));
    return STATUS_INVALID_DEVICE_STATE;
  }
  /* R143 admission registers W=0 only. A high primary must fail before MMIO;
   * relocation needs a separately proven quiesce/re-register lifecycle. */
  View->PoolBytes = View->Bytes;
  return STATUS_SUCCESS;
}

static ULONGLONG AdmissionMemoryReadU64(
    _In_reads_(8) volatile const unsigned char *Address) {
  ULONGLONG value = 0ULL;
  ULONG index;
  for (index = 0u; index < 8u; ++index)
    value |= (ULONGLONG)Address[index] << (index * 8u);
  return value;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeQualify(
    ADMISSION_CONTEXT *Context,
    ADMISSION_MEMORY_QUALIFICATION *Qualification) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  ADMISSION_PHYSICAL_ALLOCATION *allocation;
  APPLE_AGX_UAT_MAPPING *mapping;
  volatile const unsigned char *pairBase;
  ULONGLONG firstPhysical = 0ULL;
  ULONGLONG lastPhysical = 0ULL;
  ULONGLONG firstDescriptor = 0ULL;
  ULONGLONG lastDescriptor = 0ULL;
  ULONGLONG offset;

  if (Qualification == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(Qualification, sizeof(*Qualification));
  Qualification->Version = ADMISSION_MEMORY_QUALIFICATION_VERSION;
  Qualification->Size = sizeof(*Qualification);
  Qualification->QualificationStatus = STATUS_DEVICE_NOT_READY;
  Qualification->CleanupStatus = STATUS_PENDING;
  if (runtime == NULL || runtime->LocalObject.AllocationHandle == NULL ||
      runtime->Residency.Inventory.MappingCount != 1u ||
      runtime->Publication.MappedBase == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  allocation = (ADMISSION_PHYSICAL_ALLOCATION *)
      runtime->LocalObject.AllocationHandle;
  mapping = &runtime->Residency.Inventory.Mappings[0];
  if ((PUCHAR)runtime->LocalObject.CpuAddress <
      (PUCHAR)runtime->LocalObject.AllocationCpuBase)
    return STATUS_INVALID_ADDRESS;
  offset = (ULONGLONG)((PUCHAR)runtime->LocalObject.CpuAddress -
                       (PUCHAR)runtime->LocalObject.AllocationCpuBase);

  Qualification->HvcReturnStatus =
      runtime->PhysicalOwner.LastHvcReturnStatus;
  Qualification->HvcPayloadStatus =
      runtime->PhysicalOwner.LastHvcPayloadStatus;
  Qualification->HvcInvocationCount =
      runtime->PhysicalOwner.HvcInvocationCount;
  Qualification->TranslatedPageCount =
      runtime->PhysicalOwner.TranslatedPageCount;
  Qualification->Context = runtime->Residency.Context;
  Qualification->UatPageCount = runtime->Residency.Inventory.PageCount;
  Qualification->UatMappingCount =
      runtime->Residency.Inventory.MappingCount;
  Qualification->StartStage = (ULONG)InterlockedCompareExchange(
      &Context->MemoryStartStage, 0, 0);
  Qualification->GuestIpaBase = allocation->GuestIpaBase + offset;
  Qualification->HostPhysicalBase = runtime->LocalObject.DeviceAddress;
  Qualification->LocalGpuVa = runtime->LocalObject.GpuVirtualAddress;
  Qualification->LocalBytes = runtime->LocalObject.Length;
  Qualification->Ttbr0 = runtime->Published.PublishedTtbr0;
  Qualification->Ttbr1 = runtime->Published.PublishedTtbr1;

  if (Qualification->HvcReturnStatus != HV_GUEST_IPA_PA_STATUS_SUCCESS ||
      Qualification->HvcPayloadStatus != HV_GUEST_IPA_PA_STATUS_SUCCESS ||
      Qualification->HvcInvocationCount == 0u ||
      Qualification->TranslatedPageCount == 0u ||
      Qualification->StartStage != AdmissionMemoryStartComplete ||
      Qualification->Context != ADMISSION_MEMORY_UAT_CONTEXT ||
      Qualification->GuestIpaBase == 0ULL ||
      Qualification->HostPhysicalBase == 0ULL ||
      Qualification->HostPhysicalBase >= ADMISSION_HVC_PHYSICAL_LIMIT ||
      Qualification->LocalGpuVa != ADMISSION_LOCAL_GPU_VA ||
      Qualification->LocalBytes != runtime->LocalObject.Length ||
      mapping->Context != ADMISSION_MEMORY_UAT_CONTEXT ||
      mapping->VirtualAddress != ADMISSION_LOCAL_GPU_VA ||
      mapping->PhysicalAddress != runtime->LocalObject.DeviceAddress ||
      mapping->Length != runtime->LocalObject.Length ||
      mapping->PhysicalStride != APPLE_AGX_UAT_PAGE_SIZE_16K ||
      runtime->Published.Context != ADMISSION_MEMORY_UAT_CONTEXT)
    return STATUS_DEVICE_HARDWARE_ERROR;

  pairBase = runtime->Publication.MappedBase +
             (ULONGLONG)ADMISSION_MEMORY_UAT_CONTEXT * 16ULL;
  KeMemoryBarrier();
  if (AdmissionMemoryReadU64(pairBase) != Qualification->Ttbr0 ||
      AdmissionMemoryReadU64(pairBase + 8u) != Qualification->Ttbr1)
    return STATUS_DEVICE_HARDWARE_ERROR;
  if (AppleAgxUatResolvePage(
          ADMISSION_MEMORY_UAT_CONTEXT, &runtime->Residency.Roots,
          ADMISSION_LOCAL_GPU_VA, &runtime->Residency.Inventory,
          &firstPhysical, &firstDescriptor) != AppleAgxUatResultOk ||
      AppleAgxUatResolvePage(
          ADMISSION_MEMORY_UAT_CONTEXT, &runtime->Residency.Roots,
          ADMISSION_LOCAL_GPU_VA + runtime->LocalObject.Length -
              APPLE_AGX_UAT_PAGE_SIZE_16K,
          &runtime->Residency.Inventory, &lastPhysical,
          &lastDescriptor) != AppleAgxUatResultOk ||
      firstPhysical != runtime->LocalObject.DeviceAddress ||
      lastPhysical != runtime->LocalObject.DeviceAddress +
                          runtime->LocalObject.Length -
                          APPLE_AGX_UAT_PAGE_SIZE_16K)
    return STATUS_DEVICE_HARDWARE_ERROR;
  Qualification->FirstResolvedPhysical = firstPhysical;
  Qualification->LastResolvedPhysical = lastPhysical;
  Qualification->FirstLeafDescriptor = firstDescriptor;
  Qualification->LastLeafDescriptor = lastDescriptor;
  Qualification->QualificationStatus = STATUS_SUCCESS;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeMapAperture(
    ADMISSION_CONTEXT *Context, ULONGLONG ApertureByteOffset, PMDL Mdl,
    SIZE_T MdlPageOffset, UINT PageCount) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  PPFN_NUMBER pfns;
  SIZE_T mdlPages;
  ULONGLONG *pages;
  SIZE_T bytes;
  UINT index;
  APPLE_AGX_SOFTWARE_APERTURE_RESULT result;
  NTSTATUS status = STATUS_SUCCESS;

  if (runtime == NULL || Mdl == NULL || PageCount == 0u ||
      PageCount > Context->Memory.Aperture.PageCount ||
      (SIZE_T)PageCount > MAXSIZE_T / sizeof(*pages))
    return STATUS_INVALID_PARAMETER;
  mdlPages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(
      MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
  if (MdlPageOffset > mdlPages || PageCount > mdlPages - MdlPageOffset)
    return STATUS_INVALID_PARAMETER;
  pfns = MmGetMdlPfnArray(Mdl);
  if (pfns == NULL)
    return STATUS_INVALID_PARAMETER;
  bytes = (SIZE_T)PageCount * sizeof(*pages);
  pages = ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes,
                          ADMISSION_MEMORY_RUNTIME_TAG);
  if (pages == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  for (index = 0u; index < PageCount; ++index) {
    PFN_NUMBER pfn = pfns[MdlPageOffset + index];
    if ((ULONGLONG)pfn > (MAXULONGLONG >> PAGE_SHIFT)) {
      status = STATUS_INTEGER_OVERFLOW;
      goto Done;
    }
    pages[index] = (ULONGLONG)pfn << PAGE_SHIFT;
  }
  ExAcquireFastMutex(&runtime->PagingLock);
  result = AdmissionMemoryMapAperturePages(
      &Context->Memory, ApertureByteOffset, pages, PageCount);
  ExReleaseFastMutex(&runtime->PagingLock);
  if (result != AppleAgxSoftwareApertureOk)
    status = result == AppleAgxSoftwareApertureMisaligned
                 ? STATUS_DATATYPE_MISALIGNMENT
                 : result == AppleAgxSoftwareApertureOutOfRange
                       ? STATUS_INVALID_ADDRESS
                       : STATUS_INVALID_PARAMETER;
Done:
  RtlSecureZeroMemory(pages, bytes);
  ExFreePoolWithTag(pages, ADMISSION_MEMORY_RUNTIME_TAG);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeUnmapAperture(
    ADMISSION_CONTEXT *Context, ULONGLONG ApertureByteOffset,
    UINT PageCount, ULONGLONG DummyPage) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  APPLE_AGX_SOFTWARE_APERTURE_RESULT result;
  if (runtime == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  ExAcquireFastMutex(&runtime->PagingLock);
  result = AdmissionMemoryUnmapAperturePages(
      &Context->Memory, ApertureByteOffset, PageCount, DummyPage);
  ExReleaseFastMutex(&runtime->PagingLock);
  if (result == AppleAgxSoftwareApertureOk ||
      result == AppleAgxSoftwareApertureDummy)
    return STATUS_SUCCESS;
  return result == AppleAgxSoftwareApertureMisaligned
             ? STATUS_DATATYPE_MISALIGNMENT
             : result == AppleAgxSoftwareApertureOutOfRange
                   ? STATUS_INVALID_ADDRESS
                   : STATUS_INVALID_PARAMETER;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeExecutePaging(
    ADMISSION_CONTEXT *Context, const ADMISSION_PAGING_RECORD *Record) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  PMDL mdl;
  PVOID systemBase = NULL;
  ULONGLONG systemBytes = 0ULL;
  BOOLEAN createdMapping = FALSE;
  APPLE_AGX_PHYSICAL_PAGING_RESULT result;
  if (runtime == NULL || Record == NULL ||
      Record->Header.Magic != ADMISSION_PAGING_MAGIC ||
      Record->Header.Version != ADMISSION_PAGING_VERSION ||
      Record->Header.RecordBytes != sizeof(*Record) ||
      Record->Header.Reserved != 0u)
    return STATUS_INVALID_PARAMETER;
  mdl = (PMDL)Record->SystemMdl;
  if (mdl != NULL) {
    createdMapping =
        (mdl->MdlFlags &
         (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) == 0;
    systemBase = MmGetSystemAddressForMdlSafe(
        mdl, NormalPagePriority | MdlMappingNoExecute);
    if (systemBase == NULL)
      return STATUS_INSUFFICIENT_RESOURCES;
    systemBytes = MmGetMdlByteCount(mdl);
  }
  ExAcquireFastMutex(&runtime->PagingLock);
  if (Record->Plan.MemorySegmentId == ADMISSION_MEMORY_POOL_SEGMENT) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    /* M2-f2: pool offsets are relative to the pool's own CPU view. */
    ADMISSION_SCANOUT_MEMORY_VIEW pool;
    result = AdmissionMemoryPoolView(Context, &pool)
        ? AppleAgxPhysicalPagingExecute(
              &Record->Plan, (unsigned char *)pool.CpuAddress, pool.Bytes,
              (unsigned char *)systemBase, systemBytes)
        : AppleAgxPhysicalPagingUnsupportedEndpoint;
#else
    result = AppleAgxPhysicalPagingUnsupportedEndpoint;
#endif
  } else {
    result = AppleAgxPhysicalPagingExecute(
        &Record->Plan, (unsigned char *)runtime->LocalObject.CpuAddress,
        runtime->LocalObject.Length, (unsigned char *)systemBase, systemBytes);
  }
  KeMemoryBarrier();
  ExReleaseFastMutex(&runtime->PagingLock);
  if (createdMapping && systemBase != NULL)
    MmUnmapLockedPages(systemBase, mdl);
  if (result == AppleAgxPhysicalPagingOk)
    return STATUS_SUCCESS;
  if (result == AppleAgxPhysicalPagingOutOfRange)
    return STATUS_INVALID_ADDRESS;
  if (result == AppleAgxPhysicalPagingUnsupportedEndpoint)
    return STATUS_NOT_SUPPORTED;
  return STATUS_INVALID_PARAMETER;
}

typedef struct _ADMISSION_PRESENT_MEMORY_IO {
  ADMISSION_CONTEXT *Adapter;
  ADMISSION_LOCAL_MEMORY_VIEW Source, Destination;
  ULONGLONG ApertureOffset, SourceBytes;
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
  ULONGLONG FirstSourceGuestIpa;
#endif
  UINT SourceSegment;
  NTSTATUS Status;
} ADMISSION_PRESENT_MEMORY_IO;

static int AdmissionPresentReadMemory(void *Opaque, unsigned long long Offset,
    void *Bytes, unsigned int ByteCount) {
  ADMISSION_PRESENT_MEMORY_IO *io = Opaque;
  ULONGLONG physical, position;
  SIZE_T copied;
  UINT chunk;
  MM_COPY_ADDRESS source;
  if (Offset > io->SourceBytes || ByteCount > io->SourceBytes - Offset)
    return 0;
  if (io->SourceSegment == 2u) {
    RtlCopyMemory(Bytes, (PUCHAR)io->Source.CpuAddress + Offset, ByteCount);
    return 1;
  }
  while (ByteCount != 0u) {
    position = io->ApertureOffset + Offset;
    if (AppleAgxSoftwareApertureResolve(&io->Adapter->Memory.Aperture,
            position, &physical) != AppleAgxSoftwareApertureOk) {
      io->Status = STATUS_INVALID_ADDRESS;
      return 0;
    }
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
    if (io->FirstSourceGuestIpa == 0ULL)
      io->FirstSourceGuestIpa = physical;
#endif
    chunk = (UINT)PAGE_SIZE - (UINT)(position & (PAGE_SIZE - 1ULL));
    if (chunk > ByteCount)
      chunk = ByteCount;
    source.PhysicalAddress.QuadPart = (LONGLONG)physical;
    copied = 0;
    io->Status = MmCopyMemory(Bytes, source, chunk, MM_COPY_MEMORY_PHYSICAL, &copied);
    if (!NT_SUCCESS(io->Status) || copied != chunk) {
      if (NT_SUCCESS(io->Status))
        io->Status = STATUS_PARTIAL_COPY;
      return 0;
    }
    Offset += chunk;
    Bytes = (PUCHAR)Bytes + chunk;
    ByteCount -= chunk;
  }
  return 1;
}

static int AdmissionPresentWriteMemory(void *Opaque, unsigned long long Offset,
    void *Bytes, unsigned int ByteCount) {
  ADMISSION_PRESENT_MEMORY_IO *io = Opaque;
  if (Offset > io->Destination.Bytes || ByteCount > io->Destination.Bytes - Offset)
    return 0;
  RtlCopyMemory((PUCHAR)io->Destination.CpuAddress + Offset, Bytes, ByteCount);
  return 1;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeExecutePresent(
    ADMISSION_CONTEXT *Context, const VOID *Command, UINT Bytes,
    ULONGLONG *BytesCopied) {
  ADMISSION_MEMORY_RUNTIME *runtime = AdmissionMemoryGetRuntime(Context);
  ADMISSION_PRESENT_BLT_COMMAND command;
  ADMISSION_PRESENT_MEMORY_IO io;
  ULONGLONG sourceAddress, destinationAddress, sourceBacking, destinationBacking;
  UINT destinationSegment, scratchBytes;
  PVOID scratch;
  NTSTATUS status;
  int completed;
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
  ADMISSION_BLT_EXECUTION probe;
  ADMISSION_SCANOUT_MEMORY_VIEW scanout;
#endif
  if (runtime == NULL || BytesCopied == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !AdmissionPresentBltValidate(Command, Bytes, 1, &command) ||
      !AdmissionPresentBltScratchBytes(&command, &scratchBytes))
    return STATUS_INVALID_PARAMETER;
  *BytesCopied = 0;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (command.Version == ADMISSION_PRESENT_BLT_GPUVA_VERSION)
    return AdmissionGpuvaG3ExecutePresentVirtual(Context,
        Context->PresentCopyContext, Command, Bytes, BytesCopied);
#endif
  RtlZeroMemory(&io, sizeof(io));
  io.Adapter = Context;
  io.Status = STATUS_SUCCESS;
  io.SourceBytes = command.SourceDescription.Size;
  if (!AdmissionPresentLocationDecode(command.SourceLocation, &io.SourceSegment, &sourceAddress) ||
      !AdmissionPresentLocationDecode(command.DestinationLocation, &destinationSegment, &destinationAddress) ||
      destinationSegment != 2u ||
      !AdmissionAllocationAlign64K(command.SourceDescription.Size, &sourceBacking) ||
      !AdmissionAllocationAlign64K(command.DestinationDescription.Size, &destinationBacking))
    return STATUS_INVALID_ADDRESS;
  status = AdmissionMemoryRuntimeResolveLocal(Context, destinationAddress,
      destinationBacking, 0ULL, &io.Destination);
  if (!NT_SUCCESS(status))
    return status;
  io.Destination.Bytes = command.DestinationDescription.Size;
  if (io.SourceSegment == 2u) {
    status = AdmissionMemoryRuntimeResolveLocal(Context, sourceAddress,
        sourceBacking, 0ULL, &io.Source);
    if (!NT_SUCCESS(status))
      return status;
  } else {
    if (sourceAddress < Context->Memory.Topology.Aperture.Base)
      return STATUS_INVALID_ADDRESS;
    io.ApertureOffset = sourceAddress - Context->Memory.Topology.Aperture.Base;
    if (io.ApertureOffset > Context->Memory.Topology.Aperture.Size ||
        io.SourceBytes > Context->Memory.Topology.Aperture.Size - io.ApertureOffset)
      return STATUS_INVALID_ADDRESS;
  }
  scratch = ExAllocatePool2(POOL_FLAG_NON_PAGED, scratchBytes, ADMISSION_MEMORY_RUNTIME_TAG);
  if (scratch == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  /* Map/unmap and the actual aperture reads share this existing owner lock.
   * Windows PFNs are IPAs, not the host PA used by AGX/UAT. */
  ExAcquireFastMutex(&runtime->PagingLock);
  completed = AdmissionPresentBltExecute(Command, Bytes,
      AdmissionPresentReadMemory, AdmissionPresentWriteMemory, &io,
      scratch, scratchBytes, BytesCopied);
  KeMemoryBarrier();
  ExReleaseFastMutex(&runtime->PagingLock);
  ExFreePoolWithTag(scratch, ADMISSION_MEMORY_RUNTIME_TAG);
  status = completed ? STATUS_SUCCESS :
      NT_SUCCESS(io.Status) ? STATUS_INVALID_PARAMETER : io.Status;
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
  RtlZeroMemory(&probe, sizeof(probe));
  probe.Status = (ULONG)status;
  probe.SourceSegment = io.SourceSegment;
  probe.DestinationSegment = destinationSegment;
  probe.SourceAddress = sourceAddress;
  probe.DestinationAddress = destinationAddress;
  probe.BytesCopied = *BytesCopied;
  probe.DestinationCpuAddress = (ULONGLONG)(ULONG_PTR)io.Destination.CpuAddress;
  probe.DestinationHostPa = io.Destination.HostPhysicalAddress;
  probe.DestinationLocalGpuVa = io.Destination.GpuVirtualAddress;
  if (io.SourceSegment == 2u) {
    probe.SourceCpuAddress = (ULONGLONG)(ULONG_PTR)io.Source.CpuAddress;
    probe.SourceHostPa = io.Source.HostPhysicalAddress;
    probe.SourceLocalGpuVa = io.Source.GpuVirtualAddress;
  } else {
    /* Software aperture resolves Windows physical addresses (guest IPAs).
     * Their host PAs are not known to this CPU copy path. */
    probe.SourceGuestIpa = io.FirstSourceGuestIpa;
  }
  if (NT_SUCCESS(AdmissionMemoryRuntimeLocalView(Context, &scanout))) {
    if (destinationAddress >= Context->Memory.Topology.Local.Base)
      probe.DestinationGuestIpa = scanout.GuestIpaAddress +
          destinationAddress - Context->Memory.Topology.Local.Base;
    if (io.SourceSegment == 2u &&
        sourceAddress >= Context->Memory.Topology.Local.Base)
      probe.SourceGuestIpa = scanout.GuestIpaAddress +
          sourceAddress - Context->Memory.Topology.Local.Base;
  }
  /* This CPU copy has a memory barrier but no explicit clean to PoC. */
  probe.CacheCleanPerformed = 0u;
  AdmissionBltProbeRecordWindows(Context, &probe);
#endif
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionMemoryRuntimeStop(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_MEMORY_RUNTIME *runtime;
  NTSTATUS status;
  LONG before;
  if (Context == NULL)
    return STATUS_INVALID_PARAMETER;
  runtime = (ADMISSION_MEMORY_RUNTIME *)Context->MemoryRuntime;
  if (runtime == NULL)
    return STATUS_SUCCESS;
  before = runtime->PhysicalOwner.AllocationCount;
  status = AdmissionMemoryRuntimeDestroy(runtime);
  if (!NT_SUCCESS(status)) {
    AdmissionRecordMemoryStop(
        Context, status, before, runtime->PhysicalOwner.AllocationCount);
    return status;
  }
  AdmissionRecordMemoryStop(Context, STATUS_SUCCESS, before, 0);
  ExFreePoolWithTag(runtime, ADMISSION_MEMORY_RUNTIME_TAG);
  Context->MemoryRuntime = NULL;
  Context->ApertureEntries = NULL;
  RtlZeroMemory(&Context->Memory, sizeof(Context->Memory));
  return STATUS_SUCCESS;
}
