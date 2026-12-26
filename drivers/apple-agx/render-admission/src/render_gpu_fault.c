#include "render_gpu_fault.h"

static void AdmissionGpuFaultZero(void *Bytes, unsigned int Count) {
  unsigned char *bytes = (unsigned char *)Bytes;
  unsigned int index;
  for (index = 0u; index < Count; ++index)
    bytes[index] = 0u;
}

void AdmissionGpuFaultReceiptInitialize(ADMISSION_GPU_FAULT_RECEIPT *Receipt) {
  if (Receipt == (ADMISSION_GPU_FAULT_RECEIPT *)0)
    return;
  AdmissionGpuFaultZero(Receipt, (unsigned int)sizeof(*Receipt));
  Receipt->Version = ADMISSION_GPU_FAULT_RECEIPT_VERSION;
  Receipt->Bytes = (unsigned int)sizeof(*Receipt);
}

void AdmissionGpuFaultReceiptRecord(ADMISSION_GPU_FAULT_RECEIPT *Receipt,
    ADMISSION_GPU_FAULT_EVENT *Event) {
  if (Receipt == (ADMISSION_GPU_FAULT_RECEIPT *)0 ||
      Event == (ADMISSION_GPU_FAULT_EVENT *)0 ||
      Receipt->Version != ADMISSION_GPU_FAULT_RECEIPT_VERSION ||
      Receipt->Events == 0xffffffffu)
    return;
  Event->Sequence = ++Receipt->Events;
  if (Event->Flags & ADMISSION_GPU_FAULT_RESUMED)
    ++Receipt->Resumed;
  else
    ++Receipt->NotHalted;
  if (Event->Flags & ADMISSION_GPU_FAULT_INFO_VALID) {
    if (Receipt->ValidFaults++ == 0u)
      Receipt->FirstValid = *Event;
  }
  if (Event->Sequence == 1u)
    Receipt->First = *Event;
  Receipt->Last = *Event;
}

unsigned int AdmissionGpuResetFailureClass(unsigned int Quiesce,
    unsigned int RtkitCrashed, unsigned int Halted,
    unsigned int RecoveryPending) {
  /* Only a wait this thread ran to a failed end has a class: the outcomes
   * None/Ended/Unsubmitted succeeded, Worker and State never owned the
   * runtime, so its firmware words were not this thread's to read. */
  if (Quiesce != (unsigned int)AdmissionGpuResetQuiesceTimeout &&
      Quiesce != (unsigned int)AdmissionGpuResetQuiescePoll &&
      Quiesce != (unsigned int)AdmissionGpuResetQuiesceBackend)
    return ADMISSION_GPU_RESET_CLASS_NONE;
  if (RtkitCrashed != 0u)
    return ADMISSION_GPU_RESET_CLASS_F2;
  if ((Halted != 0u && Halted != 0xffffffffu) || RecoveryPending != 0u)
    return ADMISSION_GPU_RESET_CLASS_F1;
  return ADMISSION_GPU_RESET_CLASS_F3;
}

unsigned int AdmissionTdrHaltRecoverStep(unsigned int HaltSent,
    unsigned int SendOk, unsigned int Acked) {
  if (HaltSent == 0u)
    return ADMISSION_TDR_RECOVER_SKIP_HALT;
  if (SendOk == 0u)
    return ADMISSION_TDR_RECOVER_SKIP_SEND;
  if (Acked == 0u)
    return ADMISSION_TDR_RECOVER_SKIP_NOT_ACKED;
  return ADMISSION_TDR_RECOVER_SKIP_NONE;
}

unsigned int AdmissionGpuHaltAlreadyResumed(const ADMISSION_GPU_HALT_STATE *State) {
  return State->Halted == 0u && State->Resumed != 0u &&
         State->HaltCount == State->ResumedHaltCount ? 1u : 0u;
}

