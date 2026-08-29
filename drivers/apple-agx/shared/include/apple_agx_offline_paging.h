#ifndef APPLE_AGX_OFFLINE_PAGING_H
#define APPLE_AGX_OFFLINE_PAGING_H

#include "apple_agx_state.h"

/* Segment 1 is the WDDM 4-KiB software aperture; Segment 2 is local AGX RAM. */
#define APPLE_AGX_OFFLINE_APERTURE_SEGMENT_ID 1u
#define APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID 2u
#define APPLE_AGX_OFFLINE_APERTURE_PAGE_SIZE 0x1000ULL
#define APPLE_AGX_OFFLINE_LOCAL_PAGE_SIZE 0x10000ULL

typedef enum _APPLE_AGX_OFFLINE_PAGING_RESULT {
  AppleAgxOfflinePagingOk = 0,
  AppleAgxOfflinePagingInvalidArgument,
  AppleAgxOfflinePagingAlignment,
  AppleAgxOfflinePagingOutOfRange,
  AppleAgxOfflinePagingNotResident,
  AppleAgxOfflinePagingBusy,
  AppleAgxOfflinePagingStaleFence,
  AppleAgxOfflinePagingMemoryIo,
  AppleAgxOfflinePagingSubmissionFault,
} APPLE_AGX_OFFLINE_PAGING_RESULT;

typedef enum _APPLE_AGX_OFFLINE_ALLOCATION_STATE {
  AppleAgxOfflineAllocationEmpty = 0,
  AppleAgxOfflineAllocationLocal,
  AppleAgxOfflineAllocationResident,
  AppleAgxOfflineAllocationInFlight,
  AppleAgxOfflineAllocationDiscarded,
} APPLE_AGX_OFFLINE_ALLOCATION_STATE;

typedef enum _APPLE_AGX_OFFLINE_TRANSFER_DIRECTION {
  AppleAgxOfflineTransferApertureToLocal = 1,
  AppleAgxOfflineTransferLocalToAperture,
} APPLE_AGX_OFFLINE_TRANSFER_DIRECTION;

typedef enum _APPLE_AGX_OFFLINE_CACHE_DIRECTION {
  AppleAgxOfflineCacheHostToDevice = 1,
  AppleAgxOfflineCacheDeviceToHost,
} APPLE_AGX_OFFLINE_CACHE_DIRECTION;

typedef struct _APPLE_AGX_OFFLINE_TOPOLOGY {
  APPLE_AGX_U64 ApertureBase;
  APPLE_AGX_U64 ApertureBytes;
  APPLE_AGX_U64 LocalBase;
  APPLE_AGX_U64 LocalBytes;
  APPLE_AGX_U64 LocalGpuVaBase;
} APPLE_AGX_OFFLINE_TOPOLOGY;

typedef struct _APPLE_AGX_OFFLINE_ALLOCATION {
  APPLE_AGX_U64 LocalAddress;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U64 GpuVirtualAddress;
  APPLE_AGX_U64 SubmittedFence;
  APPLE_AGX_U32 ContextId;
  APPLE_AGX_BOOL ContentValid;
  APPLE_AGX_OFFLINE_ALLOCATION_STATE State;
} APPLE_AGX_OFFLINE_ALLOCATION;

/*
 * The Windows-facing memory adapter owns all address resolution and cache
 * operations.  The shared path never receives an MDL, a kernel pointer, or a
 * scheduler fence object: it sees only validated segment addresses and an
 * exact fence value supplied by the Windows queue owner.
 */
typedef struct _APPLE_AGX_OFFLINE_MEMORY_IO {
  void *Context;
  APPLE_AGX_BOOL (*Resolve)(void *Context, APPLE_AGX_U32 SegmentId,
                            APPLE_AGX_U64 SegmentAddress,
                            APPLE_AGX_U64 Bytes,
                            unsigned char **CpuAddress);
  APPLE_AGX_BOOL (*Map)(void *Context, APPLE_AGX_U32 ContextId,
                        APPLE_AGX_U64 GpuVirtualAddress,
                        APPLE_AGX_U64 LocalPhysicalAddress,
                        APPLE_AGX_U64 Bytes);
  APPLE_AGX_BOOL (*Flush)(void *Context, APPLE_AGX_U32 SegmentId,
                          APPLE_AGX_U64 SegmentAddress,
                          APPLE_AGX_U64 Bytes,
                          APPLE_AGX_OFFLINE_CACHE_DIRECTION Direction);
} APPLE_AGX_OFFLINE_MEMORY_IO;

APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTopologyValidate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineAllocationCreate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology, APPLE_AGX_U64 LocalAddress,
    APPLE_AGX_U64 Bytes, APPLE_AGX_OFFLINE_ALLOCATION *Allocation);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTransfer(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *MemoryIo,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation,
    APPLE_AGX_OFFLINE_TRANSFER_DIRECTION Direction,
    APPLE_AGX_U64 ApertureOffset, APPLE_AGX_U64 AllocationOffset,
    APPLE_AGX_U64 Bytes);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineFill(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *MemoryIo,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation, APPLE_AGX_U32 Pattern);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineDiscard(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineMakeResident(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology,
    const APPLE_AGX_OFFLINE_MEMORY_IO *MemoryIo,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation, APPLE_AGX_U32 ContextId);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineTranslate(
    const APPLE_AGX_OFFLINE_TOPOLOGY *Topology,
    const APPLE_AGX_OFFLINE_ALLOCATION *Allocation,
    APPLE_AGX_U64 AllocationOffset, APPLE_AGX_U64 *GpuVirtualAddress);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflinePatch64(
    const APPLE_AGX_OFFLINE_ALLOCATION *Allocation,
    APPLE_AGX_U64 GpuVirtualAddress, APPLE_AGX_U64 *PatchLocation);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineSubmit(
    const APPLE_AGX_OFFLINE_MEMORY_IO *MemoryIo,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation, APPLE_AGX_U64 Fence);
APPLE_AGX_OFFLINE_PAGING_RESULT AppleAgxOfflineComplete(
    const APPLE_AGX_OFFLINE_MEMORY_IO *MemoryIo,
    APPLE_AGX_OFFLINE_ALLOCATION *Allocation, APPLE_AGX_U64 Fence,
    APPLE_AGX_BOOL Succeeded);

#endif /* APPLE_AGX_OFFLINE_PAGING_H */
