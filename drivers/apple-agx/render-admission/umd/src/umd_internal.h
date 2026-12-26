#ifndef APPLE_AGX_UMD_INTERNAL_H
#define APPLE_AGX_UMD_INTERNAL_H

#include "umd_va_alias.h"
#include "umd_cpu_access.h"
#include "umd_lock2.h"
#define ADMISSION_UMD_VA_ALIAS_INITIAL 1024u
#include "umd_staging_sync.h"
#include "direct_flip_contract.h"
#include "render_win32_transport.h"
#include "umd_resource_lifetime.h"
#include "umd_primary_retention.h"
#include "umd_primary_backbuffer.h"
#include "umd_planar_share.h"
#include "agx_win32_transport.h"
#include "agx_win32_screen.h"
#include "agx_win32_construction_address.h"
#include "umd_draw_composer.h"
#ifdef APPLE_AGX_GPUVA_WINSYS
#define APPLE_AGX_NATIVE_STAGING 1
#include "umd_staging_ring.h"
#include "umd_native_arena.h"
#include "umd_upload_ring.h"
#include "agx_win32_gpuva.h"
#endif

#define ADMISSION_UMD_ADAPTER_MAGIC 0x50414455u /* "UDAP" */
#define ADMISSION_UMD_DEVICE_MAGIC 0x56454455u  /* "UDEV" */
#define ADMISSION_UMD_RESOURCE_MAGIC 0x53455255u /* "URES" */
/* EXP1203: submissions that may be in flight at once (the newest included);
 * equals AGX_GPUVA_IN_FLIGHT (agx_win32_gpuva.h). When a submission is
 * built at most ADMISSION_UMD_IN_FLIGHT_SETS - 1 others are in flight (the
 * winsys retires the oldest first), so a slot may join it while fewer than
 * ADMISSION_UMD_IN_FLIGHT_SETS sets hold it. Q19 selects a matching larger
 * bound in both owners with AgxSubmissionWindowLimit. */
#define ADMISSION_UMD_IN_FLIGHT_SETS 4u
#include "../../../mesa/winsys/agx_win32_submission_window.h"
/* The end of a loop over every buffer slot of the device: rare paths only.
 * Lookups and submissions use umd_slot_table.h (EXP1174: linear scans took
 * ~10% of the CS 1.6 game thread). */
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(Device) \
  AdmissionUmdSlotCount(&(Device)->ScreenBuffers)
#define ADMISSION_UMD_SCREEN_FENCE_LIMIT 64u
#define ADMISSION_UMD_SOURCE_HOLD_LIMIT 64u

#ifdef APPLE_AGX_NATIVE_STAGING
#define ADMISSION_UMD_NATIVE_ARENAS 4u
typedef struct _ADMISSION_UMD_NATIVE_ARENA {
  BOOL Attempted;
  BYTE *Address;
  ULONGLONG Token;
  ADMISSION_UMD_NATIVE_SPANS *Ring;
} ADMISSION_UMD_NATIVE_ARENA;
#endif

