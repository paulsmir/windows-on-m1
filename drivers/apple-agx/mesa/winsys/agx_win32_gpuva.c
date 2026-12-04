#include "agx_win32_gpuva.h"
#include <stdlib.h>
#include <string.h>

#define AGX_GPUVA_PAGE 0x10000ULL
#define AGX_GPUVA_LIMIT (1ULL << 39)

int AgxWin32RefAppend(AGX_WIN32_REF_LIST *list, const AGX_WIN32_REF *ref) {
  if (list->Incomplete) return 0;
  if (list->Count == list->Capacity) {
    unsigned cap = list->Capacity ? list->Capacity * 2u : 64u;
    if (cap < list->Capacity || (size_t)cap > SIZE_MAX / sizeof(*ref)) {
      list->Incomplete = 1; return 0;
    }
    void *items = realloc(list->Items, (size_t)cap * sizeof(*ref));
    if (!items) { list->Incomplete = 1; return 0; }
    list->Items = items; list->Capacity = cap;
  }
  list->Items[list->Count++] = *ref;
  return 1;
}
void AgxWin32RefCleanup(AGX_WIN32_REF_LIST *list) {
  free(list->Items); memset(list, 0, sizeof(*list));
}
unsigned AgxWin32RefCheck(const AGX_WIN32_REF *r,
    const AGX_WIN32_GPUVA_BO *const *refs, unsigned count) {
  if (!r->Va || !r->Bytes || r->Bytes > UINT64_MAX - r->Va)
    return AgxRefRange;
  unsigned result = AgxRefMissing;
  for (unsigned i = 0; i < count; ++i) {
    const AGX_WIN32_GPUVA_BO *b = refs[i];
    if (!b || !b->Bound || !b->Allocation || r->Va < b->Va ||
        r->Va - b->Va >= b->Bytes) continue;
    if (r->Allocation && r->Allocation != b->Allocation) {
      if (result == AgxRefMissing) result = AgxRefOwner;
      continue;
    }
    if (r->Bytes <= b->Bytes - (r->Va - b->Va)) return 0;
    result = AgxRefRange;
  }
  return result;
}
static int ref_violation(AGX_WIN32_GPUVA_SPACE *space,
    const AGX_WIN32_REF *ref, unsigned reason) {
  if (!space->RefReported) {
    space->RefReported = 1;
    if (space->RefReport) space->RefReport(space->Context, ref, reason);
  }
  return !space->RefRefuse;
}
static int validate_refs(AGX_WIN32_GPUVA_SPACE *space,
    const AGX_WIN32_GPUVA_BO *const *refs, unsigned count, int resident) {
  const AGX_WIN32_REF_LIST *list = space->Validation;
  if (!list) return 1;
  if (list->Incomplete) {
    AGX_WIN32_REF empty = {0};
    return ref_violation(space, &empty, AgxRefIncomplete);
  }
  /* Prefer actual descriptor contents, then API bindings, before generic
   * native registration: the first receipt should identify the API slot. */
  for (unsigned pass = 0; pass < 3; ++pass) {
    for (unsigned i = 0; i < list->Count; ++i) {
      const AGX_WIN32_REF *r = &list->Items[i];
      unsigned priority = r->Path == 5 ? 0 : r->Path == 2 ? 1 : 2;
      if (priority != pass) continue;
      unsigned reason = AgxWin32RefCheck(r, refs, count);
      if (!reason && resident && space->RefResident && r->Allocation &&
          !space->RefResident(space->Context, r->Allocation)) reason = AgxRefNotResident;
      if (reason) return ref_violation(space, r, reason);
    }
  }
  return 1;
}

int AgxWin32GpuvaInit(AGX_WIN32_GPUVA_SPACE *space,
                      const AGX_WIN32_GPUVA_OPS *ops, void *context) {
  if (!space || !ops || !context || !ops->Reserve || !ops->Map ||
      !ops->Free || !ops->MakeResident || !ops->WaitPaging ||
      !ops->Submit || !ops->WaitRender || !ops->Evict) return 0;
  memset(space, 0, sizeof(*space));
  space->Ops = *ops;
  space->Context = context;
  return 1;
}

