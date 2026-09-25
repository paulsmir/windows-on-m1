#include "apple_agx_gpuva_g3_graph.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct fixture {
  AGX_GPUVA_V5_REQUEST request;
  AGX_GPUVA_V5_RESPONSE response;
  unsigned int commands[32], count;
  unsigned long long range_base, range_bytes;
  unsigned int range_flags;
};

static bool write64(void *opaque, unsigned offset, unsigned long long value) {
  struct fixture *f = opaque;
  if (offset < AGX_GPUVA_V5_OFFSET ||
      offset + 8u > AGX_GPUVA_V5_OFFSET + sizeof(f->request)) return false;
  memcpy((unsigned char *)&f->request + offset - AGX_GPUVA_V5_OFFSET,
         &value, sizeof(value));
  return true;
}
static bool write32(void *opaque, unsigned offset, unsigned int value) {
  struct fixture *f = opaque;
  if (offset != AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL || value != 1u ||
      f->request.Version != AGX_GPUVA_V5_VERSION || f->count >= 32u) return false;
  f->commands[f->count++] = f->request.Command;
  if (f->request.Command == AGX_GPUVA_V5_REGISTER_RANGE) {
    f->range_base = f->request.AuxIpa;
    f->range_bytes = f->request.TableIpa;
    f->range_flags = f->request.Flags;
  }
  memset(&f->response, 0, sizeof(f->response));
  f->response.Receipt = f->request.Sequence;
  f->response.Epoch = 7u;
  if (f->request.Command == AGX_GPUVA_V5_LEASE)
    f->response.Token = 0x77u;
  return true;
}
static bool read64(void *opaque, unsigned offset, unsigned long long *value) {
  struct fixture *f = opaque;
  if (offset < AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET ||
      offset + 8u > AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET +
                        sizeof(f->response)) return false;
  memcpy(value, (const unsigned char *)&f->response + offset -
      AGX_GPUVA_V5_OFFSET - AGX_GPUVA_V5_RESPONSE_OFFSET, sizeof(*value));
  return true;
}
static void barrier(void *opaque) { (void)opaque; }
static void *allocate(void *opaque, unsigned long long bytes) {
  (void)opaque; return malloc((size_t)bytes);
}
static void release(void *opaque, void *ptr) { (void)opaque; free(ptr); }

int main(void) {
  struct fixture f = {0};
  APPLE_AGX_GPUVA_V5_CLIENT client;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier};
  APPLE_AGX_GPUVA_G3_GRAPH graph;
  static const unsigned int order[] = {
      AGX_GPUVA_V5_CREATE, AGX_GPUVA_V5_REGISTER_TABLE,
      AGX_GPUVA_V5_REGISTER_TABLE, AGX_GPUVA_V5_UPDATE_PARENT,
      AGX_GPUVA_V5_UPDATE_PARENT, AGX_GPUVA_V5_REGISTER_BACKING,
      AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REGISTER_BACKING, AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_REGISTER_BACKING, AGX_GPUVA_V5_UPDATE_LEAF,
      AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_FLUSH_TLB,
      AGX_GPUVA_V5_LEASE, AGX_GPUVA_V5_JOB_BEGIN,
      AGX_GPUVA_V5_JOB_END, AGX_GPUVA_V5_RELEASE,
      AGX_GPUVA_V5_UPDATE_LEAF, AGX_GPUVA_V5_REVOKE_BACKING,
      AGX_GPUVA_V5_UPDATE_PARENT, AGX_GPUVA_V5_UPDATE_PARENT,
      AGX_GPUVA_V5_REVOKE_TABLE, AGX_GPUVA_V5_REVOKE_TABLE,
      AGX_GPUVA_V5_DESTROY};
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&graph, &client, 1u, 1u,
                                  allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&graph, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10004000ULL,1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&graph,0x10008000ULL,2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10000000ULL,0u,
                                          0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&graph,0x10004000ULL,0u,
                                          0x10008000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20000000ULL,true));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20004000ULL,false));
  assert(AppleAgxGpuvaG3GraphUpdateLeaf(&graph,0x10008000ULL,8u,
                                        0x20000000ULL,true));
  assert(AppleAgxGpuvaG3GraphFlush(&graph,0u,0u));
  assert(AppleAgxGpuvaG3GraphContainsRange(&graph, 0x20000u, 0x1000u));
  assert(!AppleAgxGpuvaG3GraphContainsRange(&graph, 0x24000u, 0x1000u));
  {
    unsigned long long ipa = 0;
    assert(AppleAgxGpuvaG3GraphTranslateVa(&graph, 0x21234u, &ipa));
    assert(ipa == 0x20001234ULL);
  }
  assert(AppleAgxGpuvaG3GraphBeginJob(&graph, 1u));
  assert(!AppleAgxGpuvaG3GraphDestroy(&graph));
  assert(AppleAgxGpuvaG3GraphEndJob(&graph));
  assert(AppleAgxGpuvaG3GraphDestroy(&graph));
  assert(f.count == sizeof(order)/sizeof(order[0]));
  for (unsigned i=0;i<f.count;i++) assert(f.commands[i] == order[i]);
  {
    struct fixture local = {0};
    APPLE_AGX_GPUVA_V5_CLIENT local_client;
    APPLE_AGX_GPUVA_V5_IO local_io = {&local, write64, read64, write32, barrier};
    APPLE_AGX_GPUVA_G3_GRAPH local_graph;
    unsigned int page_grants = 0, range_revokes = 0;
    assert(AppleAgxGpuvaV5ClientInit(&local_client, &local_io));
    assert(AppleAgxGpuvaG3GraphInit(&local_graph, &local_client, 2u, 1u,
                                    allocate, release, 0));
    local_graph.SharedBackingGeneration = 0x20000000ULL;
    local_graph.SharedBackingBytes = 56ULL * 1024 * 1024;
    assert(AppleAgxGpuvaG3GraphCreate(&local_graph, 0x10000000ULL, false));
    assert(local.commands[0] == AGX_GPUVA_V5_CREATE);
    assert(local.commands[1] == AGX_GPUVA_V5_REGISTER_RANGE);
    assert(local.range_base == 0x20000000ULL);
    assert(local.range_bytes == 56ULL * 1024 * 1024);
    assert(local.range_flags == 7u);
    assert(AppleAgxGpuvaG3GraphRegisterTable(&local_graph, 0x10008000ULL, 2u));
    assert(AppleAgxGpuvaG3GraphUpdateLeaf(&local_graph, 0x10008000ULL, 8u,
        0x20000000ULL + 56ULL * 1024 * 1024 - 0x4000ULL, true));
    assert(AppleAgxGpuvaG3GraphDestroy(&local_graph));
    for (unsigned i = 0; i < local.count; ++i) {
      page_grants += local.commands[i] == AGX_GPUVA_V5_REGISTER_BACKING ||
                     local.commands[i] == AGX_GPUVA_V5_REGISTER_SHARED_BACKING;
      range_revokes += local.commands[i] == AGX_GPUVA_V5_REVOKE_RANGE;
    }
    assert(page_grants == 0u && range_revokes == 1u);
  }
  return 0;
}