typedef struct _ADMISSION_UMD_SCREEN_BUFFER {
  UINT NextFree, NextByToken, NextByNative; /* umd_slot_table.h */
  APPLE_AGX_U64 Token;
  APPLE_AGX_U64 Serial;
  const void *NativeBo;
  const void *NativeBackend;
  int (*NativeMapRelease)(const void *, const void *, int);
  APPLE_AGX_U64 NativeBoSerial;
  D3DKMT_HANDLE KernelAllocation;
  /* Explicit residency contribution owned only by the KMT qualification
   * callbacks. Zeroed with this authoritative slot; never another handle map. */
  BOOL KmtResidencyHeld;
  ULONGLONG KmtPagingFence;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U64 Alignment;
  PVOID LockedBase;
  APPLE_AGX_U32 ClassId;
  APPLE_AGX_U32 Flags;
  APPLE_AGX_U32 LockedAccess;
  ADMISSION_UMD_CPU_ACCESS CpuAccess;
  APPLE_AGX_U32 MapEpoch;
  APPLE_AGX_U32 SourceHolds;
  APPLE_AGX_U32 SubmissionHolds;
  BOOL Active;
  BOOL Mapped;
  BOOL Transition;
  BOOL Borrowed;
#ifdef APPLE_AGX_GPUVA_WINSYS
  BOOL WrittenPrimary;
  D3DKMT_HANDLE StagingAllocation;
  BOOL Lock2Held; /* locked with pfnLock2Cb: unlock with pfnUnlock2Cb (umd_lock2.h) */
  BOOL ProofDeferred; /* mapped without its pool proof; the next submission proves it */
  D3DKMT_HANDLE FailedCpuLock; /* exact handle retained after refused-map Unlock failure */
  /* EXP1022: CPU-only staging of an unshared slot is ordinary process memory
   * (EXP1016-1021: VidMm CPU mappings read at ~80 MB/s vs 2.5 GB/s). */
  BYTE *PrivateStaging;
  /* EXP1083: PrivateStaging was allocated with MEM_WRITE_WATCH. Legacy
   * hash sync resets after copying; T13 snapshots/resets before copying. */
  BOOL WriteWatch;
  /* T13: D3D12 CPU staging, never a GPU mapping. Shadow is allocated only
   * after a GPU writer needs byte-wise copy-out merging. */
  BOOL HeapStaging;
  BYTE *HeapStagingShadow;
  /* EXP1025/EXP1027: one CPU-visible class allocation (local segment) is both
   * the GPU and the CPU copy (no staging, no copy escapes). */
  BOOL SystemDirect;
#ifdef APPLE_AGX_NATIVE_STAGING
  BYTE *NativeStagingAddress;
  ULONGLONG NativeStagingTicket, NativeStagingToken;
#endif
  APPLE_AGX_U64 CanonicalGpuVa;
  /* Opaque hint only. KMD reauthenticates and checks invalidation under its
   * graph lock; no UMD token ever skips the batch escape. */
  APPLE_AGX_U64 NativeReadyToken;
  BOOL CopyHeld;
  /* R158: presentation allocation used directly as the GPU-local render
   * target (CpuVisible=0, local segment, 64 KiB aligned): no staging, no
   * copy, never deallocated by the UMD. */
  BOOL Direct;
  /* Content hash of the staging copy at the last upload/download. */
  ADMISSION_UMD_STAGING_SYNC Sync;
  /* EXP999: per-64 KiB-chunk record of the canonical content. */
  ADMISSION_UMD_STAGING_CHUNK_SET Chunks;
  /* EXP1003: a copy QUERY of this slot succeeded at least once. */
  BOOL Queried;
  /* EXP978: one persistent MakeResident reference for the slot lifetime;
   * dropped by DeallocateCb, or by EvictCb for borrowed Direct allocations. */
  BOOL Resident;
  /* EXP985: written by the in-flight submission; consumed by its download.
   * Only GPU-written slots may overwrite their (possibly shared) staging. */
  BOOL GpuWritten;
  /* A download of this slot's GPU result failed: the CPU copy is older than
   * the canonical one and is not uploaded or shown to a CPU until a later
   * download succeeds. */
  BOOL DownloadMissed;
  /* The kernel stayed busy when a presentation shadow was due: the shadow is
   * newer than the canonical copy and must not be downloaded over. */
  BOOL UploadMissed;
  /* EXP1093: render fence of the latest submission that holds this slot; an
   * upload into it waits for that fence while another submission holds it. */
  UINT64 LastUseFence;
  /* rc86: residency trim recency. Set to the next render fence when the
   * slot takes its residency reference (creation map, submission, restore):
   * a slot made resident after its last submission is about to be used and
   * must not rank as the least recently used one (umd_residency_trim.h). */
  UINT64 TrimRecency;
  /* RC65: the upload-ring GPU copy of this slot's snapshot is recorded and
   * its submission not yet accepted. That copy writes bytes the staging
   * already holds: it neither marks the slot GpuWritten nor lets the same
   * submission upload the slot again. Cleared by UploadRingFinish. */
  BOOL UploadRingPending;
#endif
} ADMISSION_UMD_SCREEN_BUFFER;
#include "umd_slot_table.h"

typedef struct _ADMISSION_UMD_SCREEN_SOURCE {
  APPLE_AGX_U64 Token;
  APPLE_AGX_U64 Serial;
  APPLE_AGX_U64 Offset;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U32 Generation;
  APPLE_AGX_U32 MapEpoch;
  APPLE_AGX_U64 HoldId;
  PVOID Address;
} ADMISSION_UMD_SCREEN_SOURCE;

typedef struct _ADMISSION_UMD_SOURCE_HOLD_RECORD {
  APPLE_AGX_U64 HoldId;
  APPLE_AGX_U64 Token;
  APPLE_AGX_U64 Serial;
  APPLE_AGX_U64 Offset;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U32 Generation;
  APPLE_AGX_U32 MapEpoch;
  BOOL Active;
} ADMISSION_UMD_SOURCE_HOLD_RECORD;

typedef struct _ADMISSION_UMD_SCREEN_FENCE {
  HANDLE Event;
  APPLE_AGX_U64 QueryOwner;
  APPLE_AGX_U32 QueryGeneration;
  APPLE_AGX_U32 QueryIssue;
  APPLE_AGX_U32 Token;
  APPLE_AGX_U32 Kind;
  BOOL Active;
  BOOL Completed;
} ADMISSION_UMD_SCREEN_FENCE;

enum {
  AdmissionUmdFenceDraw = 0u,
  AdmissionUmdFenceQueryAttached = 1u,
  AdmissionUmdFenceQueryDetached = 2u
};

typedef struct _ADMISSION_UMD_ADAPTER {
  ULONG Magic;
  D3D10DDI_HRTADAPTER RuntimeAdapter;
  UINT Interface;
  UINT Version;
  const D3DDDI_ADAPTERCALLBACKS *Callbacks;
  AGX_WIN32_DEVICE_INFO DeviceInfo;
} ADMISSION_UMD_ADAPTER;

