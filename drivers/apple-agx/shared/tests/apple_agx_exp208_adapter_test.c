#include "apple_agx_exp208_adapter.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned char TestArena[APPLE_AGX_EXP208_ARENA_BYTES];

static void TestManifestAndJob(void) {
  APPLE_AGX_EXP208_MANIFEST manifest;
  APPLE_AGX_EXP208_JOB_PARAMETERS parameters;
  APPLE_AGX_BACKEND_JOB_IMAGE job;
  unsigned char target[16];
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[2];
  APPLE_AGX_EXP208_RELOCATION relocations[3];

  memset(&manifest, 0, sizeof(manifest));
  assert(AppleAgxExp208GetManifest(&manifest));
  assert(manifest.ArenaGpuBase == 0x1503800000ULL);
  assert(manifest.ArenaBytes == 5799936u);
  assert(manifest.Alignment == 0x8000u);
  assert(manifest.TaRoots[0] == 0x1503880000ULL);
  assert(manifest.TaRoots[1] == 0x1503898000ULL);
  assert(manifest.D3Roots[0] == 0x1503870000ULL);
  assert(manifest.D3Roots[1] == 0x1503890000ULL);

  memset(TestArena, 0xcc, 24u);
  memset(target, 0, sizeof(target));
  memset(objects, 0, sizeof(objects));
  objects[0].GpuVa = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  objects[0].PhysicalAddress = 0x90000000ULL;
  objects[0].Size = sizeof(TestArena);
  objects[0].Data = TestArena;
  objects[1].GpuVa = 0x1504000000ULL;
  objects[1].PhysicalAddress = 0x91000000ULL;
  objects[1].Size = sizeof(target);
  objects[1].Data = target;

  memset(relocations, 0, sizeof(relocations));
  relocations[0].SourceObject = 0u;
  relocations[0].SourceOffset = 0u;
  relocations[0].TargetObject = 1u;
  relocations[0].TargetOffset = 8u;
  relocations[0].AddressSpace = AppleAgxExp208RelocationGpuVa;
  relocations[0].Encoding = AppleAgxExp208RelocationExactU64;
  relocations[1] = relocations[0];
  relocations[1].SourceOffset = 8u;
  relocations[1].TargetOffset = 0u;
  relocations[1].Encoding = AppleAgxExp208RelocationTaFlaggedGpuVa;
  relocations[1].EncodingBits = 0x8000000000000000ULL;
  relocations[2] = relocations[0];
  relocations[2].SourceOffset = 16u;
  relocations[2].TargetOffset = 0u;
  relocations[2].Encoding = AppleAgxExp208RelocationGpuVaPage32kU32;

  memset(&parameters, 0, sizeof(parameters));
  parameters.ArenaGpuAddress = manifest.ArenaGpuBase;
  parameters.ArenaBytes = manifest.ArenaBytes;
  parameters.TaEvent = 5u;
  parameters.D3Event = 127u;
  parameters.TaExpectedStamp = 0x7a000100u;
  parameters.D3ExpectedStamp = 0x3d000100u;
  parameters.TaExpectedDonePointer = 0u;
  parameters.D3ExpectedDonePointer = 0x4ffu;

  assert(AppleAgxExp208BuildJob(&parameters, objects, 2u, relocations, 3u,
                                &job));
  assert(job.TaWorkAddress == 0x1503880000ULL);
  assert(job.D3WorkAddress == 0x1503870000ULL);
  assert(job.TaEvent == 5u && job.D3Event == 127u);
  assert(job.TaExpectedStamp == 0x7a000100u);
  assert(job.D3ExpectedStamp == 0x3d000100u);
  assert(job.TaExpectedDonePointer == 0u);
  assert(job.D3ExpectedDonePointer == 0x4ffu);
  assert(TestArena[0] == 0x08u && TestArena[4] == 0x15u);
  assert(TestArena[8] == 0x00u && TestArena[12] == 0x15u &&
         TestArena[15] == 0x80u);
  assert(TestArena[16] == 0x00u && TestArena[17] == 0x08u &&
         TestArena[18] == 0x2au);
}

