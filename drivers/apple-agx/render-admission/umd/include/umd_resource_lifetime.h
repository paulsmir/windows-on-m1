#ifndef APPLE_AGX_UMD_RESOURCE_LIFETIME_H
#define APPLE_AGX_UMD_RESOURCE_LIFETIME_H

#include <windows.h>

typedef struct _ADMISSION_UMD_RETIREMENT ADMISSION_UMD_RETIREMENT;
typedef HRESULT(APIENTRY *ADMISSION_UMD_DEALLOCATE_RESOURCE)(
    void *Context, const ADMISSION_UMD_RETIREMENT *Retirement);
typedef VOID(APIENTRY *ADMISSION_UMD_REPORT_RESOURCE_ERROR)(
    void *Context, HRESULT Error);

struct _ADMISSION_UMD_RETIREMENT {
  ADMISSION_UMD_RETIREMENT *Next;
  HANDLE RuntimeResource;
  ULONG KernelResource;
  ULONG KernelAllocation;
  ULONG Origin; /* 1=CreateResource, 2=OpenResource; diagnostic only. */
  BOOL Primary;
  BOOL Shared;
  /* PL-1: allocated with D3DDDICB_ALLOCATE.hResource NULL (a non-shared
   * resource with pPrimaryDesc); released by HandleList, never by the
   * runtime resource, so it may outlive the runtime's DestroyResource. */
  BOOL DeviceAssociated;
};

typedef struct _ADMISSION_UMD_RETIREMENT_QUEUE {
  SRWLOCK Lock;
  ADMISSION_UMD_RETIREMENT *Head;
  ADMISSION_UMD_RETIREMENT *Tail;
  ULONG Count;
  BOOL HasImmediateCommands;
  void *CallbackContext;
  ADMISSION_UMD_DEALLOCATE_RESOURCE Deallocate;
  ADMISSION_UMD_REPORT_RESOURCE_ERROR ReportError;
} ADMISSION_UMD_RETIREMENT_QUEUE;

typedef struct _ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT {
  ULONG Attempted;
  ULONG Deallocated;
  ULONG Undeallocated;
  HRESULT FirstError;
  HRESULT LastError;
} ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT;

/* pfnRotateResourceIdentities, one neighbour pair.  Microsoft
 * (DXGI_DDI_BASE_FUNCTIONS): "swap the kernel handles of the corresponding
 * resources. However, the driver should not swap the corresponding runtime
 * (RT) handles."  The runtime does the same on its side: before it calls the
 * driver it exchanges the KM resource handle behind the two hRTResource
 * (d3d11.dll 26100), so pfnDeallocateCb(hRTResource) releases what that
 * resource shows after the rotation.  How an allocation is released is a
 * property of the allocation, not of the resource that shows it: a window
 * buffer goes by HandleList, a shared or primary full-screen buffer only by
 * the KM resource (dxgkrnl refuses its handle: EXP3292, 0x80070057).
 * Everything but the runtime handle and the queue link therefore moves. */
VOID AdmissionUmdRetirementExchange(ADMISSION_UMD_RETIREMENT *First,
                                    ADMISSION_UMD_RETIREMENT *Second);

/* Receipt word: how the allocation of this record is released.  Bits 0-3
 * Origin, 4 Primary, 5 Shared, 6 DeviceAssociated, 7 KM resource known. */
ULONG AdmissionUmdRetirementClass(
    const ADMISSION_UMD_RETIREMENT *Retirement);

VOID AdmissionUmdRetirementInitialize(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue, void *CallbackContext,
    ADMISSION_UMD_DEALLOCATE_RESOURCE Deallocate,
    ADMISSION_UMD_REPORT_RESOURCE_ERROR ReportError);
ADMISSION_UMD_RETIREMENT *AdmissionUmdRetirementCreate(void);
VOID AdmissionUmdRetirementFree(ADMISSION_UMD_RETIREMENT *Retirement);
VOID AdmissionUmdRetirementQueue(ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
                                 ADMISSION_UMD_RETIREMENT *Retirement);
HRESULT AdmissionUmdRetirementDeallocate(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT *Retirement);
BOOL AdmissionUmdRetirementDrain(ADMISSION_UMD_RETIREMENT_QUEUE *Queue);
VOID AdmissionUmdRetirementFinalize(
    ADMISSION_UMD_RETIREMENT_QUEUE *Queue,
    ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT *Result);

#endif /* APPLE_AGX_UMD_RESOURCE_LIFETIME_H */