typedef struct _ADMISSION_UMD_DEVICE {
  ULONG Magic;
  ADMISSION_UMD_ADAPTER *Adapter;
  D3D10DDI_HRTDEVICE RuntimeDevice;
  D3D10DDI_HRTCORELAYER RuntimeCoreLayer;
  const D3DDDI_DEVICECALLBACKS *KernelCallbacks;
  PFND3D10DDI_SETERROR_CB SetErrorCallback;
  DXGI_DDI_BASE_CALLBACKS *DxgiCallbacks;
  HANDLE KernelContext;
  /* D3D12 C4b: KernelContext belongs to a D3D12 command queue (created with
   * the core-layer CreateContextVirtualCb for its hRTCommandQueue); the
   * device never destroys it. */
  BOOL BorrowedContext;
  HANDLE QuiescedKernelContext;
  BOOL KernelContextQuiesced;
  ULONG Win32Generation;
  PVOID CommandBuffer;
  UINT CommandBufferSize;
  D3DDDI_ALLOCATIONLIST *AllocationList;
  UINT AllocationListSize;
  D3DDDI_PATCHLOCATIONLIST *PatchList;
  UINT PatchListSize;
  D3DKMT_HANDLE PagingQueue;
  D3DKMT_HANDLE PagingSyncObject;
  volatile UINT64 *PagingFenceAddress;
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* Q18: opt-in read-only proof before a paging CPU wait; pending work waits. */
  BOOL PagingWaitCompleted;
  /* DEFER-MAP (APPLE_AGX_DEFER_MAP_WAIT, D3D12 owner only, default 2). A new
   * buffer's map returns before its paging fence; Pending is the highest
   * such fence, Done the highest paging fence a wait or poll saw reached
   * (both monotonic). AdmissionUmdGpuvaSettlePaging closes the gap. Open:
   * maps deferred and not yet known complete. The rest is receipt-only. */
  /* 0: off, 1: maps only, 2: the buffer's MakeResident
   * fence too. Its map is queued behind it on the same paging queue; Pending
   * then holds either fence, so a map that returns none hides nothing. */
  UINT PagingDefer;
  APPLE_AGX_U64 PagingDeferToken; /* slot of the last map_va, for wait_paging */
  volatile LONG64 PagingDeferPending;
  volatile LONG64 PagingDeferDone;
  volatile LONG PagingDeferOpen;
  volatile LONG PagingDeferTotal;
  volatile LONG PagingDeferWaits;
  volatile LONG64 PagingDeferWaitMicros;
  volatile LONG ResidencyDeferOpen; /* level 2: MakeResident fences, as above */
  volatile LONG ResidencyDeferTotal;
  UINT SubmissionWindow; /* Q19: same bound as Backend.Gpuva, set before replay */
  D3DKMT_HANDLE RenderSyncObject;
  volatile UINT64 *RenderFenceAddress;
  UINT64 NextRenderFence;
  /* RC68: highest render fence a wait on RenderSyncObject saw reached;
   * monotonic (CAS max), read for the copy-escape no-reference proof. */
  volatile LONG64 RenderCompletedFence;
  /* EXP1082: the queued render job whose completion (wait for its fence,
   * download of held GPU-written slots) runs at its retirement. */
  UINT64 PendingRenderFence;
  UINT PendingRenderSequence;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  BOOL DwmFrameArmAttempted;
  UINT DwmFrameArmAttempts;
  ULONGLONG DwmFrameLastAllocation;
  ULONGLONG DwmFrameLastVa;
  HRESULT FrameSubmitStatus;
  UINT64 FrameSubmittedFence;
  UINT64 FrameCompletedFence;
#endif
#endif
  AGX_WIN32_SCREEN Screen;
  ADMISSION_UMD_SLOT_TABLE ScreenBuffers;
  ADMISSION_UMD_SCREEN_FENCE ScreenFences[ADMISSION_UMD_SCREEN_FENCE_LIMIT];
  APPLE_AGX_U64 NextScreenToken;
  APPLE_AGX_U64 NextScreenSerial;
  APPLE_AGX_U64 NextSourceHoldId;
  APPLE_AGX_U64 OwnerCookie;
  APPLE_AGX_U64 LastDrawRequest;
  ADMISSION_UMD_DRAW_SUBMISSION *DrawSubmission;
  BOOL DrawTerminal;
  UINT CpuAccessSnapshots; /* bit 0 failure, bit 1 device teardown */
  UINT MemoryRefusalSnapshots; /* first four allocation refusals, under ScreenBufferLock */
  /* EXP1043 diagnostic: slot of the last map_va, for paging-wait attribution. */
  APPLE_AGX_U64 PagingWaitToken;
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* C53 B0: tile aliases of slot allocations in reserved GPU VA ranges
   * (umd_va_alias.h), under ScreenBufferLock. C53 B4: a process-heap array
   * that grows on demand (a fixed 1024 entries capped reserved resources at
   * about 1000 tiles); freed with the device. */
  ADMISSION_UMD_VA_ALIAS *VaAliases;
  UINT VaAliasCount;
  UINT VaAliasCapacity;
#endif
  volatile LONG RenderCbSequence;
  APPLE_AGX_U32 NativeBackendCount;
  void *NativeBatchTransaction;
  APPLE_AGX_U64 LastNativeRequest;
  BOOL ScreenClosing;
  /* Around pfnAllocateCb of a class buffer, which can wait seconds in the
   * kernel: 1 leaves the owner's lock if this creation allows it, 0 takes it
   * again. Active and Transition keep the slot; slots never move. NULL: none. */
  void (*CreateOutside)(int Leave);
  /* The same around the paging waits and pfnLockCb of a new buffer; only for
   * the thread that fills the spare shader buffers, which is what it returns
   * (-1 only asks). NULL: none. */
  int (*WaitOutside)(int Leave);
  /* The owner's lock, only to name its holder in a lock record. NULL: none. */
  const CRITICAL_SECTION *OwnerLock;
  /* The label of a slot's NativeBo, for receipts; called under
   * ScreenBufferLock, so the BO is not detached meanwhile. NULL: no labels. */
  const char *(*NativeBoLabel)(const void *NativeBo);
#ifdef APPLE_AGX_GPUVA_WINSYS
  BOOL HeapStaging;
  UINT Lock2Mode; /* ADMISSION_UMD_LOCK2_* (umd_lock2.h) */
  volatile LONG Lock2Refused; /* in a row */
  volatile LONG Lock2RefusedTotal;
  volatile LONG Lock2Ingress; /* a queue has deferred work: pfnLock2Cb for all (umd_lock2.h) */
  volatile LONG PoolPressure; /* the pool was short once: maps are proved at the map (pool_pressure) */
  BOOL DirectCpuPool; /* RC25: opt-in canonical WC maps with pool proof */
#ifdef APPLE_AGX_NATIVE_STAGING
  BOOL NativeStagingDisabled;
  /* rc99: bytes at the top of the first arena kept for READBACK-heap
   * slices (0: off), and the intent of the BO being created, set by the
   * D3D12 owner under its lock around a READBACK heap creation. */
  UINT NativeReadbackReserve;
  BOOL NativeReadbackIntent;
  ADMISSION_UMD_NATIVE_ARENA NativeStaging[ADMISSION_UMD_NATIVE_ARENAS];
#endif
  ULONGLONG HeapStagingDirtyBytes, HeapStagingUploadBytes, HeapStagingDownloadBytes;
  /* RC64: per-Execute copy escapes by operation (query, upload, download) x
   * the transferred slot's size class (<=64 KiB, <=1 MiB, <=16 MiB, larger);
   * index 12 counts escapes outside transfer_slot. CopyEscapeClass is
   * 1 + class while transfer_slot runs, else 0. Measurement only. */
  UINT CopyEscapeClass;
  /* Set by copy_escape when the time budget ended a busy answer. Spent: ms of
   * waiting in the current transfer call. NoWait: ask once, never wait (a map
   * that must not block). MayMiss: the running copy may fail on a busy kernel
   * without harm. Pending: slots with UploadMissed. Totals of the
   * device: retries, downloads missed, presentation uploads delayed, and of
   * these the ones that never went out. */
  BOOL CopyBusy, CopyNoWait, CopyMayMiss;
  UINT UploadsPending;
  ULONGLONG CopyBusySpent;
  UINT CopyBusyRetries, CopyBusyMissed, CopyBusyDelayed, CopyBusyLost;
  UINT CopyEscapeCount[13];
  ULONGLONG CopyEscapeMicros[13];
  /* RC68: per-Execute job gate of the copy escapes, per operation (query,
   * upload, download): [0] sent with the UNREFERENCED proof, [1] ran
   * beside this device's own job (KMD OVERLAPPED), [2] waited for a job
   * (KMD WAITED); GateWaitMicros is the time of the waited escapes. */
  UINT CopyEscapeGate[3][3];
  ULONGLONG CopyEscapeGateWaitMicros[3];
#endif
  APPLE_AGX_U32 NextScreenFence;
  HRESULT LastScreenError;
  /* Current GPUVA operation failure, separate from screen allocation scratch. */
  HRESULT GpuvaFailure;
  ADMISSION_UMD_RETIREMENT_QUEUE Retirement;
  /* PL-1: the displayed (mode-setting) primary and the retained one. */
  ADMISSION_UMD_PRIMARY_RETENTION PrimaryRetention;
  HRESULT LastRetirementError;
  ULONG RetirementErrorCount;
  ULONG RetirementUndeallocated;
  BOOL RetirementTerminal;
  SRWLOCK ScreenBufferLock;
  ADMISSION_UMD_SOURCE_HOLD_RECORD SourceHolds[ADMISSION_UMD_SOURCE_HOLD_LIMIT];
} ADMISSION_UMD_DEVICE;

