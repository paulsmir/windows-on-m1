#ifndef APPLE_AGX_RENDER_NATIVE_STAGING_RECEIPT_H
#define APPLE_AGX_RENDER_NATIVE_STAGING_RECEIPT_H
/* Plain C types like render_omitted_leaves.h: no user-mode CRT header may
 * reach the KMD build (EXP1923). v1 little-endian REG_BINARY
 * Wom1G3NativePteRefusal, written by the paging receipt worker.
 *
 * RC60 (EXP1981): one native-staging UpdatePageTable page that the KMD did
 * not publish as a native leaf because it is not the authenticated ring page
 * at its allocation offset. The first refusal is kept field by field; the
 * totals count every later one. VidMm's logical mapping is still applied and
 * the process is not poisoned; only the affected 16 KiB group stays omitted.
 * No pointer in this record is dereferenced by the worker or a decoder. */
#define ADMISSION_NATIVE_PTE_REFUSAL_VERSION 1u
/* Reason: why the page cannot be published from the native ring. */
#define ADMISSION_NATIVE_PTE_OWNER 1u   /* group page owned by another hAllocation */
#define ADMISSION_NATIVE_PTE_SEGMENT 2u /* valid PTE outside system segment 0 */
#define ADMISSION_NATIVE_PTE_RANGE 3u   /* allocation offset outside the binding */
#define ADMISSION_NATIVE_PTE_RING 4u    /* PFN is a ring page at another offset */
#define ADMISSION_NATIVE_PTE_FOREIGN 5u /* PFN is not a page of the ring */
#define ADMISSION_NATIVE_PTE_NONE (~0ULL)
typedef struct {
  unsigned int Version, Bytes, Reason, UpdateFlags;
  /* Input geometry of the first refused update (DXGK units). InputIndex is
   * ~0u for a retained neighbour page that this update did not supply. */
  unsigned int StartIndex, NumPageTableEntries, PageIndex, InputIndex;
  unsigned int Segment, OsProcessId, PageTableLevel, Reserved;
  unsigned long long Qpc, ProcessId, Allocation, PageOwner;
  unsigned long long FirstPteVirtualAddress, AllocationOffsetInBytes;
  unsigned long long PageVa, PageAllocationOffset, PageIpa;
  unsigned long long InputPteFlags, InputPageAddress;
  /* Ring identity: ExpectedIpa is the authenticated page at
   * BindingOffset + PageAllocationOffset, RingOffset the ring offset whose
   * page equals PageIpa; both ADMISSION_NATIVE_PTE_NONE when absent. */
  unsigned long long ExpectedIpa, BindingOffset, BindingBytes, RingOffset;
  unsigned long long RefusedGroups, RefusedUpdates;
} ADMISSION_NATIVE_PTE_REFUSAL;

/* D2 (EXP3193): v1 little-endian REG_BINARY Wom1NativeRingState, written by
 * the paging receipt worker after every native-ring lifetime event. Portal 2
 * device removal left all four global ring slots charged (NativeStagingBytes
 * 60 MiB) and every later process in the boot mapped no arena. The record
 * tells apart: (i) DxgkDdiDestroyProcess never called (slot DestroyCalls 0),
 * (ii) DestroyProcess refused by a non-native branch (LastDestroyResult),
 * (iii) a bound allocation kept by a refused DestroyAllocation
 * (BusyAllocations, Bindings). Diagnostics only: no field drives behaviour. */
