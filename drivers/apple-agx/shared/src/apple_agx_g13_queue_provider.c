#include "apple_agx_g13_queue_provider.h"

#define APPLE_AGX_G13_PROVIDER_NULL ((void *)0)

static void AppleAgxG13ProviderZero(void *Address,
                                    APPLE_AGX_BACKEND_U32 Bytes) {
  unsigned char *bytes = (unsigned char *)Address;
  APPLE_AGX_BACKEND_U32 index;
  for (index = 0u; index < Bytes; ++index)
    bytes[index] = 0u;
}

static void AppleAgxG13ProviderClearStaged(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider) {
  AppleAgxG13ProviderZero(&Provider->Staged3d,
                          (APPLE_AGX_BACKEND_U32)sizeof(Provider->Staged3d));
  Provider->PendingFence = 0u;
  Provider->FailureQuiesced = APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderExpectedDone(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_G13_QUEUE_BINDING *Binding,
    APPLE_AGX_BACKEND_U32 Expected) {
  APPLE_AGX_BACKEND_U32 current;
  APPLE_AGX_BACKEND_U32 next;
  if (Expected >= Binding->RingCapacity)
    return APPLE_AGX_BACKEND_FALSE;
  current = Provider->RuntimeIo.ReadU32(Provider->RuntimeIo.Context,
                                        Binding->CpuWritePointer);
  if (current >= Binding->RingCapacity)
    return APPLE_AGX_BACKEND_FALSE;
  next = current + 1u;
  if (next >= Binding->RingCapacity)
    next = 0u;
  return next == Expected ? APPLE_AGX_BACKEND_TRUE
                          : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13Provider3dValid(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  return Job != APPLE_AGX_G13_PROVIDER_NULL && Job->D3WorkAddress != 0ULL &&
         (Job->D3WorkAddress & 0x1fULL) == 0ULL &&
         Job->D3Event == Provider->Config.D3.EventNumber &&
         Job->D3ExpectedStamp != 0u &&
         AppleAgxG13ProviderExpectedDone(
             Provider, &Provider->Config.D3, Job->D3ExpectedDonePointer);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderTaValid(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  return Job != APPLE_AGX_G13_PROVIDER_NULL && Job->TaWorkAddress != 0ULL &&
         (Job->TaWorkAddress & 0x1fULL) == 0ULL &&
         Job->TaEvent == Provider->Config.Ta.EventNumber &&
         Job->TaExpectedStamp != 0u &&
         AppleAgxG13ProviderExpectedDone(
             Provider, &Provider->Config.Ta, Job->TaExpectedDonePointer);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13Provider3dMatches(
    const APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  return Job->D3WorkAddress == Provider->Staged3d.WorkAddress &&
         Job->D3Event == Provider->Staged3d.Event &&
         Job->D3ExpectedStamp == Provider->Staged3d.ExpectedStamp &&
         Job->D3ExpectedDonePointer ==
             Provider->Staged3d.ExpectedDonePointer;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderCreate(void *Context) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL ||
      provider->Phase != AppleAgxG13QueueProviderInitialized ||
      provider->RuntimeIo.Quiesce == APPLE_AGX_G13_PROVIDER_NULL ||
      AppleAgxG13QueueRuntimeInitialize(&provider->Runtime, &provider->Config,
                                        &provider->RuntimeIo) !=
          AppleAgxG13QueueRuntimeResultOk)
    return APPLE_AGX_BACKEND_FALSE;
  provider->Phase = AppleAgxG13QueueProviderCreated;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderDestroy(void *Context) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL)
    return APPLE_AGX_BACKEND_FALSE;
  if (provider->Phase == AppleAgxG13QueueProviderInitialized)
    return APPLE_AGX_BACKEND_TRUE;
  if (provider->Phase != AppleAgxG13QueueProviderCreated)
    return APPLE_AGX_BACKEND_FALSE;
  if (AppleAgxG13QueueRuntimeReset(&provider->Runtime) !=
      AppleAgxG13QueueRuntimeResultOk)
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxG13ProviderClearStaged(provider);
  provider->Phase = AppleAgxG13QueueProviderInitialized;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderRun3d(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL || Fence == 0u ||
      provider->Phase != AppleAgxG13QueueProviderCreated ||
      !AppleAgxG13Provider3dValid(provider, Job))
    return APPLE_AGX_BACKEND_FALSE;
  provider->Staged3d.WorkAddress = Job->D3WorkAddress;
  provider->Staged3d.Event = Job->D3Event;
  provider->Staged3d.ExpectedStamp = Job->D3ExpectedStamp;
  provider->Staged3d.ExpectedDonePointer = Job->D3ExpectedDonePointer;
  provider->PendingFence = Fence;
  provider->Phase = AppleAgxG13QueueProvider3dStaged;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderRunTa(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  APPLE_AGX_G13_QUEUE_RUNTIME_SUBMISSION submission;
  APPLE_AGX_G13_QUEUE_RUNTIME_RESULT result;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL || Job == APPLE_AGX_G13_PROVIDER_NULL ||
      provider->Phase != AppleAgxG13QueueProvider3dStaged ||
      Fence != provider->PendingFence ||
      !AppleAgxG13Provider3dMatches(provider, Job) ||
      !AppleAgxG13Provider3dValid(provider, Job) ||
      !AppleAgxG13ProviderTaValid(provider, Job))
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxG13ProviderZero(&submission,
                          (APPLE_AGX_BACKEND_U32)sizeof(submission));
  if (!provider->ProviderIo.BuildSubmission(
          provider->ProviderIo.Context, Job, Fence, &submission))
    return APPLE_AGX_BACKEND_FALSE;
  submission.Fence = Fence;
  submission.D3.GpuAddress = provider->Staged3d.WorkAddress;
  submission.D3.ExpectedStamp = provider->Staged3d.ExpectedStamp;
  submission.Ta.GpuAddress = Job->TaWorkAddress;
  submission.Ta.ExpectedStamp = Job->TaExpectedStamp;
  result = AppleAgxG13QueueRuntimeSubmit(&provider->Runtime, &submission);
  if (result != AppleAgxG13QueueRuntimeResultOk) {
    if (provider->Runtime.Phase == AppleAgxG13QueueRuntimeFaulted) {
      provider->FailureQuiesced =
          result == AppleAgxG13QueueRuntimeResultResetFailed
              ? APPLE_AGX_BACKEND_FALSE
              : APPLE_AGX_BACKEND_TRUE;
      provider->Phase = AppleAgxG13QueueProviderFaulted;
    }
    return APPLE_AGX_BACKEND_FALSE;
  }
  provider->Phase = AppleAgxG13QueueProviderSubmitted;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderRestoreAfterQuiesce(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider) {
  if (AppleAgxG13QueueRuntimeReset(&Provider->Runtime) !=
      AppleAgxG13QueueRuntimeResultOk)
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxG13ProviderClearStaged(Provider);
  Provider->Phase = AppleAgxG13QueueProviderCreated;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderStop(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  APPLE_AGX_G13_QUEUE_RUNTIME_COMPLETION completion;
  APPLE_AGX_G13_QUEUE_RUNTIME_RESULT result;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL)
    return APPLE_AGX_BACKEND_FALSE;
  if (Fence == 0u)
    return provider->Phase == AppleAgxG13QueueProviderCreated &&
                   provider->PendingFence == 0u
               ? APPLE_AGX_BACKEND_TRUE
               : APPLE_AGX_BACKEND_FALSE;
  if (Fence != provider->PendingFence)
    return APPLE_AGX_BACKEND_FALSE;
  if (provider->Phase == AppleAgxG13QueueProvider3dStaged) {
    AppleAgxG13ProviderClearStaged(provider);
    provider->Phase = AppleAgxG13QueueProviderCreated;
    return APPLE_AGX_BACKEND_TRUE;
  }
  if (provider->Phase == AppleAgxG13QueueProviderFaulted) {
    if (!provider->FailureQuiesced)
      return APPLE_AGX_BACKEND_FALSE;
    return AppleAgxG13ProviderRestoreAfterQuiesce(provider);
  }
  if (provider->Phase != AppleAgxG13QueueProviderSubmitted)
    return APPLE_AGX_BACKEND_FALSE;
  result = AppleAgxG13QueueRuntimeCancel(&provider->Runtime, Fence);
  if (result == AppleAgxG13QueueRuntimeResultResetFailed) {
    provider->FailureQuiesced = APPLE_AGX_BACKEND_FALSE;
    provider->Phase = AppleAgxG13QueueProviderFaulted;
    return APPLE_AGX_BACKEND_FALSE;
  }
  if (result != AppleAgxG13QueueRuntimeResultCancelled ||
      !AppleAgxG13QueueRuntimeTakeCompletion(&provider->Runtime, &completion) ||
      completion.Fence != Fence ||
      completion.Status != AppleAgxG13QueueCompletionCancelled)
    return APPLE_AGX_BACKEND_FALSE;
  provider->FailureQuiesced = APPLE_AGX_BACKEND_TRUE;
  return AppleAgxG13ProviderRestoreAfterQuiesce(provider);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxG13ProviderReset(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_G13_QUEUE_PROVIDER *provider =
      (APPLE_AGX_G13_QUEUE_PROVIDER *)Context;
  if (provider == APPLE_AGX_G13_PROVIDER_NULL || Fence == 0u ||
      Fence != provider->PendingFence)
    return APPLE_AGX_BACKEND_FALSE;
  if (provider->Phase == AppleAgxG13QueueProvider3dStaged) {
    AppleAgxG13ProviderClearStaged(provider);
    provider->Phase = AppleAgxG13QueueProviderCreated;
    return APPLE_AGX_BACKEND_TRUE;
  }
  if (provider->Phase == AppleAgxG13QueueProviderFaulted &&
      !provider->FailureQuiesced)
    return APPLE_AGX_BACKEND_FALSE;
  if (provider->Phase != AppleAgxG13QueueProviderSubmitted &&
      provider->Phase != AppleAgxG13QueueProviderFaulted)
    return APPLE_AGX_BACKEND_FALSE;
  return AppleAgxG13ProviderRestoreAfterQuiesce(provider);
}

APPLE_AGX_BACKEND_BOOL AppleAgxG13QueueProviderInitialize(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_G13_QUEUE_RUNTIME_CONFIG *Config,
    const APPLE_AGX_G13_QUEUE_RUNTIME_IO *RuntimeIo,
    const APPLE_AGX_G13_QUEUE_PROVIDER_IO *ProviderIo) {
  if (Provider == APPLE_AGX_G13_PROVIDER_NULL ||
      Config == APPLE_AGX_G13_PROVIDER_NULL ||
      RuntimeIo == APPLE_AGX_G13_PROVIDER_NULL ||
      ProviderIo == APPLE_AGX_G13_PROVIDER_NULL ||
      ProviderIo->BuildSubmission == APPLE_AGX_G13_PROVIDER_NULL)
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxG13ProviderZero(Provider,
                          (APPLE_AGX_BACKEND_U32)sizeof(*Provider));
  Provider->Config = *Config;
  Provider->RuntimeIo = *RuntimeIo;
  Provider->ProviderIo = *ProviderIo;
  Provider->Phase = AppleAgxG13QueueProviderInitialized;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxG13QueueProviderInstall(
    APPLE_AGX_BACKEND_IO *Io) {
  if (Io == APPLE_AGX_G13_PROVIDER_NULL ||
      Io->Context == APPLE_AGX_G13_PROVIDER_NULL)
    return APPLE_AGX_BACKEND_FALSE;
  Io->Queues.Create = AppleAgxG13ProviderCreate;
  Io->Queues.Destroy = AppleAgxG13ProviderDestroy;
  Io->Queues.Run3d = AppleAgxG13ProviderRun3d;
  Io->Queues.RunTa = AppleAgxG13ProviderRunTa;
  Io->Queues.Stop = AppleAgxG13ProviderStop;
  Io->Queues.Reset = AppleAgxG13ProviderReset;
  return APPLE_AGX_BACKEND_TRUE;
}

static void AppleAgxG13ProviderAppendObservation(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    APPLE_AGX_G13_QUEUE_PROVIDER_EVENT_BATCH *Batch,
    APPLE_AGX_BACKEND_QUEUE Queue,
    const APPLE_AGX_G13_QUEUE_BINDING *Binding,
    const APPLE_AGX_G13_QUEUE_PENDING *Pending) {
  APPLE_AGX_BACKEND_OBSERVATION *observation =
      &Batch->Observations[Batch->ObservationCount++];
  observation->Queue = Queue;
  observation->Event = Pending->EventNumber;
  observation->Stamp = Provider->RuntimeIo.ReadU32(
      Provider->RuntimeIo.Context, Binding->Stamp);
  observation->DonePointer = Provider->RuntimeIo.ReadU32(
      Provider->RuntimeIo.Context, Binding->GpuDonePointer);
  observation->Status = AppleAgxBackendObservationComplete;
}

APPLE_AGX_BACKEND_BOOL AppleAgxG13QueueProviderIngestEvent(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider, const unsigned char *Message,
    APPLE_AGX_BACKEND_U32 MessageBytes,
    APPLE_AGX_G13_QUEUE_PROVIDER_EVENT_BATCH *Batch) {
  APPLE_AGX_BACKEND_BOOL d3WasComplete;
  APPLE_AGX_BACKEND_BOOL taWasComplete;
  APPLE_AGX_G13_QUEUE_RUNTIME_RESULT result;
  APPLE_AGX_G13_QUEUE_RUNTIME_COMPLETION completion;
  if (Provider == APPLE_AGX_G13_PROVIDER_NULL ||
      Message == APPLE_AGX_G13_PROVIDER_NULL ||
      Batch == APPLE_AGX_G13_PROVIDER_NULL ||
      Provider->Phase != AppleAgxG13QueueProviderSubmitted)
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxG13ProviderZero(Batch, (APPLE_AGX_BACKEND_U32)sizeof(*Batch));
  d3WasComplete = Provider->Runtime.D3Pending.Complete;
  taWasComplete = Provider->Runtime.TaPending.Complete;
  result = AppleAgxG13QueueRuntimeHandleEvent(&Provider->Runtime, Message,
                                              MessageBytes);
  if (result == AppleAgxG13QueueRuntimeResultInvalidArgument ||
      result == AppleAgxG13QueueRuntimeResultInvalidState ||
      result == AppleAgxG13QueueRuntimeResultResetFailed) {
    if (result == AppleAgxG13QueueRuntimeResultResetFailed)
      Provider->Phase = AppleAgxG13QueueProviderFaulted;
    return APPLE_AGX_BACKEND_FALSE;
  }
  if (!d3WasComplete && Provider->Runtime.D3Pending.Complete)
    AppleAgxG13ProviderAppendObservation(
        Provider, Batch, AppleAgxBackendQueue3d, &Provider->Config.D3,
        &Provider->Runtime.D3Pending);
  if (!taWasComplete && Provider->Runtime.TaPending.Complete)
    AppleAgxG13ProviderAppendObservation(
        Provider, Batch, AppleAgxBackendQueueTa, &Provider->Config.Ta,
        &Provider->Runtime.TaPending);
  if (!AppleAgxG13QueueRuntimeTakeCompletion(&Provider->Runtime, &completion))
    return APPLE_AGX_BACKEND_TRUE;
  if (completion.Fence != Provider->PendingFence)
    return APPLE_AGX_BACKEND_FALSE;
  Batch->CompletedFence = completion.Fence;
  if (completion.Status == AppleAgxG13QueueCompletionSuccess) {
    AppleAgxG13ProviderClearStaged(Provider);
    Provider->Phase = AppleAgxG13QueueProviderCreated;
    return APPLE_AGX_BACKEND_TRUE;
  }
  Batch->ObservationCount = 1u;
  AppleAgxG13ProviderZero(&Batch->Observations[0],
      (APPLE_AGX_BACKEND_U32)sizeof(Batch->Observations[0]));
  Batch->Observations[0].Status = AppleAgxBackendObservationFault;
  Provider->FailureQuiesced = APPLE_AGX_BACKEND_TRUE;
  Provider->Phase = AppleAgxG13QueueProviderFaulted;
  return APPLE_AGX_BACKEND_TRUE;
}