/* Receipt-only. Call without ScreenBufferLock held. Reasons: 2 failure,
 * 3 teardown. Destruction uses reason 1 directly under the slot lock. */
#ifdef __cplusplus
extern "C" {
#endif
VOID AdmissionUmdScreenCpuAccessSnapshot(ADMISSION_UMD_DEVICE *Device,
                                        HRESULT Status, UINT Reason);
VOID AdmissionUmdScreenCpuAccessEvent(ADMISSION_UMD_DEVICE *Device,
                                     APPLE_AGX_U64 Token, UINT Event);
#ifdef __cplusplus
}
#endif

#ifdef APPLE_AGX_GPUVA_WINSYS
#ifdef __cplusplus
extern "C"
#endif
const AGX_WIN32_GPUVA_OPS *AdmissionUmdGpuvaOperations(void);
#ifdef __cplusplus
extern "C"
#endif
VOID AdmissionUmdGpuCompletionDrain(ADMISSION_UMD_DEVICE *Device,
    unsigned long long *Cursor);
#ifdef __cplusplus
extern "C"
#endif
int AdmissionUmdGpuvaValidateRefResident(void *, uint64_t);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
#ifdef __cplusplus
extern "C"
#endif
ULONGLONG AdmissionUmdGpuvaFrameArm(ADMISSION_UMD_DEVICE *Device,
    D3DKMT_HANDLE Allocation, ULONGLONG CanonicalVa);
#endif
#endif

typedef struct _ADMISSION_UMD_RESOURCE {
  ULONG Magic;
  D3D10DDI_HRTRESOURCE RuntimeResource;
  D3DKMT_HANDLE KernelAllocation;
  ADMISSION_UMD_DIRECT_FLIP_RESOURCE DirectFlip;
  ADMISSION_UMD_RETIREMENT *Retirement;
  BOOL WrittenPrimary;
  /* The DXGI_FORMAT the resource was created with (EXP1327). */
  UINT DxgiFormat;
} ADMISSION_UMD_RESOURCE;

/* Rotation of two neighbours: all that describes the kernel allocation moves
 * with it.  The runtime handle and the format the application created the
 * resource with stay.  Both must have a retirement record. */
