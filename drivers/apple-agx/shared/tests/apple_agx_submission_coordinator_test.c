#include "apple_agx_submission_coordinator.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static APPLE_AGX_BACKEND_BOOL ReadU32(
    void *Context, const volatile APPLE_AGX_U32 *Address,
    APPLE_AGX_U32 *Value) {
  (void)Context;
  if (Address == NULL || Value == NULL)
    return APPLE_AGX_BACKEND_FALSE;
  *Value = *Address;
  return APPLE_AGX_BACKEND_TRUE;
}

static void MakeSubmissionBytes(unsigned char *Bytes) {
  APPLE_AGX_GDI_DMA_COMMAND command;
  memset(&command, 0, sizeof(command));
  command.Magic = APPLE_AGX_GDI_DMA_MAGIC;
  command.Version = APPLE_AGX_GDI_DMA_VERSION;
  command.RecordBytes = (APPLE_AGX_U32)sizeof(command);
  command.Opcode = AppleAgxGdiEscape;
  memcpy(Bytes, &command, sizeof(command));
}

int main(void) {
  APPLE_AGX_SUBMISSION_COORDINATOR coordinator;
  APPLE_AGX_SUBMISSION_COORDINATOR_CONFIG config;
  APPLE_AGX_RENDER_PROVIDER render;
  APPLE_AGX_INITDATA_MEMORY_GRAPH initdata;
  APPLE_AGX_G13_QUEUE_PROVIDER queue;
  APPLE_AGX_MEMORY_OBJECT pool;
  APPLE_AGX_BACKEND_SUBMISSION submission;
  APPLE_AGX_BACKEND_JOB_IMAGE image;
  APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
  volatile APPLE_AGX_U32 ta_write = 0u;
  volatile APPLE_AGX_U32 d3_write = 0u;
  unsigned char submission_bytes[sizeof(APPLE_AGX_GDI_DMA_COMMAND)];
  unsigned char *pool_bytes =
      (unsigned char *)calloc(1u, APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES);
  unsigned char *arena;
  unsigned char *shared_bytes = (unsigned char *)calloc(
      APPLE_AGX_RENDER_SHARED_MEMORY_OBJECT_COUNT, 0x8000u);
  APPLE_AGX_U32 shared_index;

  assert(pool_bytes != NULL && shared_bytes != NULL);
  arena = pool_bytes + APPLE_AGX_RENDER_PROVIDER_ARENA_OFFSET;
  assert(AppleAgxRenderTemplateMaterialize(
      arena, APPLE_AGX_EXP208_ARENA_BYTES, &roots));
  memset(&pool, 0, sizeof(pool));
  pool.CpuAddress = pool_bytes;
  pool.DeviceAddress = 0x900000000ULL;
  pool.GpuVirtualAddress = APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE;
  pool.Length = APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES;
  pool.Context = APPLE_AGX_RENDER_PROVIDER_CONTEXT;
  pool.State = AppleAgxMemoryGpuMapped;

  memset(&render, 0, sizeof(render));
  memset(&initdata, 0, sizeof(initdata));
  initdata.Initialized = 1u;
  initdata.Built = 1u;
  initdata.RenderSharedMemory.Initialized = APPLE_AGX_TRUE;
  initdata.RenderSharedMemory.Built = APPLE_AGX_TRUE;
  initdata.RenderSharedMemory.ObjectCount =
      APPLE_AGX_RENDER_SHARED_MEMORY_OBJECT_COUNT;
  for (shared_index = 0u;
       shared_index < APPLE_AGX_RENDER_SHARED_MEMORY_OBJECT_COUNT;
       ++shared_index) {
    initdata.RenderSharedMemory.Objects[shared_index].CpuAddress =
        shared_bytes + shared_index * 0x8000u;
    initdata.RenderSharedMemory.Objects[shared_index].DeviceAddress =
        0x30000000ULL + shared_index * 0x8000ULL;
    initdata.RenderSharedMemory.Objects[shared_index].Length = 0x8000u;
    initdata.RenderSharedMemory.Objects[shared_index].State =
        AppleAgxMemoryGpuMapped;
    initdata.RenderSharedMemory.VirtualAddresses[shared_index] =
        0xffffffa010000000ULL + shared_index * 0x8000ULL;
  }
  render.PreparedPool = &pool;
  render.PreparedRoots = roots;
  render.Initdata = &initdata;
  render.Initialized = APPLE_AGX_TRUE;
  render.ContextPublication.Active = 1u;

  memset(&queue, 0, sizeof(queue));
  queue.Phase = AppleAgxG13QueueProviderCreated;
  queue.Config.Ta.RingCapacity = APPLE_AGX_EXP208_QUEUE_CAPACITY;
  queue.Config.Ta.CpuWritePointer = &ta_write;
  queue.Config.D3.RingCapacity = APPLE_AGX_EXP208_QUEUE_CAPACITY;
  queue.Config.D3.CpuWritePointer = &d3_write;
  queue.RuntimeIo.ReadU32 = ReadU32;

  memset(&config, 0, sizeof(config));
  config.RenderProvider = &render;
  config.QueueProvider = &queue;
  config.EventPair.Ta = 7u;
  config.EventPair.D3 = 9u;
  config.EventPair.Lease = 1u;
  assert(AppleAgxSubmissionCoordinatorInitialize(&coordinator, &config));

  memset(&submission, 0, sizeof(submission));
  submission.ContextIdentity = APPLE_AGX_RENDER_PROVIDER_CONTEXT;
  submission.Submission.Kind = AppleAgxSubmissionGdi;
  submission.Submission.Fence = 41u;
  MakeSubmissionBytes(submission_bytes);
  assert(AppleAgxSubmissionCoordinatorStage(
      &coordinator, &submission, submission_bytes,
      (APPLE_AGX_U32)sizeof(submission_bytes)));
  assert(coordinator.Sequence == 1u);
  assert(render.StagedJob.Parameters.TaEvent == 7u);
  assert(render.StagedJob.Parameters.D3Event == 9u);
  assert(render.StagedJob.Parameters.TaExpectedStamp == 0x7a000100u);
  assert(render.StagedJob.Parameters.D3ExpectedStamp == 0x3d000100u);
  assert(render.StagedJob.Parameters.TaExpectedDonePointer == 2u);
  assert(render.StagedJob.Parameters.D3ExpectedDonePointer == 2u);
  assert(AppleAgxRenderProviderRelocate(
      &render, pool_bytes, (APPLE_AGX_U32)pool.Length, &roots,
      submission_bytes, (APPLE_AGX_U32)sizeof(submission_bytes), &submission,
      &image));
  assert(image.TaWorkAddresses[0] ==
         initdata.RenderSharedMemory.VirtualAddresses[16]);
  assert(image.TaWorkAddresses[1] ==
         initdata.RenderSharedMemory.VirtualAddresses[19]);
  assert(image.D3WorkAddresses[0] ==
         initdata.RenderSharedMemory.VirtualAddresses[14]);
  assert(image.D3WorkAddresses[1] ==
         initdata.RenderSharedMemory.VirtualAddresses[18]);

  queue.Runtime.BufferManagerInitialized = APPLE_AGX_TRUE;
  ta_write = 2u;
  d3_write = 2u;
  submission.Submission.Fence = 42u;
  assert(AppleAgxSubmissionCoordinatorStage(
      &coordinator, &submission, submission_bytes,
      (APPLE_AGX_U32)sizeof(submission_bytes)));
  assert(coordinator.Sequence == 2u);
  assert(render.StagedJob.Parameters.TaExpectedStamp == 0x7a000200u);
  assert(render.StagedJob.Parameters.D3ExpectedStamp == 0x3d000200u);
  assert(render.StagedJob.Parameters.TaExpectedDonePointer == 3u);
  assert(render.StagedJob.Parameters.D3ExpectedDonePointer == 4u);
  assert(AppleAgxRenderProviderRelocate(
      &render, pool_bytes, (APPLE_AGX_U32)pool.Length, &roots,
      submission_bytes, (APPLE_AGX_U32)sizeof(submission_bytes), &submission,
      &image));

  queue.Runtime.BufferManagerInitialized = APPLE_AGX_FALSE;
  assert(AppleAgxSubmissionCoordinatorReset(&coordinator));
  assert(coordinator.Sequence == 0u);
  free(pool_bytes);
  free(shared_bytes);
  return 0;
}
