#include "apple_agx_backend_runtime.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum {
  OP_MAP = 1,
  OP_MATERIALIZE,
  OP_POWER_ON,
  OP_CREATE_FW_UAT,
  OP_BOOT_ASC,
  OP_START_FW_EP,
  OP_START_DB_EP,
  OP_PUBLISH_INITDATA,
  OP_SEND_INITDATA,
  OP_DEVCTRL_INIT,
  OP_IDLE_TS,
  OP_HEARTBEAT,
  OP_PUBLISH_CONTEXT,
  OP_CREATE_QUEUES,
  OP_RESOLVE,
  OP_RELOCATE,
  OP_FLUSH,
  OP_RUN_3D,
  OP_RUN_TA,
  OP_STOP_QUEUES,
  OP_DESTROY_QUEUES,
  OP_UNPUBLISH_CONTEXT,
  OP_UNPUBLISH_INITDATA,
  OP_STOP_DB_EP,
  OP_STOP_FW_EP,
  OP_STOP_ASC,
  OP_DESTROY_FW_UAT,
  OP_POWER_OFF,
  OP_UNMAP,
  OP_COMPLETE
};

typedef struct _FAKE_BACKEND {
  unsigned int Operations[128];
  unsigned int OperationCount;
  unsigned int FailOperation;
  unsigned char Arena[4096];
  unsigned char SubmissionBytes[64];
  unsigned int CompletionFence;
  APPLE_AGX_BACKEND_COMPLETION_STATUS CompletionStatus;
  unsigned int CompletionCount;
} FAKE_BACKEND;

static unsigned char FakeRecord(FAKE_BACKEND *Fake, unsigned int Operation) {
  assert(Fake->OperationCount < 128u);
  Fake->Operations[Fake->OperationCount++] = Operation;
  return Fake->FailOperation == Operation ? 0u : 1u;
}

static APPLE_AGX_FW_U64 FakeNowMs(void *Context) {
  (void)Context;
  return 1000ULL;
}

#define FW_SIMPLE(name, operation)                                             \
  static APPLE_AGX_FW_BOOL name(void *Context, APPLE_AGX_FW_U64 Deadline) {   \
    (void)Deadline;                                                           \
    return FakeRecord((FAKE_BACKEND *)Context, operation);                    \
  }

FW_SIMPLE(FakePowerOn, OP_POWER_ON)
FW_SIMPLE(FakeCreateFirmwareUat, OP_CREATE_FW_UAT)
FW_SIMPLE(FakeBootAsc, OP_BOOT_ASC)
FW_SIMPLE(FakeSendDeviceControlInit, OP_DEVCTRL_INIT)
FW_SIMPLE(FakeUpdateIdleTimestamp, OP_IDLE_TS)
FW_SIMPLE(FakeObserveHeartbeat, OP_HEARTBEAT)
FW_SIMPLE(FakeUnpublishInitdata, OP_UNPUBLISH_INITDATA)
FW_SIMPLE(FakeStopAsc, OP_STOP_ASC)
FW_SIMPLE(FakeDestroyFirmwareUat, OP_DESTROY_FW_UAT)
FW_SIMPLE(FakePowerOff, OP_POWER_OFF)

static APPLE_AGX_FW_BOOL FakeStartEndpoint(void *Context,
                                           APPLE_AGX_FW_U32 Endpoint,
                                           APPLE_AGX_FW_U64 Deadline) {
  (void)Deadline;
  return FakeRecord((FAKE_BACKEND *)Context,
                    Endpoint == J313_AGX_G2_FIRMWARE_ENDPOINT ? OP_START_FW_EP
                                                             : OP_START_DB_EP);
}

static APPLE_AGX_FW_BOOL FakeStopEndpoint(void *Context,
                                          APPLE_AGX_FW_U32 Endpoint,
                                          APPLE_AGX_FW_U64 Deadline) {
  (void)Deadline;
  return FakeRecord((FAKE_BACKEND *)Context,
                    Endpoint == J313_AGX_G2_FIRMWARE_ENDPOINT ? OP_STOP_FW_EP
                                                             : OP_STOP_DB_EP);
}

static APPLE_AGX_FW_BOOL FakePublishInitdata(void *Context,
                                             APPLE_AGX_FW_U64 Deadline,
                                             APPLE_AGX_FW_U64 *Address) {
  (void)Deadline;
  *Address = 0x100000000ULL;
  return FakeRecord((FAKE_BACKEND *)Context, OP_PUBLISH_INITDATA);
}