static inline VOID AdmissionUmdResourceExchangeIdentity(
    ADMISSION_UMD_RESOURCE *First, ADMISSION_UMD_RESOURCE *Second) {
  const ADMISSION_UMD_RESOURCE first = *First;
  First->KernelAllocation = Second->KernelAllocation;
  First->DirectFlip = Second->DirectFlip;
  First->WrittenPrimary = Second->WrittenPrimary;
  Second->KernelAllocation = first.KernelAllocation;
  Second->DirectFlip = first.DirectFlip;
  Second->WrittenPrimary = first.WrittenPrimary;
  AdmissionUmdRetirementExchange(First->Retirement, Second->Retirement);
}

VOID APIENTRY AdmissionUmdOpenResource(
    D3D10DDI_HDEVICE DeviceHandle,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRESOURCE ResourceHandle,
    D3D10DDI_HRTRESOURCE RuntimeResource);
/* Internal creation variant: extra wire flags, never a runtime DDI.
 * CreateFlags are UMD-local requests (ADMISSION_UMD_CREATE_*,
 * umd_primary_backbuffer.h), never written to the wire. */
VOID AdmissionUmdCreateResourceWithMetadata(
    D3D10DDI_HDEVICE DeviceHandle, const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRESOURCE ResourceHandle, D3D10DDI_HRTRESOURCE RuntimeResource,
    UINT MetadataFlags, UINT CreateFlags);
VOID APIENTRY AdmissionUmdCreateResource(
    D3D10DDI_HDEVICE DeviceHandle,
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRESOURCE ResourceHandle,
    D3D10DDI_HRTRESOURCE RuntimeResource);
VOID APIENTRY AdmissionUmdDestroyResource(
    D3D10DDI_HDEVICE DeviceHandle, D3D10DDI_HRESOURCE ResourceHandle);
HRESULT AdmissionUmdReleaseRuntimeResource(
    D3D10DDI_HDEVICE DeviceHandle, D3D10DDI_HRESOURCE ResourceHandle);
HRESULT AdmissionUmdSubmitPresent(ADMISSION_UMD_DEVICE *Device,
                                  ADMISSION_UMD_RESOURCE *Source,
                                  const ADMISSION_UMD_RESOURCE *Destination,
                                  PVOID DxgiContext);
HRESULT APIENTRY AdmissionUmdSetDisplayMode(
    DXGI_DDI_ARG_SETDISPLAYMODE *Args);

