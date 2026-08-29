#include <assert.h>
#include <string.h>

#include "apple_agx_offline_paging.h"

#define PAGE_4K 0x1000ULL
#define PAGE_64K 0x10000ULL

typedef struct _FAKE_MEMORY {
  unsigned char Aperture[16u * PAGE_4K];
  unsigned char Local[4u * PAGE_64K];
  unsigned int ResolveCalls;
  unsigned int MapCalls;
  unsigned int FlushHostToDeviceCalls;
  unsigned int FlushDeviceToHostCalls;
} FAKE_MEMORY;

static APPLE_AGX_BOOL resolve(void *context, APPLE_AGX_U32 segment_id,
                              APPLE_AGX_U64 segment_address,
                              APPLE_AGX_U64 bytes,
                              unsigned char **cpu_address) {
  FAKE_MEMORY *memory = (FAKE_MEMORY *)context;
  unsigned char *base;
  APPLE_AGX_U64 base_address;
  APPLE_AGX_U64 limit;

  if (memory == 0 || cpu_address == 0 || bytes == 0u)
    return APPLE_AGX_FALSE;
  if (segment_id == APPLE_AGX_OFFLINE_APERTURE_SEGMENT_ID) {
    base = memory->Aperture;
    base_address = 0x10000000ULL;
    limit = sizeof(memory->Aperture);
  } else if (segment_id == APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID) {
    base = memory->Local;
    base_address = 0x20000000ULL;
    limit = sizeof(memory->Local);
  } else {
    return APPLE_AGX_FALSE;
  }
  if (segment_address < base_address ||
      segment_address - base_address > limit ||
      bytes > limit - (segment_address - base_address))
    return APPLE_AGX_FALSE;
  *cpu_address = base + (segment_address - base_address);
  ++memory->ResolveCalls;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL map(void *context, APPLE_AGX_U32 context_id,
                          APPLE_AGX_U64 gpu_va,
                          APPLE_AGX_U64 local_physical_address,
                          APPLE_AGX_U64 bytes) {
  FAKE_MEMORY *memory = (FAKE_MEMORY *)context;
  assert(context_id == 7u);
  assert(gpu_va == 0x1500010000ULL);
  assert(local_physical_address == 0x20010000ULL);
  assert(bytes == PAGE_64K);
  ++memory->MapCalls;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_BOOL flush(void *context, APPLE_AGX_U32 segment_id,
                            APPLE_AGX_U64 segment_address,
                            APPLE_AGX_U64 bytes,
                            APPLE_AGX_OFFLINE_CACHE_DIRECTION direction) {
  FAKE_MEMORY *memory = (FAKE_MEMORY *)context;
  assert(segment_id == APPLE_AGX_OFFLINE_LOCAL_SEGMENT_ID);
  assert(segment_address == 0x20010000ULL);
  assert(bytes == PAGE_64K);
  if (direction == AppleAgxOfflineCacheHostToDevice)
    ++memory->FlushHostToDeviceCalls;
  else if (direction == AppleAgxOfflineCacheDeviceToHost)
    ++memory->FlushDeviceToHostCalls;
  else
    return APPLE_AGX_FALSE;
  return APPLE_AGX_TRUE;
}

static APPLE_AGX_OFFLINE_TOPOLOGY make_topology(void) {
  APPLE_AGX_OFFLINE_TOPOLOGY topology;
  memset(&topology, 0, sizeof(topology));
  topology.ApertureBase = 0x10000000ULL;
  topology.ApertureBytes = 16u * PAGE_4K;
  topology.LocalBase = 0x20000000ULL;
  topology.LocalBytes = 4u * PAGE_64K;
  topology.LocalGpuVaBase = 0x1500000000ULL;
  return topology;
}

static APPLE_AGX_OFFLINE_MEMORY_IO make_memory_io(FAKE_MEMORY *memory) {
  APPLE_AGX_OFFLINE_MEMORY_IO io;
  io.Context = memory;
  io.Resolve = resolve;
  io.Map = map;
  io.Flush = flush;
  return io;
}

static void test_offline_transfer_residency_patch_and_exact_fence(void) {
  APPLE_AGX_OFFLINE_TOPOLOGY topology = make_topology();
  APPLE_AGX_OFFLINE_ALLOCATION allocation;
  APPLE_AGX_OFFLINE_MEMORY_IO io;
  FAKE_MEMORY memory;
  APPLE_AGX_U64 gpu_va;
  APPLE_AGX_U64 patched = 0ULL;
  APPLE_AGX_U32 index;

  memset(&memory, 0, sizeof(memory));
  io = make_memory_io(&memory);
  for (index = 0u; index < PAGE_64K; ++index)
    memory.Aperture[index] = (unsigned char)(index & 0xffu);

  assert(AppleAgxOfflineTopologyValidate(&topology) ==
         AppleAgxOfflinePagingOk);
  assert(AppleAgxOfflineAllocationCreate(
             &topology, 0x20010000ULL, PAGE_64K, &allocation) ==
         AppleAgxOfflinePagingOk);
  assert(AppleAgxOfflineTranslate(&topology, &allocation, 0u, &gpu_va) ==
         AppleAgxOfflinePagingNotResident);

  assert(AppleAgxOfflineTransfer(
             &topology, &io, &allocation,
             AppleAgxOfflineTransferApertureToLocal, 0u, 0u,
             PAGE_64K) == AppleAgxOfflinePagingOk);
  assert(memcmp(memory.Local + PAGE_64K, memory.Aperture, PAGE_64K) == 0);
  assert(memory.FlushHostToDeviceCalls == 1u);

  assert(AppleAgxOfflineMakeResident(&topology, &io, &allocation, 7u) ==
         AppleAgxOfflinePagingOk);
  assert(memory.MapCalls == 1u);
  assert(AppleAgxOfflineTranslate(&topology, &allocation, 0u, &gpu_va) ==
         AppleAgxOfflinePagingOk);
  assert(gpu_va == 0x1500010000ULL);
  assert(AppleAgxOfflinePatch64(&allocation, gpu_va, &patched) ==
         AppleAgxOfflinePagingOk);
  assert(patched == gpu_va);

  assert(AppleAgxOfflineSubmit(&io, &allocation, 41u) ==
         AppleAgxOfflinePagingOk);
  assert(allocation.State == AppleAgxOfflineAllocationInFlight);
  assert(AppleAgxOfflineDiscard(&topology, &allocation) ==
         AppleAgxOfflinePagingBusy);
  assert(AppleAgxOfflineComplete(&io, &allocation, 40u,
                                 APPLE_AGX_TRUE) ==
         AppleAgxOfflinePagingStaleFence);
  assert(AppleAgxOfflineComplete(&io, &allocation, 41u,
                                 APPLE_AGX_TRUE) ==
         AppleAgxOfflinePagingOk);
  assert(memory.FlushDeviceToHostCalls == 1u);
  assert(allocation.State == AppleAgxOfflineAllocationResident);
}

static void test_fill_and_discard_are_local_segment_only(void) {
  APPLE_AGX_OFFLINE_TOPOLOGY topology = make_topology();
  APPLE_AGX_OFFLINE_ALLOCATION allocation;
  APPLE_AGX_OFFLINE_MEMORY_IO io;
  FAKE_MEMORY memory;
  APPLE_AGX_U32 index;

  memset(&memory, 0, sizeof(memory));
  io = make_memory_io(&memory);
  assert(AppleAgxOfflineAllocationCreate(
             &topology, 0x20010000ULL, PAGE_64K, &allocation) ==
         AppleAgxOfflinePagingOk);
  assert(AppleAgxOfflineFill(&topology, &io, &allocation, 0xa1b2c3d4u) ==
         AppleAgxOfflinePagingOk);
  for (index = 0u; index < PAGE_64K; index += 4u) {
    assert(memory.Local[PAGE_64K + index] == 0xd4u);
    assert(memory.Local[PAGE_64K + index + 1u] == 0xc3u);
    assert(memory.Local[PAGE_64K + index + 2u] == 0xb2u);
    assert(memory.Local[PAGE_64K + index + 3u] == 0xa1u);
  }
  assert(AppleAgxOfflineDiscard(&topology, &allocation) ==
         AppleAgxOfflinePagingOk);
  assert(allocation.State == AppleAgxOfflineAllocationDiscarded);
  assert(AppleAgxOfflineMakeResident(&topology, &io, &allocation, 7u) ==
         AppleAgxOfflinePagingNotResident);
}

int main(void) {
  test_offline_transfer_residency_patch_and_exact_fence();
  test_fill_and_discard_are_local_segment_only();
  return 0;
}