unsigned int AdmissionGpuFaultInfoSkip(const ADMISSION_GPU_HALT_STATE *State,
    unsigned int HostHalt, unsigned int Resetting, unsigned int SwitchOn,
    unsigned int SgxMapped) {
  if (HostHalt != 0u)
    return ADMISSION_GPU_FAULT_SKIP_HOST_HALT;
  if (AdmissionGpuHaltAlreadyResumed(State) != 0u)
    return ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN;
  if (State->Halted == 0u)
    return ADMISSION_GPU_FAULT_SKIP_NOT_HALTED;
  if (State->Resume != 0u ||
      (State->Resumed != 0u && State->HaltCount == State->ResumedHaltCount))
    return ADMISSION_GPU_FAULT_SKIP_RESUME_GIVEN;
  if (Resetting != 0u)
    return ADMISSION_GPU_FAULT_SKIP_RESETTING;
  if (SwitchOn == 0u)
    return ADMISSION_GPU_FAULT_SKIP_SWITCH_OFF;
  return SgxMapped == 0u ? ADMISSION_GPU_FAULT_SKIP_NO_SGX
                         : ADMISSION_GPU_FAULT_SKIP_NONE;
}

unsigned int AdmissionTdrHaltRecoverOutcome(
    const ADMISSION_GPU_TDR_HALT_RECOVER *Recover, unsigned int Entry,
    unsigned int ResetSucceeded) {
  if (Recover == (const ADMISSION_GPU_TDR_HALT_RECOVER *)0)
    return ADMISSION_TDR_RECOVER_OUTCOME_NONE;
  if (Recover->Outcome != ADMISSION_TDR_RECOVER_OUTCOME_PENDING ||
      Entry != ADMISSION_GPU_RESET_ADAPTER)
    return Recover->Outcome;
  if (ResetSucceeded != 0u)
    return ADMISSION_TDR_RECOVER_OUTCOME_RESET_SUCCEEDED;
  if (Recover->QuiesceEnd == 0u)
    return ADMISSION_TDR_RECOVER_OUTCOME_UNOBSERVED;
  if (Recover->AtQuiesceEnd[2] != 0u)
    return ADMISSION_TDR_RECOVER_OUTCOME_STILL_HALTED;
  return ADMISSION_TDR_RECOVER_OUTCOME_JOB_SILENT;
}

unsigned int AdmissionTdrHaltRecoverHungQueue(
    const ADMISSION_GPU_RECOVERY_SNAPSHOT *Before) {
  unsigned int index;
  if (Before == (const ADMISSION_GPU_RECOVERY_SNAPSHOT *)0 ||
      Before->Captured == 0u || (Before->QueueMask & 7u) == 0u)
    return ADMISSION_TDR_RECOVER_NO_QUEUE;
  for (index = 0u; index < 3u; ++index)
    if ((Before->QueueMask & (1u << index)) != 0u &&
        (Before->Queues[index].ReadMask & 2u) != 0u &&
        Before->Queues[index].Done != Before->Queues[index].ExpectedDone)
      return index;
  for (index = 0u; index < 3u; ++index)
    if ((Before->QueueMask & (1u << index)) != 0u)
      return index;
  return ADMISSION_TDR_RECOVER_NO_QUEUE;
}

unsigned int AdmissionTdrHaltRecoverJobEnded(
    const ADMISSION_GPU_RECOVERY_SNAPSHOT *Before) {
  unsigned int index;
  if (Before == (const ADMISSION_GPU_RECOVERY_SNAPSHOT *)0 ||
      Before->Captured == 0u || (Before->QueueMask & 7u) == 0u)
    return 0u;
  for (index = 0u; index < 3u; ++index)
    if ((Before->QueueMask & (1u << index)) != 0u &&
        ((Before->Queues[index].ReadMask & 6u) != 6u ||
         Before->Queues[index].Done != Before->Queues[index].ExpectedDone ||
         Before->Queues[index].Done != Before->Queues[index].Write))
      return 0u;
  return 1u;
}

