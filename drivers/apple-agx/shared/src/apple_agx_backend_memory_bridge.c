#include "apple_agx_backend_memory_bridge.h"

static void AppleAgxBackendMemoryBridgeZero(void *address, unsigned int bytes) {
  unsigned char *out = (unsigned char *)address;
  unsigned int index;
  for (index = 0u; index < bytes; ++index)
    out[index] = 0u;
}

static unsigned char AppleAgxBackendMemoryBridgePoolValid(
    const APPLE_AGX_MEMORY_OBJECT *pool) {
  return pool != 0 && pool->CpuAddress != 0 &&
                 pool->GpuVirtualAddress == APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE &&
                 pool->Length == APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES &&
                 (pool->State == AppleAgxMemoryGpuMapped ||
                  pool->State == AppleAgxMemoryCompleted)
             ? 1u
             : 0u;
}

unsigned char AppleAgxBackendMemoryBridgeRootsValid(
    const APPLE_AGX_BACKEND_BRIDGE_ROOTS *roots) {
  return roots != 0 && roots->Ta[0] == 0x1503880000ULL &&
                 roots->Ta[1] == 0x1503898000ULL &&
                 roots->D3[0] == 0x1503870000ULL &&
                 roots->D3[1] == 0x1503890000ULL
             ? 1u
             : 0u;
}

unsigned char AppleAgxBackendMemoryBridgeInitialize(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, APPLE_AGX_MEMORY_OBJECT *pool,
    const APPLE_AGX_BACKEND_BRIDGE_ROOTS *roots) {
  if (bridge == 0 || !AppleAgxBackendMemoryBridgePoolValid(pool) ||
      !AppleAgxBackendMemoryBridgeRootsValid(roots))
    return 0u;
  AppleAgxBackendMemoryBridgeZero(bridge, sizeof(*bridge));
  bridge->Pool = pool;
  bridge->Roots = *roots;
  return 1u;
}

unsigned char AppleAgxBackendMemoryBridgeBorrow(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, void **cpu_address,
    unsigned long long *gpu_address, unsigned int *bytes) {
  if (cpu_address != 0)
    *cpu_address = 0;
  if (gpu_address != 0)
    *gpu_address = 0ULL;
  if (bytes != 0)
    *bytes = 0u;
  if (bridge == 0 || cpu_address == 0 || gpu_address == 0 || bytes == 0 ||
      bridge->Borrowed || !AppleAgxBackendMemoryBridgePoolValid(bridge->Pool) ||
      !AppleAgxBackendMemoryBridgeRootsValid(&bridge->Roots))
    return 0u;
  *cpu_address = bridge->Pool->CpuAddress;
  *gpu_address = bridge->Pool->GpuVirtualAddress;
  *bytes = (unsigned int)bridge->Pool->Length;
  bridge->Borrowed = 1u;
  return 1u;
}

unsigned char AppleAgxBackendMemoryBridgeRelease(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, void *cpu_address,
    unsigned int bytes) {
  if (bridge == 0 || !bridge->Borrowed ||
      !AppleAgxBackendMemoryBridgePoolValid(bridge->Pool) ||
      cpu_address != bridge->Pool->CpuAddress ||
      bytes != APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES ||
      bridge->SubmittedFence != 0ULL)
    return 0u;
  bridge->Borrowed = 0u;
  return 1u;
}

unsigned char AppleAgxBackendMemoryBridgeResolve(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, const void *private_data,
    unsigned int private_data_bytes, unsigned int submission_start,
    unsigned int submission_end, const unsigned char **bytes,
    unsigned int *byte_count) {
  unsigned int copied = 0u;
  if (bytes != 0)
    *bytes = 0;
  if (byte_count != 0)
    *byte_count = 0u;
  if (bridge == 0 || !bridge->Borrowed || private_data == 0 || bytes == 0 ||
      byte_count == 0 || submission_start >= submission_end ||
      submission_end > private_data_bytes ||
      submission_end - submission_start > APPLE_AGX_BACKEND_BRIDGE_DMA_SCRATCH_BYTES ||
      !AppleAgxDmaShadowCopySubmission(
          private_data, private_data_bytes, submission_start, submission_end,
          bridge->DmaScratch, sizeof(bridge->DmaScratch), &copied) ||
      copied != submission_end - submission_start)
    return 0u;
  *bytes = bridge->DmaScratch;
  *byte_count = copied;
  return 1u;
}

static unsigned char AppleAgxBackendMemoryBridgeFlush(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, const void *address,
    unsigned int bytes) {
  if (bridge == 0 || !bridge->Borrowed ||
      !AppleAgxBackendMemoryBridgePoolValid(bridge->Pool) ||
      address != bridge->Pool->CpuAddress ||
      bytes != APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES)
    return 0u;
#if defined(_MSC_VER)
  _ReadWriteBarrier();
#else
  __sync_synchronize();
#endif
  return 1u;
}

unsigned char AppleAgxBackendMemoryBridgeFlushForDevice(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, const void *address,
    unsigned int bytes) {
  return AppleAgxBackendMemoryBridgeFlush(bridge, address, bytes);
}

unsigned char AppleAgxBackendMemoryBridgeFlushForCpu(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, const void *address,
    unsigned int bytes) {
  return AppleAgxBackendMemoryBridgeFlush(bridge, address, bytes);
}

unsigned char AppleAgxBackendMemoryBridgeMarkSubmitted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, unsigned long long fence) {
  if (bridge == 0 || !bridge->Borrowed || fence == 0ULL ||
      bridge->SubmittedFence != 0ULL ||
      AppleAgxMemoryMarkSubmitted(bridge->Pool, fence) != AppleAgxMemoryResultOk)
    return 0u;
  bridge->SubmittedFence = fence;
  return 1u;
}

static unsigned char AppleAgxBackendMemoryBridgeRetire(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, unsigned long long fence,
    unsigned char aborted) {
  APPLE_AGX_MEMORY_RESULT result;
  if (bridge == 0 || !bridge->Borrowed || fence == 0ULL ||
      fence != bridge->SubmittedFence)
    return 0u;
  result = aborted ? AppleAgxMemoryMarkAborted(bridge->Pool, fence)
                   : AppleAgxMemoryMarkCompleted(bridge->Pool, fence);
  if (result != AppleAgxMemoryResultOk)
    return 0u;
  bridge->SubmittedFence = 0ULL;
  AppleAgxBackendMemoryBridgeZero(bridge->DmaScratch,
                                  sizeof(bridge->DmaScratch));
  return 1u;
}

unsigned char AppleAgxBackendMemoryBridgeMarkCompleted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, unsigned long long fence) {
  return AppleAgxBackendMemoryBridgeRetire(bridge, fence, 0u);
}

unsigned char AppleAgxBackendMemoryBridgeMarkAborted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *bridge, unsigned long long fence) {
  return AppleAgxBackendMemoryBridgeRetire(bridge, fence, 1u);
}