static APPLE_AGX_FW_BOOL FakeSendInitdata(void *Context,
                                          APPLE_AGX_FW_U64 Address,
                                          APPLE_AGX_FW_U64 Deadline) {
  (void)Address;
  (void)Deadline;
  return FakeRecord((FAKE_BACKEND *)Context, OP_SEND_INITDATA);
}

static void FakeRecordFirmwarePhase(void *Context,
                                    APPLE_AGX_FIRMWARE_PHASE Phase,
                                    APPLE_AGX_FW_U32 CompletedMask,
                                    APPLE_AGX_FIRMWARE_RESULT Result) {
  (void)Context;
  (void)Phase;
  (void)CompletedMask;
  (void)Result;
}

static APPLE_AGX_FIRMWARE_IO FakeFirmwareIo(FAKE_BACKEND *Fake) {
  APPLE_AGX_FIRMWARE_IO io;
  memset(&io, 0, sizeof(io));
  io.Context = Fake;
  io.NowMs = FakeNowMs;
  io.PowerOn = FakePowerOn;
  io.CreateFirmwareUat = FakeCreateFirmwareUat;
  io.BootAsc = FakeBootAsc;
  io.StartEndpoint = FakeStartEndpoint;
  io.PublishInitdata = FakePublishInitdata;
  io.SendInitdata = FakeSendInitdata;
  io.SendDeviceControlInit = FakeSendDeviceControlInit;
  io.UpdateIdleTimestamp = FakeUpdateIdleTimestamp;
  io.ObserveHeartbeat = FakeObserveHeartbeat;
  io.UnpublishInitdata = FakeUnpublishInitdata;
  io.StopEndpoint = FakeStopEndpoint;
  io.StopAsc = FakeStopAsc;
  io.DestroyFirmwareUat = FakeDestroyFirmwareUat;
  io.PowerOff = FakePowerOff;
  io.RecordPhase = FakeRecordFirmwarePhase;
  return io;
}

static APPLE_AGX_BACKEND_BOOL FakeMap(void *Context, void **CpuAddress,
                                      APPLE_AGX_BACKEND_U64 *GpuAddress,
                                      APPLE_AGX_BACKEND_U32 *Bytes) {
  FAKE_BACKEND *fake = Context;
  *CpuAddress = fake->Arena;
  *GpuAddress = 0x1503800000ULL;
  *Bytes = sizeof(fake->Arena);
  return FakeRecord(fake, OP_MAP);
}

static APPLE_AGX_BACKEND_BOOL FakeUnmap(void *Context, void *CpuAddress,
                                        APPLE_AGX_BACKEND_U32 Bytes) {
  FAKE_BACKEND *fake = Context;
  assert(CpuAddress == fake->Arena);
  assert(Bytes == sizeof(fake->Arena));
  return FakeRecord(fake, OP_UNMAP);
}

static APPLE_AGX_BACKEND_BOOL FakeResolve(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    const unsigned char **Bytes, APPLE_AGX_BACKEND_U32 *ByteCount) {
  FAKE_BACKEND *fake = Context;
  assert(Submission->PrivateDataStart == 8u);
  assert(Submission->PrivateDataEnd == 24u);
  *Bytes = fake->SubmissionBytes + 8u;
  *ByteCount = 16u;
  return FakeRecord(fake, OP_RESOLVE);
}

static APPLE_AGX_BACKEND_BOOL FakeFlush(void *Context, const void *Address,
                                        APPLE_AGX_BACKEND_U32 Bytes) {
  FAKE_BACKEND *fake = Context;
  assert(Address == fake->Arena);
  assert(Bytes == sizeof(fake->Arena));
  return FakeRecord(fake, OP_FLUSH);
}

static APPLE_AGX_BACKEND_BOOL FakeMaterialize(
    void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
    APPLE_AGX_BACKEND_IMAGE_ROOTS *Roots) {
  FAKE_BACKEND *fake = Context;
  assert(Arena == fake->Arena);
  assert(ArenaBytes == sizeof(fake->Arena));
  Roots->Ta[0] = 0x1503880000ULL;
  Roots->Ta[1] = 0x1503898000ULL;
  Roots->D3[0] = 0x1503870000ULL;
  Roots->D3[1] = 0x1503890000ULL;
  return FakeRecord(fake, OP_MATERIALIZE);
}

