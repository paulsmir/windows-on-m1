#ifndef APPLE_AGX_BACKEND_MEMORY_BRIDGE_H
#define APPLE_AGX_BACKEND_MEMORY_BRIDGE_H

#include "apple_agx_dma_shadow.h"
#include "apple_agx_memory.h"
#include "apple_agx_render_template.h"

#define APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES (64u * 1024u * 1024u)
#define APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE 0x1500000000ULL
#define APPLE_AGX_BACKEND_BRIDGE_DMA_SCRATCH_BYTES 8192u

typedef struct _APPLE_AGX_BACKEND_MEMORY_BRIDGE {
  APPLE_AGX_MEMORY_OBJECT *Pool;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS Roots;
  unsigned char DmaScratch[APPLE_AGX_BACKEND_BRIDGE_DMA_SCRATCH_BYTES];
  unsigned long long SubmittedFence;
  unsigned char Borrowed;
} APPLE_AGX_BACKEND_MEMORY_BRIDGE;

unsigned char AppleAgxBackendMemoryBridgeRootsValid(
    const APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots);
unsigned char AppleAgxBackendMemoryBridgeInitialize(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, APPLE_AGX_MEMORY_OBJECT *Pool,
    const APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots);
unsigned char AppleAgxBackendMemoryBridgeBorrow(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, void **CpuAddress,
    unsigned long long *GpuAddress, unsigned int *Bytes);
unsigned char AppleAgxBackendMemoryBridgeRelease(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, void *CpuAddress,
    unsigned int Bytes);
unsigned char AppleAgxBackendMemoryBridgeResolve(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, const void *PrivateData,
    unsigned int PrivateDataBytes, unsigned int SubmissionStart,
    unsigned int SubmissionEnd, const unsigned char **Bytes,
    unsigned int *ByteCount);
unsigned char AppleAgxBackendMemoryBridgeFlushForDevice(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, const void *Address,
    unsigned int Bytes);
unsigned char AppleAgxBackendMemoryBridgeFlushForCpu(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, const void *Address,
    unsigned int Bytes);
unsigned char AppleAgxBackendMemoryBridgeMarkSubmitted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, unsigned long long Fence);
unsigned char AppleAgxBackendMemoryBridgeMarkCompleted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, unsigned long long Fence);
unsigned char AppleAgxBackendMemoryBridgeMarkAborted(
    APPLE_AGX_BACKEND_MEMORY_BRIDGE *Bridge, unsigned long long Fence);

#endif /* APPLE_AGX_BACKEND_MEMORY_BRIDGE_H */
