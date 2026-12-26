#include "umd_resource_lifetime.h"
#include <stdint.h>

VOID AdmissionUmdDiagnostic(const char *Stage, HRESULT Status,
                            const UINT *Values, UINT Count);

VOID AdmissionUmdRetirementInitialize(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue, void *CallbackContext,
    ADMISSION_UMD_DEALLOCATE_RESOURCE Deallocate,
    ADMISSION_UMD_REPORT_RESOURCE_ERROR ReportError) {
  if (Queue == NULL)
    return;
  ZeroMemory(Queue, sizeof(*Queue));
  InitializeSRWLock(&Queue->Lock);
  Queue->CallbackContext = CallbackContext;
  Queue->Deallocate = Deallocate;
  Queue->ReportError = ReportError;
}

ADMISSION_UMD_RETIREMENT *AdmissionUmdRetirementCreate(void) {
  return (ADMISSION_UMD_RETIREMENT *)HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ADMISSION_UMD_RETIREMENT));
}

VOID AdmissionUmdRetirementFree(ADMISSION_UMD_RETIREMENT *Retirement) {
  if (Retirement != NULL)
    HeapFree(GetProcessHeap(), 0u, Retirement);
}

VOID AdmissionUmdRetirementExchange(
    ADMISSION_UMD_RETIREMENT *First, ADMISSION_UMD_RETIREMENT *Second) {
  const ADMISSION_UMD_RETIREMENT first = *First;
  const ADMISSION_UMD_RETIREMENT second = *Second;
  *First = second;
  First->Next = first.Next;
  First->RuntimeResource = first.RuntimeResource;
  *Second = first;
  Second->Next = second.Next;
  Second->RuntimeResource = second.RuntimeResource;
}

ULONG AdmissionUmdRetirementClass(
    const ADMISSION_UMD_RETIREMENT *Retirement) {
  return (Retirement->Origin & 15u) | (Retirement->Primary ? 16u : 0u) |
      (Retirement->Shared ? 32u : 0u) |
      (Retirement->DeviceAssociated ? 64u : 0u) |
      (Retirement->KernelResource != 0u ? 128u : 0u);
}

VOID AdmissionUmdRetirementQueue(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT *Retirement) {
  if (Queue == NULL || Retirement == NULL)
    return;
  Retirement->Next = NULL;
  AcquireSRWLockExclusive(&Queue->Lock);
  if (Queue->Tail != NULL)
    Queue->Tail->Next = Retirement;
  else
    Queue->Head = Retirement;
  Queue->Tail = Retirement;
  ++Queue->Count;
  ReleaseSRWLockExclusive(&Queue->Lock);
}

static VOID AdmissionUmdRetirementRequeueFront(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT *Retirement) {
  AcquireSRWLockExclusive(&Queue->Lock);
  Retirement->Next = Queue->Head;
  Queue->Head = Retirement;
  if (Queue->Tail == NULL)
    Queue->Tail = Retirement;
  ++Queue->Count;
  ReleaseSRWLockExclusive(&Queue->Lock);
}

static ADMISSION_UMD_RETIREMENT *AdmissionUmdRetirementPop(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue) {
  ADMISSION_UMD_RETIREMENT *retirement;
  if (Queue == NULL)
    return NULL;
  AcquireSRWLockExclusive(&Queue->Lock);
  retirement = Queue->Head;
  if (retirement != NULL) {
    Queue->Head = retirement->Next;
    if (Queue->Head == NULL)
      Queue->Tail = NULL;
    retirement->Next = NULL;
    --Queue->Count;
  }
  ReleaseSRWLockExclusive(&Queue->Lock);
  return retirement;
}

HRESULT AdmissionUmdRetirementDeallocate(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT *Retirement) {
  if (Queue == NULL || Retirement == NULL ||
      Retirement->RuntimeResource == NULL || Queue->Deallocate == NULL)
    return E_INVALIDARG;
  return Queue->Deallocate(Queue->CallbackContext, Retirement);
}

BOOL AdmissionUmdRetirementDrain(ADMISSION_UMD_RETIREMENT_QUEUE *Queue) {
  ADMISSION_UMD_RETIREMENT *retirement;
  HRESULT result;
  if (Queue == NULL)
    return FALSE;
  if (Queue->HasImmediateCommands) {
    if (Queue->ReportError != NULL)
      Queue->ReportError(Queue->CallbackContext, E_NOTIMPL);
    return FALSE;
  }
  while ((retirement = AdmissionUmdRetirementPop(Queue)) != NULL) {
    result = AdmissionUmdRetirementDeallocate(Queue, retirement);
    if (FAILED(result)) {
      UINT receipt[8] = {
          retirement->Origin, (UINT)retirement->Primary,
          (UINT)retirement->Shared, retirement->KernelResource,
          retirement->KernelAllocation,
          (UINT)(uintptr_t)retirement->RuntimeResource,
          (UINT)((uint64_t)(uintptr_t)retirement->RuntimeResource >> 32),
          Queue->Count};
      AdmissionUmdDiagnostic("umd-retirement-failure", result, receipt,
                             (UINT)(sizeof(receipt) / sizeof(receipt[0])));
      AdmissionUmdRetirementRequeueFront(Queue, retirement);
      if (Queue->ReportError != NULL)
        Queue->ReportError(Queue->CallbackContext, result);
      return FALSE;
    }
    AdmissionUmdRetirementFree(retirement);
  }
  return TRUE;
}

VOID AdmissionUmdRetirementFinalize(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT *Result) {
  ADMISSION_UMD_RETIREMENT *retirement;
  HRESULT status;
  if (Result != NULL) {
    ZeroMemory(Result, sizeof(*Result));
    Result->FirstError = S_OK;
    Result->LastError = S_OK;
  }
  if (Queue == NULL || Result == NULL)
    return;
  while ((retirement = AdmissionUmdRetirementPop(Queue)) != NULL) {
    ++Result->Attempted;
    status = AdmissionUmdRetirementDeallocate(Queue, retirement);
    if (SUCCEEDED(status)) {
      ++Result->Deallocated;
    } else {
      if (Result->Undeallocated == 0u)
        Result->FirstError = status;
      Result->LastError = status;
      ++Result->Undeallocated;
    }
    AdmissionUmdRetirementFree(retirement);
  }
}