int AgxWin32GpuvaBind(AGX_WIN32_GPUVA_SPACE *space, AGX_WIN32_GPUVA_BO *bo,
                      uint64_t allocation, uint64_t bytes, int low_va,
                      unsigned protection) {
  uint64_t length, va = 0, fence = 0;
  int mapped;
  /* LOW_VA means a 32-bit USC offset, not an absolute VA below 4 GiB.
   * Keep offset zero unused, as native USC fields use zero as absent. */
  const uint64_t minimum = low_va ?
      APPLE_AGX_G4_USC_EXECUTION_BASE + AGX_GPUVA_PAGE : AGX_GPUVA_PAGE;
  const uint64_t limit = low_va ? APPLE_AGX_G4_USC_EXECUTION_BASE +
      APPLE_AGX_G4_USC_WINDOW_BYTES : AGX_GPUVA_LIMIT;
  if (!space || !bo || !allocation || bo->Bound || space->Terminal ||
      (protection & ~(AGX_GPUVA_MAP_WRITE | AGX_GPUVA_MAP_EXECUTE)) ||
      !bytes || bytes > limit - minimum ||
      bytes > UINT64_MAX - (AGX_GPUVA_PAGE - 1)) return 0;
  length = (bytes + AGX_GPUVA_PAGE - 1) & ~(AGX_GPUVA_PAGE - 1);
  if (!space->Ops.Reserve(space->Context, length, minimum, limit, &va))
    return 0;
  if (va < minimum || (va & (AGX_GPUVA_PAGE - 1)) || va >= limit ||
      length > limit - va) {
    if (va && !space->Ops.Free(space->Context, va, length))
      space->Terminal = 1;
    return 0;
  }
  mapped = space->Ops.Map(space->Context, allocation, va, length >> 12,
                          protection, &fence);
  if (mapped == 3) {
    /* Callback accepted a mapping but its returned ownership is uncertain. */
    space->Terminal = 1;
    return 0;
  }
  if (!mapped) {
    if (!space->Ops.Free(space->Context, va, length)) space->Terminal = 1;
    return 0;
  }
  /* DFW: with the switch on, a returned fence is remembered on the buffer
   * and waited for by the first submission that names it (or by Settle /
   * Unbind). A pending update without a fence stays an error either way. */
  if ((mapped == 2 && !fence) ||
      (fence && !space->DeferBindWait &&
       !space->Ops.WaitPaging(space->Context, fence))) {
    /* A pending page-table update has uncertain ownership: do not free it. */
    space->Terminal = 1;
    return 0;
  }
  bo->Allocation = allocation;
  bo->Va = va;
  bo->Bytes = length;
  bo->Bound = 1;
  bo->PagingFence = 0;
  if (fence && space->DeferBindWait) {
    bo->PagingFence = fence;
    ++space->DeferredBinds;
  } else if (fence > space->PagingDone) {
    space->PagingDone = fence;
  }
  return 1;
}

/* DFW: wait for paging fence `fence` unless an earlier wait covered it.
 * 0: the wait failed; the page tables are then unknown and the space is
 * terminal, as after a failed wait in Bind. */
static int gpuva_wait_deferred(AGX_WIN32_GPUVA_SPACE *space, uint64_t fence) {
  if (fence <= space->PagingDone) return 1;
  ++space->DeferredWaits;
  if (!space->Ops.WaitPaging(space->Context, fence)) {
    space->Terminal = 1;
    return 0;
  }
  space->PagingDone = fence;
  return 1;
}

int AgxWin32GpuvaSettle(AGX_WIN32_GPUVA_SPACE *space,
                        const AGX_WIN32_GPUVA_BO *bo) {
  if (!space || !bo || space->Terminal) return 0;
  if (!bo->Bound) return 1;
  return gpuva_wait_deferred(space, bo->PagingFence);
}

int AgxWin32GpuvaUnbind(AGX_WIN32_GPUVA_SPACE *space,
                        AGX_WIN32_GPUVA_BO *bo) {
  /* DFW: never free an address under a page-table build still pending. */
  if (!space || !bo || !bo->Bound || space->Terminal || space->Held ||
      space->OlderCount || !gpuva_wait_deferred(space, bo->PagingFence) ||
      !space->Ops.Free(space->Context, bo->Va, bo->Bytes)) return 0;
  memset(bo, 0, sizeof(*bo));
  return 1;
}

uint64_t AgxWin32GpuvaNewestFence(const AGX_WIN32_GPUVA_SPACE *space) {
  if (!space) return 0;
  if (space->Held) return space->RenderFence;
  return space->OlderCount ? space->Older[space->OlderCount - 1u].Fence : 0;
}