static void TestRelocationFailureIsTransactional(void) {
  APPLE_AGX_EXP208_JOB_PARAMETERS parameters;
  APPLE_AGX_BACKEND_JOB_IMAGE job;
  APPLE_AGX_BACKEND_JOB_IMAGE job_before;
  unsigned char before[16];
  unsigned char target[8];
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[2];
  APPLE_AGX_EXP208_RELOCATION relocations[2];

  memset(TestArena, 0xa5, sizeof(before));
  memcpy(before, TestArena, sizeof(before));
  memset(target, 0, sizeof(target));
  memset(objects, 0, sizeof(objects));
  objects[0].GpuVa = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  objects[0].Size = sizeof(TestArena);
  objects[0].Data = TestArena;
  objects[1].GpuVa = 0x1504000000ULL;
  objects[1].Size = sizeof(target);
  objects[1].Data = target;
  memset(relocations, 0, sizeof(relocations));
  relocations[0].SourceObject = 0u;
  relocations[0].TargetObject = 1u;
  relocations[0].Encoding = AppleAgxExp208RelocationExactU64;
  relocations[0].AddressSpace = AppleAgxExp208RelocationGpuVa;
  relocations[1] = relocations[0];
  relocations[1].SourceOffset = APPLE_AGX_EXP208_ARENA_BYTES - 4u;

  memset(&parameters, 0, sizeof(parameters));
  parameters.ArenaGpuAddress = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  parameters.ArenaBytes = APPLE_AGX_EXP208_ARENA_BYTES;
  parameters.TaEvent = 1u;
  parameters.D3Event = 2u;
  parameters.TaExpectedStamp = 1u;
  parameters.D3ExpectedStamp = 1u;
  parameters.TaExpectedDonePointer = 1u;
  parameters.D3ExpectedDonePointer = 1u;
  memset(&job, 0x5a, sizeof(job));
  job_before = job;

  assert(!AppleAgxExp208BuildJob(&parameters, objects, 2u, relocations, 2u,
                                 &job));
  assert(memcmp(TestArena, before, sizeof(before)) == 0);
  assert(memcmp(&job, &job_before, sizeof(job)) == 0);
}

static void TestUnknownInputsFailClosed(void) {
  APPLE_AGX_EXP208_JOB_PARAMETERS parameters;
  APPLE_AGX_BACKEND_JOB_IMAGE job;
  APPLE_AGX_EXP208_RELOCATION_OBJECT object;
  APPLE_AGX_EXP208_RELOCATION relocation;

  memset(&parameters, 0, sizeof(parameters));
  parameters.ArenaGpuAddress = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  parameters.ArenaBytes = APPLE_AGX_EXP208_ARENA_BYTES;
  parameters.TaEvent = 1u;
  parameters.D3Event = 2u;
  parameters.TaExpectedStamp = 1u;
  parameters.D3ExpectedStamp = 1u;
  parameters.TaExpectedDonePointer = 1u;
  parameters.D3ExpectedDonePointer = 1u;
  memset(&object, 0, sizeof(object));
  object.GpuVa = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  object.Size = sizeof(TestArena);
  object.Data = TestArena;
  memset(&relocation, 0, sizeof(relocation));
  relocation.SourceObject = 0u;
  relocation.TargetObject = 0u;

  object.GpuVa = 0x1504000000ULL;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
  object.GpuVa = APPLE_AGX_EXP208_ARENA_GPU_BASE;
  parameters.TaEvent = 128u;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
  parameters.TaEvent = 1u;
  parameters.D3ExpectedStamp = 0u;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
  parameters.D3ExpectedStamp = 1u;
  parameters.D3Event = parameters.TaEvent;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
  parameters.D3Event = 2u;
  parameters.D3ExpectedDonePointer = 0x500u;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
  parameters.D3ExpectedDonePointer = 1u;
  relocation.Encoding = 99u;
  assert(!AppleAgxExp208BuildJob(&parameters, &object, 1u, &relocation, 1u,
                                 &job));
}

int main(void) {
  TestManifestAndJob();
  TestRelocationFailureIsTransactional();
  TestUnknownInputsFailClosed();
  puts("apple_agx_exp208_adapter_test: ok");
  return 0;
}
