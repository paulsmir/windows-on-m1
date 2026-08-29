#include <assert.h>
#include <string.h>

#include "apple_agx_backend_memory_bridge.h"

static unsigned char pool_token;

static APPLE_AGX_RENDER_TEMPLATE_ROOTS roots(void) {
  APPLE_AGX_RENDER_TEMPLATE_ROOTS value = {
      {0x1503880000ULL, 0x1503898000ULL},
      {0x1503870000ULL, 0x1503890000ULL}};
  return value;
}

static void initialize_pool(APPLE_AGX_MEMORY_OBJECT *pool) {
  memset(pool, 0, sizeof(*pool));
  pool->CpuAddress = &pool_token;
  pool->GpuVirtualAddress = APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE;
  pool->Length = APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES;
  pool->State = AppleAgxMemoryGpuMapped;
}

static void test_borrow_is_validation_not_a_second_mapping(void) {
  APPLE_AGX_MEMORY_OBJECT pool;
  APPLE_AGX_BACKEND_MEMORY_BRIDGE bridge;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS prepared = roots();
  void *cpu;
  unsigned long long gpu;
  unsigned int bytes;

  initialize_pool(&pool);
  assert(AppleAgxBackendMemoryBridgeInitialize(&bridge, &pool, &prepared));
  assert(AppleAgxBackendMemoryBridgeBorrow(&bridge, &cpu, &gpu, &bytes));
  assert(cpu == pool.CpuAddress);
  assert(gpu == APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE);
  assert(bytes == APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES);
  assert(AppleAgxBackendMemoryBridgeFlushForDevice(&bridge, cpu, bytes));
  assert(AppleAgxBackendMemoryBridgeRelease(&bridge, cpu, bytes));
  assert(pool.State == AppleAgxMemoryGpuMapped);
}

static void test_real_record_shadow_is_reconstructed_and_fence_is_exact(void) {
  APPLE_AGX_MEMORY_OBJECT pool;
  APPLE_AGX_BACKEND_MEMORY_BRIDGE bridge;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS prepared = roots();
  APPLE_AGX_DMA_SHADOW shadow;
  unsigned char storage[256];
  const unsigned char first[] = {0x11u, 0x22u};
  const unsigned char second[] = {0x33u, 0x44u};
  const unsigned char *resolved;
  unsigned int resolved_bytes;
  void *cpu;
  unsigned long long gpu;
  unsigned int bytes;

  initialize_pool(&pool);
  AppleAgxDmaShadowInitialize(&shadow, storage, sizeof(storage));
  assert(AppleAgxDmaShadowAppend(&shadow, 8u, first, sizeof(first)));
  assert(AppleAgxDmaShadowAppend(&shadow, 10u, second, sizeof(second)));
  assert(AppleAgxBackendMemoryBridgeInitialize(&bridge, &pool, &prepared));
  assert(AppleAgxBackendMemoryBridgeBorrow(&bridge, &cpu, &gpu, &bytes));
  assert(AppleAgxBackendMemoryBridgeResolve(
      &bridge, storage, shadow.BytesUsed, 8u, 12u, &resolved,
      &resolved_bytes));
  assert(resolved_bytes == 4u);
  assert(resolved[0] == 0x11u && resolved[1] == 0x22u &&
         resolved[2] == 0x33u && resolved[3] == 0x44u);
  assert(AppleAgxBackendMemoryBridgeMarkSubmitted(&bridge, 17u));
  assert(!AppleAgxBackendMemoryBridgeMarkCompleted(&bridge, 16u));
  assert(AppleAgxBackendMemoryBridgeMarkAborted(&bridge, 17u));
  assert(pool.State == AppleAgxMemoryCompleted);
}

int main(void) {
  test_borrow_is_validation_not_a_second_mapping();
  test_real_record_shadow_is_reconstructed_and_fence_is_exact();
  return 0;
}