int AgxWin32GpuvaUnbindAfter(AGX_WIN32_GPUVA_SPACE *space,
                             AGX_WIN32_GPUVA_BO *bo, uint64_t fence) {
  if (!space || !bo || !bo->Bound || space->Terminal) return 0;
  if (!fence) return AgxWin32GpuvaUnbind(space, bo);
  /* DFW: the release fence is checked first (no wait while it is in flight),
   * then the buffer's own page-table build is settled before the free. */
  if (AgxWin32GpuvaFenceHeld(space, fence) ||
      !gpuva_wait_deferred(space, bo->PagingFence) ||
      !space->Ops.Free(space->Context, bo->Va, bo->Bytes)) return 0;
  memset(bo, 0, sizeof(*bo));
  return 1;
}

int AgxWin32GpuvaReserveRange(AGX_WIN32_GPUVA_SPACE *space, uint64_t bytes,
                              uint64_t *va) {
  uint64_t reserved = 0;
  if (!space || !va || space->Terminal || !bytes ||
      (bytes & (AGX_GPUVA_PAGE - 1)) ||
      bytes > AGX_GPUVA_LIMIT - AGX_GPUVA_PAGE - AGX_WIN32_GPUVA_RANGE_GUARD) return 0;
  bytes += AGX_WIN32_GPUVA_RANGE_GUARD;
  if (!space->Ops.Reserve(space->Context, bytes, AGX_GPUVA_PAGE,
                          AGX_GPUVA_LIMIT, &reserved)) return 0;
  if (reserved < AGX_GPUVA_PAGE || (reserved & (AGX_GPUVA_PAGE - 1)) ||
      reserved >= AGX_GPUVA_LIMIT || bytes > AGX_GPUVA_LIMIT - reserved) {
    if (reserved && !space->Ops.Free(space->Context, reserved, bytes))
      space->Terminal = 1;
    return 0;
  }
  *va = reserved;
  return 1;
}

int AgxWin32GpuvaMapRange(AGX_WIN32_GPUVA_SPACE *space, uint64_t va,
                          uint64_t allocation, uint64_t offset, uint64_t bytes,
                          unsigned protection) {
  uint64_t fence = 0;
  int mapped;
  if (!space || !space->Ops.MapAt || space->Terminal || !allocation ||
      (protection & ~(AGX_GPUVA_MAP_WRITE | AGX_GPUVA_MAP_EXECUTE)) ||
      !bytes || ((va | offset | bytes) & (AGX_WIN32_GPUVA_MAP_PAGE - 1)) ||
      va < AGX_GPUVA_PAGE || va >= AGX_GPUVA_LIMIT ||
      bytes > AGX_GPUVA_LIMIT - va) return 0;
  mapped = space->Ops.MapAt(space->Context, allocation, va, offset >> 12,
                            bytes >> 12, protection, &fence);
  /* An accepted mapping with uncertain ownership, or a pending update
   * without a fence to wait on, leaves the page tables unknown. */
  if (mapped == 3 || (mapped == 2 && !fence) ||
      (mapped && fence && !space->Ops.WaitPaging(space->Context, fence))) {
    space->Terminal = 1;
    return 0;
  }
  return mapped != 0;
}

int AgxWin32GpuvaFreeRange(AGX_WIN32_GPUVA_SPACE *space, uint64_t va,
                           uint64_t bytes) {
  if (!space || space->Terminal || space->Held || space->OlderCount || !va ||
      !bytes || ((va | bytes) & (AGX_GPUVA_PAGE - 1)) ||
      bytes > AGX_GPUVA_LIMIT - AGX_GPUVA_PAGE - AGX_WIN32_GPUVA_RANGE_GUARD) return 0;
  return space->Ops.Free(space->Context, va, bytes + AGX_WIN32_GPUVA_RANGE_GUARD) != 0;
}

/* Diagnostic only: record which check refused, never changes the result. */
static int gpuva_refuse(AGX_WIN32_GPUVA_SPACE *space, unsigned line) {
  if (space) space->LastFailure = line;
  return 0;
}

/* EXP1093: the newest in-flight submission becomes the newest older one
 * (the caller guaranteed a free older slot). */
static void gpuva_shift(AGX_WIN32_GPUVA_SPACE *space) {
  if (!space->Held) return;
  AGX_WIN32_GPUVA_SET *older = &space->Older[space->OlderCount++];
  older->Handles = space->Held;
  older->Count = space->HeldCount;
  older->Fence = space->RenderFence;
  space->Held = NULL;
  space->HeldCount = 0;
  space->RenderFence = 0;
}