/* DEFER-MAP: who asked for the deferred maps to be complete. */
enum {
  ADMISSION_UMD_SETTLE_SUBMIT = 1,
  ADMISSION_UMD_SETTLE_TOUCH,
  ADMISSION_UMD_SETTLE_COPY,
  ADMISSION_UMD_SETTLE_CPU_MAP,
  ADMISSION_UMD_SETTLE_TRIM,
  ADMISSION_UMD_SETTLE_FREE_VA,
  ADMISSION_UMD_SETTLE_DESTROY,
  ADMISSION_UMD_SETTLE_RESTORE /* level 2 only: Resident found already set */
};
#if defined(__cplusplus)
extern "C" {
#endif
#ifdef APPLE_AGX_GPUVA_WINSYS
void AdmissionUmdVaRecordDeallocate(const void *device, ULONGLONG token,
                                    D3DKMT_HANDLE allocation, ULONGLONG va,
                                    HRESULT hr);
int AdmissionUmdGpuvaWaitLastUse(ADMISSION_UMD_DEVICE *device,
                                 uint64_t fence);
int AdmissionUmdGpuvaDeferCpuPoolMap(ADMISSION_UMD_DEVICE *device,
                                     uint64_t token);
int AdmissionUmdGpuvaValidateCpuPoolMap(ADMISSION_UMD_DEVICE *device,
                                       APPLE_AGX_U64 token);
int AdmissionUmdGpuvaRenderIdle(const ADMISSION_UMD_DEVICE *device);
int AdmissionUmdGpuvaSettlePaging(ADMISSION_UMD_DEVICE *device, UINT reason);
int AdmissionUmdGpuvaRestoreCpuMapResidency(ADMISSION_UMD_DEVICE *device,
                                           uint64_t token);
#ifdef APPLE_AGX_NATIVE_STAGING
int AdmissionUmdGpuvaWaitNativeStaging(ADMISSION_UMD_DEVICE *device,
                                      unsigned long long fence);
#endif
int AdmissionUmdGpuvaPrepareCpuMap(ADMISSION_UMD_DEVICE *device,
                                   uint64_t token);
/* RC65 upload ring (umd_upload_ring.h). Stage: 1 when the slot's dirty runs
 * were copied into a reserved ring slice and appended to Copies (dirty bits
 * consumed, slot UploadRingPending); 0 when nothing was consumed (clean,
 * ineligible, ring/copy capacity: the escape path keeps the bytes); -1 when
 * the snapshot no longer fit after its reset (Sync invalidated: the next
 * submission restores the whole slot). Finish clears UploadRingPending after
 * the copy submission; without an accepted fence it invalidates those slots
 * and disables the ring. Retire reclaims slices up to the completed fence. */
int AdmissionUmdGpuvaUploadRingStage(ADMISSION_UMD_DEVICE *device,
    uint64_t token, unsigned int target, ADMISSION_UMD_UPLOAD_RING *ring,
    ADMISSION_UMD_UPLOAD_COPY *copies, unsigned int capacity,
    unsigned int *count);
unsigned int AdmissionUmdGpuvaUploadRingFinish(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_UPLOAD_RING *ring, int accepted, unsigned long long fence);
void AdmissionUmdGpuvaUploadRingRetire(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_UPLOAD_RING *ring);
/* RC65: whether Cpu is the native staging map of the slot (no escapes). */
int AdmissionUmdGpuvaNativeStagingSlot(ADMISSION_UMD_DEVICE *device,
    uint64_t token, const void *cpu);
/* LVL-GPU: whether the slot is the RC25 canonical CPU map (Mapped, SystemDirect, pool-proven); the GPU level copy's source rule. */
int AdmissionUmdGpuvaCanonicalMapped(ADMISSION_UMD_DEVICE *device, uint64_t token);
int AdmissionUmdGpuvaPrepareDirectMap(ADMISSION_UMD_DEVICE *device,
                                      uint64_t token);
int AdmissionUmdGpuvaFinishDirectMap(ADMISSION_UMD_DEVICE *device,
                                     uint64_t token);
int AdmissionUmdGpuvaPublishDirectMap(ADMISSION_UMD_DEVICE *device,
                                      uint64_t token);
/* GDI-2: the destination of a blt present is mapped and resident, its paging
 * reached. No submission names it, so nothing else waits for that. */
int AdmissionUmdGpuvaPresentDestination(ADMISSION_UMD_DEVICE *device,
                                        uint64_t token);
/* GDI-2: returns when everything queued on Context has ended: the copies
 * dxgkrnl makes for blt presents name two allocations of ours, and nothing
 * documents that releasing one waits for them. For the release of such an
 * allocation, before its context goes; no lock that the context's progress may
 * need is held. S_OK also after a device removal. Not for ever: a queue the
 * application itself has stopped gives up after ADMISSION_UMD_PRESENT_END_MS
 * (longer than Windows' own GPU timeout), and the release goes on as without
 * this wait. */
#define ADMISSION_UMD_PRESENT_END_MS 3000u
HRESULT AdmissionUmdPresentsEnd(ADMISSION_UMD_DEVICE *device, HANDLE context);
/* Sends delayed presentation uploads whose surface nobody uses; no wait. */
void AdmissionUmdGpuvaRetryUploads(ADMISSION_UMD_DEVICE *device);
/* The last attempt, before the slot's allocations are released. */
void AdmissionUmdGpuvaLastUpload(ADMISSION_UMD_DEVICE *device,
                                 ADMISSION_UMD_SCREEN_BUFFER *slot);
/* measure-copy-busy-total, if a copy was ever answered busy. */
void AdmissionUmdGpuvaCopyBusyTotals(ADMISSION_UMD_DEVICE *device);
HRESULT AdmissionUmdScreenNewCanonical(ADMISSION_UMD_DEVICE *Device,
    APPLE_AGX_U32 ClassId, APPLE_AGX_U32 Flags, APPLE_AGX_U64 Bytes,
    D3DKMT_HANDLE *Allocation);
HRESULT AdmissionUmdScreenFreeAllocation(ADMISSION_UMD_DEVICE *Device,
    D3DKMT_HANDLE Allocation);
#endif
VOID AdmissionUmdDiagnostic(PCSTR Stage, HRESULT Status,
                            const UINT *Values, UINT Count);
/* EXP2360 receipt-only (architect 2026-11-12): which UMD device, runtime
 * device and kernel context a DWM row belongs to (the kernel D3DKMT device
 * handle is the runtime's and not visible here). {device pointer low/high,
 * hRTDevice low, KernelContext low}.  Here (not in umd.c) because
 * umd_runtime_device.c also writes PL-1b rows and is linked without umd.c
 * (ICD, one-shot). */
static inline void AdmissionUmdDeviceIds(const ADMISSION_UMD_DEVICE *Device,
                                         UINT *Ids) {
  Ids[0] = (UINT)(ULONG_PTR)Device;
  Ids[1] = (UINT)(((ULONG_PTR)Device >> 16) >> 16);
  Ids[2] = Device != NULL ? (UINT)(ULONG_PTR)Device->RuntimeDevice.handle : 0u;
  Ids[3] = Device != NULL ? (UINT)(ULONG_PTR)Device->KernelContext : 0u;
}
/* PL-1b receipt "measure-primary-retention" (receipt-only).  Path: 1 retained
 * at its destroy, 2 released by the superseded bound, 3 superseded (no
 * deallocation), 4 released at device destroy.  {allocation, path, HRESULT,
 * AdmissionUmdDeviceIds[4], hDevice low/high that pfnDeallocateCb receives
 * for this device's retirements (the retirement queue's callback context's
 * RuntimeDevice.handle, AdmissionUmdDeallocateResource), superseded count
 * after the step}. */
#define ADMISSION_UMD_RETENTION_RECEIPT_VALUES 10u
static inline void AdmissionUmdRetentionReceipt(
    const ADMISSION_UMD_DEVICE *Device, UINT Allocation, UINT Path,
    HRESULT Result) {
  UINT values[ADMISSION_UMD_RETENTION_RECEIPT_VALUES];
  const ADMISSION_UMD_DEVICE *owner = NULL;
  ULONG_PTR deallocateDevice = 0u;
  if (Device != NULL)
    owner = (const ADMISSION_UMD_DEVICE *)Device->Retirement.CallbackContext;
  if (owner != NULL)
    deallocateDevice = (ULONG_PTR)owner->RuntimeDevice.handle;
  values[0] = Allocation;
  values[1] = Path;
  values[2] = (UINT)Result;
  AdmissionUmdDeviceIds(Device, &values[3]);
  values[7] = (UINT)deallocateDevice;
  values[8] = (UINT)((deallocateDevice >> 16) >> 16);
  values[9] = Device != NULL ? Device->PrimaryRetention.SupersededCount : 0u;
  AdmissionUmdDiagnostic("measure-primary-retention", Result, values,
                         ADMISSION_UMD_RETENTION_RECEIPT_VALUES);
}
#ifndef ADMISSION_UMD_PRESENT_MEASURE_KIND_DEFINED
#define ADMISSION_UMD_PRESENT_MEASURE_KIND_DEFINED
typedef enum ADMISSION_UMD_PRESENT_MEASURE_KIND {
  AdmissionUmdMeasureNativeDevice,
  AdmissionUmdMeasureNativePresentEntry,
  AdmissionUmdMeasureNativePresentReturn,
  AdmissionUmdMeasureNativeBltEntry,
  AdmissionUmdMeasureNativeBltReturn,
  AdmissionUmdMeasureNativeFlushStage,
  AdmissionUmdMeasureNativeSubmitEntry,
  AdmissionUmdMeasureNativeSubmitReturn,
  AdmissionUmdMeasurePresentCallbackEnter,
  AdmissionUmdMeasurePresentCallbackReturn,
  AdmissionUmdMeasureLegacyPresentEntry,
  AdmissionUmdMeasureLegacyPresent1Entry,
  AdmissionUmdMeasureNativeContextFlush,
  AdmissionUmdMeasureNativeFlushStatus,
  AdmissionUmdMeasurePresentGuard,
  AdmissionUmdMeasureCount
} ADMISSION_UMD_PRESENT_MEASURE_KIND;
#endif
VOID AdmissionUmdPresentMeasure(UINT Kind, HRESULT Status,
                                const UINT *Values, UINT Count);
BOOL AdmissionUmdDiagnosticEnabled(VOID);
BOOL AdmissionUmdMeasureEnabled(VOID);
/* Write the buffered trace lines now (EXP1109). */
VOID AdmissionUmdDiagnosticFlush(VOID);
VOID AdmissionUmdDiagnosticDetach(VOID);
VOID AdmissionUmdDiagnosticNoWait(PCSTR Stage, HRESULT Status,
                                  const UINT *Values, UINT Count);
VOID AdmissionUmdPassStoreReceipt(const UINT *Values, UINT Count);
VOID AdmissionUmdSetError(ADMISSION_UMD_DEVICE *Device, HRESULT Error);
/* The same for a refused CreateResource or OpenResource: the device lives on. */
VOID AdmissionUmdSetCreateError(ADMISSION_UMD_DEVICE *Device, HRESULT Error);
BOOL AdmissionUmdNextRenderSequence(
    ADMISSION_UMD_DEVICE *Device, UINT *Sequence);
/* Populates validated metadata only. Caller owns stable adapter storage. */
HRESULT AdmissionUmdRuntimeAdapterInitialize(
    ADMISSION_UMD_ADAPTER *Adapter, const D3D10DDIARG_OPENADAPTER *Args);
/* Initializes Windows ownership only; does not publish a DDI table or caps.
 * Storage and callback lifetimes belong to the calling runtime device. */
HRESULT AdmissionUmdRuntimeDeviceInitialize(
    ADMISSION_UMD_DEVICE *Device, ADMISSION_UMD_ADAPTER *Adapter,
    const D3D10DDIARG_CREATEDEVICE *Args);
/* D3D12 C4b: the same device storage (paging queue, render monitored fence,
 * native screen) on a D3D12 command queue's kernel context. ErrorHandle and
 * ErrorCallback forward device errors to the D3D12 runtime. */
HRESULT AdmissionUmdRuntimeDeviceInitializeForQueue(
    ADMISSION_UMD_DEVICE *Device, ADMISSION_UMD_ADAPTER *Adapter,
    const D3DDDI_DEVICECALLBACKS *KernelCallbacks, HANDLE RuntimeDevice,
    D3D10DDI_HRTCORELAYER ErrorHandle, PFND3D10DDI_SETERROR_CB ErrorCallback,
    HANDLE QueueContext, ULONG Generation);
/* Synchronously quiesces and destroys the runtime kernel context while its
 * callback table is still valid. Success clears the context and borrowed
 * command/list pointers so finalization cannot call it twice. */
HRESULT AdmissionUmdRuntimeDeviceDestroyKernelContext(
    ADMISSION_UMD_DEVICE *Device, BOOL *Destroyed);
/* Consumed is true only after the kernel context and all device-owned storage
 * have been released and Device has been cleared. A failed, unconsumed result
 * leaves the same storage reachable for retry. */
HRESULT AdmissionUmdRuntimeDeviceFinalize(ADMISSION_UMD_DEVICE *Device,
                                          BOOL *Consumed);
HRESULT AdmissionUmdScreenInitialize(ADMISSION_UMD_DEVICE *Device);
#ifdef APPLE_AGX_GPUVA_WINSYS
D3DKMT_HANDLE AdmissionUmdScreenKernelAllocation(ADMISSION_UMD_DEVICE *Device,
                                                 uint64_t Token);
#endif
HRESULT AdmissionUmdScreenFinalize(ADMISSION_UMD_DEVICE *Device,
                                   ULONG *Undeallocated);
BOOL AdmissionUmdScreenHasLiveSources(ADMISSION_UMD_DEVICE *Device);
VOID AdmissionUmdScreenForgetAllocation(ADMISSION_UMD_DEVICE *Device,
                                        D3DKMT_HANDLE Allocation);
HRESULT AdmissionUmdScreenBeginClose(ADMISSION_UMD_DEVICE *Device);
VOID AdmissionUmdScreenCancelClose(ADMISSION_UMD_DEVICE *Device);
HRESULT AdmissionUmdScreenSignalFence(ADMISSION_UMD_DEVICE *Device,
                                      APPLE_AGX_U32 *Fence);
HRESULT AdmissionUmdScreenSignalQueryFence(ADMISSION_UMD_DEVICE *Device,
    APPLE_AGX_U64 Owner, APPLE_AGX_U32 Generation, APPLE_AGX_U32 Issue,
    APPLE_AGX_U32 *Fence);
HRESULT AdmissionUmdScreenPollQueryFence(ADMISSION_UMD_DEVICE *Device,
    APPLE_AGX_U64 Owner, APPLE_AGX_U32 Generation, APPLE_AGX_U32 Issue,
    APPLE_AGX_U32 Fence, BOOL *Completed);
HRESULT AdmissionUmdScreenConsumeQueryFence(ADMISSION_UMD_DEVICE *Device,
    APPLE_AGX_U64 Owner, APPLE_AGX_U32 Generation, APPLE_AGX_U32 Issue,
    APPLE_AGX_U32 Fence);
HRESULT AdmissionUmdScreenDetachQueryFence(ADMISSION_UMD_DEVICE *Device,
    APPLE_AGX_U64 Owner, APPLE_AGX_U32 Generation, APPLE_AGX_U32 Issue,
    APPLE_AGX_U32 Fence);
HRESULT AdmissionUmdScreenCollectDetachedQueryFences(
    ADMISSION_UMD_DEVICE *Device);
HRESULT AdmissionUmdScreenAdoptAllocation(
    ADMISSION_UMD_DEVICE *Device, D3DKMT_HANDLE KernelAllocation,
    APPLE_AGX_U64 Bytes, APPLE_AGX_U64 Alignment,
    APPLE_AGX_U32 ClassId, APPLE_AGX_U32 Flags,
#ifdef APPLE_AGX_GPUVA_WINSYS
    BOOL WrittenPrimary, BOOL Direct,
#endif
    AGX_WIN32_SCREEN_BUFFER *Buffer);
/* PITCH-2: the General class MaximumBytes the KMD reported for this
 * adapter (the adopt limit); 0 when unknown, so every size check fails. */
APPLE_AGX_U64 AdmissionUmdPresentationClassMaximumBytes(
    const ADMISSION_UMD_DEVICE *Device);
BOOL AdmissionUmdScreenAllocationRegistered(
    ADMISSION_UMD_DEVICE *Device, D3DKMT_HANDLE KernelAllocation);
HRESULT AdmissionUmdScreenQuerySource(ADMISSION_UMD_DEVICE *Device,
                                      APPLE_AGX_U64 Token,
                                      ADMISSION_UMD_SCREEN_SOURCE *Source);
HRESULT AdmissionUmdScreenAcquireSource(
    ADMISSION_UMD_DEVICE *Device,
    const ADMISSION_UMD_SCREEN_SOURCE *Expected,
    ADMISSION_UMD_SCREEN_SOURCE *Held);
HRESULT AdmissionUmdScreenReleaseSource(
    ADMISSION_UMD_DEVICE *Device,
    const ADMISSION_UMD_SCREEN_SOURCE *Held);
HRESULT AdmissionUmdScreenAssociateNativeBo(
    ADMISSION_UMD_DEVICE *Device, APPLE_AGX_U64 Token,
    const void *NativeBo, APPLE_AGX_U64 NativeBoSerial);
HRESULT AdmissionUmdScreenQueryNativeBo(
    ADMISSION_UMD_DEVICE *Device, const void *NativeBo,
    APPLE_AGX_U64 NativeBoSerial, ADMISSION_UMD_SCREEN_SOURCE *Source);
HRESULT AdmissionUmdScreenDetachNativeBo(
    ADMISSION_UMD_DEVICE *Device, APPLE_AGX_U64 Token,
    const void *NativeBo, APPLE_AGX_U64 NativeBoSerial);
#ifdef APPLE_AGX_GPUVA_WINSYS
/* ADMISSION_UMD_LOCK2_WAY_* of this buffer now */
int AdmissionUmdScreenLock2Way(const ADMISSION_UMD_DEVICE *Device,
                               const ADMISSION_UMD_SCREEN_BUFFER *Buffer);
BOOL AdmissionUmdScreenLock2(ADMISSION_UMD_DEVICE *Device,
                             const ADMISSION_UMD_SCREEN_BUFFER *Buffer,
                             UINT Site, D3DDDICB_LOCK *Lock);
#endif
#ifdef APPLE_AGX_GPUVA_WINSYS
BOOL AdmissionUmdScreenLock2Shared(ADMISSION_UMD_DEVICE *Device,
                                   const ADMISSION_UMD_SCREEN_BUFFER *Buffer,
                                   UINT Site, ULONGLONG LastUse,
                                   D3DDDICB_LOCK *Lock);
#endif
HRESULT AdmissionUmdScreenUnlock(ADMISSION_UMD_DEVICE *Device,
                                 D3DKMT_HANDLE Allocation, BOOL Lock2);
HRESULT AdmissionUmdScreenPrepareSubmissionMaps(
    ADMISSION_UMD_DEVICE *Device,
    const ADMISSION_UMD_DRAW_SUBMISSION *Submission);
#if defined(__cplusplus)
}
#endif

#endif /* APPLE_AGX_UMD_INTERNAL_H */