#define ADMISSION_NATIVE_RING_STATE_VERSION 1u
#define ADMISSION_NATIVE_RING_STATE_SLOTS 4u
/* LastEvent */
#define ADMISSION_NATIVE_RING_EVENT_MAP 1u
#define ADMISSION_NATIVE_RING_EVENT_MAP_FULL 2u     /* no free global slot */
#define ADMISSION_NATIVE_RING_EVENT_UNBIND 3u
#define ADMISSION_NATIVE_RING_EVENT_EXIT_UNMAP 4u   /* process-exit notify */
#define ADMISSION_NATIVE_RING_EVENT_DESTROY 5u      /* DestroyProcess result */
#define ADMISSION_NATIVE_RING_EVENT_EARLY_RELEASE 6u
#define ADMISSION_NATIVE_RING_EVENT_EARLY_KEEP 7u
#define ADMISSION_NATIVE_RING_EVENT_FINAL_RELEASE 8u
#define ADMISSION_NATIVE_RING_EVENT_ALLOCATION_BUSY 9u
#define ADMISSION_NATIVE_RING_EVENT_CANCEL 10u
/* DestroyResults index / slot LastDestroyResult (0: never called) */
#define ADMISSION_NATIVE_DESTROY_OK 1u
#define ADMISSION_NATIVE_DESTROY_NATIVE_BUSY 2u     /* rings mapped/bound/preparing */
#define ADMISSION_NATIVE_DESTROY_SCENE 3u           /* private scene queued or quarantined */
#define ADMISSION_NATIVE_DESTROY_DEVICE_REFS 4u
#define ADMISSION_NATIVE_DESTROY_CONTEXT_REFS 5u
#define ADMISSION_NATIVE_DESTROY_MAP_REFS 6u
#define ADMISSION_NATIVE_DESTROY_UNCERTAIN 7u
#define ADMISSION_NATIVE_DESTROY_GRAPH 8u
#define ADMISSION_NATIVE_DESTROY_STORAGE 9u
#define ADMISSION_NATIVE_DESTROY_SHADOW 10u
#define ADMISSION_NATIVE_DESTROY_BOOTSTRAP 11u
#define ADMISSION_NATIVE_DESTROY_HANDLE 12u
#define ADMISSION_NATIVE_DESTROY_RESULTS 16u
/* KeepReasons index / slot LastKeepReason: why DestroyProcess kept a ring
 * before the non-native branches. */
#define ADMISSION_NATIVE_KEEP_NOT_IDLE 1u           /* mapped, bound, preparing or releasing */
#define ADMISSION_NATIVE_KEEP_UNCERTAIN 2u          /* graph TLB state uncertain */
#define ADMISSION_NATIVE_KEEP_PTE 3u                /* a table-shadow PTE still names a ring page */
#define ADMISSION_NATIVE_KEEP_NO_MEMORY 4u          /* proof table not allocated */
#define ADMISSION_NATIVE_KEEP_REASONS 8u
/* DestroyAllocation refusals of a bound native allocation */
#define ADMISSION_NATIVE_ALLOCATION_BUSY_OPEN 1u
#define ADMISSION_NATIVE_ALLOCATION_BUSY_SCANOUT 2u
/* Slot Flags */
#define ADMISSION_NATIVE_RING_MAPPED 1u
#define ADMISSION_NATIVE_RING_CLOSING 2u
#define ADMISSION_NATIVE_RING_PREPARING 4u
#define ADMISSION_NATIVE_RING_RELEASING 8u
#define ADMISSION_NATIVE_RING_EVER_BOUND 16u
typedef struct {
  unsigned int OsProcessId, Bytes, Bindings, Flags;
  unsigned int DestroyCalls, LastDestroyResult, LastKeepReason, BusyAllocations;
  unsigned long long Token;
} ADMISSION_NATIVE_RING_SLOT;
typedef struct {
  unsigned int Version, Bytes, Sequence, LastEvent;
  unsigned int LastOsProcessId, LastResult, Maps, MapRefusedFull;
  unsigned int ExitUnmaps, Unbinds, DestroyCalls, EarlyReleased;
  unsigned int EarlyKept, FinalReleased, AllocationBusyOpen, AllocationBusyScanout;
  unsigned int DestroyResults[ADMISSION_NATIVE_DESTROY_RESULTS];
  unsigned int KeepReasons[ADMISSION_NATIVE_KEEP_REASONS];
  ADMISSION_NATIVE_RING_SLOT Slots[ADMISSION_NATIVE_RING_STATE_SLOTS];
} ADMISSION_NATIVE_RING_STATE;
#endif
