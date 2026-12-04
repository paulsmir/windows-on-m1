#ifndef AGX_WIN32_GPUVA_H
#define AGX_WIN32_GPUVA_H

#include <stdint.h>
#include "agx_win32_submission_window.h"
#include "apple_agx_g3_private_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AGX_GPUVA_MAP_WRITE 1u
#define AGX_GPUVA_MAP_EXECUTE 2u
/* Default submissions in flight (newest included). Q19 configures the
 * same bounded window in the winsys and runtime hold admission. */
#define AGX_GPUVA_IN_FLIGHT 4u

/* Host-testable boundary around WDDM callbacks. Return 0 on failure, 1 for
 * completed work, 2 for pending work. Map and MakeResident may return 3 after uncertain
 * accepted mapping; Submit may return 2 after an accepted command whose
 * completion signal failed. All calls are serialized. */
typedef struct {
  int (*Reserve)(void *, uint64_t, uint64_t, uint64_t, uint64_t *);
  int (*Map)(void *, uint64_t, uint64_t, uint64_t, unsigned, uint64_t *);
  int (*Free)(void *, uint64_t, uint64_t);
  int (*MakeResident)(void *, const uint64_t *, unsigned, uint64_t *);
  int (*WaitPaging)(void *, uint64_t);
  int (*Submit)(void *, const uint64_t *, unsigned, uint64_t, uint32_t,
                const void *, uint32_t, uint64_t *);
  int (*WaitRender)(void *, uint64_t);
  int (*Evict)(void *, const uint64_t *, unsigned);
  int (*PrivateEscape)(void *, APPLE_AGX_G3_PRIVATE_REQUEST *);
  /* EXP1082 (optional): non-blocking, 1 once the render fence is signalled. */
  int (*QueryRender)(void *, uint64_t);
  /* GPU timestamps (optional): 1 with the firmware start/end ticks, the
   * tick frequency and the KMD's QPC when it took them, for the completed
   * batch whose command BO is at the GPU VA (0: the newest job's end and
   * QPC, for calibration); 0 when the KMD holds none. */
  int (*GpuTimestamps)(void *, uint64_t, uint64_t *, uint64_t *, uint64_t *,
                       uint64_t *);
  /* C53 B0 (optional): Map at an allocation offset (in 4 KiB pages) into a
   * reserved range; an alias, never the allocation's canonical VA. Same
   * results as Map. */
  int (*MapAt)(void *, uint64_t, uint64_t, uint64_t, uint64_t, unsigned, uint64_t *);
} AGX_WIN32_GPUVA_OPS;

typedef struct {
  uint64_t Allocation; /* UMD token resolved to a VidMm handle by the adapter */
  uint64_t Va;
  uint64_t Bytes;
  unsigned Bound;
  /* DFW (deferred fence wait): the paging fence of this buffer's page-table
   * build when Bind did not wait for it (0: none). It stays set; whether it
   * is still pending is PagingFence > the space's PagingDone. */
  uint64_t PagingFence;
} AGX_WIN32_GPUVA_BO;

/* Diagnostic snapshots contain values, never borrowed resource pointers. */
enum AGX_WIN32_REF_KIND {
  AgxRefDescriptor=1, AgxRefCbv, AgxRefSrv, AgxRefUav, AgxRefVertex,
  AgxRefIndex, AgxRefIndirect, AgxRefCount, AgxRefTarget, AgxRefDepth,
  AgxRefStreamOutput, AgxRefEncoder, AgxRefPool, AgxRefSampler,
  AgxRefQuery, AgxRefScratch, AgxRefNative, AgxRefHeap
};
enum AGX_WIN32_REF_RESULT {
  AgxRefMissing=1, AgxRefOwner, AgxRefRange, AgxRefIncomplete, AgxRefNotResident
};
typedef struct {
  uint64_t Va, Bytes, Allocation, Object, Execute;
  unsigned Command, Kind, Stage, Slot, Root, Path, List;
} AGX_WIN32_REF;
typedef struct {
  AGX_WIN32_REF *Items;
  unsigned Count, Capacity, Incomplete;
} AGX_WIN32_REF_LIST;
int AgxWin32RefAppend(AGX_WIN32_REF_LIST *, const AGX_WIN32_REF *);
void AgxWin32RefCleanup(AGX_WIN32_REF_LIST *);
unsigned AgxWin32RefCheck(const AGX_WIN32_REF *, const AGX_WIN32_GPUVA_BO *const *, unsigned);

/* EXP1093: a submission still in flight behind the newest one. */
typedef struct {
  uint64_t *Handles;
  unsigned Count;
  uint64_t Fence;
} AGX_WIN32_GPUVA_SET;