int AgxWin32GpuvaSubmit(AGX_WIN32_GPUVA_SPACE *space,
                        const AGX_WIN32_GPUVA_BO *const *references,
                        unsigned count, const AGX_WIN32_GPUVA_BO *command,
                        uint32_t command_bytes,
                        const AGX_WIN32_GPUVA_BO *const *written,
                        unsigned written_count, const void *private_data,
                        uint32_t private_bytes, uint64_t *completion) {
  uint64_t *handles, *written_handles = NULL, paging_fence = 0, render_fence = 0;
  int resident;
  unsigned found_command = 0;
  if (completion) *completion = 0;
  if (!space || !references || !count ||
      !command || !command->Bound || !command_bytes ||
      command_bytes > command->Bytes || !private_data || !private_bytes ||
      !completion || (written_count && !written) || written_count > count ||
      space->Terminal || space->OlderCount >= AgxSubmissionWindowLimit(space->SubmissionWindow) - 1u)
    return gpuva_refuse(space, __LINE__);
  handles = malloc((size_t)count * sizeof(*handles));
  if (!handles) return gpuva_refuse(space, __LINE__);
  for (unsigned i = 0; i < count; ++i) {
    const AGX_WIN32_GPUVA_BO *bo = references[i];
    if (!bo || !bo->Bound || !bo->Allocation || !bo->Va ||
        bo->Va >= AGX_GPUVA_LIMIT || bo->Bytes > AGX_GPUVA_LIMIT - bo->Va) {
      free(handles);
      return gpuva_refuse(space, __LINE__);
    }
    for (unsigned j = 0; j < i; ++j) {
      if (handles[j] == bo->Allocation) { free(handles); return gpuva_refuse(space, __LINE__); }
    }
    handles[i] = bo->Allocation;
    if (bo == command) found_command = 1;
  }
  if (!found_command) { free(handles); return gpuva_refuse(space, __LINE__); }
  if (written_count) {
    written_handles = malloc((size_t)written_count * sizeof(*written_handles));
    if (!written_handles) { free(handles); return gpuva_refuse(space, __LINE__); }
    for (unsigned i = 0; i < written_count; ++i) {
      const AGX_WIN32_GPUVA_BO *bo = written[i];
      unsigned found = 0;
      if (!bo || !bo->Bound) { free(written_handles); free(handles); return gpuva_refuse(space, __LINE__); }
      for (unsigned j = 0; j < count; ++j)
        if (references[j] == bo) found = 1;
      for (unsigned j = 0; j < i; ++j)
        if (written_handles[j] == bo->Allocation) found = 0;
      if (!found) { free(written_handles); free(handles); return gpuva_refuse(space, __LINE__); }
      written_handles[i] = bo->Allocation;
    }
  }
  if (!validate_refs(space, references, count, 0)) {
    free(written_handles); free(handles); return gpuva_refuse(space, __LINE__);
  }
  /* DFW: the page-table builds of the buffers this submission names must
   * have completed before it is submitted (the fence Bind did not wait
   * for). One wait for the highest; nothing is held yet, so a failure
   * (space terminal) refuses the submission with nothing to release. */
  {
    uint64_t deferred = 0;
    for (unsigned i = 0; i < count; ++i)
      if (references[i]->PagingFence > deferred)
        deferred = references[i]->PagingFence;
    if (!gpuva_wait_deferred(space, deferred)) {
      free(written_handles); free(handles); return gpuva_refuse(space, __LINE__);
    }
  }
  resident = space->Ops.MakeResident(space->Context, handles, count,
                                      &paging_fence);
  space->LastDetail = (unsigned)resident;
  /* Submission uses the written tokens only during this call. */
  if (resident == 3 || (resident == 2 && !paging_fence)) {
    space->Terminal = 1;
    gpuva_shift(space);
    space->Held = handles;
    space->HeldCount = count;
    free(written_handles);
    return gpuva_refuse(space, __LINE__);
  }
  if (!resident) {
    free(written_handles);
    free(handles);
    return gpuva_refuse(space, __LINE__);
  }
  if (paging_fence && !space->Ops.WaitPaging(space->Context, paging_fence)) {
    /* Residency was accepted, but paging completion is unknown. Retain
     * these holds exactly as for an uncertain Map/MakeResident; releasing
     * them could let trim invalidate a mapping still being updated. */
    space->Terminal = 1;
    gpuva_shift(space);
    space->Held = handles;
    space->HeldCount = count;
    free(written_handles);
    return gpuva_refuse(space, __LINE__);
  }
  /* MakeResident's paging fence has completed before inspecting UMD holds. */
  if (!validate_refs(space, references, count, 1)) {
    if (!space->Ops.Evict(space->Context, handles, count)) space->Terminal = 1;
    free(written_handles); free(handles); return gpuva_refuse(space, __LINE__);
  }
  int submitted = space->Ops.Submit(space->Context, written_handles,
      written_count, command->Va,
      command_bytes, private_data, private_bytes, &render_fence);
  space->LastDetail = 0x100u | (unsigned)submitted;
  free(written_handles);
  if (submitted == 2) {
    space->Terminal = 1;
    gpuva_shift(space);
    space->Held = handles;
    space->HeldCount = count;
    return gpuva_refuse(space, __LINE__);
  }
  if (!submitted || !render_fence) {
    if (!space->Ops.Evict(space->Context, handles, count)) space->Terminal = 1;
    free(handles);
    return gpuva_refuse(space, __LINE__);
  }
  gpuva_shift(space);
  space->Held = handles;
  space->HeldCount = count;
  space->RenderFence = render_fence;
  *completion = render_fence;
  return 1;
}

