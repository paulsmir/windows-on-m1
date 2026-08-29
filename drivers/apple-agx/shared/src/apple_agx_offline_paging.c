#include "apple_agx_offline_paging.h"

#define APPLE_AGX_OFFLINE_U64_MAX (~(APPLE_AGX_U64)0ULL)

static APPLE_AGX_BOOL AppleAgxOfflineAligned(APPLE_AGX_U64 value,
                                             APPLE_AGX_U64 alignment) {
  return (value & (alignment - 1ULL)) == 0ULL ? APPLE_AGX_TRUE
                                               : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxOfflineRange(APPLE_AGX_U64 base,
                                           APPLE_AGX_U64 bytes,
                                           APPLE_AGX_U64 address,
                                           APPLE_AGX_U64 length) {
  return bytes != 0ULL && length != 0ULL && address >= base &&
                 address - base <= bytes && length <= bytes - (address - base)
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxOfflineIoValid(
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io) {
  return memory_io != (const APPLE_AGX_OFFLINE_MEMORY_IO *)0 &&
                 memory_io->Resolve != 0 && memory_io->Map != 0 &&
                 memory_io->Flush != 0
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxOfflineAllocationHasLocalExtent(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    const APPLE_AGX_OFFLINE_ALLOCATION *allocation) {
  return topology != 0 && allocation != 0 && allocation->Bytes != 0ULL &&
                 AppleAgxOfflineRange(topology->LocalBase,
                                      topology->LocalBytes,
                                      allocation->LocalAddress,
                                      allocation->Bytes)
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineLocalAddress(
    const APPLE_AGX_OFFLINE_ALLOCATION *allocation,
    APPLE_AGX_U64 offset, APPLE_AGX_U64 bytes, APPLE_AGX_U64 *address) {
  if (allocation == 0 || address == 0 || bytes == 0ULL ||
      offset > allocation->Bytes || bytes > allocation->Bytes - offset)
    return AppleAgxOfflinePagingOutOfRange;
  if (allocation->LocalAddress > APPLE_AGX_OFFLINE_U64_MAX - offset)
    return AppleAgxOfflinePagingOutOfRange;
  *address = allocation->LocalAddress + offset;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTopologyValidate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology) {
  if (topology == 0 || topology->ApertureBytes == 0ULL ||
      topology->LocalBytes == 0ULL)
    return AppleAgxOfflinePagingInvalidArgument;
  if (!AppleAgxOfflineAligned(topology->ApertureBase,
                              APPLE_AGX_OFFLINE_APERTURE_PAGE_SIZE) ||
      !AppleAgxOfflineAligned(topology->ApertureBytes,
                              APPLE_AGX_OFFLINE_APERTURE_PAGE_SIZE) ||
      !AppleAgxOfflineAligned(topology->LocalBase,
                              APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE) ||
      !AppleAgxOfflineAligned(topology->LocalBytes,
                              APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE) ||
      !AppleAgxOfflineAligned(topology->LocalGpuVaBase,
                              APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE))
    return AppleAgxOfflinePagingAlignment;
  if (topology->ApertureBase >
          APPLE_AGX_OFFLINE_U64_MAX - topology->ApertureBytes ||
      topology->LocalBase > APPLE_AGX_OFFLINE_U64_MAX - topology->LocalBytes ||
      topology->LocalGpuVaBase >
          APPLE_AGX_OFFLINE_U64_MAX - topology->LocalBytes)
    return AppleAgxOfflinePagingOutOfRange;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineAllocationCreate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology, APPLE_AGX_U64 local_address,
    APPLE_AGX_U64 bytes, APPLE_AGX_OFFLINE_ALLOCATION *allocation) {
  if (allocation == 0)
    return AppleAgxOfflinePagingInvalidArgument;
  allocation->LocalAddress = 0ULL;
  allocation->Bytes = 0ULL;
  allocation->GpuVirtualAddress = 0ULL;
  allocation->SubmittedFence = 0ULL;
  allocation->ContextId = 0u;
  allocation->ContentValid = APPLE_AGX_FALSE;
  allocation->State = AppleAgxOfflineAllocationEmpty;
  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk)
    return AppleAgxOfflinePagingInvalidArgument;
  if (bytes == 0ULL ||
      !AppleAgxOfflineAligned(local_address,
                              APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE) ||
      !AppleAgxOfflineAligned(bytes, APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE))
    return AppleAgxOfflinePagingAlignment;
  if (!AppleAgxOfflineRange(topology->LocalBase, topology->LocalBytes,
                            local_address, bytes))
    return AppleAgxOfflinePagingOutOfRange;
  allocation->LocalAddress = local_address;
  allocation->Bytes = bytes;
  allocation->State = AppleAgxOfflineAllocationLocal;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTransfer(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation,
    APPLE_AGX_OFFLINE_TRANSFER_DIRECTION direction,
    APPLE_AGX_U64 aperture_offset, APPLE_AGX_U64 allocation_offset,
    APPLE_AGX_U64 bytes) {
  APPLE_AGX_U64 aperture_address;
  APPLE_AGX_U64 local_address;
  unsigned char *aperture;
  unsigned char *local;
  APPLE_AGX_U64 index;

  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk ||
      !AppleAgxOfflineIoValid(memory_io) || !AppleAgxOfflineAllocationHasLocalExtent(topology, allocation) ||
      allocation->State == AppleAgxOfflineAllocationInFlight || bytes == 0ULL ||
      aperture_offset > topology->ApertureBytes ||
      bytes > topology->ApertureBytes - aperture_offset)
    return AppleAgxOfflinePagingInvalidArgument;
  if (direction != AppleAgxOfflineTransferApertureToLocal &&
      direction != AppleAgxOfflineTransferLocalToAperture)
    return AppleAgxOfflinePagingInvalidArgument;
  if (AppleAgxOfflineLocalAddress(allocation, allocation_offset, bytes,
                                  &local_address) != AppleAgxOfflinePagingOk)
    return AppleAgxOfflinePagingOutOfRange;
  aperture_address = topology->ApertureBase + aperture_offset;
  if (!memory_io->Resolve(memory_io->Context,
                          APPLE_AGX_OFFLINE_APERTURE_SEGMENT_ID,
                          aperture_address, bytes, &aperture) ||
      !memory_io->Resolve(memory_io->Context,
                          APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID, local_address,
                          bytes, &local))
    return AppleAgxOfflinePagingMemoryIo;
  if (direction == AppleAgxOfflineTransferLocalToAperture &&
      !memory_io->Flush(memory_io->Context,
                        APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID, local_address,
                        bytes, AppleAgxOfflineCacheDeviceToHost))
    return AppleAgxOfflinePagingMemoryIo;
  for (index = 0ULL; index < bytes; ++index) {
    if (direction == AppleAgxOfflineTransferApertureToLocal)
      local[index] = aperture[index];
    else
      aperture[index] = local[index];
  }
  if (direction == AppleAgxOfflineTransferApertureToLocal &&
      !memory_io->Flush(memory_io->Context,
                        APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID, local_address,
                        bytes, AppleAgxOfflineCacheHostToDevice))
    return AppleAgxOfflinePagingMemoryIo;
  allocation->ContentValid = APPLE_AGX_TRUE;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineFill(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation, APPLE_AGX_U32 pattern) {
  unsigned char *local;
  APPLE_AGX_U64 index;

  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk ||
      !AppleAgxOfflineIoValid(memory_io) || !AppleAgxOfflineAllocationHasLocalExtent(topology, allocation) ||
      allocation->State == AppleAgxOfflineAllocationInFlight)
    return AppleAgxOfflinePagingInvalidArgument;
  if (!memory_io->Resolve(memory_io->Context,
                          APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID,
                          allocation->LocalAddress, allocation->Bytes,
                          &local))
    return AppleAgxOfflinePagingMemoryIo;
  for (index = 0ULL; index < allocation->Bytes; ++index)
    local[index] = (unsigned char)(pattern >> ((index & 3ULL) * 8ULL));
  if (!memory_io->Flush(memory_io->Context,
                        APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID,
                        allocation->LocalAddress, allocation->Bytes,
                        AppleAgxOfflineCacheHostToDevice))
    return AppleAgxOfflinePagingMemoryIo;
  allocation->ContentValid = APPLE_AGX_TRUE;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineDiscard(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation) {
  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk ||
      !AppleAgxOfflineAllocationHasLocalExtent(topology, allocation))
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State == AppleAgxOfflineAllocationInFlight)
    return AppleAgxOfflinePagingBusy;
  if (allocation->State != AppleAgxOfflineAllocationLocal &&
      allocation->State != AppleAgxOfflineAllocationResident)
    return AppleAgxOfflinePagingNotResident;
  allocation->ContentValid = APPLE_AGX_FALSE;
  allocation->GpuVirtualAddress = 0ULL;
  allocation->SubmittedFence = 0ULL;
  allocation->ContextId = 0u;
  allocation->State = AppleAgxOfflineAllocationDiscarded;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineMakeResident(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation, APPLE_AGX_U32 context_id) {
  APPLE_AGX_U64 offset;
  APPLE_AGX_U64 gpu_va;

  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk ||
      !AppleAgxOfflineIoValid(memory_io) || !AppleAgxOfflineAllocationHasLocalExtent(topology, allocation) ||
      context_id == 0u)
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State != AppleAgxOfflineAllocationLocal ||
      allocation->ContentValid == APPLE_AGX_FALSE)
    return AppleAgxOfflinePagingNotResident;
  offset = allocation->LocalAddress - topology->LocalBase;
  if (topology->LocalGpuVaBase > APPLE_AGX_OFFLINE_U64_MAX - offset)
    return AppleAgxOfflinePagingOutOfRange;
  gpu_va = topology->LocalGpuVaBase + offset;
  if (!memory_io->Map(memory_io->Context, context_id, gpu_va,
                      allocation->LocalAddress, allocation->Bytes))
    return AppleAgxOfflinePagingMemoryIo;
  allocation->ContextId = context_id;
  allocation->GpuVirtualAddress = gpu_va;
  allocation->State = AppleAgxOfflineAllocationResident;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTranslate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *topology,
    const APPLE_AGX_OFFLINE_ALLOCATION *allocation,
    APPLE_AGX_U64 allocation_offset, APPLE_AGX_U64 *gpu_virtual_address) {
  if (gpu_virtual_address == 0)
    return AppleAgxOfflinePagingInvalidArgument;
  *gpu_virtual_address = 0ULL;
  if (AppleAgxOfflineTopologyValidate(topology) != AppleAgxOfflinePagingOk ||
      !AppleAgxOfflineAllocationHasLocalExtent(topology, allocation))
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State != AppleAgxOfflineAllocationResident &&
      allocation->State != AppleAgxOfflineAllocationInFlight)
    return AppleAgxOfflinePagingNotResident;
  if (allocation_offset >= allocation->Bytes ||
      allocation->GpuVirtualAddress >
          APPLE_AGX_OFFLINE_U64_MAX - allocation_offset)
    return AppleAgxOfflinePagingOutOfRange;
  *gpu_virtual_address = allocation->GpuVirtualAddress + allocation_offset;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflinePatch64(
    const APPLE_AGX_OFFLINE_ALLOCATION *allocation,
    APPLE_AGX_U64 gpu_virtual_address, APPLE_AGX_U64 *patch_location) {
  if (allocation == 0 || patch_location == 0)
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State != AppleAgxOfflineAllocationResident ||
      allocation->GpuVirtualAddress == 0ULL ||
      gpu_virtual_address < allocation->GpuVirtualAddress ||
      gpu_virtual_address - allocation->GpuVirtualAddress >= allocation->Bytes)
    return AppleAgxOfflinePagingNotResident;
  *patch_location = gpu_virtual_address;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineSubmit(
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation, APPLE_AGX_U64 fence) {
  if (!AppleAgxOfflineIoValid(memory_io) || allocation == 0 || fence == 0ULL)
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State != AppleAgxOfflineAllocationResident)
    return AppleAgxOfflinePagingNotResident;
  if (!memory_io->Flush(memory_io->Context,
                        APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID,
                        allocation->LocalAddress, allocation->Bytes,
                        AppleAgxOfflineCacheHostToDevice))
    return AppleAgxOfflinePagingMemoryIo;
  allocation->SubmittedFence = fence;
  allocation->State = AppleAgxOfflineAllocationInFlight;
  return AppleAgxOfflinePagingOk;
}

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineComplete(
    const APPLE_AGX_OFFLINE_MEMORY_IO *memory_io,
    APPLE_AGX_OFFLINE_ALLOCATION *allocation, APPLE_AGX_U64 fence,
    APPLE_AGX_BOOL succeeded) {
  if (!AppleAgxOfflineIoValid(memory_io) || allocation == 0 || fence == 0ULL)
    return AppleAgxOfflinePagingInvalidArgument;
  if (allocation->State != AppleAgxOfflineAllocationInFlight)
    return AppleAgxOfflinePagingBusy;
  if (fence != allocation->SubmittedFence)
    return AppleAgxOfflinePagingStaleFence;
  allocation->SubmittedFence = 0ULL;
  allocation->State = AppleAgxOfflineAllocationResident;
  if (succeeded == APPLE_AGX_FALSE)
    return AppleAgxOfflinePagingSubmissionFault;
  if (!memory_io->Flush(memory_io->Context,
                        APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID,
                        allocation->LocalAddress, allocation->Bytes,
                        AppleAgxOfflineCacheDeviceToHost))
    return AppleAgxOfflinePagingMemoryIo;
  return AppleAgxOfflinePagingOk;
}
