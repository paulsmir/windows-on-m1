#ifndef APPLE_AGX_RENDER_NATIVE_STAGING_H
#define APPLE_AGX_RENDER_NATIVE_STAGING_H

/* WDK types are supplied by the including driver header. Opaque bindings are
 * held by KMD allocation objects; neither kernel pointers nor MDLs cross ABI. */
struct _ADMISSION_CONTEXT;
#include "render_native_staging_receipt.h"
#define ADMISSION_NATIVE_CLAIM_RINGS 4u
/* D2: the idle rings of one KMD process, claimed (Releasing) so that the
 * caller can prove under its GPU lock that no acknowledged page-table entry
 * still names one of their pages. Chunks: sorted 64 KiB chunk addresses. */
typedef struct _ADMISSION_NATIVE_CLAIM {
  PVOID Rings[ADMISSION_NATIVE_CLAIM_RINGS];
  ULONG Slots[ADMISSION_NATIVE_CLAIM_RINGS];
  ULONG Count, ChunkCount;
  PULONGLONG Chunks;
} ADMISSION_NATIVE_CLAIM;
#ifdef __cplusplus
extern "C" {
#endif
NTSTATUS AdmissionNativeStagingInitialize(void);
/* Final driver unload only: normal Stop must first prove AdapterIdle. An
 * unexpected live owner loses its CPU view/callback but retains GPU backing. */
VOID AdmissionNativeStagingUninitialize(void);
NTSTATUS AdmissionNativeStagingMap(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONG Bytes, PULONGLONG Token, PULONGLONG UserVa);
/* Cancellation is only for a ring that has never had a WDDM binding. */
NTSTATUS AdmissionNativeStagingCancel(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONGLONG Token);
BOOLEAN AdmissionNativeStagingBind(struct _ADMISSION_CONTEXT *Adapter,
    ULONGLONG Token, ULONGLONG Offset, ULONGLONG Bytes, PVOID *Binding);
VOID AdmissionNativeStagingUnbind(PVOID Binding);
BOOLEAN AdmissionNativeStagingPage(PVOID Binding,
    ULONGLONG AllocationOffset, ULONGLONG Ipa);
/* Inverse of Page: the offset of Ipa inside this binding's own slice, or
 * FALSE for every page that is not one of its slice pages. */
BOOLEAN AdmissionNativeStagingLocate(PVOID Binding, ULONGLONG Ipa,
    PULONGLONG AllocationOffset);
/* Receipt-only, like Page: the authenticated page at AllocationOffset and
 * the ring offset whose page is Ipa (ADMISSION_NATIVE_PTE_NONE if absent). */
VOID AdmissionNativeStagingDescribe(PVOID Binding, ULONGLONG AllocationOffset,
    ULONGLONG Ipa, PULONGLONG ExpectedIpa, PULONGLONG BindingOffset,
    PULONGLONG BindingBytes, PULONGLONG RingOffset);
BOOLEAN AdmissionNativeStagingOwns(PVOID Binding,
    struct _ADMISSION_CONTEXT *Adapter, PVOID GpuProcess);
VOID AdmissionNativeStagingUnmapProcess(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess);
BOOLEAN AdmissionNativeStagingProcessIdle(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess);
BOOLEAN AdmissionNativeStagingAdapterIdle(struct _ADMISSION_CONTEXT *Adapter);
/* Caller has acknowledged graph retirement after ProcessIdle returned TRUE.
 * New map/bind admission must already be stopped for this KMD process. */
VOID AdmissionNativeStagingDestroyProcess(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess);
/* D2 early release, before DestroyProcess branches that do not concern the
 * rings. ClaimIdle returns 0 with Claim->Count rings claimed (possibly none),
 * or an ADMISSION_NATIVE_KEEP_* reason with nothing claimed. Never call it
 * or Finish under a GPU/pool lock. ClaimHolds takes no lock: the claimed
 * rings and their MDLs cannot change until Finish. Finish(0) releases the
 * claimed rings; any other reason returns them to the process unchanged. */
ULONG AdmissionNativeStagingClaimIdle(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ADMISSION_NATIVE_CLAIM *Claim);
BOOLEAN AdmissionNativeStagingClaimHolds(const ADMISSION_NATIVE_CLAIM *Claim,
    ULONGLONG Ipa);
VOID AdmissionNativeStagingClaimFinish(struct _ADMISSION_CONTEXT *Adapter,
    ADMISSION_NATIVE_CLAIM *Claim, ULONG KeepReason);
/* Receipt-only (Wom1NativeRingState): DestroyProcess result for every ring
 * of GpuProcess, and a refused DestroyAllocation of a bound allocation. */
VOID AdmissionNativeStagingNoteDestroy(struct _ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONG Result);
VOID AdmissionNativeStagingNoteAllocationBusy(struct _ADMISSION_CONTEXT *Adapter,
    PVOID Binding, ULONG Reason);
/* Implemented by the receipt owner: stage only, no registry I/O here. */
VOID AdmissionNativeRingStateStage(struct _ADMISSION_CONTEXT *Adapter,
    const ADMISSION_NATIVE_RING_STATE *State);

BOOLEAN AdmissionMemoryPoolChargeNative(struct _ADMISSION_CONTEXT *Adapter,
    ULONGLONG Bytes);
VOID AdmissionMemoryPoolUnchargeNative(struct _ADMISSION_CONTEXT *Adapter,
    ULONGLONG Bytes);
#ifdef __cplusplus
}
#endif
#endif