static APPLE_AGX_BACKEND_BOOL FakeRelocate(
    void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
    const APPLE_AGX_BACKEND_IMAGE_ROOTS *Roots,
    const unsigned char *SubmissionBytes,
    APPLE_AGX_BACKEND_U32 SubmissionByteCount,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  FAKE_BACKEND *fake = Context;
  assert(Arena == fake->Arena && ArenaBytes == sizeof(fake->Arena));
  assert(Roots->Ta[0] == 0x1503880000ULL);
  assert(SubmissionBytes == fake->SubmissionBytes + 8u);
  assert(SubmissionByteCount == 16u);
  assert(Submission->Fence == 77u);
  Job->TaWorkAddress = Roots->Ta[0];
  Job->D3WorkAddress = Roots->D3[0];
  Job->TaEvent = 5u;
  Job->D3Event = 6u;
  Job->TaExpectedStamp = 0x7a000100u;
  Job->D3ExpectedStamp = 0x3d000100u;
  Job->TaExpectedDonePointer = 1u;
  Job->D3ExpectedDonePointer = 1u;
  return FakeRecord(fake, OP_RELOCATE);
}

#define BACKEND_SIMPLE(name, operation)                                        \
  static APPLE_AGX_BACKEND_BOOL name(void *Context) {                         \
    return FakeRecord((FAKE_BACKEND *)Context, operation);                    \
  }

BACKEND_SIMPLE(FakePublishContext, OP_PUBLISH_CONTEXT)
BACKEND_SIMPLE(FakeUnpublishContext, OP_UNPUBLISH_CONTEXT)
BACKEND_SIMPLE(FakeCreateQueues, OP_CREATE_QUEUES)
BACKEND_SIMPLE(FakeDestroyQueues, OP_DESTROY_QUEUES)

static APPLE_AGX_BACKEND_BOOL FakeRun3d(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  assert(Job->D3WorkAddress == 0x1503870000ULL && Fence == 77u);
  return FakeRecord((FAKE_BACKEND *)Context, OP_RUN_3D);
}

static APPLE_AGX_BACKEND_BOOL FakeRunTa(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  assert(Job->TaWorkAddress == 0x1503880000ULL && Fence == 77u);
  return FakeRecord((FAKE_BACKEND *)Context, OP_RUN_TA);
}

static APPLE_AGX_BACKEND_BOOL FakeStopQueues(void *Context,
                                             APPLE_AGX_BACKEND_U32 Fence) {
  assert(Fence == 0u || Fence == 77u);
  return FakeRecord((FAKE_BACKEND *)Context, OP_STOP_QUEUES);
}

static void FakeComplete(void *Context, APPLE_AGX_BACKEND_U32 Fence,
                         APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  FAKE_BACKEND *fake = Context;
  (void)FakeRecord(fake, OP_COMPLETE);
  fake->CompletionFence = Fence;
  fake->CompletionStatus = Status;
  ++fake->CompletionCount;
}

static APPLE_AGX_BACKEND_IO FakeIo(FAKE_BACKEND *Fake) {
  APPLE_AGX_BACKEND_IO io;
  memset(&io, 0, sizeof(io));
  io.Context = Fake;
  io.Firmware = FakeFirmwareIo(Fake);
  io.Memory.Map = FakeMap;
  io.Memory.Unmap = FakeUnmap;
  io.Memory.Resolve = FakeResolve;
  io.Memory.FlushForDevice = FakeFlush;
  io.Image.Materialize = FakeMaterialize;
  io.Image.Relocate = FakeRelocate;
  io.RenderContext.Publish = FakePublishContext;
  io.RenderContext.Unpublish = FakeUnpublishContext;
  io.Queues.Create = FakeCreateQueues;
  io.Queues.Destroy = FakeDestroyQueues;
  io.Queues.Run3d = FakeRun3d;
  io.Queues.RunTa = FakeRunTa;
  io.Queues.Stop = FakeStopQueues;
  io.Complete = FakeComplete;
  return io;
}