int AgxWin32GpuvaRetire(AGX_WIN32_GPUVA_SPACE *space, uint64_t completion) {
  unsigned upto = 0;
  int held;
  if (!space || !completion || space->Terminal) return 0;
  held = space->Held && completion == space->RenderFence;
  if (held) upto = space->OlderCount;
  else {
    while (upto < space->OlderCount && space->Older[upto].Fence != completion) ++upto;
    if (upto == space->OlderCount) return 0;  /* not an in-flight submission */
    ++upto;
  }
  /* EXP1093: older submissions complete (and retire) first, in GPU order. */
  while (upto--) {
    AGX_WIN32_GPUVA_SET *oldest = &space->Older[0];
    if (!space->Ops.WaitRender(space->Context, oldest->Fence)) return 0;
    if (!space->Ops.Evict(space->Context, oldest->Handles, oldest->Count)) {
      space->Terminal = 1;
      return 0;
    }
    free(oldest->Handles);
    memmove(&space->Older[0], &space->Older[1],
            (size_t)(--space->OlderCount) * sizeof(space->Older[0]));
    memset(&space->Older[space->OlderCount], 0, sizeof(space->Older[0]));
  }
  if (!held) return 1;
  if (!space->Ops.WaitRender(space->Context, completion)) return 0;
  if (!space->Ops.Evict(space->Context, space->Held, space->HeldCount)) {
    space->Terminal = 1;
    return 0;
  }
  free(space->Held);
  space->Held = NULL;
  space->HeldCount = 0;
  space->RenderFence = 0;
  return 1;
}

/* EXP1082: whether a submission's completion fence is signalled, without
 * waiting. Without the query every submission counts as complete, so callers
 * retire it (and wait) as before. */
int AgxWin32GpuvaComplete(AGX_WIN32_GPUVA_SPACE *space, uint64_t completion) {
  if (!space || !completion) return 0;
  return !space->Ops.QueryRender ||
         space->Ops.QueryRender(space->Context, completion) != 0;
}

uint64_t AgxWin32GpuvaHoldingFence(const AGX_WIN32_GPUVA_SPACE *space,
                                   uint64_t allocation) {
  if (!space || !allocation) return 0;
  for (unsigned i = 0; space->Held && i < space->HeldCount; ++i)
    if (space->Held[i] == allocation) return space->RenderFence;
  for (unsigned k = space->OlderCount; k--;)   /* newest older first */
    for (unsigned i = 0; i < space->Older[k].Count; ++i)
      if (space->Older[k].Handles[i] == allocation) return space->Older[k].Fence;
  return 0;
}

int AgxWin32GpuvaFenceHeld(const AGX_WIN32_GPUVA_SPACE *space,
                           uint64_t completion) {
  if (!space || !completion) return 0;
  if (space->Held && completion == space->RenderFence) return 1;
  for (unsigned k = 0; k < space->OlderCount; ++k)
    if (space->Older[k].Fence == completion) return 1;
  return 0;
}