ADMISSION_GPU_HANG_JOB *AdmissionGpuHangJobSlot(ADMISSION_GPU_HANG_JOB *Slots,
    unsigned int *Next, unsigned int Fence, unsigned int Restart) {
  static const ADMISSION_GPU_HANG_JOB empty = {0};
  ADMISSION_GPU_HANG_JOB *slot = (ADMISSION_GPU_HANG_JOB *)0;
  unsigned int index;
  for (index = 0u; index < ADMISSION_GPU_HANG_JOB_SLOTS; ++index)
    if (Slots[index].Fence == Fence)
      slot = &Slots[index];
  if (slot == (ADMISSION_GPU_HANG_JOB *)0) {
    slot = &Slots[*Next % ADMISSION_GPU_HANG_JOB_SLOTS];
    *Next = (*Next + 1u) % ADMISSION_GPU_HANG_JOB_SLOTS;
    Restart = 1u;
  }
  if (Restart != 0u) {
    *slot = empty;
    slot->Fence = Fence;
  }
  return slot;
}

const ADMISSION_GPU_HANG_JOB *AdmissionGpuHangJobFind(
    const ADMISSION_GPU_HANG_JOB *Slots, unsigned int Fence) {
  unsigned int index;
  for (index = 0u; Fence != 0u && index < ADMISSION_GPU_HANG_JOB_SLOTS; ++index)
    if (Slots[index].Fence == Fence)
      return &Slots[index];
  return (const ADMISSION_GPU_HANG_JOB *)0;
}

static void HangStreamPrepare(ADMISSION_GPU_HANG_STREAM *Stream,
    unsigned long long Va, unsigned long long Length) {
  if (Va == 0ULL)
    return;
  Stream->Va = Va;
  Stream->Length = Length;
  Stream->HeadBytes = Length != 0ULL && Length < ADMISSION_GPU_HANG_STREAM_BYTES
      ? (unsigned int)Length : ADMISSION_GPU_HANG_STREAM_BYTES;
  if (Length != 0ULL) {
    Stream->TailBytes = Stream->HeadBytes;
    Stream->TailVa = Va + Length - Stream->TailBytes;
  }
}

void AdmissionGpuHangCapturePrepare(ADMISSION_GPU_HANG_CAPTURE *Capture,
    const ADMISSION_GPU_HANG_JOB *Job, unsigned int Source,
    unsigned int EventKind, unsigned int Fence) {
  static const ADMISSION_GPU_HANG_CAPTURE empty = {0};
  *Capture = empty;
  Capture->Source = Source;
  Capture->EventKind = EventKind;
  Capture->Fence = Fence;
  Capture->Status = AdmissionGpuHangUnknownJob;
  if (Job == (const ADMISSION_GPU_HANG_JOB *)0 || Job->Fence != Fence)
    return;
  Capture->Status = AdmissionGpuHangNone;
  HangStreamPrepare(&Capture->Cdm, Job->CdmVa, Job->CdmBytes);
  HangStreamPrepare(&Capture->Vdm, Job->VdmVa, 0ULL);
}

unsigned int AdmissionGpuHangNeeded(const ADMISSION_GPU_HANG_RECEIPT *Receipt,
    unsigned int Fence) {
  return Fence != 0u && (Receipt->Captures == 0u ||
      Receipt->Last.Fence != Fence ||
      Receipt->Last.Status == AdmissionGpuHangBusy) ? 1u : 0u;
}

void AdmissionGpuHangRecord(ADMISSION_GPU_HANG_RECEIPT *Receipt) {
  Receipt->Version = ADMISSION_GPU_HANG_STREAM_VERSION;
  Receipt->Bytes = sizeof(*Receipt);
  Receipt->Last.Sequence = ++Receipt->Captures;
  if (Receipt->Captures == 1u || (Receipt->First.Fence == Receipt->Last.Fence &&
      Receipt->First.Status == AdmissionGpuHangBusy))
    Receipt->First = Receipt->Last;
}
