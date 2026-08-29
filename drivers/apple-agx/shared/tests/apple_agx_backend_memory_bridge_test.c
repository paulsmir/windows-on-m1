#include <assert.h>
#include <string.h>

#include "apple_agx_backend_memory_bridge.h"

static unsigned char pool_bytes_a[APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES];
static unsigned char pool_bytes_b[APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES];

unsigned char AppleAgxDmaShadowCopySubmission(
    const void *storage, unsigned int bytes_used, unsigned int start,
    unsigned int end, void *destination, unsigned int capacity,
    unsigned int *copied) {
  const unsigned char *source = (const unsigned char *)storage;
  if (source == 0 || destination == 0 || copied == 0 || start >= end ||
      end > bytes_used || end - start > capacity)
    return 0u;
  memcpy(destination, source + start, end - start);
  *copied = end - start;
  return 1u;
}

APPLE_AGX_MEMORY_RESULT AppleAgxMemoryMarkAborted(
    APPLE_AGX_MEMORY_OBJECT *object, unsigned long long fence) {
  return AppleAgxMemoryMarkCompleted(object, fence);
}

static APPLE_AGX_BACKEND_BRIDGE_ROOTS roots(void) {
  APPLE_AGX_BACKEND_BRIDGE_ROOTS roots = {
      {0x1503880000ULL, 0x1503898000ULL},
      {0x1503870000ULL, 0x1503890000ULL}};
  return roots;
}

static void test_borrows_the_full_prepared_pool_and_releases_without_unmap(void) {
  APPLE_AGX_MEMORY_OBJECT pool;
  APPLE_AGX_BACKEND_MEMORY_BRIDGE bridge;
  APPLE_AGX_BACKEND_BRIDGE_ROOTS prepared_roots = roots();
  void *cpu;
  unsigned long long gpu;
  unsigned int bytes;

  memset(&pool, 0, sizeof(pool));
  pool.CpuAddress = pool_bytes_a;
  pool.GpuVirtualAddress = APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE;
  pool.Length = APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES;
  pool.State = AppleAgxMemoryGpuMapped;
  assert(AppleAgxBackendMemoryBridgeInitialize(&bridge, &pool,
                                                &prepared_roots));
  assert(AppleAgxBackendMemoryBridgeBorrow(&bridge, &cpu, &gpu, &bytes));
  assert(cpu == pool_bytes_a && gpu == APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE);
  assert(bytes == APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES);
  assert(AppleAgxBackendMemoryBridgeFlushForDevice(&bridge, cpu, bytes));
  assert(AppleAgxBackendMemoryBridgeRelease(&bridge, cpu, bytes));
  assert(pool.State == AppleAgxMemoryGpuMapped);
}

static void test_resolves_exact_private_dma_shadow_and_exact_fences(void) {
  APPLE_AGX_MEMORY_OBJECT pool;
  APPLE_AGX_BACKEND_MEMORY_BRIDGE bridge;
  APPLE_AGX_BACKEND_BRIDGE_ROOTS prepared_roots = roots();
  unsigned char shadow[64];
  const unsigned char *resolved;
  unsigned int resolved_bytes;
  void *borrowed_cpu;
  unsigned long long borrowed_gpu;
  unsigned int borrowed_bytes;

  memset(&pool, 0, sizeof(pool));
  memset(shadow, 0, sizeof(shadow));
  pool.CpuAddress = pool_bytes_b;
  pool.GpuVirtualAddress = APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE;
  pool.Length = APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES;
  pool.State = AppleAgxMemoryGpuMapped;
  shadow[8] = 0x11u;
  shadow[9] = 0x22u;
  assert(AppleAgxBackendMemoryBridgeInitialize(&bridge, &pool,
                                                &prepared_roots));
  assert(AppleAgxBackendMemoryBridgeBorrow(&bridge, &borrowed_cpu,
                                           &borrowed_gpu, &borrowed_bytes));
  assert(AppleAgxBackendMemoryBridgeResolve(&bridge, shadow, sizeof(shadow),
                                            8u, 10u, &resolved,
                                            &resolved_bytes));
  assert(resolved_bytes == 2u && resolved[0] == 0x11u && resolved[1] == 0x22u);
  assert(AppleAgxBackendMemoryBridgeMarkSubmitted(&bridge, 17u));
  assert(!AppleAgxBackendMemoryBridgeMarkCompleted(&bridge, 16u));
  assert(AppleAgxBackendMemoryBridgeMarkAborted(&bridge, 17u));
  assert(pool.State == AppleAgxMemoryCompleted);
}

int main(void) {
  test_borrows_the_full_prepared_pool_and_releases_without_unmap();
  test_resolves_exact_private_dma_shadow_and_exact_fences();
  return 0;
}