static APPLE_AGX_BACKEND_SUBMISSION ValidSubmission(FAKE_BACKEND *Fake) {
  APPLE_AGX_BACKEND_SUBMISSION submission;
  memset(&submission, 0, sizeof(submission));
  submission.ContextIdentity = 3ULL;
  submission.PrivateData = Fake->SubmissionBytes;
  submission.PrivateDataBytes = sizeof(Fake->SubmissionBytes);
  submission.PrivateDataStart = 8u;
  submission.PrivateDataEnd = 24u;
  submission.Fence = 77u;
  return submission;
}

static void AssertOperation(const FAKE_BACKEND *Fake, unsigned int Index,
                            unsigned int Operation) {
  assert(Index < Fake->OperationCount);
  if (Fake->Operations[Index] != Operation)
    fprintf(stderr, "operation[%u]=%u, expected %u (count=%u)\n", Index,
            Fake->Operations[Index], Operation, Fake->OperationCount);
  assert(Fake->Operations[Index] == Operation);
}

static void TestStartSubmitJoinAndStop(void) {
  FAKE_BACKEND fake;
  APPLE_AGX_BACKEND_IO io;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_SUBMISSION submission;
  APPLE_AGX_BACKEND_OBSERVATION observation;
  memset(&fake, 0, sizeof(fake));
  io = FakeIo(&fake);
  submission = ValidSubmission(&fake);
  AppleAgxBackendRuntimeInitialize(&runtime, 3ULL);

  assert(AppleAgxBackendRuntimeStart(&runtime, &io) ==
         AppleAgxBackendRuntimeResultOk);
  assert(runtime.Phase == AppleAgxBackendRuntimeReady);
  AssertOperation(&fake, 0u, OP_MAP);
  AssertOperation(&fake, 1u, OP_MATERIALIZE);
  AssertOperation(&fake, 2u, OP_POWER_ON);
  AssertOperation(&fake, 12u, OP_PUBLISH_CONTEXT);
  AssertOperation(&fake, 13u, OP_CREATE_QUEUES);

  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultOk);
  assert(runtime.Phase == AppleAgxBackendRuntimeSubmitted);
  AssertOperation(&fake, 14u, OP_RESOLVE);
  AssertOperation(&fake, 15u, OP_RELOCATE);
  AssertOperation(&fake, 16u, OP_FLUSH);
  AssertOperation(&fake, 17u, OP_RUN_3D);
  AssertOperation(&fake, 18u, OP_RUN_TA);

  memset(&observation, 0, sizeof(observation));
  observation.Queue = AppleAgxBackendQueue3d;
  observation.Event = 6u;
  observation.Stamp = 0x3d000100u;
  observation.DonePointer = 1u;
  observation.Status = AppleAgxBackendObservationComplete;
  assert(AppleAgxBackendRuntimeObserve(&runtime, &observation) ==
         AppleAgxBackendRuntimeResultOk);
  assert(fake.CompletionCount == 0u);

  observation.Queue = AppleAgxBackendQueueTa;
  observation.Event = 5u;
  observation.Stamp = 0x7a000100u;
  assert(AppleAgxBackendRuntimeObserve(&runtime, &observation) ==
         AppleAgxBackendRuntimeResultOk);
  assert(fake.CompletionCount == 1u);
  assert(fake.CompletionFence == 77u);
  assert(fake.CompletionStatus == AppleAgxBackendCompletionSuccess);
  assert(runtime.Phase == AppleAgxBackendRuntimeReady);

  assert(AppleAgxBackendRuntimeStop(&runtime) ==
         AppleAgxBackendRuntimeResultOk);
  assert(runtime.Phase == AppleAgxBackendRuntimeStopped);
  AssertOperation(&fake, fake.OperationCount - 10u, OP_STOP_QUEUES);
  AssertOperation(&fake, fake.OperationCount - 9u, OP_DESTROY_QUEUES);
  AssertOperation(&fake, fake.OperationCount - 8u, OP_UNPUBLISH_CONTEXT);
  AssertOperation(&fake, fake.OperationCount - 1u, OP_UNMAP);
}

static void TestStartFailureRollsBack(void) {
  FAKE_BACKEND fake;
  APPLE_AGX_BACKEND_IO io;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  memset(&fake, 0, sizeof(fake));
  fake.FailOperation = OP_CREATE_QUEUES;
  io = FakeIo(&fake);
  AppleAgxBackendRuntimeInitialize(&runtime, 3ULL);
  assert(AppleAgxBackendRuntimeStart(&runtime, &io) ==
         AppleAgxBackendRuntimeResultQueueFailed);
  assert(runtime.Phase == AppleAgxBackendRuntimeStopped);
  AssertOperation(&fake, fake.OperationCount - 8u, OP_UNPUBLISH_CONTEXT);
  AssertOperation(&fake, fake.OperationCount - 1u, OP_UNMAP);
}