typedef struct {
  AGX_WIN32_GPUVA_OPS Ops;
  void *Context;
  /* The newest submission's residency set and fence. */
  uint64_t *Held;
  uint64_t RenderFence;
  unsigned HeldCount;
  /* EXP1093: older submissions still in flight behind the newest one,
   * oldest first; they retire in this (GPU) order. EXP1203: up to
   * AGX_GPUVA_IN_FLIGHT submissions in flight (was two): CS 1.6 submits
   * three per frame, so with two every frame waited for its own previous
   * submission. A submission needs a free older slot. */
  AGX_WIN32_GPUVA_SET Older[AGX_SUBMISSION_WINDOW_MAX - 1u];
  unsigned SubmissionWindow; /* zero/default: four; opt-in: sixteen */
  unsigned OlderCount;
  unsigned Terminal;
  unsigned LastFailure; /* diagnostic: source line of the last refused call */
  unsigned LastDetail;  /* diagnostic: MakeResident/Submit callback result */
  /* Set only for the duration of one caller-serialized native submission. */
  const AGX_WIN32_REF_LIST *Validation;
  void (*RefReport)(void *, const AGX_WIN32_REF *, unsigned);
  int (*RefResident)(void *, uint64_t); /* UMD token has a residency + submit hold */
  unsigned RefRefuse, RefReported;
  /* DFW (deferred fence wait; default off). Windows requires the paging
   * fence of a Map only before the first submission that uses the mapping.
   * DeferBindWait != 0: Bind stores the fence in the buffer instead of
   * waiting; Submit waits the highest pending fence among its references;
   * Unbind / UnbindAfter / Settle wait a buffer's own. Paging fences of one
   * paging queue only grow, so PagingDone (the highest fence waited for)
   * covers every fence up to it. DeferredBinds / DeferredWaits: binds that
   * did not wait, and waits made later for them (receipt only). */
  unsigned DeferBindWait;
  uint64_t PagingDone;
  unsigned DeferredBinds, DeferredWaits;
} AGX_WIN32_GPUVA_SPACE;

int AgxWin32GpuvaInit(AGX_WIN32_GPUVA_SPACE *, const AGX_WIN32_GPUVA_OPS *, void *);
int AgxWin32GpuvaBind(AGX_WIN32_GPUVA_SPACE *, AGX_WIN32_GPUVA_BO *,
                      uint64_t Allocation, uint64_t Bytes, int LowVa,
                      unsigned Protection);
int AgxWin32GpuvaUnbind(AGX_WIN32_GPUVA_SPACE *, AGX_WIN32_GPUVA_BO *);
/* DFW: wait for this buffer's page-table build if Bind deferred it and no
 * later wait has covered it. 1: nothing pending any more. 0: the wait
 * failed and the space is terminal. Call before destroying the buffer's
 * allocation and before handing its GPU address to the kernel outside
 * AgxWin32GpuvaSubmit; Submit, Unbind and UnbindAfter do it themselves. */
int AgxWin32GpuvaSettle(AGX_WIN32_GPUVA_SPACE *, const AGX_WIN32_GPUVA_BO *);
/* C53 B0 (D3D12-C53-tiled-buffers-plan.md): a reserved range of 64 KiB tiles
 * with no backing; tiles are then mapped at allocation offsets. A range and
 * its size are 64 KiB aligned; a map is AGX_WIN32_GPUVA_MAP_PAGE aligned. Free refuses while any
 * submission is in flight, as Unbind does. C53 B4: each reservation carries
 * one never-mapped 64 KiB guard tile after its Bytes (reserved and freed with
 * it), so no tile mapping, and no merged UMD alias, continues into the next
 * reservation. */
#define AGX_WIN32_GPUVA_RANGE_GUARD 0x10000ull
/* C53 T2D: MapRange maps whole AGX pages (16 KiB): a reserved texture binds
 * its hardware tiles one page each. Ranges stay 64 KiB tiles. */
#define AGX_WIN32_GPUVA_MAP_PAGE 0x4000ull
int AgxWin32GpuvaReserveRange(AGX_WIN32_GPUVA_SPACE *, uint64_t Bytes, uint64_t *Va);
int AgxWin32GpuvaMapRange(AGX_WIN32_GPUVA_SPACE *, uint64_t Va, uint64_t Allocation,
                          uint64_t Offset, uint64_t Bytes, unsigned Protection);
int AgxWin32GpuvaFreeRange(AGX_WIN32_GPUVA_SPACE *, uint64_t Va, uint64_t Bytes);
int AgxWin32GpuvaSubmit(AGX_WIN32_GPUVA_SPACE *,
                        const AGX_WIN32_GPUVA_BO *const *, unsigned Count,
                        const AGX_WIN32_GPUVA_BO *Command, uint32_t CommandBytes,
                        const AGX_WIN32_GPUVA_BO *const *Written,
                        unsigned WrittenCount,
                        const void *PrivateData, uint32_t PrivateBytes,
                        uint64_t *CompletionFence);
int AgxWin32GpuvaRetire(AGX_WIN32_GPUVA_SPACE *, uint64_t CompletionFence);
int AgxWin32GpuvaComplete(AGX_WIN32_GPUVA_SPACE *, uint64_t CompletionFence);
/* EXP1093: whether an in-flight submission names this allocation, and the
 * fence of the newest one that does (0: none). */
uint64_t AgxWin32GpuvaHoldingFence(const AGX_WIN32_GPUVA_SPACE *, uint64_t Allocation);
/* Whether CompletionFence is an in-flight (held) submission's fence. */
int AgxWin32GpuvaFenceHeld(const AGX_WIN32_GPUVA_SPACE *, uint64_t CompletionFence);
/* RC71: the completion fence of the newest submission in flight (0: none). */
uint64_t AgxWin32GpuvaNewestFence(const AGX_WIN32_GPUVA_SPACE *);
/* RC71 (EXP1990): free the VA of a BO whose allocation is already destroyed
 * once Fence -- the newest submission in flight when it was released
 * (AgxWin32GpuvaNewestFence) -- has retired. Submissions retire in order and
 * no later one can name a destroyed allocation, so nothing can still use the
 * range. Fence 0 needs an idle space, as Unbind. 0 while Fence is in flight. */
int AgxWin32GpuvaUnbindAfter(AGX_WIN32_GPUVA_SPACE *, AGX_WIN32_GPUVA_BO *,
                             uint64_t Fence);

#ifdef __cplusplus
}
#endif

#endif