static void TestInvalidSubmissionAndBusyAreRejected(void) {
  FAKE_BACKEND fake;
  APPLE_AGX_BACKEND_IO io;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_SUBMISSION submission;
  memset(&fake, 0, sizeof(fake));
  io = FakeIo(&fake);
  AppleAgxBackendRuntimeInitialize(&runtime, 3ULL);
  assert(AppleAgxBackendRuntimeStart(&runtime, &io) ==
         AppleAgxBackendRuntimeResultOk);
  submission = ValidSubmission(&fake);
  submission.Fence = 0u;
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultInvalidArgument);
  submission = ValidSubmission(&fake);
  submission.ContextIdentity = 4ULL;
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultInvalidArgument);
  submission = ValidSubmission(&fake);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultOk);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultBusy);
  assert(AppleAgxBackendRuntimeStop(&runtime) ==
         AppleAgxBackendRuntimeResultOk);
  assert(fake.CompletionCount == 1u);
  assert(fake.CompletionFence == 77u);
  assert(fake.CompletionStatus == AppleAgxBackendCompletionCancelled);
}

static void TestPartialPublishFaultsExactFence(void) {
  FAKE_BACKEND fake;
  APPLE_AGX_BACKEND_IO io;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_SUBMISSION submission;
  memset(&fake, 0, sizeof(fake));
  fake.FailOperation = OP_RUN_TA;
  io = FakeIo(&fake);
  submission = ValidSubmission(&fake);
  AppleAgxBackendRuntimeInitialize(&runtime, 3ULL);
  assert(AppleAgxBackendRuntimeStart(&runtime, &io) ==
         AppleAgxBackendRuntimeResultOk);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultQueueFailed);
  assert(runtime.Phase == AppleAgxBackendRuntimeFailed);
  assert(fake.CompletionCount == 1u);
  assert(fake.CompletionFence == 77u);
  assert(fake.CompletionStatus == AppleAgxBackendCompletionFaulted);
  assert(AppleAgxBackendRuntimeStop(&runtime) ==
         AppleAgxBackendRuntimeResultOk);
  assert(fake.CompletionCount == 1u);
}

static void TestFaultCompletesExactFenceOnce(void) {
  FAKE_BACKEND fake;
  APPLE_AGX_BACKEND_IO io;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_SUBMISSION submission;
  APPLE_AGX_BACKEND_OBSERVATION observation;
  memset(&fake, 0, sizeof(fake));
  io = FakeIo(&fake);
  submission = ValidSubmission(&fake);
  AppleAgxBackendRuntimeInitialize(&runtime, 3ULL);
  assert(AppleAgxBackendRuntimeStart(&runtime, &io) ==
         AppleAgxBackendRuntimeResultOk);
  assert(AppleAgxBackendRuntimeSubmit(&runtime, &submission) ==
         AppleAgxBackendRuntimeResultOk);
  memset(&observation, 0, sizeof(observation));
  observation.Queue = AppleAgxBackendQueueTa;
  observation.Status = AppleAgxBackendObservationFault;
  assert(AppleAgxBackendRuntimeObserve(&runtime, &observation) ==
         AppleAgxBackendRuntimeResultFaulted);
  assert(fake.CompletionCount == 1u);
  assert(fake.CompletionFence == 77u);
  assert(fake.CompletionStatus == AppleAgxBackendCompletionFaulted);
  assert(AppleAgxBackendRuntimeObserve(&runtime, &observation) ==
         AppleAgxBackendRuntimeResultInvalidState);
  assert(fake.CompletionCount == 1u);
  assert(AppleAgxBackendRuntimeStop(&runtime) ==
         AppleAgxBackendRuntimeResultOk);
}

int main(void) {
  TestStartSubmitJoinAndStop();
  TestStartFailureRollsBack();
  TestInvalidSubmissionAndBusyAreRejected();
  TestPartialPublishFaultsExactFence();
  TestFaultCompletesExactFenceOnce();
  puts("apple_agx_backend_runtime_test: ok");
  return 0;
}
