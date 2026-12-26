#include "gpuva_g3_private.h"
#include "apple_agx_gpuva_g3_caps.h"
/* L1 receipt-only lock profile: every fast mutex in this file is the G3
 * state Lock (gpuva_g3_private.h). */
#define ADMISSION_G3_LOCK_FILE 2u
#define ExAcquireFastMutex(m) ADMISSION_G3_PROFILED_ACQUIRE(m)
#define ExReleaseFastMutex(m) ADMISSION_G3_PROFILED_RELEASE(m)

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)

enum {
  AdmissionG3PagingFailureTableAddress = 1u,
  AdmissionG3PagingFailureTableGraph = 2u,
  AdmissionG3PagingFailureParentFlags = 3u,
  AdmissionG3PagingFailureChildAddress = 4u,
  AdmissionG3PagingFailureChildGraph = 5u,
  AdmissionG3PagingFailureParentLink = 6u,
  AdmissionG3PagingFailureLeafGraph = 7u,
  AdmissionG3PagingTableInitialized = 8u,
  AdmissionG3PagingFailureTableMirror = 9u,
  AdmissionG3PagingFailureSubpage = 10u
};

static NTSTATUS AdmissionG3RejectPaging(
    ADMISSION_G3_PAGING_FAILURE *failure, ULONG branch,
    UINT index, const DXGK_PTE *pte, ULONGLONG child_ipa, NTSTATUS status) {
  failure->Branch = branch;
  failure->Index = index;
  failure->Status = (ULONG)status;
  failure->ChildIpa = child_ipa;
  if (pte != NULL) {
    failure->PteFlags = pte->Flags;
    failure->PageAddress = pte->PageTableAddress;
    failure->PageTablePageSize = (ULONG)pte->PageTablePageSize;
  }
  return status;
}

/* A removed edge retires its subtree only when no other parent retains it.
 * Tables populated before their first link are left alone. Local native leaves
 * keep their existing policy; only VidMm system residency is retired here. */
/* EXP1001 diagnostic: whole-table shadow clears in the leaf ring. */
static VOID AdmissionG3RecordTableEvent(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, ULONG flags) {
  ADMISSION_G3_LEAF_HISTORY *h;
  if (process == NULL || process->State == NULL) return;
  h = &process->State->LeafHistory[
      process->State->LeafHistoryNext++ % ADMISSION_G3_LEAF_RING];
  RtlZeroMemory(h, sizeof(*h));
  h->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  h->ProcessId = process->Graph.ProcessId;
  h->TableIpa = table_ipa;
  h->MappingGeneration = process->Graph.MappingGeneration;
  h->Count = 8192u;
  h->Flags = flags;
  h->FirstSegment = MAXULONG;
}

/* M2-f3: paging-process PTEs into segment 3 hold their granules. After is
 * NULL when the entries are dropped without replacement. */
static VOID AdmissionG3PoolPagingRefs(ADMISSION_CONTEXT *adapter,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *before,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *after, UINT first, UINT count) {
  ADMISSION_POOL_DEMAND *demand;
  BOOLEAN any = FALSE;
  UINT i;
  if (adapter == NULL || before == NULL) return;
  for (i = first; i < first + count && !any; ++i)
    any = (before[i].Flags &&
           before[i].SegmentId == ADMISSION_MEMORY_POOL_SEGMENT) ||
          (after != NULL && after[i].Flags &&
           after[i].SegmentId == ADMISSION_MEMORY_POOL_SEGMENT);
  if (!any) return;
  demand = AdmissionMemoryPoolLock(adapter);
  if (demand == NULL) return;
  for (i = first; i < first + count; ++i) {
    if (after != NULL && after[i].Flags &&
        after[i].SegmentId == ADMISSION_MEMORY_POOL_SEGMENT)
      AdmissionPoolDemandPagingRef(demand,
          after[i].GuestIpa - adapter->PoolIpa, 1);
    if (before[i].Flags &&
        before[i].SegmentId == ADMISSION_MEMORY_POOL_SEGMENT)
      AdmissionPoolDemandPagingRef(demand,
          before[i].GuestIpa - adapter->PoolIpa, -1);
  }
  AdmissionMemoryPoolUnlock(adapter);
}

/* Eviction tracking: a user process's entries [first, first + count) are about
 * to be published (+1) or have ended (-1). Exactly the arrays that become or
 * were ResidentPtes, once each. The paging process has none. */
VOID AdmissionG3PoolUserRefs(ADMISSION_G3_PROCESS *process,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count,
    const ADMISSION_POOL_PLACEMENT *owner, int delta) {
  ADMISSION_CONTEXT *adapter = process->State->Adapter;
  ADMISSION_POOL_DEMAND *demand = NULL;
  UINT i;
  if (ptes == NULL || adapter == NULL || !adapter->PoolEvictTrack) return;
  for (i = first; i < first + count; ++i) {
    if (!ptes[i].Flags || ptes[i].SegmentId != ADMISSION_MEMORY_POOL_SEGMENT)
      continue;
    if (demand == NULL && (demand = AdmissionMemoryPoolLock(adapter)) == NULL)
      return;
    AdmissionPoolEvictUserRef(demand, ptes[i].GuestIpa - adapter->PoolIpa,
                              owner, process->Graph.ProcessId, delta);
  }
  if (demand != NULL) AdmissionMemoryPoolUnlock(adapter);
}

static BOOLEAN AdmissionG3RetireSystemSubtree(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, ULONGLONG retired_parent, UINT depth) {
  APPLE_AGX_GPUVA_G3_NODE *edge;
  ADMISSION_G3_TABLE_SHADOW *shadow;
  if (!table_ipa || table_ipa == process->Graph.RootIpa) return TRUE;
  if (depth > 2u) return FALSE;
  /* Clears leaves of tables that this update does not copy back. */
  InterlockedIncrement64(&process->State->LeafWork.CopyEpoch);
  for (edge = process->Graph.Parents; edge; edge = edge->Next)
    if (edge->AuxIpa == table_ipa && !edge->SystemRetired &&
        edge->Ipa != retired_parent) return TRUE;
  for (edge = process->Graph.Parents; edge; edge = edge->Next) {
    if (edge->Ipa != table_ipa) continue;
    edge->SystemRetired = 1u;
    if (!AdmissionG3RetireSystemSubtree(process, edge->AuxIpa, table_ipa, depth + 1u))
      return FALSE;
  }
  for (UINT index = 0u; index < 2048u; ++index) {
    const APPLE_AGX_GPUVA_G3_NODE *leaf =
        AppleAgxGpuvaG3GraphLeaf(&process->Graph, table_ipa, index);
    if (!leaf || leaf->Kind != AppleAgxGpuvaG3SystemBacking) continue;
    if (!AppleAgxGpuvaG3GraphUpdateLeaf(&process->Graph,
            table_ipa, index, 0ULL, false)) return FALSE;
  }
  AdmissionG3RecordTableEvent(process, table_ipa,
                              ADMISSION_G3_LEAF_EVENT_SYSTEM_RETIRE);
  for (shadow = process->TableShadows; shadow; shadow = shadow->Next) {
    if (shadow->BrokerIpa != table_ipa) continue;
    AdmissionG3NativeInvalidatePtes(process, shadow->ResidentPtes, 0u, 8192u);
    AdmissionG3PoolUserRefs(process, shadow->ResidentPtes, 0u, 8192u, NULL, -1);
    if (process->CpuOnlyMappings)
      AdmissionG3PoolPagingRefs(process->State->Adapter, shadow->LogicalPtes,
                                NULL, 0u, 8192u);
    for (UINT i = 0u; i < 8192u; ++i) {
      if (shadow->ResidentPtes && shadow->ResidentPtes[i].Flags &&
          ADMISSION_G3_FRAME_SEGMENT(shadow->ResidentPtes[i].SegmentId)) {
        AppleAgxGpuvaG3MappingRelease(&process->Graph, shadow->ResidentPtes[i].GuestIpa);
        RtlZeroMemory(&shadow->ResidentPtes[i], sizeof(*shadow->ResidentPtes));
      }
      if (shadow->LogicalPtes &&
          ADMISSION_G3_FRAME_SEGMENT(shadow->LogicalPtes[i].SegmentId))
        RtlZeroMemory(&shadow->LogicalPtes[i], sizeof(*shadow->LogicalPtes));
    }
  }
  return !process->Graph.Uncertain;
}

static void AdmissionG3ActivateSystemSubtree(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, UINT depth) {
  APPLE_AGX_GPUVA_G3_NODE *edge;
  if (depth > 2u) return;
  for (edge = process->Graph.Parents; edge; edge = edge->Next) {
    if (edge->Ipa != table_ipa) continue;
    edge->SystemRetired = 0u;
    AdmissionG3ActivateSystemSubtree(process, edge->AuxIpa, depth + 1u);
  }
}

/* GraphRegisterTable has already removed the old native edges. */
static void AdmissionG3ResetTableShadow(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa) {
  ADMISSION_G3_TABLE_SHADOW *s;
  AdmissionG3RecordTableEvent(process, table_ipa, ADMISSION_G3_LEAF_EVENT_RESET);
  for (s = process->TableShadows; s; s = s->Next) {
    if (s->BrokerIpa != table_ipa) continue;
    AdmissionG3NativeInvalidatePtes(process, s->ResidentPtes, 0u, 8192u);
    AdmissionG3PoolUserRefs(process, s->ResidentPtes, 0u, 8192u, NULL, -1);
    if (s->ResidentPtes) {
      for (UINT i = 0u; i < 8192u; ++i)
        if (s->ResidentPtes[i].Flags &&
            ADMISSION_G3_FRAME_SEGMENT(s->ResidentPtes[i].SegmentId))
          AppleAgxGpuvaG3MappingRelease(&process->Graph, s->ResidentPtes[i].GuestIpa);
      RtlZeroMemory(s->ResidentPtes, 8192u * sizeof(*s->ResidentPtes));
    }
    if (s->LogicalPtes && process->CpuOnlyMappings)
      AdmissionG3PoolPagingRefs(process->State->Adapter, s->LogicalPtes, NULL,
                                0u, 8192u);
    if (s->LogicalPtes) RtlZeroMemory(s->LogicalPtes, 8192u * sizeof(*s->LogicalPtes));
  }
}

/* Level reuse removes parent edges inside the graph as well. Remember those
 * children until after broker retirement, then release only unaliased system
 * descendants. A failed/uncertain broker operation never drops their records. */
static BOOLEAN AdmissionG3RegisterTable(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, UINT level) {
  APPLE_AGX_GPUVA_G3_NODE *table, *edge;
  ULONGLONG *children = NULL;
  UINT count = 0u, i = 0u;
  BOOLEAN reused, ok;
  for (table = process->Graph.Tables; table; table = table->Next)
    if (table->Ipa == table_ipa) break;
  reused = table && table->Level != level;
  if (reused) {
    /* The broker's table is emptied here; VidMm's page is not. */
    InterlockedIncrement64(&process->State->LeafWork.CopyEpoch);
    for (edge = process->Graph.Parents; edge; edge = edge->Next)
      if (edge->Ipa == table_ipa) ++count;
    if (count) {
      children = ExAllocatePool2(POOL_FLAG_NON_PAGED, count * sizeof(*children),
                                ADMISSION_POOL_TAG);
      if (!children) return FALSE;
      for (edge = process->Graph.Parents; edge; edge = edge->Next)
        if (edge->Ipa == table_ipa) children[i++] = edge->AuxIpa;
    }
  }
  ok = AppleAgxGpuvaG3GraphRegisterTable(&process->Graph, table_ipa, level);
  if (ok && reused) {
    AdmissionG3ResetTableShadow(process, table_ipa);
    for (i = 0u; i < count; ++i)
      if (!AdmissionG3RetireSystemSubtree(process, children[i], 0ULL, 0u)) {
        process->Graph.Uncertain = 1u;
        ok = FALSE;
        break;
      }
  }
  if (children) ExFreePoolWithTag(children, ADMISSION_POOL_TAG);
  return ok;
}

/* InitialUpdate is VidMm's new-residency boundary. An empty former root
 * can be reused at another level before SetRootPageTable names the next root
 * (EXP854B). Park the broker on our private bootstrap root first; neither
 * GraphRegisterTable nor the broker may revoke a current root. */
static BOOLEAN AdmissionG3PrepareTableReuse(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, UINT level, BOOLEAN initial_update) {
  APPLE_AGX_GPUVA_G3_GRAPH *graph = &process->Graph;
  APPLE_AGX_GPUVA_G3_NODE *entry;
  BOOLEAN bootstrap_found = FALSE;
  if (table_ipa != graph->RootIpa || level == 0u) return TRUE;
  /* V1 rule R: a retained idle lease is released before the root moves
   * (RELOCATE_ROOT is refused while the owner holds any slot). */
  if (!initial_update || table_ipa == process->BootstrapIpa ||
      graph->JobInFlight || !AppleAgxGpuvaG3GraphReleaseRetained(graph) ||
      graph->LeaseToken || graph->Slot ||
      graph->Uncertain) return FALSE;
  for (entry = graph->Tables; entry; entry = entry->Next)
    if (entry->Ipa == process->BootstrapIpa && entry->Level == 0u)
      bootstrap_found = TRUE;
  if (!bootstrap_found) return FALSE;
  if (process->PrivateLeafIpa) {
    ULONGLONG roots[2] = { table_ipa, process->BootstrapIpa };
    ULONGLONG middles[2] = { 0ULL, 0ULL };
    ULONGLONG vas[ADMISSION_G3_PRIVATE_LEAVES];
    ULONGLONG leaves[ADMISSION_G3_PRIVATE_LEAVES];
    UINT i, rejected;
    /* rc80: the private branch also holds the TVB window's leaves. */
    UINT leaf_count = AdmissionG3PrivateLeafSet(process, vas, leaves);
    /* Inspect BOTH roots before detaching either. Refusal must preserve the
     * private mapping and MappingGeneration, including an ordinary parking
     * root whose reserved edge is absent. Re-linking the leaf below the new
     * root must not depend on an allocation after the detach. */
    if (!AppleAgxGpuvaG3GraphReserveNode(graph)) return FALSE;
    for (i = 0u; i < 2u; ++i) {
      if (!AppleAgxGpuvaG3GraphCanDetachPrivateRootSet(graph, roots[i], vas,
              leaves, leaf_count)) return FALSE;
      for (entry = graph->Parents; entry; entry = entry->Next)
        if (entry->Ipa == roots[i] &&
            entry->Index == (UINT)(process->PrivateVa >> 36))
          middles[i] = entry->AuxIpa;
    }
    for (i = 0u; i < 2u; ++i)
      if (!AppleAgxGpuvaG3GraphDetachPrivateRootSet(graph, roots[i], vas,
              leaves, leaf_count)) break;
    if (i == 2u && AppleAgxGpuvaG3GraphBindRoot(graph, process->BootstrapIpa)) {
      if (AdmissionG3AttachPrivateLeaves(process)) return TRUE;
      /* The root was relocated; failure to restore private reachability is
       * an incomplete transaction and must not permit a clean retry. */
      graph->Uncertain = 1u;
      return FALSE;
    }
    rejected = graph->LastStatus;
    for (i = 0u; i < 2u && !graph->Uncertain; ++i)
      if (middles[i] && !AppleAgxGpuvaG3GraphUpdateParent(graph, roots[i],
              (UINT)(process->PrivateVa >> 36), middles[i]))
        graph->Uncertain = 1u;
    graph->LastStatus = rejected;
    return FALSE;
  }
  for (entry = graph->Parents; entry; entry = entry->Next)
    if (entry->Ipa == table_ipa || entry->Ipa == process->BootstrapIpa)
      return FALSE;
  /* BindRoot advances MappingGeneration; queued former-root jobs stay stale. */
  return AppleAgxGpuvaG3GraphBindRoot(graph, process->BootstrapIpa);
}

static NTSTATUS AdmissionG3UpdateParent(
    ADMISSION_G3_PROCESS *process, ULONGLONG table_ipa,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    ADMISSION_CONTEXT *adapter, ADMISSION_G3_PAGING_FAILURE *failure) {
  UINT index, end, child_level, applied = 0u;
  struct { ULONGLONG Ipa; UINT Retired; } *old_children = NULL;
  NTSTATUS result = STATUS_SUCCESS;
  DXGK_PAGETABLEUPDATEADDRESS address;
  ULONGLONG child_ipa = 0ULL, child_offset;
  if (update->PageTableLevel != 1u && update->PageTableLevel != 2u)
    return STATUS_INVALID_PARAMETER;
  child_level = 2u - update->PageTableLevel + 1u;
  end = update->StartIndex + update->NumPageTableEntries;
  for (index = update->StartIndex; index < end; ++index) {
    const DXGK_PTE *pte = &update->pPageTableEntries[
        AppleAgxGpuvaG3PteInputIndex(index - update->StartIndex,
                                     update->Flags.Repeat)];
    if (!pte->Valid) continue;
    /* The parent PTE chooses its child leaf type independently of the
     * current table's UpdatePageTable Use64KBPages flag. */
    if ((pte->Flags & ~(1ULL << 17)) !=
            (1ULL | ((ULONGLONG)ADMISSION_MEMORY_LOCAL_SEGMENT << 5)) ||
        (update->PageTableLevel == 2u && pte->PageTablePageSize != 0u))
      return AdmissionG3RejectPaging(failure,
          AdmissionG3PagingFailureParentFlags, index, pte, 0ULL,
          STATUS_NOT_SUPPORTED);
    if (!AppleAgxGpuvaG3PteAddressBytes(pte->PageTableAddress,
                                         &child_offset))
      return AdmissionG3RejectPaging(failure,
          AdmissionG3PagingFailureChildAddress, index, pte, 0ULL,
          STATUS_INVALID_ADDRESS);
    RtlZeroMemory(&address, sizeof(address));
    address.GpuPhysical.SegmentId = (UINT)pte->Segment;
    address.GpuPhysical.SegmentOffset = child_offset;
    if (!NT_SUCCESS(AdmissionGpuvaG3ResolveTable(adapter, &address,
            DXGK_PAGETABLEUPDATE_GPU_PHYSICAL, &child_ipa)))
      return AdmissionG3RejectPaging(failure,
          AdmissionG3PagingFailureChildAddress, index, pte, 0ULL,
          STATUS_INVALID_ADDRESS);
  }
  if (process->Graph.MappingGeneration > MAXULONGLONG -
      (2ULL * update->NumPageTableEntries + 1ULL)) return STATUS_INTEGER_OVERFLOW;
  old_children = ExAllocatePool2(POOL_FLAG_NON_PAGED,
      update->NumPageTableEntries * sizeof(*old_children), ADMISSION_POOL_TAG);
  if (!old_children) return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(old_children, update->NumPageTableEntries * sizeof(*old_children));
  for (index = update->StartIndex; index < end; ++index) {
    APPLE_AGX_GPUVA_G3_NODE *edge;
    const DXGK_PTE *pte = &update->pPageTableEntries[
        AppleAgxGpuvaG3PteInputIndex(index - update->StartIndex, update->Flags.Repeat)];
    for (edge = process->Graph.Parents; edge; edge = edge->Next)
      if (edge->Ipa == table_ipa && edge->Index == index) {
        old_children[index - update->StartIndex].Ipa = edge->AuxIpa;
        old_children[index - update->StartIndex].Retired = edge->SystemRetired;
        break;
      }
    child_ipa = 0ULL;
    if (pte->Valid) {
      (void)AppleAgxGpuvaG3PteAddressBytes(pte->PageTableAddress, &child_offset);
      RtlZeroMemory(&address, sizeof(address));
      address.GpuPhysical.SegmentId = (UINT)pte->Segment;
      address.GpuPhysical.SegmentOffset = child_offset;
      if (!NT_SUCCESS(AdmissionGpuvaG3ResolveTable(adapter, &address,
              DXGK_PAGETABLEUPDATE_GPU_PHYSICAL, &child_ipa)) ||
          !NT_SUCCESS(AdmissionGpuvaG3BrokerTable(process, child_ipa, TRUE, &child_ipa))) {
        result = AdmissionG3RejectPaging(failure, AdmissionG3PagingFailureChildAddress,
            index, pte, child_ipa, STATUS_INVALID_ADDRESS); goto Rollback;
      }
      if (!AdmissionG3RegisterTable(process, child_ipa, child_level)) {
        result = AdmissionG3RejectPaging(failure, AdmissionG3PagingFailureChildGraph,
            index, pte, child_ipa, STATUS_INVALID_ADDRESS); goto Rollback;
      }
    }
    if (!AppleAgxGpuvaG3GraphUpdateParent(&process->Graph, table_ipa, index, child_ipa)) {
      result = AdmissionG3RejectPaging(failure, AdmissionG3PagingFailureParentLink,
          index, pte, child_ipa, STATUS_INVALID_ADDRESS); goto Rollback;
    }
    ++applied;
  }
  /* All replacement aliases are installed before retiring any old child. */
  {
    APPLE_AGX_GPUVA_G3_NODE *edge;
    for (edge = process->Graph.Parents; edge; edge = edge->Next)
      if (edge->Ipa == table_ipa && edge->Index >= update->StartIndex && edge->Index < end) {
        edge->SystemRetired = 0u;
        AdmissionG3ActivateSystemSubtree(process, edge->AuxIpa, 0u);
      }
  }
  for (index = 0u; index < update->NumPageTableEntries; ++index)
    if (old_children[index].Ipa &&
        !AdmissionG3RetireSystemSubtree(process, old_children[index].Ipa, 0ULL, 0u)) {
      process->Graph.Uncertain = 1u;
      result = STATUS_DEVICE_HARDWARE_ERROR;
      break;
    }
  ExFreePoolWithTag(old_children, ADMISSION_POOL_TAG);
  return result;
Rollback:
  if (applied && process->Graph.JobInFlight) process->Graph.Uncertain = 1u;
  while (applied && !process->Graph.Uncertain) {
    --applied;
    if (!AppleAgxGpuvaG3GraphUpdateParent(&process->Graph, table_ipa,
            update->StartIndex + applied, old_children[applied].Ipa))
      process->Graph.Uncertain = 1u;
    else {
      APPLE_AGX_GPUVA_G3_NODE *edge;
      for (edge = process->Graph.Parents; edge; edge = edge->Next)
        if (edge->Ipa == table_ipa && edge->Index == update->StartIndex + applied) {
          edge->SystemRetired = old_children[applied].Retired;
          break;
        }
    }
  }
  ExFreePoolWithTag(old_children, ADMISSION_POOL_TAG);
  return result;
}

static VOID AdmissionG3CountLeaf64K(ADMISSION_G3_STATE *state,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update) {
  UINT i;
  if (!update->Flags.Use64KBPages) return;
  for (i = 0u; i < update->NumPageTableEntries; ++i) {
    const DXGK_PTE *pte = &update->pPageTableEntries[
        AppleAgxGpuvaG3PteInputIndex(i, update->Flags.Repeat)];
    if (pte->Valid && pte->Segment < 32u &&
        state->Leaf64KPtes[pte->Segment] != MAXULONGLONG)
      ++state->Leaf64KPtes[pte->Segment];
  }
}

/* M2 receipt: attribute one system 16 KiB group outcome to the shape of the
 * allocation VidMm named in the leaf update (receipt only). M2-f2: pool
 * (segment 3) groups are tallied as their own shapes, trait 0x10. */
static VOID AdmissionG3NoteSystemShape(ADMISSION_G3_STATE *state,
    ULONGLONG allocation, BOOLEAN use64k, BOOLEAN published, BOOLEAN pool,
    ULONGLONG va, ULONGLONG ipa) {
  const ADMISSION_ALLOCATION_HANDLE *handle =
      (const ADMISSION_ALLOCATION_HANDLE *)(ULONG_PTR)allocation;
  ADMISSION_G3_SYSTEM_SHAPE *slot = NULL;
  ULONG class_id = 0u, win32_flags = 0u, traits = 8u, size_log2 = 0u, k;
  ULONGLONG *groups;
  /* hAllocation is the KMD's own allocation pointer (DXGK_ALLOCATIONINFO.
   * hAllocation); anything else is never dereferenced. */
  if (handle != NULL &&
      (allocation & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) == 0ULL &&
      handle->Object.Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC) {
    ULONGLONG size = handle->Object.Description.Size;
    class_id = handle->Win32ClassId;
    win32_flags = handle->Win32Flags;
    traits = (handle->Object.Description.CpuVisible ? 1u : 0u) |
        (handle->Presentation ? 2u : 0u) | (handle->WrittenPrimary ? 4u : 0u);
    while (size_log2 < 63u && (1ULL << size_log2) < size) ++size_log2;
  }
  traits |= 0x40000000u | (pool ? 0x10u : 0u);
  for (k = 0u; k < ADMISSION_G3_SYSTEM_SHAPE_COUNT; ++k) {
    ADMISSION_G3_SYSTEM_SHAPE *s = &state->SystemShapes[k];
    if (s->Traits == 0u ||
        (s->Traits == traits && s->ClassId == class_id &&
         s->Win32Flags == win32_flags && s->SizeLog2 == size_log2) ||
        (k + 1u == ADMISSION_G3_SYSTEM_SHAPE_COUNT &&
         (s->Traits & 0x80000000u))) {
      slot = s;
      break;
    }
  }
  if (slot == NULL) {
    /* The last slot becomes the overflow bucket for every later shape. */
    slot = &state->SystemShapes[ADMISSION_G3_SYSTEM_SHAPE_COUNT - 1u];
    slot->Traits = 0x80000000u | 0x40000000u;
    slot->ClassId = slot->Win32Flags = slot->SizeLog2 = 0u;
  } else if (slot->Traits == 0u) {
    slot->Traits = traits;
    slot->ClassId = class_id;
    slot->Win32Flags = win32_flags;
    slot->SizeLog2 = size_log2;
  }
  groups = &slot->Groups[(use64k ? 2u : 0u) + (published ? 0u : 1u)];
  if (*groups != MAXULONGLONG) ++*groups;
  if (!published && slot->UnpublishedVa == 0ULL) {
    slot->UnpublishedVa = va;
    slot->UnpublishedIpa = ipa;
  }
  ++state->SystemShapesGeneration;
}

/* M2-f3: before an update is published, the segment-3 pages it maps are
 * committed: the allocation's whole placement when every segment-3 PTE
 * describes the same one (base = segment offset - allocation offset), else
 * the referenced pages for good. A user process that maps the allocation
 * outside segment 3 ends its placement there; the paging process maps
 * eviction destinations before anything is decided and is ignored. */
static NTSTATUS AdmissionG3PoolPlace(ADMISSION_CONTEXT *adapter,
    const ADMISSION_G3_PROCESS *process,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  ADMISSION_ALLOCATION_HANDLE *handle =
      (ADMISSION_ALLOCATION_HANDLE *)update->hAllocation;
  ULONGLONG key = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  ULONGLONG base = MAXULONGLONG, bytes = 0ULL, pool_ipa = adapter->PoolIpa;
  BOOLEAN pool_pages = FALSE, elsewhere = FALSE, consistent = TRUE;
  ADMISSION_POOL_PLACE placed = AdmissionPoolPlaceInvalid;
  ADMISSION_POOL_DEMAND *demand;
  NTSTATUS status = STATUS_SUCCESS;
  UINT i;
  if (adapter->PoolDemand == NULL) return STATUS_SUCCESS;
  /* hAllocation is the KMD's own allocation pointer; anything else is never
   * dereferenced beyond the magic (as AdmissionG3NoteSystemShape). */
  if (handle != NULL &&
      ((key & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) != 0ULL ||
       handle->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC))
    handle = NULL;
  for (i = first; i < first + count; ++i) {
    ULONGLONG offset;
    if (!ptes[i].Flags) continue;
    if (ptes[i].SegmentId != ADMISSION_MEMORY_POOL_SEGMENT) {
      elsewhere = TRUE;
      continue;
    }
    pool_pages = TRUE;
    offset = ptes[i].GuestIpa - pool_ipa;
    if (ptes[i].AllocationOffset > offset)
      consistent = FALSE;
    else if (base == MAXULONGLONG)
      base = offset - ptes[i].AllocationOffset;
    else if (base != offset - ptes[i].AllocationOffset)
      consistent = FALSE;
  }
  if (!pool_pages &&
      (!elsewhere || handle == NULL || process->CpuOnlyMappings ||
       handle->PoolPlacement.Bytes == 0ULL))
    return STATUS_SUCCESS;
  demand = AdmissionMemoryPoolLock(adapter);
  if (demand == NULL) return STATUS_SUCCESS;
  if (!pool_pages) {
    AdmissionPoolDemandUnplace(demand, &handle->PoolPlacement);
  } else {
    if (handle != NULL && consistent &&
        AdmissionAllocationAlign64K(handle->Object.Description.Size, &bytes))
      placed = AdmissionPoolDemandPlace(demand, &handle->PoolPlacement, base,
                                        bytes);
    if (placed == AdmissionPoolPlaceNoMemory) {
      status = STATUS_INSUFFICIENT_RESOURCES;
    } else if (placed == AdmissionPoolPlaceInvalid) {
      ++demand->Stats.Unaligned;
      for (i = first; i < first + count && NT_SUCCESS(status); ++i)
        if (ptes[i].Flags &&
            ptes[i].SegmentId == ADMISSION_MEMORY_POOL_SEGMENT &&
            !AdmissionPoolDemandPin(demand, ptes[i].GuestIpa - pool_ipa,
                                    0x1000ULL))
          status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (placed == AdmissionPoolPlaced)
      AdmissionPoolEvictPlaced(demand, &handle->PoolPlacement,
                               handle->Object.Description.Size);
  }
  AdmissionMemoryPoolUnlock(adapter);
  return status;
}

/* CUR-1 receipt input: a user process's update whose valid PTEs all map
 * the allocation in the local segment (segment 2) at one base records
 * that base (1 + offset into the local view); any other valid mapping
 * clears it.  The paging process maps eviction destinations and is
 * ignored.  Read only by the Check3 clip receipt; nothing else uses it. */
static VOID AdmissionG3NoteLocalPlacement(ADMISSION_CONTEXT *adapter,
    const ADMISSION_G3_PROCESS *process,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  ADMISSION_ALLOCATION_HANDLE *handle =
      (ADMISSION_ALLOCATION_HANDLE *)update->hAllocation;
  ULONGLONG key = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  ADMISSION_SCANOUT_MEMORY_VIEW view;
  ULONGLONG base = MAXULONGLONG, offset;
  BOOLEAN local = FALSE, consistent = TRUE;
  UINT i;
  /* Only while the receipt switch is on: a boot without it runs none of
   * this, so a speed difference between the two is attributable. */
  if (InterlockedCompareExchange(&adapter->Mpo.ClipReadSwitch, 0, 0) == 0 ||
      handle == NULL || process->CpuOnlyMappings ||
      (key & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) != 0ULL ||
      handle->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      !NT_SUCCESS(AdmissionMemoryRuntimeLocalView(adapter, &view)))
    return;
  for (i = first; i < first + count; ++i) {
    if (!ptes[i].Flags) continue;
    if (ptes[i].SegmentId != ADMISSION_MEMORY_LOCAL_SEGMENT ||
        ptes[i].GuestIpa < view.GuestIpaAddress) {
      consistent = FALSE;
      break;
    }
    local = TRUE;
    offset = ptes[i].GuestIpa - view.GuestIpaAddress;
    if (ptes[i].AllocationOffset > offset ||
        (base != MAXULONGLONG && base != offset - ptes[i].AllocationOffset)) {
      consistent = FALSE;
      break;
    }
    base = offset - ptes[i].AllocationOffset;
  }
  if (!local && consistent) return;
  InterlockedExchange64(&handle->LocalPlacement,
                        local && consistent && base < view.Bytes
                            ? (LONG64)(base + 1ULL)
                            : 0);
}

/* Called only after successful native publication and logical commit. */
static VOID AdmissionG3RecordOmitted(ADMISSION_G3_PROCESS *process,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    ADMISSION_OMITTED_EVENT *event) {
  ADMISSION_OMITTED_LEAVES *ring = &process->State->OmittedLeaves;
  const ADMISSION_ALLOCATION_HANDLE *allocation =
      (const ADMISSION_ALLOCATION_HANDLE *)update->hAllocation;
  if (!event->OmittedGroups) return;
  event->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  event->ProcessId = process->Graph.ProcessId;
  event->OsProcessId = process->OsProcessId;
  event->Allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  if (update->FirstPteVirtualAddress >= update->AllocationOffsetInBytes) {
    event->AllocationVa = update->FirstPteVirtualAddress - update->AllocationOffsetInBytes;
    event->Flags |= ADMISSION_OMITTED_BASE_VALID;
  }
  /* The paging callback owns hAllocation here, as in RecordLeaf below. */
  if (allocation && !(event->Allocation & (sizeof(ULONG_PTR) - 1u)) &&
      allocation->Object.Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC) {
    event->AllocationBytes = allocation->Object.Description.Size;
    event->Flags |= ADMISSION_OMITTED_METADATA;
  }
  ring->Version = 1u;
  ring->Bytes = sizeof(*ring);
  if (ring->TotalEvents != MAXULONGLONG) ++ring->TotalEvents;
  event->Sequence = ring->TotalEvents;
  if (ring->TotalGroups <= MAXULONGLONG - event->OmittedGroups)
    ring->TotalGroups += event->OmittedGroups;
  else ring->TotalGroups = MAXULONGLONG;
  ring->Events[ring->Next] = *event;
  ring->Next = (ring->Next + 1u) % ADMISSION_OMITTED_RING;
  if (ring->Count < ADMISSION_OMITTED_RING) ++ring->Count;
  AdmissionRecordG4OmittedLeaves(process->State->Adapter, ring);
}

/* EXP1939: invalidation usually supplies hAllocation=NULL. Keep the previous
 * logical owners before the successful commit erases them. Runs contain only
 * adjacent invalidated pages of one owner/segment; holes cannot imply coverage.
 * The caller holds the G3 lock. No allocation, token dereference or I/O here.
 * These bounded historical records do not prove current or native residency. */
static VOID AdmissionG3RecordUnmapOwners(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *before,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *after, UINT first, UINT count) {
  UINT i = first;
  while (i < first + count) {
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *old = &before[i];
    UINT start = i++;
    ADMISSION_G3_LEAF_HISTORY *h;
    if (!(old->Flags & APPLE_AGX_GPUVA_G3_VALID) || !old->Allocation ||
        (after[start].Flags & APPLE_AGX_GPUVA_G3_VALID)) continue;
    while (i < first + count &&
        (before[i].Flags & APPLE_AGX_GPUVA_G3_VALID) &&
        !(after[i].Flags & APPLE_AGX_GPUVA_G3_VALID) &&
        before[i].Allocation == old->Allocation &&
        before[i].SegmentId == old->SegmentId) ++i;
    h = &process->State->LeafHistory[
        process->State->LeafHistoryNext++ % ADMISSION_G3_LEAF_RING];
    RtlZeroMemory(h, sizeof(*h));
    h->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    h->ProcessId = process->Graph.ProcessId;
    h->TableIpa = table_ipa;
    h->Allocation = old->Allocation;
    h->FirstVa = update->FirstPteVirtualAddress + (ULONGLONG)(start - first) * 0x1000ULL;
    h->MappingGeneration = process->Graph.MappingGeneration;
    h->First = start;
    h->Count = h->ValidCount = i - start;
    h->Flags = ADMISSION_G3_LEAF_EVENT_UNMAP_OWNER;
    h->Status = (ULONG)STATUS_SUCCESS;
    h->FirstSegment = old->SegmentId;
  }
}

#ifdef APPLE_AGX_NATIVE_STAGING
/* As in AdmissionG3PoolPlace, opaque VidMm allocation identities are not our
 * extended allocation object: prove alignment and magic before reading the
 * optional native binding. NULL for every other owner. */
static PVOID AdmissionG3NativeStagingBinding(HANDLE allocation) {
  const ADMISSION_ALLOCATION_HANDLE *owner =
      (const ADMISSION_ALLOCATION_HANDLE *)allocation;
  if (owner == NULL || ((ULONG_PTR)owner & (sizeof(ULONG_PTR) - 1u)) != 0u ||
      owner->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC)
    return NULL;
  return owner->NativeStagingBinding;
}

/* RC60 (EXP1981): VidMm's UpdatePageTable for the third 32 MiB native-staging
 * allocation failed this check with STATUS_INVALID_PARAMETER (Wom1DdiStatus
 * slot 123); BuildPagingBufferChecked then poisoned the whole process (site
 * 0x26) and every later private ACQUIRE and ring map was refused.
 * DxgkDdiBuildPagingBuffer may not fail an UpdatePageTable, and VidMm owns
 * the logical mapping of an ExistingSysMem allocation (dummy page, Repeat,
 * partial ranges, 64 KiB PTEs). The native contract is narrower: a group of
 * this allocation becomes a native leaf only if all four pages are owned by
 * it, lie in system segment 0, and equal the authenticated ring page at
 * their allocation offset. Anything else is kept logical-only and omitted
 * (the readiness proof then refuses GPU use of that range, not the process).
 * Caller holds the G3 lock; checks valid pages of one candidate group. */
static BOOLEAN AdmissionG3NativeStagingGroup(ADMISSION_G3_PROCESS *process,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update, PVOID binding,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT group, UINT first,
    UINT count, UINT scale, BOOLEAN *noted) {
  const ULONGLONG key = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  ADMISSION_NATIVE_PTE_REFUSAL *r = &process->State->NativePteRefusal;
  const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *page = NULL;
  UINT j, index = 0u, reason = 0u;
  for (j = 0u; j < 4u && reason == 0u; ++j) {
    index = group * 4u + j;
    page = &ptes[index];
    if (!(page->Flags & APPLE_AGX_GPUVA_G3_VALID)) continue;
    if (page->Allocation != key) reason = ADMISSION_NATIVE_PTE_OWNER;
    else if (page->SegmentId != 0u) reason = ADMISSION_NATIVE_PTE_SEGMENT;
    else if (!AdmissionNativeStagingPage(binding, page->AllocationOffset,
                                         page->GuestIpa))
      reason = ADMISSION_NATIVE_PTE_FOREIGN; /* classified below */
  }
  if (reason == 0u) return TRUE;
  if (r->RefusedGroups != MAXULONGLONG) ++r->RefusedGroups;
  if (!*noted) {
    *noted = TRUE;
    if (r->RefusedUpdates != MAXULONGLONG) ++r->RefusedUpdates;
  }
  if (r->Version == 0u) {
    r->Version = ADMISSION_NATIVE_PTE_REFUSAL_VERSION;
    r->Bytes = sizeof(*r);
    r->UpdateFlags = (update->Flags.Repeat ? 1u : 0u) |
        (update->Flags.InitialUpdate ? 2u : 0u) |
        (update->Flags.NotifyEviction ? 4u : 0u) |
        (update->Flags.Use64KBPages ? 8u : 0u);
    r->StartIndex = update->StartIndex;
    r->NumPageTableEntries = update->NumPageTableEntries;
    r->PageIndex = index;
    r->InputIndex = MAXULONG;
    r->Segment = page->SegmentId;
    r->OsProcessId = process->OsProcessId;
    r->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    r->ProcessId = process->Graph.ProcessId;
    r->Allocation = key;
    r->PageOwner = page->Allocation;
    r->FirstPteVirtualAddress = update->FirstPteVirtualAddress;
    r->AllocationOffsetInBytes = update->AllocationOffsetInBytes;
    r->PageVa = update->FirstPteVirtualAddress -
        (ULONGLONG)first * 0x1000ULL + (ULONGLONG)index * 0x1000ULL;
    r->PageAllocationOffset = page->AllocationOffset;
    r->PageIpa = page->GuestIpa;
    if (index >= first && index < first + count) {
      const DXGK_PTE *input;
      r->InputIndex = AppleAgxGpuvaG3PteInputIndex((index - first) / scale,
                                                   update->Flags.Repeat);
      input = &update->pPageTableEntries[r->InputIndex];
      r->InputPteFlags = input->Flags;
      r->InputPageAddress = input->PageAddress;
    }
    AdmissionNativeStagingDescribe(binding, page->AllocationOffset,
        page->GuestIpa, &r->ExpectedIpa, &r->BindingOffset,
        &r->BindingBytes, &r->RingOffset);
    if (reason == ADMISSION_NATIVE_PTE_FOREIGN)
      reason = r->ExpectedIpa == ADMISSION_NATIVE_PTE_NONE ?
          ADMISSION_NATIVE_PTE_RANGE :
          r->RingOffset != ADMISSION_NATIVE_PTE_NONE ?
          ADMISSION_NATIVE_PTE_RING : ADMISSION_NATIVE_PTE_FOREIGN;
    r->Reason = reason;
  }
  /* Staging only (no registry I/O here); first, then at powers of two. */
  if ((r->RefusedGroups & (r->RefusedGroups - 1ULL)) == 0ULL)
    AdmissionRecordG3NativePteRefusal(process->State->Adapter, r);
  return FALSE;
}

/* RC61 (EXP1983, Wom1G3NativePteRefusal reason 4; Wom1G4OmittedLeaves events
 * 35-37): when one VidMm mapping of a native-staging allocation crosses a
 * 32 MiB leaf table, the update for the second table (StartIndex 0,
 * FirstPteVirtualAddress = table base) arrives with AllocationOffsetInBytes
 * still 0, while its PTEs carry the right ring pages: 0x96cfa0000 is ring
 * offset 0x6020000 = BindingOffset 0x4090000 + 0x1f90000, the VA distance
 * 0x1106000000 - 0x1104070000 from the UMD's GPU VA. The UMD pointer and the
 * KMD binding agree; only AllocationOffsetInBytes + i * step is not this
 * update's frame. Anchor the frame of the whole update on its first system
 * page: if that page is not the authenticated page at VidMm's offset but is
 * one of this binding's own slice pages, shift every valid PTE of the update
 * by the same delta. Every group is then still authenticated page by page
 * (AdmissionG3NativeStagingGroup), so a native leaf can only map this
 * allocation's own slice in the order VidMm placed it; a dummy, foreign or
 * other-slice anchor changes nothing. The logical offsets feed the readiness
 * identity check (pte->AllocationOffset == va - GpuVa), so they are rebased
 * too. Caller holds the G3 lock; candidate is not yet published. */
static VOID AdmissionG3NativeStagingRebase(PVOID binding,
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *ptes, UINT first, UINT count) {
  const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *anchor = NULL;
  ULONGLONG located, delta;
  BOOLEAN up;
  UINT i;
  for (i = first; i < first + count && anchor == NULL; ++i)
    if ((ptes[i].Flags & APPLE_AGX_GPUVA_G3_VALID) && ptes[i].SegmentId == 0u)
      anchor = &ptes[i];
  if (anchor == NULL ||
      AdmissionNativeStagingPage(binding, anchor->AllocationOffset,
                                 anchor->GuestIpa) ||
      !AdmissionNativeStagingLocate(binding, anchor->GuestIpa, &located))
    return;
  up = located >= anchor->AllocationOffset;
  delta = up ? located - anchor->AllocationOffset :
               anchor->AllocationOffset - located;
  for (i = first; i < first + count; ++i)
    if ((ptes[i].Flags & APPLE_AGX_GPUVA_G3_VALID) &&
        (up ? ptes[i].AllocationOffset > MAXULONGLONG - delta :
              ptes[i].AllocationOffset < delta))
      return; /* no consistent frame: leave VidMm's offsets, groups refuse */
  for (i = first; i < first + count; ++i)
    if (ptes[i].Flags & APPLE_AGX_GPUVA_G3_VALID)
      ptes[i].AllocationOffset = up ? ptes[i].AllocationOffset + delta :
                                      ptes[i].AllocationOffset - delta;
}
#endif

/* GC (opt-in, Wom1GpuPrivateCached): a GPU-only allocation the CPU never
 * maps and the display never scans out; hAllocation is the KMD's own pointer
 * (validated as in the shape receipt above) or the leaf stays coherent. */
/* MP-1 coverage: the KMD's own allocation behind a leaf update, or NULL. */
static const ADMISSION_ALLOCATION_HANDLE *AdmissionG3LeafHandle(
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update) {
  const ULONGLONG allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  const ADMISSION_ALLOCATION_HANDLE *handle =
      (const ADMISSION_ALLOCATION_HANDLE *)(ULONG_PTR)allocation;
  return handle != NULL &&
         (allocation & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) == 0ULL &&
         handle->Object.Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC ? handle : NULL;
}

/* GC scope: the local segment (Wom1GpuPrivateCached = 1), or also the pool
 * segment (= 2, MP-1b measurement only: pool pages are CPU-mapped by the KMD
 * and get no cache maintenance). */
static bool AdmissionG3GcSegment(const ADMISSION_CONTEXT *adapter, UINT segment) {
  return !ADMISSION_G3_FRAME_SEGMENT(segment) ||
         (adapter != NULL && adapter->GpuPrivateCached == 2u &&
          segment == ADMISSION_MEMORY_POOL_SEGMENT);
}

/* MP-1 coverage receipt (render_admission.h GcLeaves): one published 16 KiB
 * leaf group of this update, classified by segment, eligibility and the
 * graph's cached switch. */
static VOID AdmissionG3GcCount(ADMISSION_CONTEXT *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    const ADMISSION_G3_PROCESS *process, UINT segment, bool gpu_private,
    ULONGLONG ipa) {
  const bool local = !ADMISSION_G3_FRAME_SEGMENT(segment);
  const bool cached = AdmissionG3GcSegment(adapter, segment) && gpu_private &&
                      process->Graph.PrivateCached;
  const ADMISSION_ALLOCATION_HANDLE *gc = AdmissionG3LeafHandle(update);
  if (adapter == NULL) return;
  InterlockedIncrement(&adapter->GcLeaves[cached ? 0 : !local ? 3 : gpu_private ? 1 : 2]);
  /* MP-2 placement receipt: allocations of >= 64 MiB */
  if (gc != NULL && gc->Object.Description.Size >= (64ULL << 20)) {
    const ULONG key = (ULONG)(ULONG_PTR)gc;
    ULONG r;
    for (r = 0u; r < 4u && adapter->Mp2[r].Handle != key; ++r) {}
    if (r == 4u) {
      r = (ULONG)(InterlockedIncrement(&adapter->Mp2Next) - 1) & 3u;
      RtlZeroMemory(&adapter->Mp2[r], sizeof(adapter->Mp2[r]));
      adapter->Mp2[r].Handle = key;
      adapter->Mp2[r].SizeMib = (ULONG)(gc->Object.Description.Size >> 20);
      adapter->Mp2[r].FirstIpa = ipa;
    }
    {
      const ULONGLONG frame = ipa >> 14;
      adapter->Mp2[r].Segments |= 1u << (segment & 31u);
      if (adapter->Mp2[r].Groups != 0u && ipa == adapter->Mp2[r].LastIpa + 0x4000ULL) {
        ++adapter->Mp2[r].Current;
      } else {
        ++adapter->Mp2[r].Runs;
        adapter->Mp2[r].Current = 1u;
      }
      if (adapter->Mp2[r].Current > adapter->Mp2[r].LargestRun)
        adapter->Mp2[r].LargestRun = adapter->Mp2[r].Current;
      ++adapter->Mp2[r].Groups;
      adapter->Mp2[r].LastIpa = ipa;
      ++adapter->Mp2[r].Mod16[frame & 15u];
      adapter->Mp2[r].Bitmap1024[(frame & 1023u) >> 5] |= 1u << (frame & 31u);
    }
  }
  if (gc != NULL && gc->Object.Description.Size >= (16ULL << 20)) {
    InterlockedIncrement(&adapter->GcLeaves[cached ? 4 : 5]);
    InterlockedExchange(&adapter->GcLeaves[6],
        (LONG)(gc->Object.Description.Size >> 20 > 0x7fffffffULL ? 0x7fffffffULL :
               gc->Object.Description.Size >> 20));
    InterlockedExchange(&adapter->GcLeaves[7],
        (LONG)((gc->Object.Description.CpuVisible ? 1u : 0u) |
               (gc->Presentation ? 2u : 0u) | (gc->WrittenPrimary ? 4u : 0u) |
               (gpu_private ? 8u : 0u) | ((segment & 0xffu) << 8)));
  }
}

static BOOLEAN AdmissionG3LeafGpuPrivate(
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update) {
  const ULONGLONG allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  const ADMISSION_ALLOCATION_HANDLE *handle =
      (const ADMISSION_ALLOCATION_HANDLE *)(ULONG_PTR)allocation;
  return handle != NULL &&
         (allocation & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) == 0ULL &&
         handle->Object.Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC &&
         !handle->Object.Description.CpuVisible && !handle->Presentation &&
         !handle->WrittenPrimary ? TRUE : FALSE;
}

/* A 16-KiB group is published only as four consecutive 4-KiB PTEs of one
 * segment and flags inside the segment's window; anything else is omitted. */
static BOOLEAN AdmissionG3GroupComplete(
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *group,
    const ADMISSION_SCANOUT_MEMORY_VIEW *pool,
    const ADMISSION_SCANOUT_MEMORY_VIEW *view) {
  ULONGLONG ipa = group[0].GuestIpa;
  UINT segment = group[0].SegmentId, flags = group[0].Flags, j;
  BOOLEAN complete = (flags & APPLE_AGX_GPUVA_G3_VALID) && ipa &&
      !(ipa & 0x3fffULL) && ipa <= MAXULONGLONG - 0x3fffULL;
  for (j = 1u; complete && j < 4u; ++j)
    if (group[j].Flags != flags || group[j].SegmentId != segment ||
        group[j].GuestIpa != ipa + (ULONGLONG)j * 0x1000ULL) complete = FALSE;
  if (complete && segment == ADMISSION_MEMORY_POOL_SEGMENT &&
      !AppleAgxGpuvaG3TableSpanWithinLocal(pool->GuestIpaAddress, pool->Bytes,
                                           ipa, 0x4000ULL)) complete = FALSE;
  if (complete && segment != 0u && segment != ADMISSION_MEMORY_POOL_SEGMENT &&
      (segment != ADMISSION_MEMORY_LOCAL_SEGMENT ||
       !AppleAgxGpuvaG3TableSpanWithinLocal(view->GuestIpaAddress, view->Bytes,
                                            ipa, 0x4000ULL))) complete = FALSE;
  return complete;
}

/* Map the groups from candidate[0] on that one MAP_RUN can take: complete,
 * empty before, and with the segment and flags of the first one. Returns the
 * mapped count; the caller's loop then finds those leaves already published. */
static UINT AdmissionG3MapGroupRun(ADMISSION_G3_PROCESS *process,
    ADMISSION_CONTEXT *adapter, ULONGLONG table_ipa, UINT index,
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *candidate,
    const APPLE_AGX_GPUVA_G3_NATIVE_LEAF *before, UINT groups,
    const ADMISSION_SCANOUT_MEMORY_VIEW *pool,
    const ADMISSION_SCANOUT_MEMORY_VIEW *view, bool gpu_private,
    bool *refused) {
  unsigned long long pages[AGX_GPUVA_V5_RUN_PAGES];
  const UINT segment = candidate[0].SegmentId, flags = candidate[0].Flags;
  UINT n;
  for (n = 0u; n < groups && n < AGX_GPUVA_V5_RUN_PAGES; ++n) {
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *group = candidate + n * 4u;
    if (before[n].GuestIpa || group[0].SegmentId != segment ||
        group[0].Flags != flags || !AdmissionG3GroupComplete(group, pool, view))
      break;
    pages[n] = group[0].GuestIpa;
  }
  if (n < 2u) return 0u;
  return AppleAgxGpuvaG3GraphMapRun(&process->Graph, table_ipa, index, pages, n,
      (flags & APPLE_AGX_GPUVA_G3_WRITE) != 0u,
      ADMISSION_G3_FRAME_SEGMENT(segment) ? AppleAgxGpuvaG3SystemBacking :
                                            AppleAgxGpuvaG3LocalBacking,
      AdmissionG3GcSegment(adapter, segment) && gpu_private, refused);
}

static NTSTATUS AdmissionG3UpdateLeaf(
    ADMISSION_G3_PROCESS *process, ULONGLONG table_ipa,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    ADMISSION_CONTEXT *adapter, ADMISSION_G3_PAGING_FAILURE *failure) {
  ADMISSION_OMITTED_EVENT omitted = {0};
  ADMISSION_SCANOUT_MEMORY_VIEW view, pool;
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *candidate = NULL;
  APPLE_AGX_GPUVA_G3_NATIVE_LEAF *before = NULL;
  ADMISSION_G3_TABLE_SHADOW *shadow;
  UINT i, j, first, count, first_group, groups, acquired = 0u, published = 0u;
  UINT valid_ptes = 0u;
  UINT run_end = 0u; /* groups below it are mapped or were offered to a run */
  BOOLEAN referenced = FALSE; /* candidate counts in the eviction tracking */
  APPLE_AGX_GPUVA_G3_LEAF_WORK *work = &process->State->LeafWork;
  /* With the kept table: a first resident record, installed on success. */
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *resident = NULL;
  const UINT table_bytes = (UINT)(8192u * sizeof(*candidate));
  ULONGLONG started, spent = 0ULL, touched = 0ULL, phase;
  UINT kept, group_bytes;
  BOOLEAN runs = process->State->Client.RunPages != 0u;
  UINT scale = update->Flags.Use64KBPages ? 16u : 1u;
  UINT limit = update->Flags.Use64KBPages ? 512u : 8192u;
  ULONGLONG step = (ULONGLONG)scale * 0x1000ULL;
  NTSTATUS status = STATUS_INVALID_PARAMETER;
  const bool gpu_private = AdmissionG3LeafGpuPrivate(update) ? true : false;
  const ADMISSION_ALLOCATION_HANDLE *gdi = AdmissionG3LeafHandle(update);
  const bool gdi_staging = gdi != NULL &&
      gdi->GdiType == ADMISSION_ALLOCATION_TYPE_GDI_STAGING_CPUVISIBLE;
#ifdef APPLE_AGX_NATIVE_STAGING
  /* pSystemMem is a separate runtime input: the private token alone cannot
   * prove that VidMm mapped the authenticated native bytes. */
  PVOID native_binding = AdmissionG3NativeStagingBinding(update->hAllocation);
  BOOLEAN native_noted = FALSE;
#endif
  if (process->Graph.JobInFlight &&
      !process->Graph.LiveAdditive) return STATUS_DEVICE_BUSY;
  if (process->Graph.MappingGeneration == MAXULONGLONG ||
      update->NumPageTableEntries == 0u || update->StartIndex >= limit ||
      update->NumPageTableEntries > limit - update->StartIndex ||
      (update->FirstPteVirtualAddress & (step - 1ULL)) ||
      update->FirstPteVirtualAddress >= (1ULL << 39) ||
      (ULONGLONG)update->NumPageTableEntries * step >
          (1ULL << 39) - update->FirstPteVirtualAddress)
    return STATUS_INVALID_PARAMETER;
  if (!NT_SUCCESS(AdmissionMemoryRuntimeLocalView(adapter, &view)))
    return STATUS_INVALID_DEVICE_STATE;
  /* M2-f2: without the pool every segment-3 PTE is refused below. */
  (void)AdmissionMemoryPoolView(adapter, &pool);
  first = update->StartIndex * scale;
  count = update->NumPageTableEntries * scale;
  first_group = first / 4u;
  groups = (first + count - 1u) / 4u - first_group + 1u;
  omitted.UpdateVa = update->FirstPteVirtualAddress;
  omitted.UpdateBytes = (ULONGLONG)count * 0x1000ULL;
  omitted.GroupVa = update->FirstPteVirtualAddress & ~0x3fffULL;
  omitted.GroupCount = groups;
  omitted.Segment = ~0u;
  for (shadow = process->TableShadows; shadow; shadow = shadow->Next)
    if (shadow->BrokerIpa == table_ipa) break;
  if (!shadow || shadow->PendingPtes) return STATUS_INVALID_DEVICE_STATE;
  group_bytes = (UINT)(groups * 4u * sizeof(*candidate));
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  if (work->On && !work->Buffer) {
    work->Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        8192u * sizeof(*candidate), ADMISSION_POOL_TAG);
    if (work->Buffer) ++work->Allocated; else ++work->Refused;
  }
  kept = work->On && work->Buffer ? 1u : 0u;
  candidate = kept ? work->Buffer : ExAllocatePool2(POOL_FLAG_NON_PAGED,
      8192u * sizeof(*candidate), ADMISSION_POOL_TAG);
  before = ExAllocatePool2(POOL_FLAG_NON_PAGED,
      groups * sizeof(*before), ADMISSION_POOL_TAG);
  if (!candidate || !before) { status = STATUS_INSUFFICIENT_RESOURCES; goto Done; }
  RtlZeroMemory(before, groups * sizeof(*before));
  if (kept) {
    /* Everything below reads and writes whole groups of this update only, so
     * these are made valid here and nothing else ever is. */
    if (!shadow->ResidentPtes && !process->CpuOnlyMappings) {
      resident = ExAllocatePool2(POOL_FLAG_NON_PAGED,
          8192u * sizeof(*resident), ADMISSION_POOL_TAG);
      if (!resident) { status = STATUS_INSUFFICIENT_RESOURCES; goto Done; }
      RtlZeroMemory(resident, 8192u * sizeof(*resident));
      touched += table_bytes;
    }
    if (shadow->ResidentPtes)
      RtlCopyMemory(candidate + first_group * 4u,
                    shadow->ResidentPtes + first_group * 4u, group_bytes);
    else
      RtlZeroMemory(candidate + first_group * 4u, group_bytes);
    touched += group_bytes;
  } else {
    RtlZeroMemory(candidate, 8192u * sizeof(*candidate));
    touched += table_bytes;
    if (shadow->ResidentPtes) {
      RtlCopyMemory(candidate, shadow->ResidentPtes, 8192u * sizeof(*candidate));
      touched += table_bytes;
    }
  }
  RtlZeroMemory(candidate + first, count * sizeof(*candidate));
  spent = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - started;
  if (!shadow->LogicalPtes) {
    shadow->LogicalPtes = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        8192u * sizeof(*candidate), ADMISSION_POOL_TAG);
    if (!shadow->LogicalPtes) { status = STATUS_INSUFFICIENT_RESOURCES; goto Done; }
    RtlZeroMemory(shadow->LogicalPtes, 8192u * sizeof(*candidate));
  }
  /* Validate the entire input before acquiring references or publishing. */
  for (i = 0u; i < update->NumPageTableEntries; ++i) {
    const DXGK_PTE *pte = &update->pPageTableEntries[
        AppleAgxGpuvaG3PteInputIndex(i, update->Flags.Repeat)];
    ULONGLONG ipa, offset, allocation_offset;
    if (!pte->Valid) continue;
    ++valid_ptes;
    /* CacheCoherent: only of a cache-coherent segment, which is reported with
     * Wom1GdiAccel=1. Every leaf published here is coherent. */
    if (pte->Zero || (pte->CacheCoherent && !adapter->GdiAccel) ||
        pte->NoExecute || pte->LargePage ||
        pte->PhysicalAdapterIndex || pte->PageTablePageSize ||
        pte->SystemReserved0 || pte->Reserved ||
        !AppleAgxGpuvaG3PteAddressBytes(pte->PageAddress, &offset) ||
        (pte->Segment == ADMISSION_MEMORY_POOL_SEGMENT ?
            AppleAgxGpuvaG3ResolvePoolPage(offset, pool.GuestIpaAddress,
                pool.Bytes, &ipa) :
            AppleAgxGpuvaG3ResolvePageAddress((UINT)pte->Segment, offset,
                ADMISSION_MEMORY_LOCAL_SEGMENT, view.GuestIpaAddress,
                view.Bytes, &ipa)) != AppleAgxGpuvaG3Ok ||
        ipa > MAXULONGLONG - (step - 1ULL) ||
        (update->Flags.Use64KBPages &&
         ((pte->Segment != 0u && pte->Segment != ADMISSION_MEMORY_LOCAL_SEGMENT &&
           pte->Segment != ADMISSION_MEMORY_POOL_SEGMENT) ||
          (pte->Segment == ADMISSION_MEMORY_LOCAL_SEGMENT &&
           ((ipa & 0xffffULL) || view.Bytes < step ||
            offset > view.Bytes - step)) ||
          (pte->Segment == ADMISSION_MEMORY_POOL_SEGMENT &&
           ((ipa & 0xffffULL) || pool.Bytes < step ||
            offset > pool.Bytes - step)))) ||
        update->AllocationOffsetInBytes > MAXULONGLONG - (ULONGLONG)i * step)
      goto Done;
    allocation_offset = update->AllocationOffsetInBytes + (ULONGLONG)i * step;
    if (allocation_offset > MAXULONGLONG - (step - 1ULL)) goto Done;
    for (j = 0u; j < scale; ++j) {
      APPLE_AGX_GPUVA_G3_LOGICAL_PTE *out = &candidate[first + i * scale + j];
      out->GuestIpa = ipa + (ULONGLONG)j * 0x1000ULL;
      out->SegmentId = (UINT)pte->Segment;
      out->Flags = APPLE_AGX_GPUVA_G3_VALID |
          (pte->ReadOnly ? 0u : APPLE_AGX_GPUVA_G3_WRITE);
      out->Allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
      out->AllocationOffset = allocation_offset + (ULONGLONG)j * 0x1000ULL;
    }
  }
  work->ValidPtes += valid_ptes;
  work->InvalidPtes += update->NumPageTableEntries - valid_ptes;
#ifdef APPLE_AGX_NATIVE_STAGING
  if (native_binding) {
    /* A run does not know the per-group rule of AdmissionG3NativeStagingGroup. */
    runs = FALSE;
    AdmissionG3NativeStagingRebase(native_binding, candidate, first, count);
  }
#endif
  if (process->Graph.MappingGeneration > MAXULONGLONG - (2ULL * groups + 1ULL)) {
    status = STATUS_INTEGER_OVERFLOW;
    goto Done;
  }
  phase = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  status = AdmissionG3PoolPlace(adapter, process, update, candidate, first,
                                count);
  if (!NT_SUCCESS(status)) goto Done;
  AdmissionG3NoteLocalPlacement(adapter, process, update, candidate, first,
                                count);
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  work->Phase[APPLE_AGX_GPUVA_G3_PHASE_PLACE] += started - phase;
  phase = started;
  status = STATUS_INVALID_PARAMETER;
  if (process->CpuOnlyMappings) {
    /* Only the CPU paging executor reads paging-process VAs (it resolves
     * them through LogicalPtes). Publish no leaf, take no grant or mapping
     * reference, and keep ResidentPtes empty so no release path runs. */
    if (shadow->ResidentPtes) { status = STATUS_INVALID_DEVICE_STATE; goto Done; }
    AdmissionG3PoolPagingRefs(adapter, shadow->LogicalPtes, candidate, first,
                              count);
    RtlCopyMemory(shadow->LogicalPtes + first, candidate + first,
                  count * sizeof(*shadow->LogicalPtes));
    ++process->Graph.MappingGeneration;
    status = STATUS_SUCCESS;
    AdmissionG3CountLeaf64K(process->State, update);
    goto Done;
  }
  for (i = 0u; i < count; ++i) {
    APPLE_AGX_GPUVA_G3_LOGICAL_PTE *pte = &candidate[first + i];
    if (pte->Flags && ADMISSION_G3_FRAME_SEGMENT(pte->SegmentId) &&
        !AppleAgxGpuvaG3MappingAcquire(&process->Graph, pte->GuestIpa)) {
      status = STATUS_INSUFFICIENT_RESOURCES;
      goto Done;
    }
    ++acquired;
  }
  {
    /* Before the first of them is published. */
    const ADMISSION_ALLOCATION_HANDLE *handle = AdmissionG3LeafHandle(update);
    AdmissionG3PoolUserRefs(process, candidate, first, count,
                            handle ? &handle->PoolPlacement : NULL, 1);
    referenced = TRUE;
  }
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  work->Phase[APPLE_AGX_GPUVA_G3_PHASE_FRAMES] += started - phase;
  phase = started;
  for (i = 0u; i < groups; ++i) {
    const APPLE_AGX_GPUVA_G3_NODE *leaf =
        AppleAgxGpuvaG3GraphLeaf(&process->Graph, table_ipa, first_group + i);
    if (leaf) {
      before[i].GuestIpa = leaf->AuxIpa;
      before[i].WritableMask = leaf->Writable;
      before[i].SegmentId = leaf->Kind == AppleAgxGpuvaG3SystemBacking ?
          0u : ADMISSION_MEMORY_LOCAL_SEGMENT;
    }
  }
  for (i = 0u; i < groups; ++i) {
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *group = candidate + (first_group + i) * 4u;
    ULONGLONG ipa = group[0].GuestIpa;
    UINT segment = group[0].SegmentId, flags = group[0].Flags;
    BOOLEAN complete = AdmissionG3GroupComplete(group, &pool, &view);
#ifdef APPLE_AGX_NATIVE_STAGING
    /* A native-staging group is published only from its own ring pages;
     * every other legal VidMm mapping stays logical-only (omitted). */
    if (native_binding && !AdmissionG3NativeStagingGroup(process, update,
            native_binding, candidate, first_group + i, first, count, scale,
            &native_noted))
      complete = FALSE;
#endif
    if (runs && i >= run_end) {
      bool run_refused = false;
      UINT mapped = AdmissionG3MapGroupRun(process, adapter, table_ipa,
          first_group + i, group, before + i, groups - i, &pool, &view,
          gpu_private, &run_refused);
      /* The single calls take the refused group and handle its refusal. After
       * a run that mapped nothing they take the rest of this update too. */
      run_end = i + mapped + (run_refused ? 1u : 0u);
      if (run_refused && !mapped) runs = FALSE;
    }
    bool unavailable = false;
    BOOLEAN refused = FALSE;
    BOOLEAN updated = AppleAgxGpuvaG3GraphTryLeafBackingEx(&process->Graph, table_ipa,
        first_group + i, complete ? ipa : 0ULL,
        complete && (flags & APPLE_AGX_GPUVA_G3_WRITE),
        ADMISSION_G3_FRAME_SEGMENT(segment) ? AppleAgxGpuvaG3SystemBacking :
                                              AppleAgxGpuvaG3LocalBacking,
        &unavailable,
        AdmissionG3GcSegment(adapter, segment) && gpu_private);
    if (!updated && unavailable) {
      /* VidMm's logical mapping may be CPU-only under the retained broker
       * contract. Retire any previous GPU leaf before acknowledging it. */
      complete = FALSE;
      refused = TRUE;
      updated = AppleAgxGpuvaG3GraphUpdateLeafBacking(&process->Graph, table_ipa,
          first_group + i, 0ULL, false, AppleAgxGpuvaG3SystemBacking);
    }
    if (!updated) {
      UINT rejected_broker_status = process->Graph.LastStatus;
      UINT input = (first_group + i) * 4u < first ? 0u :
          ((first_group + i) * 4u - first) / scale;
      status = AdmissionG3RejectPaging(failure, AdmissionG3PagingFailureLeafGraph,
          (first_group + i) * 4u, &update->pPageTableEntries[
              AppleAgxGpuvaG3PteInputIndex(input, update->Flags.Repeat)],
          complete ? ipa : 0ULL, STATUS_DEVICE_HARDWARE_ERROR);
      /* Restore all acknowledged publications before returning failure.
       * Uncertain TLB state retains both sets of mapping/grant references. */
      if (published && process->Graph.JobInFlight) process->Graph.Uncertain = 1u;
      while (published && !process->Graph.Uncertain) {
        --published;
        if (!AppleAgxGpuvaG3GraphUpdateLeafBacking(&process->Graph, table_ipa,
                first_group + published, before[published].GuestIpa,
                before[published].WritableMask != 0u,
                before[published].SegmentId == 0u ? AppleAgxGpuvaG3SystemBacking :
                                                   AppleAgxGpuvaG3LocalBacking))
          process->Graph.Uncertain = 1u;
      }
      /* Successful rollback calls must not erase the original refusal. */
      process->Graph.LastStatus = rejected_broker_status;
      if (process->Graph.Uncertain) {
        /* Only the updated range acquired new references. */
        RtlZeroMemory(candidate, first * sizeof(*candidate));
        RtlZeroMemory(candidate + first + count,
            (8192u - first - count) * sizeof(*candidate));
        shadow->PendingPtes = candidate;
        if (kept) work->Buffer = NULL; /* the shadow owns it now */
        candidate = NULL;
        acquired = 0u;
        /* Both sets stay counted: either may still be in use. */
        referenced = FALSE;
        if (adapter->PoolEvictTrack) {
          ADMISSION_POOL_DEMAND *demand = AdmissionMemoryPoolLock(adapter);
          if (demand != NULL) {
            ++demand->EvictStats.UncertainLeaves;
            AdmissionMemoryPoolUnlock(adapter);
          }
        }
      }
      goto Done;
    }
    ++published;
    if (gdi_staging && flags) AdmissionNoteGdiGroup(complete);
    if (complete)
      AdmissionG3GcCount(adapter, update, process, segment, gpu_private, ipa);
    if (!complete) {
      BOOLEAN valid = FALSE;
      /* Count only valid PTEs belonging to this update, including a group
       * whose first PTE is invalid. Retained neighbour allocations are not
       * attributed to the current hAllocation. */
      for (j = 0u; j < 4u; ++j) {
        UINT index = (first_group + i) * 4u + j;
        if (index >= first && index < first + count && group[j].Flags) {
          if (!omitted.OmittedGroups && !valid) omitted.Segment = group[j].SegmentId;
          else if (omitted.Segment != group[j].SegmentId) omitted.Segment = ~0u;
          valid = TRUE;
        }
      }
      if (valid) {
        ULONGLONG va = omitted.GroupVa + (ULONGLONG)i * 0x4000ULL;
        if (!omitted.OmittedGroups) omitted.FirstOmittedVa = va;
        omitted.LastOmittedVa = va;
        ++omitted.OmittedGroups;
        omitted.Bitmap[i / 8u] |= (unsigned char)(1u << (i % 8u));
      }
    }
    if (ADMISSION_G3_FRAME_SEGMENT(segment) && flags) {
      if (segment == 0u) {
        ULONGLONG *tally = &process->State->SystemGroups[
            (update->Flags.Use64KBPages ? 4u : 0u) +
            (complete ? 0u : refused ? 2u : 1u)];
        if (*tally != MAXULONGLONG) ++*tally;
      }
      AdmissionG3NoteSystemShape(process->State, group[0].Allocation,
          update->Flags.Use64KBPages ? TRUE : FALSE, complete,
          segment == ADMISSION_MEMORY_POOL_SEGMENT ? TRUE : FALSE,
          update->FirstPteVirtualAddress - (ULONGLONG)first * 0x1000ULL +
              (ULONGLONG)(first_group + i) * 0x4000ULL, ipa);
    }
    /* Record the acknowledged native identity separately from the original
     * paging IPA. A one-PTE edit republishes/omits the entire native quartet,
     * so update all four identities, including the unchanged logical pages.
     * Failed/uncertain publications never commit this candidate metadata. */
    for (j = 0u; j < 4u; ++j)
      candidate[(first_group + i) * 4u + j].NativeIpa =
          complete ? ipa + (ULONGLONG)j * 0x1000ULL : 0ULL;
    if (!complete && flags && segment < 32u &&
        process->State->UnpublishedGroups[segment] != MAXULONGLONG)
      ++process->State->UnpublishedGroups[segment];
  }
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  work->Phase[APPLE_AGX_GPUVA_G3_PHASE_PUBLISH] += started - phase;
  phase = started;
  /* Publication and TLB acknowledgement precede release of the old lifetime. */
  AdmissionG3PoolUserRefs(process, shadow->ResidentPtes, first, count, NULL, -1);
  referenced = FALSE; /* the new ones stay with the shadow */
  AdmissionG3NativeInvalidatePtes(process, shadow->ResidentPtes,
      first_group * 4u, groups * 4u);
  AdmissionG3NativeInvalidatePtes(process, candidate,
      first_group * 4u, groups * 4u);
  if (shadow->ResidentPtes) {
    for (i = first; i < first + count; ++i)
      if (shadow->ResidentPtes[i].Flags &&
          ADMISSION_G3_FRAME_SEGMENT(shadow->ResidentPtes[i].SegmentId))
        AppleAgxGpuvaG3MappingRelease(&process->Graph, shadow->ResidentPtes[i].GuestIpa);
  }
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  if (kept) {
    if (!shadow->ResidentPtes) {
      shadow->ResidentPtes = resident;
      resident = NULL;
    }
    RtlCopyMemory(shadow->ResidentPtes + first_group * 4u,
                  candidate + first_group * 4u, group_bytes);
    touched += group_bytes;
  } else {
    if (shadow->ResidentPtes)
      ExFreePoolWithTag(shadow->ResidentPtes, ADMISSION_POOL_TAG);
    shadow->ResidentPtes = candidate;
  }
  spent += (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - started;
  candidate = NULL;
  acquired = 0u;
  /* M2-a: a 64-KiB PTE is sixteen 4-KiB envelope entries (an invalid one
   * leaves them zero), so the CPU paging executor and the G4 CPU-envelope
   * checks resolve 64K-mapped VAs and R131's stale 4-KiB shadow is overwritten. */
  AdmissionG3RecordUnmapOwners(process, table_ipa, update,
      shadow->LogicalPtes, shadow->ResidentPtes, first, count);
  RtlCopyMemory(shadow->LogicalPtes + first, shadow->ResidentPtes + first,
                count * sizeof(*shadow->LogicalPtes));
  ++process->Graph.MappingGeneration;
  status = STATUS_SUCCESS;
  AdmissionG3CountLeaf64K(process->State, update);
  AdmissionG3RecordOmitted(process, update, &omitted);
  work->Phase[APPLE_AGX_GPUVA_G3_PHASE_RECORD] +=
      (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - phase;
Done:
  if (referenced)
    AdmissionG3PoolUserRefs(process, candidate, first, count, NULL, -1);
  for (i = 0u; i < acquired; ++i)
    if (candidate[first + i].Flags &&
        ADMISSION_G3_FRAME_SEGMENT(candidate[first + i].SegmentId))
      AppleAgxGpuvaG3MappingRelease(&process->Graph, candidate[first + i].GuestIpa);
  if (before) ExFreePoolWithTag(before, ADMISSION_POOL_TAG);
  started = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  if (candidate && !kept) ExFreePoolWithTag(candidate, ADMISSION_POOL_TAG);
  if (resident) ExFreePoolWithTag(resident, ADMISSION_POOL_TAG);
  spent += (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - started;
  ++work->Updates[kept];
  work->Bytes[kept] += touched;
  work->Ticks[kept] += spent;
  return status;
}

/* EXP979 diagnostic: every leaf UpdatePageTable outcome, including early
 * refusals, under the G3 lock held by the caller. */
static VOID AdmissionG3RecordLeaf(ADMISSION_G3_PROCESS *process,
    ULONGLONG table_ipa, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    NTSTATUS status) {
  ADMISSION_G3_LEAF_HISTORY *h;
  UINT i, valid = 0u, entries, scale;
  if (process == NULL || process->State == NULL || update == NULL) return;
  h = &process->State->LeafHistory[
      process->State->LeafHistoryNext++ % ADMISSION_G3_LEAF_RING];
  scale = update->Flags.Use64KBPages ? 16u : 1u;
  entries = update->Flags.Repeat ? 1u : update->NumPageTableEntries;
  h->FirstSegment = MAXULONG;
  for (i = 0u; i < entries; ++i)
    if (update->pPageTableEntries[i].Valid) {
      if (!valid) h->FirstSegment = (ULONG)update->pPageTableEntries[i].Segment;
      ++valid;
    }
  h->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  h->ProcessId = process->Graph.ProcessId;
  h->TableIpa = table_ipa;
  h->Allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  h->FirstVa = update->FirstPteVirtualAddress;
  h->MappingGeneration = process->Graph.MappingGeneration;
  h->First = update->StartIndex * scale;
  h->Count = update->NumPageTableEntries * scale;
  h->ValidCount = valid;
  h->Flags = (update->Flags.Use64KBPages ? 1u : 0u) |
      (update->Flags.Repeat ? 2u : 0u) |
      (update->Flags.NotifyEviction ? 4u : 0u) |
      (update->Flags.InitialUpdate ? 8u : 0u);
  h->Status = (ULONG)status;
  if (update->hAllocation != NULL) {
    ULONGLONG key = (ULONGLONG)(ULONG_PTR)update->hAllocation;
    ULONG slot = (ULONG)((key >> 6) ^ (key >> 16)) % ADMISSION_G3_ALLOC_TRACK_COUNT;
    ADMISSION_G3_ALLOC_TRACK *t = &process->State->AllocTrack[slot];
    if (t->Allocation != key) {
      RtlZeroMemory(t, sizeof(*t));
      t->Allocation = key;
    }
    /* The callback owns this allocation now; do not defer the dereference
     * to SubmitCommandVirtual. Native-fence handles are not allocations. */
    t->MetadataValid = 0u;
    t->AllocationBytes = 0ULL;
    t->ClassId = t->Win32Flags = t->AllocationType = t->CpuVisible = 0u;
    if (!update->Flags.NativeFence &&
        (key & (ULONGLONG)(sizeof(ULONG_PTR) - 1u)) == 0ULL) {
      const ADMISSION_ALLOCATION_HANDLE *allocation =
          (const ADMISSION_ALLOCATION_HANDLE *)update->hAllocation;
      if (allocation->Object.Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC) {
        t->AllocationBytes = allocation->Object.Description.Size;
        t->ClassId = allocation->Win32ClassId;
        t->Win32Flags = allocation->Win32Flags;
        t->AllocationType = (ULONG)allocation->Object.Description.Type;
        t->CpuVisible = allocation->Object.Description.CpuVisible ? 1u : 0u;
        t->MetadataValid = 1u;
      }
    }
    t->LastStatus = (ULONG)status;
    t->ProcessId = h->ProcessId;
    t->LastAnyQpc = h->Qpc;
    t->LastAnyVa = h->FirstVa;
    t->LastFlags = h->Flags;
    ++t->Maps;
    if (valid) {
      t->LastValidVa = h->FirstVa;
      t->LastValidQpc = h->Qpc;
      t->LastValidCount = valid;
      t->LastSegment = h->FirstSegment;
    }
  }
}

/* EXP1007 diagnostic: UPDATE_PAGE_TABLE exits that return before a graph
 * process is resolved (validation, table address, missing/poisoned process).
 * ProcessId is 0xffff0000 | reason; Status is the returned status. */
static VOID AdmissionG3RecordLeafEarly(ADMISSION_G3_STATE *state,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update, ULONG reason,
    NTSTATUS status) {
  ADMISSION_G3_LEAF_HISTORY *h;
  UINT scale;
  if (state == NULL || update == NULL) return;
  ExAcquireFastMutex(&state->Lock);
  h = &state->LeafHistory[state->LeafHistoryNext++ % ADMISSION_G3_LEAF_RING];
  RtlZeroMemory(h, sizeof(*h));
  scale = update->Flags.Use64KBPages ? 16u : 1u;
  h->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  h->ProcessId = 0xffff0000ULL | reason;
  h->Allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
  h->FirstVa = update->FirstPteVirtualAddress;
  h->First = update->StartIndex * scale;
  h->Count = update->NumPageTableEntries * scale;
  h->Flags = (update->Flags.Use64KBPages ? 1u : 0u) |
      (update->Flags.Repeat ? 2u : 0u) |
      (update->Flags.NotifyEviction ? 4u : 0u) |
      (update->Flags.InitialUpdate ? 8u : 0u) |
      ((ULONG)update->PageTableLevel << 8);
  h->Status = (ULONG)status;
  h->FirstSegment = MAXULONG;
  ExReleaseFastMutex(&state->Lock);
}

static APPLE_AGX_GPUVA_G3_NODE *AdmissionG3FindPagingEdge(
    APPLE_AGX_GPUVA_G3_NODE *nodes, ULONGLONG table_ipa, UINT index) {
  for (; nodes != NULL; nodes = nodes->Next)
    if (nodes->Ipa == table_ipa && nodes->Index == index)
      return nodes;
  return NULL;
}

static NTSTATUS AdmissionG3ResolveLogicalVa(
    ADMISSION_G3_PROCESS *process, ULONGLONG root_ipa, ULONGLONG va,
    BOOLEAN writable,
    ULONGLONG *ipa, UINT *segment) {
  APPLE_AGX_GPUVA_G3_NODE *edge;
  ADMISSION_G3_TABLE_SHADOW *shadow;
  const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *pte;
  ULONGLONG table_ipa;
  if (process == NULL || ipa == NULL || segment == NULL ||
      !process->Graph.Created || process->Graph.Uncertain ||
      root_ipa == 0ULL || va >= (1ULL << 39))
    return STATUS_INVALID_ADDRESS;
  edge = AdmissionG3FindPagingEdge(process->Graph.Parents,
      root_ipa, (UINT)((va >> 36) & 7u));
  if (edge == NULL) return STATUS_INVALID_ADDRESS;
  edge = AdmissionG3FindPagingEdge(process->Graph.Parents,
      edge->AuxIpa, (UINT)((va >> 25) & 2047u));
  if (edge == NULL) return STATUS_INVALID_ADDRESS;
  table_ipa = edge->AuxIpa;
  for (shadow = process->TableShadows; shadow != NULL; shadow = shadow->Next)
    if (shadow->BrokerIpa == table_ipa) break;
  if (shadow == NULL || shadow->LogicalPtes == NULL)
    return STATUS_INVALID_ADDRESS;
  pte = &shadow->LogicalPtes[(UINT)((va >> 12) & 8191u)];
  if ((pte->Flags & APPLE_AGX_GPUVA_G3_VALID) == 0u ||
      (writable && (pte->Flags & APPLE_AGX_GPUVA_G3_WRITE) == 0u) ||
      pte->GuestIpa == 0ULL || pte->GuestIpa > MAXULONGLONG - (va & 0xfffu))
    return STATUS_INVALID_ADDRESS;
  *ipa = pte->GuestIpa + (va & 0xfffu);
  *segment = pte->SegmentId;
  return STATUS_SUCCESS;
}

static NTSTATUS AdmissionG3SnapshotAperture(
    ADMISSION_CONTEXT *adapter, ULONGLONG *ipa, UINT *segment) {
  ULONGLONG physical;
  if (adapter == NULL || ipa == NULL || segment == NULL)
    return STATUS_INVALID_PARAMETER;
  if (*segment != ADMISSION_MEMORY_APERTURE_SEGMENT)
    return STATUS_SUCCESS;
  if (AppleAgxSoftwareApertureResolve(
          &adapter->Memory.Aperture, *ipa, &physical) !=
      AppleAgxSoftwareApertureOk)
    return STATUS_INVALID_ADDRESS;
  *ipa = physical;
  *segment = 0u;
  return STATUS_SUCCESS;
}

static NTSTATUS AdmissionG3EncodeVirtualPaging(
    ADMISSION_CONTEXT *adapter, DXGKARG_BUILDPAGINGBUFFER *args) {
  ADMISSION_G3_STATE *state = (ADMISSION_G3_STATE *)adapter->GpuvaG3State;
  ADMISSION_RENDER_CONTEXT *context =
      (ADMISSION_RENDER_CONTEXT *)args->hSystemContext;
  ADMISSION_G3_PROCESS *process;
  ADMISSION_PAGING_RECORD record;
  ADMISSION_PAGING_MARKER marker;
  ULONGLONG source_va = 0ULL, destination_va, total, offset;
  UINT remaining, slots, produced = 0u;
  NTSTATUS status;
  if (state == NULL || context == NULL ||
      context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      context->Object.Device == NULL ||
      context->Object.Device->Adapter != &adapter->ObjectAdapter ||
      context->GpuvaG3Process == NULL || context->GpuvaG3Poisoned)
    return STATUS_INVALID_PARAMETER;
  process = context->GpuvaG3Process;
  if (args->Operation == DXGK_OPERATION_VIRTUAL_FILL) {
    destination_va = args->FillVirtual.DestinationVirtualAddress;
    total = args->FillVirtual.FillSizeInBytes;
  } else if (args->Operation == DXGK_OPERATION_SIGNAL_MONITORED_FENCE) {
    destination_va = args->SignalMonitoredFence.MonitoredFenceGpuVa;
    total = sizeof(args->SignalMonitoredFence.MonitoredFenceValue);
  } else {
    source_va = args->TransferVirtual.SourceVirtualAddress;
    destination_va = args->TransferVirtual.DestinationVirtualAddress;
    total = args->TransferVirtual.TransferSizeInBytes;
    /* WDK DXGK_TRANSFERVIRTUALFLAGS defines Src64KBPages/Dst64KBPages.
     * Logical PTE resolution already normalizes either page size to 4-KiB
     * slices; the CPU transfer must preserve its exact byte range. Only
     * reserved bits are invalid, not the page-size hints on eviction/page-in. */
    if (args->TransferVirtual.Flags.Reserved != 0u ||
        args->TransferVirtual.TransferDirection >
            DXGK_MEMORY_TRANSFER_LOCAL_TO_LOCAL)
      return STATUS_INVALID_PARAMETER;
  }
  if (total == 0ULL || total > MAXULONG ||
      destination_va >= (1ULL << 39) ||
      total > (1ULL << 39) - destination_va ||
      (args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER &&
       (source_va >= (1ULL << 39) ||
        total > (1ULL << 39) - source_va)) ||
      args->MultipassOffset > total)
    return STATUS_INVALID_PARAMETER;
  offset = args->MultipassOffset;
  remaining = args->DmaSize / sizeof(marker);
  if (args->DmaBufferPrivateDataSize / sizeof(record) < remaining)
    remaining = args->DmaBufferPrivateDataSize / sizeof(record);
  slots = args->DmaBufferWriteOffset / sizeof(marker);
  if (slots >= ADMISSION_MAX_PAGING_RECORDS) remaining = 0u;
  else if (remaining > ADMISSION_MAX_PAGING_RECORDS - slots)
    remaining = ADMISSION_MAX_PAGING_RECORDS - slots;
  if (remaining == 0u || args->pDmaBuffer == NULL ||
      args->pDmaBufferPrivateData == NULL)
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
  RtlZeroMemory(&marker, sizeof(marker));
  marker.Magic = ADMISSION_PAGING_MAGIC;
  marker.Version = ADMISSION_PAGING_VERSION;
  marker.RecordBytes = sizeof(record);
  while (offset < total && produced < remaining) {
    ULONGLONG dst = destination_va + offset;
    ULONGLONG src = source_va + offset;
    UINT bytes = (UINT)(total - offset);
    UINT boundary = 0x1000u - (UINT)(dst & 0xfffu);
    if (bytes > boundary) bytes = boundary;
    if (args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER) {
      boundary = 0x1000u - (UINT)(src & 0xfffu);
      if (bytes > boundary) bytes = boundary;
    }
    RtlZeroMemory(&record, sizeof(record));
    record.Header = marker;
    record.Kind = args->Operation == DXGK_OPERATION_VIRTUAL_FILL ?
        AdmissionPagingVirtualFill :
        args->Operation == DXGK_OPERATION_SIGNAL_MONITORED_FENCE ?
        AdmissionPagingMonitoredFence : AdmissionPagingVirtualTransfer;
    record.Virtual.DestinationVa = dst;
    record.Virtual.SourceVa = record.Kind == AdmissionPagingVirtualTransfer ? src : 0ULL;
    record.Bytes = bytes;
    record.PatternOffset = (UINT)(offset & 3u);
    if (record.Kind == AdmissionPagingVirtualFill)
      record.FillPattern = args->FillVirtual.FillPattern;
    if (record.Kind == AdmissionPagingMonitoredFence) {
      record.PatternOffset = (UINT)offset;
      record.FenceValue = args->SignalMonitoredFence.MonitoredFenceValue;
    }
    ExAcquireFastMutex(&state->Lock);
    status = AdmissionG3ResolveLogicalVa(process, context->GpuvaG3RootIpa,
        dst, TRUE,
        &record.DestinationIpa, &record.DestinationSegment);
    if (NT_SUCCESS(status) &&
        args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER)
      status = AdmissionG3ResolveLogicalVa(process,
          context->GpuvaG3RootIpa, src, FALSE,
          &record.SourceIpa, &record.SourceSegment);
    ExReleaseFastMutex(&state->Lock);
    if (!NT_SUCCESS(status)) return status;
    if (record.Kind == AdmissionPagingVirtualTransfer) {
      /* VidMm's "local" is any memory segment: 2 and (M2-f2) 3. */
      BOOLEAN source_local =
          ADMISSION_PAGING_MEMORY_SEGMENT(record.SourceSegment);
      BOOLEAN destination_local =
          ADMISSION_PAGING_MEMORY_SEGMENT(record.DestinationSegment);
      if ((args->TransferVirtual.TransferDirection ==
               DXGK_MEMORY_TRANSFER_LOCAL_TO_SYSTEM &&
           (!source_local || destination_local)) ||
          (args->TransferVirtual.TransferDirection ==
               DXGK_MEMORY_TRANSFER_SYSTEM_TO_LOCAL &&
           (source_local || !destination_local)) ||
          (args->TransferVirtual.TransferDirection ==
               DXGK_MEMORY_TRANSFER_LOCAL_TO_LOCAL &&
           (!source_local || !destination_local)))
        return STATUS_INVALID_PARAMETER;
    }
    status = AdmissionG3SnapshotAperture(adapter,
        &record.DestinationIpa, &record.DestinationSegment);
    if (!NT_SUCCESS(status)) return status;
    if (record.Kind == AdmissionPagingVirtualTransfer) {
      status = AdmissionG3SnapshotAperture(adapter,
          &record.SourceIpa, &record.SourceSegment);
      if (!NT_SUCCESS(status)) return status;
    }
    /* Extend resolved system/local/pool endpoints only after checking every
     * logical page. A segment or physical discontinuity starts a new record.
     * Unresolved aperture offsets conservatively stay page-sized. */
    if (AdmissionPagingContiguousRun(&record) &&
        (record.Kind != AdmissionPagingVirtualTransfer ||
         ((src ^ dst) & 0xfffULL) == 0ULL)) {
      ExAcquireFastMutex(&state->Lock);
      while (offset + bytes < total && bytes < ADMISSION_PAGING_LOCAL_RUN_MAX) {
        ULONGLONG next_ipa;
        UINT next_segment;
        UINT chunk = total - offset - bytes < 0x1000ULL ?
            (UINT)(total - offset - bytes) : 0x1000u;
        if (chunk > ADMISSION_PAGING_LOCAL_RUN_MAX - bytes)
          chunk = ADMISSION_PAGING_LOCAL_RUN_MAX - bytes;
        if (!NT_SUCCESS(AdmissionG3ResolveLogicalVa(process,
                context->GpuvaG3RootIpa, dst + bytes, TRUE,
                &next_ipa, &next_segment)) ||
            next_segment != record.DestinationSegment ||
            next_ipa != record.DestinationIpa + bytes)
          break;
        if (record.Kind == AdmissionPagingVirtualTransfer &&
            (!NT_SUCCESS(AdmissionG3ResolveLogicalVa(process,
                 context->GpuvaG3RootIpa, src + bytes, FALSE,
                 &next_ipa, &next_segment)) ||
             next_segment != record.SourceSegment ||
             next_ipa != record.SourceIpa + bytes))
          break;
        bytes += chunk;
      }
      ExReleaseFastMutex(&state->Lock);
      record.Bytes = bytes;
    }
    /* M2-f3: segment-3 pages this record names stay committed until it has
     * executed. */
    AdmissionMemoryPoolNoteRecord(adapter, &record);
    RtlCopyMemory(args->pDmaBuffer, &marker, sizeof(marker));
    RtlCopyMemory(args->pDmaBufferPrivateData, &record, sizeof(record));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + sizeof(marker);
    args->DmaSize -= sizeof(marker);
    args->pDmaBufferPrivateData =
        (PUCHAR)args->pDmaBufferPrivateData + sizeof(record);
    args->DmaBufferPrivateDataSize -= sizeof(record);
    offset += bytes;
    ++produced;
  }
  args->MultipassOffset = (UINT)offset;
  AdmissionPagingNoteEncoded(adapter, produced);
  return offset == total ? STATUS_SUCCESS :
      STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

/* A write of the paging or GDI executor to the local segment, called before
 * and after it. One into a page that ever held a table ends the copy epoch. */
static VOID AdmissionG3NoteLocalWrite(ADMISSION_CONTEXT *adapter,
    ULONGLONG ipa, UINT segment, UINT bytes) {
  ADMISSION_G3_STATE *state = (ADMISSION_G3_STATE *)adapter->GpuvaG3State;
  ULONGLONG page, last;
  if (state == NULL || segment != ADMISSION_MEMORY_LOCAL_SEGMENT) return;
  last = (ipa + bytes - 1u) >> 14;
  for (page = ipa >> 14; page <= last; ++page) {
    LONG pages = InterlockedCompareExchange((volatile LONG *)
        &state->LeafWork.TablePages[APPLE_AGX_GPUVA_G3_TABLE_PAGE_WORD(page)],
        0, 0);
    if (((ULONG)pages >> (page & 31u)) & 1u) {
      InterlockedIncrement64(&state->LeafWork.CopyEpoch);
      return;
    }
  }
}

static NTSTATUS AdmissionG3MapPagingIpa(
    ADMISSION_CONTEXT *adapter, const ADMISSION_SCANOUT_MEMORY_VIEW *view,
    ULONGLONG ipa, UINT segment, UINT bytes, PUCHAR *address,
    PVOID *system_mapping) {
  PHYSICAL_ADDRESS physical;
  ULONGLONG page = ipa & ~0xfffULL;
  if (address == NULL || system_mapping == NULL || bytes == 0u)
    return STATUS_INVALID_PARAMETER;
  *address = NULL;
  *system_mapping = NULL;
  if (segment == ADMISSION_MEMORY_LOCAL_SEGMENT) {
    if (view == NULL || view->CpuAddress == NULL ||
        ipa < view->GuestIpaAddress || bytes > view->Bytes ||
        ipa - view->GuestIpaAddress > view->Bytes - bytes)
      return STATUS_INVALID_ADDRESS;
    *address = (PUCHAR)view->CpuAddress +
        (SIZE_T)(ipa - view->GuestIpaAddress);
    return STATUS_SUCCESS;
  }
  if (segment == ADMISSION_MEMORY_POOL_SEGMENT) {
    /* M2-f2: the pool is one contiguous block mapped write-combined. */
    ADMISSION_SCANOUT_MEMORY_VIEW pool;
    if (!AdmissionMemoryPoolView(adapter, &pool) || pool.CpuAddress == NULL ||
        ipa < pool.GuestIpaAddress || bytes > pool.Bytes ||
        ipa - pool.GuestIpaAddress > pool.Bytes - bytes)
      return STATUS_INVALID_ADDRESS;
    *address = (PUCHAR)pool.CpuAddress +
        (SIZE_T)(ipa - pool.GuestIpaAddress);
    return STATUS_SUCCESS;
  }
  if ((segment != 0u && segment != ADMISSION_MEMORY_APERTURE_SEGMENT) ||
      bytes > (segment == 0u ? ADMISSION_PAGING_LOCAL_RUN_MAX :
          0x1000u - (UINT)(ipa & 0xfffu)))
    return STATUS_INVALID_PARAMETER;
  if (ipa > 0x7fffffffffffffffULL - (bytes - 1u)) return STATUS_INVALID_ADDRESS;
  physical.QuadPart = (LONGLONG)page;
  *system_mapping = MmMapIoSpace(physical,
      ((SIZE_T)(ipa & 0xfffu) + bytes + 0xfffu) & ~(SIZE_T)0xfffu, MmCached);
  if (*system_mapping == NULL) return STATUS_INSUFFICIENT_RESOURCES;
  *address = (PUCHAR)*system_mapping + (SIZE_T)(ipa & 0xfffu);
  UNREFERENCED_PARAMETER(adapter);
  return STATUS_SUCCESS;
}

/* Byte i of a fill is byte (phase + i) & 3 of the pattern.  The bulk is
 * written as aligned 8-byte words: the pattern repeats every 4 bytes. */
static VOID AdmissionG3FillPattern(PUCHAR destination, UINT bytes,
    UINT pattern, UINT phase) {
  const UCHAR *p = (const UCHAR *)&pattern;
  UCHAR lanes[8];
  ULONGLONG word;
  UINT index = 0u, lane;
  while (index < bytes && ((ULONG_PTR)(destination + index) & 7u) != 0u) {
    destination[index] = p[(phase + index) & 3u];
    ++index;
  }
  if (bytes - index >= 8u) {
    for (lane = 0u; lane < 8u; ++lane)
      lanes[lane] = p[(phase + index + lane) & 3u];
    RtlCopyMemory(&word, lanes, sizeof(word));
    for (; bytes - index >= 8u; index += 8u)
      *(ULONGLONG *)(destination + index) = word;
  }
  for (; index < bytes; ++index)
    destination[index] = p[(phase + index) & 3u];
}

NTSTATUS AdmissionG3ExecuteVirtualPaging(
    ADMISSION_CONTEXT *adapter, const ADMISSION_PAGING_RECORD *record) {
  ADMISSION_SCANOUT_MEMORY_VIEW view;
  PUCHAR destination = NULL, source = NULL;
  PVOID destination_mapping = NULL, source_mapping = NULL;
  NTSTATUS status;
  UINT index;
  if (adapter == NULL || record == NULL ||
      (record->Kind != AdmissionPagingVirtualFill &&
       record->Kind != AdmissionPagingVirtualTransfer &&
       record->Kind != AdmissionPagingMonitoredFence) ||
      record->Bytes == 0u ||
      record->Bytes > (AdmissionPagingContiguousRun(record) ?
          ADMISSION_PAGING_LOCAL_RUN_MAX : 0x1000u) ||
      KeGetCurrentIrql() > APC_LEVEL)
    return STATUS_INVALID_PARAMETER;
  status = AdmissionMemoryRuntimeLocalView(adapter, &view);
  if (!NT_SUCCESS(status)) return status;
  status = AdmissionG3MapPagingIpa(adapter, &view,
      record->DestinationIpa, record->DestinationSegment, record->Bytes,
      &destination, &destination_mapping);
  if (!NT_SUCCESS(status)) return status;
  AdmissionG3NoteLocalWrite(adapter, record->DestinationIpa,
                            record->DestinationSegment, record->Bytes);
  if (record->Kind == AdmissionPagingVirtualTransfer) {
    status = AdmissionG3MapPagingIpa(adapter, &view,
        record->SourceIpa, record->SourceSegment, record->Bytes,
        &source, &source_mapping);
    if (NT_SUCCESS(status)) RtlMoveMemory(destination, source, record->Bytes);
  } else if (record->Kind == AdmissionPagingVirtualFill) {
    AdmissionG3FillPattern(destination, record->Bytes, record->FillPattern,
                           record->PatternOffset);
  } else {
    const UCHAR *value = (const UCHAR *)&record->FenceValue;
    if (record->PatternOffset >= sizeof(record->FenceValue) ||
        record->Bytes > sizeof(record->FenceValue) - record->PatternOffset)
      status = STATUS_INVALID_PARAMETER;
    else
      for (index = 0u; index < record->Bytes; ++index)
        destination[index] = value[record->PatternOffset + index];
  }
  KeMemoryBarrier();
  AdmissionG3NoteLocalWrite(adapter, record->DestinationIpa,
                            record->DestinationSegment, record->Bytes);
  if (source_mapping != NULL) MmUnmapIoSpace(source_mapping,
      ((SIZE_T)(record->SourceIpa & 0xfffu) + record->Bytes + 0xfffu) &
          ~(SIZE_T)0xfffu);
  if (destination_mapping != NULL)
    MmUnmapIoSpace(destination_mapping,
        ((SIZE_T)(record->DestinationIpa & 0xfffu) + record->Bytes + 0xfffu) &
            ~(SIZE_T)0xfffu);
  return status;
}

typedef struct _ADMISSION_G3_GDI_CPU {
  ADMISSION_G3_PROCESS *Process;
  ADMISSION_SCANOUT_MEMORY_VIEW Local;
  LONGLONG SliceEnd; /* performance counter */
  PVOID Mapping[APPLE_AGX_GDI_CPU_ROLES];
} ADMISSION_G3_GDI_CPU;

/* APPLE_AGX_GDI_CPU_MAP. Windows maps 4 KiB pages; the GPU only whole
 * 16 KiB groups of them, so the CPU reaches surfaces the GPU does not. */
static unsigned char *AdmissionG3GdiCpuPage(void *opaque, unsigned long long va,
                                            unsigned int role) {
  ADMISSION_G3_GDI_CPU *cpu = (ADMISSION_G3_GDI_CPU *)opaque;
  ADMISSION_CONTEXT *adapter = cpu->Process->State->Adapter;
  PUCHAR address = NULL;
  ULONGLONG ipa = 0ULL;
  UINT segment = 0u;
  if (cpu->Mapping[role] != NULL) {
    MmUnmapIoSpace(cpu->Mapping[role], APPLE_AGX_GDI_CPU_PAGE_BYTES);
    cpu->Mapping[role] = NULL;
  }
  if (!NT_SUCCESS(AdmissionG3ResolveLogicalVa(cpu->Process,
          cpu->Process->Graph.RootIpa, va,
          role == APPLE_AGX_GDI_CPU_DESTINATION ? TRUE : FALSE, &ipa,
          &segment)) ||
      !NT_SUCCESS(AdmissionG3SnapshotAperture(adapter, &ipa, &segment)) ||
      !NT_SUCCESS(AdmissionG3MapPagingIpa(adapter, &cpu->Local, ipa, segment,
          APPLE_AGX_GDI_CPU_PAGE_BYTES - (UINT)(ipa & 0xfffu), &address,
          &cpu->Mapping[role])))
    return NULL;
  if (role == APPLE_AGX_GDI_CPU_DESTINATION)
    AdmissionG3NoteLocalWrite(adapter, ipa, segment,
        APPLE_AGX_GDI_CPU_PAGE_BYTES - (UINT)(ipa & 0xfffu));
  return address;
}

/* Whether the page tables kept here are the ones Windows believes in; under
 * state->Lock. They are not once an update was refused: Windows is told
 * SUCCESS all the same (BuildPagingBufferChecked poisons the process) and may
 * give the pages away. The other ways to a stale table:
 * - Graph.Uncertain: a change of the graph ended half done;
 * - a refused SetRootPageTable before the process was reached: the context
 *   has no root and is poisoned, the process still has the old one. (A GPU
 *   reset poisons the context too, but leaves its root: the table is good.)
 * - teardown: the context is closing or has left its process.
 * An update still being refused has not been answered yet: Windows owns its
 * pages until then, and the poison waits for this lock. */
static BOOLEAN AdmissionG3GdiTableCurrent(const ADMISSION_G3_STATE *state,
    const ADMISSION_RENDER_CONTEXT *context) {
  const ADMISSION_G3_PROCESS *process =
      (const ADMISSION_G3_PROCESS *)context->GpuvaG3Process;
  return process != NULL && process->State == state && !process->Poisoned &&
      process->Graph.Created && !process->Graph.Uncertain &&
      !context->GpuvaG3Closing &&
      !(context->GpuvaG3Poisoned && context->GpuvaG3RootIpa == 0ULL)
      ? TRUE : FALSE;
}

/* APPLE_AGX_GDI_CPU_STOP */
static int AdmissionG3GdiCpuStop(void *opaque) {
  const ADMISSION_G3_GDI_CPU *cpu = (const ADMISSION_G3_GDI_CPU *)opaque;
  return KeQueryPerformanceCounter(NULL).QuadPart >= cpu->SliceEnd;
}

/* The lock is held at entry and at return, but not all the time between: no
 * longer than one slice at a time, so that page table updates and other
 * processes go on. A slice trusts nothing from the one before: it checks the
 * tables again, and finds and maps every page anew. */
_Use_decl_annotations_ BOOLEAN AdmissionG3DrawGdiLocked(
    ADMISSION_G3_STATE *state, ADMISSION_RENDER_CONTEXT *context,
    APPLE_AGX_GDI_JOB *job) {
  ADMISSION_CONTEXT *adapter = state->Adapter;
  ADMISSION_G3_GDI_CPU cpu;
  APPLE_AGX_GDI_CPU_CURSOR at;
  LARGE_INTEGER frequency;
  LONGLONG now = KeQueryPerformanceCounter(&frequency).QuadPart, slice, end;
  ULONGLONG lost;
  UINT i;
  BOOLEAN current = TRUE, finished = FALSE;
  if (!AdmissionG3GdiTableCurrent(state, context)) return FALSE;
  slice = frequency.QuadPart * ADMISSION_GDI_CPU_SLICE_US / 1000000;
  end = now + frequency.QuadPart * ADMISSION_GDI_CPU_LIMIT_MS / 1000;
  RtlZeroMemory(&at, sizeof(at));
  while (current && now < end) {
    RtlZeroMemory(&cpu, sizeof(cpu));
    cpu.Process = (ADMISSION_G3_PROCESS *)context->GpuvaG3Process;
    cpu.SliceEnd = now + slice < end ? now + slice : end;
    if (!NT_SUCCESS(AdmissionMemoryRuntimeLocalView(adapter, &cpu.Local)))
      break;
    finished = AppleAgxGdiJobDrawCpu(job, AdmissionG3GdiCpuPage,
                   AdmissionG3GdiCpuStop, &cpu, &at) ? TRUE : FALSE;
    KeMemoryBarrier();
    for (i = 0u; i < APPLE_AGX_GDI_CPU_ROLES; ++i)
      if (cpu.Mapping[i] != NULL)
        MmUnmapIoSpace(cpu.Mapping[i], APPLE_AGX_GDI_CPU_PAGE_BYTES);
    if (finished) break;
    ExReleaseFastMutex(&state->Lock);
    /* A fast mutex goes to whoever asks first: give a waiter time to wake. */
    KeStallExecutionProcessor(ADMISSION_GDI_CPU_GAP_US);
    ExAcquireFastMutex(&state->Lock);
    current = AdmissionG3GdiTableCurrent(state, context);
    now = KeQueryPerformanceCounter(NULL).QuadPart;
  }
  for (i = 0u; i < job->OpCount && i < APPLE_AGX_GDI_JOB_MAX_OPS; ++i)
    job->Ops[i].Skip = 1u;
  InterlockedIncrement(&adapter->GdiJobs[AdmissionGdiJobCpu]);
  lost = at.Lost + AppleAgxGdiJobCpuRest(job, &at);
  if (lost == 0ULL) return TRUE;
  InterlockedExchangeAdd(&adapter->GdiJobs[AdmissionGdiJobCpuPixelsLost],
                         lost > 0xffffffULL ? 0xffffff : (LONG)lost);
  InterlockedIncrement(&adapter->GdiJobs[AdmissionGdiJobLost]);
  InterlockedExchange(&adapter->GdiJobs[AdmissionGdiJobLostWhy],
                      current ? ADMISSION_GDI_LOST_PIXELS
                              : ADMISSION_GDI_LOST_CONTEXT);
  return TRUE;
}

/* Map the surface pages of [va, va + pages * 4 KiB) at the reserved address:
 * one mapping for many pages, wherever Windows put them. Only system memory;
 * the GPU maps what lies in the segments itself. */
static PUCHAR AdmissionG3GdiBounceMapPages(ADMISSION_G3_PROCESS *process,
    ULONGLONG va, ULONG pages, BOOLEAN write) {
  ADMISSION_GDI_BOUNCE_MEMORY *memory = process->BounceMemory;
  PFN_NUMBER *frames = MmGetMdlPfnArray(memory->View);
  ULONG i;
  for (i = 0u; i < pages; ++i) {
    ULONGLONG ipa = 0ULL;
    UINT segment = 0u;
    if (!NT_SUCCESS(AdmissionG3ResolveLogicalVa(process,
            process->Graph.RootIpa, va + (ULONGLONG)i * PAGE_SIZE, write, &ipa,
            &segment)) ||
        !NT_SUCCESS(AdmissionG3SnapshotAperture(process->State->Adapter, &ipa,
            &segment)) ||
        segment != 0u || (ipa & (PAGE_SIZE - 1ULL)) != 0ULL)
      return NULL;
    frames[i] = (PFN_NUMBER)(ipa >> PAGE_SHIFT);
  }
  MmInitializeMdl(memory->View, NULL, (SIZE_T)pages * PAGE_SIZE);
  /* VidMm keeps the pages of a submission's allocations locked. */
  memory->View->MdlFlags |= MDL_PAGES_LOCKED;
  return (PUCHAR)MmMapLockedPagesWithReservedMapping(memory->Window,
      ADMISSION_POOL_TAG, memory->View, MmCached);
}

static VOID AdmissionG3GdiBounceFlush(ADMISSION_GDI_BOUNCE_MEMORY *memory,
    ULONG bytes, BOOLEAN read) {
  MmPrepareMdlForReuse(memory->Part);
  IoBuildPartialMdl(memory->Pages, memory->Part,
                    MmGetMdlVirtualAddress(memory->Pages), bytes);
  KeFlushIoBuffers(memory->Part, read, TRUE);
}

/* As the CPU drawing: slices, with the tables checked after each gap, and an
 * end after ADMISSION_GDI_CPU_LIMIT_MS. Only the touched bytes of the touched
 * rows are read or written. */
_Use_decl_annotations_ BOOLEAN AdmissionG3GdiBounceCopyLocked(
    ADMISSION_G3_STATE *state, ADMISSION_RENDER_CONTEXT *context,
    const APPLE_AGX_GDI_JOB *job, const APPLE_AGX_GDI_BOUNCE *plan,
    BOOLEAN out) {
  ADMISSION_CONTEXT *adapter = state->Adapter;
  ADMISSION_G3_PROCESS *process =
      (ADMISSION_G3_PROCESS *)context->GpuvaG3Process;
  volatile LONG *counters = &adapter->GdiBounce[
      out ? AdmissionGdiBounceRowsOut : AdmissionGdiBounceRowsIn];
  LARGE_INTEGER frequency;
  const LONGLONG start = KeQueryPerformanceCounter(&frequency).QuadPart;
  const LONGLONG slice =
      frequency.QuadPart * ADMISSION_GDI_CPU_SLICE_US / 1000000;
  const LONGLONG end =
      start + frequency.QuadPart * ADMISSION_GDI_CPU_LIMIT_MS / 1000;
  LONGLONG now = start, sliceEnd = start + slice;
  APPLE_AGX_GDI_BOUNCE_CURSOR cursor = {0};
  APPLE_AGX_GDI_BOUNCE_SEGMENT piece;
  LONGLONG mapping = 0;
  ULONGLONG bytes = 0ULL;
  ULONG i, rows = 0u;
  LONG us;
  BOOLEAN done = AdmissionG3GdiTableCurrent(state, context) &&
      process->BounceMemory != NULL && process->BounceMapped ? TRUE : FALSE;
  if (done && out)
    AdmissionG3GdiBounceFlush(process->BounceMemory, plan->Bytes, TRUE);
  while (done && AppleAgxGdiBounceNext(job, plan, out, &cursor, &piece)) {
    const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &piece;
    const ULONGLONG last =
        s->Va + (ULONGLONG)(s->Rows - 1u) * s->Pitch + s->RowBytes;
    ULONGLONG at = s->Va;
    rows += s->Rows;
    bytes += (ULONGLONG)s->Rows * s->RowBytes;
    while (at < last) {
      const ULONGLONG page = at & ~(PAGE_SIZE - 1ULL);
      const ULONGLONG stop =
          last - page > ADMISSION_GDI_BOUNCE_WINDOW_BYTES ?
              page + ADMISSION_GDI_BOUNCE_WINDOW_BYTES : last;
      const LONGLONG asked = KeQueryPerformanceCounter(NULL).QuadPart;
      const PUCHAR surface = AdmissionG3GdiBounceMapPages(process, page,
          (ULONG)((stop - page + PAGE_SIZE - 1ULL) / PAGE_SIZE), out);
      ULONGLONG row = (at - s->Va) / s->Pitch;
      mapping += KeQueryPerformanceCounter(NULL).QuadPart - asked;
      if (surface == NULL) { done = FALSE; break; }
      for (; row < s->Rows; ++row) {
        const ULONGLONG first = s->Va + row * s->Pitch;
        const ULONGLONG from = first > at ? first : at;
        const ULONGLONG to =
            first + s->RowBytes < stop ? first + s->RowBytes : stop;
        PUCHAR arena;
        if (first >= stop) break;
        if (from >= to) continue;
        arena = process->BounceMemory->Cpu + s->Offset +
            (SIZE_T)(from - s->Va);
        if (out)
          RtlCopyMemory(surface + (SIZE_T)(from - page), arena,
                        (SIZE_T)(to - from));
        else
          RtlCopyMemory(arena, surface + (SIZE_T)(from - page),
                        (SIZE_T)(to - from));
      }
      KeMemoryBarrier();
      MmUnmapReservedMapping(process->BounceMemory->Window,
                             ADMISSION_POOL_TAG, process->BounceMemory->View);
      at = stop;
      now = KeQueryPerformanceCounter(NULL).QuadPart;
      if (now < sliceEnd) continue;
      ExReleaseFastMutex(&state->Lock);
      KeStallExecutionProcessor(ADMISSION_GDI_CPU_GAP_US);
      ExAcquireFastMutex(&state->Lock);
      now = KeQueryPerformanceCounter(NULL).QuadPart;
      sliceEnd = now + slice;
      if (now >= end || !AdmissionG3GdiTableCurrent(state, context)) {
        done = FALSE;
        break;
      }
    }
  }
  if (done && !out)
    AdmissionG3GdiBounceFlush(process->BounceMemory, plan->Bytes, FALSE);
  us = (LONG)((KeQueryPerformanceCounter(NULL).QuadPart - start) * 1000000 /
              frequency.QuadPart);
  InterlockedExchangeAdd(&counters[0], (LONG)rows);
  InterlockedExchangeAdd(&counters[1], (LONG)((bytes + 1023ULL) / 1024ULL));
  InterlockedExchangeAdd(&counters[2], us);
  if (us > counters[3]) InterlockedExchange(&counters[3], us);
  if (!out) {
    for (i = 0u, bytes = 0ULL; i < plan->Count; ++i)
      if (plan->Segments[i].In)
        bytes += (ULONGLONG)plan->Segments[i].Rows * plan->Segments[i].RowBytes;
    InterlockedExchangeAdd(&adapter->GdiBounce[AdmissionGdiBounceKiBSpan],
                           (LONG)((bytes + 1023ULL) / 1024ULL));
    InterlockedExchangeAdd(&adapter->GdiBounce[AdmissionGdiBounceUsMapIn],
                           (LONG)(mapping * 1000000 / frequency.QuadPart));
  }
  return done;
}

/* The paging worker, for an ADMISSION_CPU_PACKET_GDI: its fence is active on
 * node 0, so every earlier job of the node has ended and no later one runs,
 * also between two slices. The context lives as long as its fence. */
_Use_decl_annotations_ void AdmissionGpuvaG3DrawGdi(
    ADMISSION_CONTEXT *Adapter, ADMISSION_GDI_SUBMISSION *Submission) {
  ADMISSION_RENDER_CONTEXT *context =
      (ADMISSION_RENDER_CONTEXT *)(ULONG_PTR)Submission->ContextToken;
  ADMISSION_G3_STATE *state = (ADMISSION_G3_STATE *)Adapter->GpuvaG3State;
  BOOLEAN drawn = FALSE;
  if (state != NULL) {
    ExAcquireFastMutex(&state->Lock);
    drawn = AdmissionG3DrawGdiLocked(state, context, &Submission->Job);
    ExReleaseFastMutex(&state->Lock);
  }
  if (!drawn) {
    InterlockedIncrement(&Adapter->GdiJobs[AdmissionGdiJobLost]);
    InterlockedExchange(&Adapter->GdiJobs[AdmissionGdiJobLostWhy],
                        ADMISSION_GDI_LOST_CONTEXT);
  }
  AdmissionRecordGdiJobs(Adapter);
}

/* EXP987 receipt-only: account one R155/R165 wait (G3 lock held). */
static VOID AdmissionG3NotePagingWait(ADMISSION_CONTEXT *adapter,
    ULONG operation, UINT iterations, ULONGLONG ticks, BOOLEAN timedOut,
    const ADMISSION_G3_PAGING_WAIT_RECEIPT *at) {
  ADMISSION_G3_PAGING_WAIT_RECEIPT *r;
  LARGE_INTEGER frequency;
  if (adapter == NULL || iterations == 0u) return;
  r = &adapter->G3PagingWait;
  r->Version = 1u; r->Bytes = sizeof(*r);
  (void)KeQueryPerformanceCounter(&frequency);
  r->QpcFrequency = (ULONGLONG)frequency.QuadPart;
  ++r->Waits; r->TotalIterations += iterations; r->TotalTicks += ticks;
  if (timedOut) ++r->Timeouts;
  if (ticks > r->MaxTicks) {
    r->MaxTicks = ticks; r->MaxIterations = iterations;
    r->MaxOperation = operation; r->MaxQpc = at->MaxQpc;
    r->MaxGraphProcessId = at->MaxGraphProcessId;
    r->MaxActiveGraphProcessId = at->MaxActiveGraphProcessId;
    r->MaxJobInFlight = at->MaxJobInFlight; r->MaxLease = at->MaxLease;
    r->MaxActiveIsProcess = at->MaxActiveIsProcess;
    r->MaxActiveFence = at->MaxActiveFence;
    r->MaxLastCompletedFence = at->MaxLastCompletedFence;
    r->MaxPrivateCompletionFence = at->MaxPrivateCompletionFence;
    InterlockedExchange(&adapter->G3PagingWaitDirty, 1);
  } else if (timedOut) {
    InterlockedExchange(&adapter->G3PagingWaitDirty, 1);
  }
}

static VOID AdmissionG3SnapPagingWait(ADMISSION_G3_STATE *state,
    ADMISSION_G3_PROCESS *process, ADMISSION_G3_PAGING_WAIT_RECEIPT *at) {
  at->MaxQpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  at->MaxGraphProcessId = process->Graph.ProcessId;
  at->MaxActiveGraphProcessId = state->ActiveProcess ?
      state->ActiveProcess->Graph.ProcessId : 0ULL;
  at->MaxJobInFlight = process->Graph.JobInFlight ? 1u : 0u;
  at->MaxLease = process->Graph.LeaseToken ? 1u : 0u;
  at->MaxActiveIsProcess = state->ActiveProcess == process ? 1u : 0u;
  at->MaxActiveFence = state->ActiveFence;
  at->MaxLastCompletedFence = state->LastCompletedFence;
  at->MaxPrivateCompletionFence = state->PrivateCompletionFence;
}

/* Q22d: snapshot only under the G3 mutex; stage through the receipt worker. */
static VOID AdmissionG3LiveWaitSnapshot(ADMISSION_G3_STATE *State,
    ADMISSION_G3_PROCESS *Process, ADMISSION_G3_LIVE_WAIT_ENTRY *Entry) {
  LARGE_INTEGER frequency;
  Entry->Qpc = (ULONGLONG)KeQueryPerformanceCounter(&frequency).QuadPart;
  Entry->QpcFrequency = (ULONGLONG)frequency.QuadPart;
  Entry->ProcessId = Process->Graph.ProcessId;
  Entry->ActiveProcessId = State->ActiveProcess ? State->ActiveProcess->Graph.ProcessId : 0ULL;
  Entry->ActiveFence = State->ActiveFence;
  Entry->CompletedFence = State->LastCompletedFence;
  Entry->JobState = (Process->Graph.JobInFlight ? 1u : 0u) |
      (Process->Graph.LeaseToken ? 2u : 0u) | (Process->Graph.JobNested ? 4u : 0u);
}

/* EXP983 receipt-only: per-allocation FILL (1) / TRANSFER (2) history. Unlocked
 * diagnostic writes; never consulted by any paging or copy decision. */
VOID AdmissionGpuvaG3NoteAllocationPaging(ADMISSION_CONTEXT *adapter,
                                          HANDLE allocation, ULONG operation,
                                          ULONG segment) {
  ADMISSION_G3_STATE *state;
  ADMISSION_G3_ALLOC_TRACK *t;
  ULONGLONG key = (ULONGLONG)(ULONG_PTR)allocation;
  ULONGLONG now;
  if (adapter == NULL || allocation == NULL) return;
  state = (ADMISSION_G3_STATE *)adapter->GpuvaG3State;
  if (state == NULL) return;
  t = &state->AllocTrack[(ULONG)((key >> 6) ^ (key >> 16)) %
                         ADMISSION_G3_ALLOC_TRACK_COUNT];
  if (t->Allocation != key) {
    RtlZeroMemory(t, sizeof(*t));
    t->Allocation = key;
  }
  now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  t->LastPagingOperation = operation;
  t->LastPagingSegment = segment;
  if (operation == 1u) {
    t->LastFillQpc = now; ++t->Fills;
  } else {
    t->LastTransferQpc = now; ++t->Transfers;
  }
}

/* EXP1026: DxgkDdiBuildPagingBuffer may return only STATUS_SUCCESS,
 * STATUS_GRAPHICS_ALLOCATION_BUSY or STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
 * any other code bugchecks 0x10E/0xB (EXP1014 and EXP1025 dumps: an
 * UpdatePageTable issued while VidMm evicted a resource returned
 * STATUS_INVALID_DEVICE_STATE for a destroyed/poisoned process). A page-table
 * update or TLB flush the KMD cannot apply instead poisons the owning process,
 * whose GPU jobs are then refused, and completes for VidMm. */
/* EXP1320 (0x10E/0xB, P3 0xC01E0102, dxgmms2 UpdatePageTable from
 * CommitVirtualAddressRange): STATUS_GRAPHICS_ALLOCATION_BUSY is permitted
 * only where VidMm retries with AllocationIsIdle -- Transfer, DiscardContent
 * and SpecialLockTransfer (DXGKDDI_BUILDPAGINGBUFFER remarks); for an
 * UpdatePageTable or FlushTlb it is an invalid code like any other. */
static BOOLEAN AdmissionG3PagingStatusAllowed(NTSTATUS Status,
                                              DXGK_BUILDPAGINGBUFFER_OPERATION Operation) {
  if (Status == STATUS_GRAPHICS_ALLOCATION_BUSY)
    return Operation == DXGK_OPERATION_TRANSFER ||
           Operation == DXGK_OPERATION_DISCARD_CONTENT ||
           Operation == DXGK_OPERATION_SPECIAL_LOCK_TRANSFER;
  return Status == STATUS_SUCCESS ||
         Status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

NTSTATUS AdmissionGpuvaG3BuildPagingBufferChecked(ADMISSION_CONTEXT *adapter,
                                            DXGKARG_BUILDPAGINGBUFFER *args) {
  ADMISSION_G3_STATE *state;
  ADMISSION_G3_PROCESS *process;
  HANDLE handle;
  NTSTATUS status = AdmissionGpuvaG3BuildPagingBuffer(adapter, args);
  AdmissionRecordPagingInternalStatus(adapter, args, status);
  if (args == NULL || AdmissionG3PagingStatusAllowed(status, args->Operation) ||
      (args->Operation != DXGK_OPERATION_UPDATE_PAGE_TABLE &&
       args->Operation != DXGK_OPERATION_FLUSH_TLB))
    return status;
  handle = args->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE ?
      args->UpdatePageTable.hProcess : args->FlushTlb.hProcess;
  state = adapter != NULL ? (ADMISSION_G3_STATE *)adapter->GpuvaG3State : NULL;
  if (state != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
    ExAcquireFastMutex(&state->Lock);
    process = AdmissionGpuvaG3FindProcess(state, handle);
    if (process != NULL && !process->Poisoned)
      ADMISSION_G3_POISON(process, 0x26u);
    ExReleaseFastMutex(&state->Lock);
  }
  if (adapter != NULL) {
    (void)InterlockedIncrement(&adapter->G3PagingContractCompletions);
    InterlockedExchange(&adapter->G3PagingContractLastStatus, (LONG)status);
  }
  return STATUS_SUCCESS;
}

/* Pure preflight, under state->Lock. A whole update must be additive before
 * any table registration, pool placement, mapping acquisition or PTE store.
 * Unsupported shapes retain the ordinary joined-completion path. */
static ULONG AdmissionG3LiveTable(ADMISSION_G3_PROCESS *Process,
    ULONGLONG Original, UINT Level, ULONGLONG *Broker,
    ADMISSION_G3_TABLE_SHADOW **Shadow) {
  APPLE_AGX_GPUVA_G3_NODE *table;
  ADMISSION_G3_TABLE_SHADOW *s;
  *Broker = 0ULL;
  *Shadow = NULL;
  for (s = Process->TableShadows; s; s = s->Next)
    if (s->OriginalIpa == Original) {
      if (s->PendingPtes) return AdmissionLiveWaitPendingShadow;
      *Broker = s->BrokerIpa;
      *Shadow = s;
      break;
    }
  if (!*Broker) return AdmissionLiveWaitEligible; /* fresh shadow, registration still authenticates */
  for (table = Process->Graph.Tables; table; table = table->Next)
    if (table->Ipa == *Broker && table->Level != Level) return AdmissionLiveWaitTableLevel;
  return AdmissionLiveWaitEligible;
}

static ULONG AdmissionG3LiveUpdateReason(ADMISSION_G3_PROCESS *Process,
    ULONGLONG Original, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update,
    ADMISSION_CONTEXT *Adapter, ADMISSION_G3_LIVE_WAIT_ENTRY *Detail) {
  ADMISSION_SCANOUT_MEMORY_VIEW view = {0}, pool = {0};
  ADMISSION_G3_TABLE_SHADOW *shadow;
  APPLE_AGX_GPUVA_G3_NODE *edge;
  ULONGLONG broker, previous = 0ULL, group = 0ULL;
  UINT i, scale, first, count, segment = 0u, writable = 0u;
  ULONG reason;
  Detail->Index = ~0ULL;
  if (!Process) return AdmissionLiveWaitNoProcess;
  if (!Process->Graph.LiveAdditive) return AdmissionLiveWaitDisabled;
  if (Process->Poisoned) return AdmissionLiveWaitPoisoned;
  if (Process->Graph.Uncertain) return AdmissionLiveWaitUncertain;
  if (Process->CpuOnlyMappings) return AdmissionLiveWaitCpuOnly;
  if (Update->Flags.NotifyEviction) return AdmissionLiveWaitNotifyEviction;
  if (!Update->NumPageTableEntries || !Update->pPageTableEntries ||
      Update->PageTableLevel > 2u) return AdmissionLiveWaitInputShape;
  reason = AdmissionG3LiveTable(Process, Original, 2u - Update->PageTableLevel,
                                &broker, &shadow);
  if (reason) return reason;
  if (!NT_SUCCESS(AdmissionMemoryRuntimeLocalView(Adapter, &view)))
    return AdmissionLiveWaitLocalView;
#ifdef APPLE_AGX_NATIVE_STAGING
  /* Native staging can intentionally omit otherwise valid local groups. */
  if (AdmissionG3NativeStagingBinding(Update->hAllocation)) return AdmissionLiveWaitNativeStaging;
#endif
  if (Process->Graph.MappingGeneration > MAXULONGLONG -
      (32ULL * Update->NumPageTableEntries + 1ULL)) return AdmissionLiveWaitGeneration;
  if (Original < view.GuestIpaAddress || view.Bytes < 0x4000ULL ||
      Original - view.GuestIpaAddress > view.Bytes - 0x4000ULL) return AdmissionLiveWaitTableRange;
  if (Update->PageTableLevel == 0u) {
    ULONGLONG step = Update->Flags.Use64KBPages ? 0x10000ULL : 0x1000ULL;
    if ((Update->FirstPteVirtualAddress & (step - 1ULL)) ||
        Update->FirstPteVirtualAddress >= (1ULL << 39) ||
        (ULONGLONG)Update->NumPageTableEntries * step >
            (1ULL << 39) - Update->FirstPteVirtualAddress) return AdmissionLiveWaitLeafVa;
  }
  /* VidMm initializes new non-root tables to invalid before adding entries.
   * No old shadow/descriptor exists and graph no-ops issue no broker store. */
  if (!broker && Update->Flags.InitialUpdate && Update->PageTableLevel < 2u) {
    for (i = 0u; i < Update->NumPageTableEntries; ++i)
      if (Update->pPageTableEntries[
          AppleAgxGpuvaG3PteInputIndex(i, Update->Flags.Repeat)].Valid) break;
    if (i == Update->NumPageTableEntries) return AdmissionLiveWaitEligible;
  }
  if (Update->PageTableLevel != 0u) {
    if (Update->PageTableLevel == 2u && broker != Process->Graph.RootIpa)
      return AdmissionLiveWaitRootChange; /* root selection is destructive */
    for (i = 0u; i < Update->NumPageTableEntries; ++i) {
      const DXGK_PTE *pte = &Update->pPageTableEntries[
          AppleAgxGpuvaG3PteInputIndex(i, Update->Flags.Repeat)];
      DXGK_PAGETABLEUPDATEADDRESS address = {0};
      ULONGLONG child, childBroker;
      ADMISSION_G3_TABLE_SHADOW *childShadow;
      Detail->Index = i; Detail->PteFlags = pte->Flags;
      Detail->PteAddress = pte->PageTableAddress;
      if (!pte->Valid || (pte->Flags & ~(1ULL << 17)) !=
          (1ULL | ((ULONGLONG)ADMISSION_MEMORY_LOCAL_SEGMENT << 5)) ||
          (Update->PageTableLevel == 2u && pte->PageTablePageSize) ||
          !AppleAgxGpuvaG3PteAddressBytes(pte->PageTableAddress, &child)) return AdmissionLiveWaitParentPte;
      address.GpuPhysical.SegmentId = (UINT)pte->Segment;
      address.GpuPhysical.SegmentOffset = child;
      if (!NT_SUCCESS(AdmissionGpuvaG3ResolveTable(Adapter, &address,
              DXGK_PAGETABLEUPDATE_GPU_PHYSICAL, &child))) return AdmissionLiveWaitChildResolve;
      if (child == Original) return AdmissionLiveWaitChildSelf;
      reason = AdmissionG3LiveTable(Process, child, 3u - Update->PageTableLevel,
                                    &childBroker, &childShadow);
      if (reason) return reason;
      for (edge = Process->Graph.Parents; edge; edge = edge->Next)
        if (edge->Ipa == broker && edge->Index == Update->StartIndex + i)
          return AdmissionLiveWaitNativeOccupied;
    }
    return AdmissionLiveWaitEligible;
  }
  scale = Update->Flags.Use64KBPages ? 16u : 1u;
  first = Update->StartIndex * scale;
  count = Update->NumPageTableEntries * scale;
  /* A partial group can replace a neighboring logical owner's native leaf.
   * Keep it on the legacy path even when its supplied PTE is fresh. */
  if ((first & 3u) || (count & 3u)) return AdmissionLiveWaitPartialGroup;
  if (first >= 8192u || count > 8192u - first ||
      (Update->FirstPteVirtualAddress & ((ULONGLONG)scale * 0x1000ULL - 1ULL)) ||
      Update->FirstPteVirtualAddress >= (1ULL << 39) ||
      (ULONGLONG)count * 0x1000ULL > (1ULL << 39) - Update->FirstPteVirtualAddress ||
      Update->AllocationOffsetInBytes > MAXULONGLONG - (ULONGLONG)count * 0x1000ULL)
    return AdmissionLiveWaitLeafRange;
  (void)AdmissionMemoryPoolView(Adapter, &pool);
  for (i = 0u; i < count; ++i) {
    const DXGK_PTE *pte = &Update->pPageTableEntries[
        AppleAgxGpuvaG3PteInputIndex(i / scale, Update->Flags.Repeat)];
    ULONGLONG offset, ipa;
    Detail->Index = i / scale; Detail->PteFlags = pte->Flags;
    Detail->PteAddress = pte->PageAddress;
    if (shadow && shadow->LogicalPtes && shadow->LogicalPtes[first + i].Flags)
      return AdmissionLiveWaitLogicalOccupied;
    if (shadow && shadow->ResidentPtes && shadow->ResidentPtes[first + i].Flags)
      return AdmissionLiveWaitResidentOccupied;
    if (!pte->Valid) return AdmissionLiveWaitInvalidPte;
    if (pte->Zero || (pte->CacheCoherent && !Adapter->GdiAccel) ||
        pte->NoExecute || pte->LargePage ||
        pte->PhysicalAdapterIndex || pte->PageTablePageSize ||
        pte->SystemReserved0 || pte->Reserved) return AdmissionLiveWaitPteFlags;
    if (!AppleAgxGpuvaG3PteAddressBytes(pte->PageAddress, &offset))
      return AdmissionLiveWaitPteAddress;
    if (pte->Segment != ADMISSION_MEMORY_LOCAL_SEGMENT &&
        pte->Segment != ADMISSION_MEMORY_POOL_SEGMENT) return AdmissionLiveWaitSegment;
    if ((pte->Segment == ADMISSION_MEMORY_POOL_SEGMENT ?
          AppleAgxGpuvaG3ResolvePoolPage(offset, pool.GuestIpaAddress, pool.Bytes, &ipa) :
          AppleAgxGpuvaG3ResolvePageAddress((UINT)pte->Segment, offset,
            ADMISSION_MEMORY_LOCAL_SEGMENT, view.GuestIpaAddress, view.Bytes, &ipa)) != AppleAgxGpuvaG3Ok)
      return AdmissionLiveWaitBackingRange;
    if (ipa > MAXULONGLONG - (ULONGLONG)scale * 0x1000ULL)
      return AdmissionLiveWaitBackingOverflow;
    if (scale == 16u && (ipa & 0xffffULL)) return AdmissionLiveWaitPage64Alignment;
    ipa += (ULONGLONG)(i % scale) * 0x1000ULL;
    if ((i & 3u) == 0u) {
      if (ipa & 0x3fffULL) return AdmissionLiveWaitNativeAlignment;
      if (broker && AppleAgxGpuvaG3GraphLeaf(&Process->Graph, broker, (first + i) / 4u))
        return AdmissionLiveWaitNativeOccupied;
      group = ipa; segment = (UINT)pte->Segment; writable = (UINT)pte->ReadOnly;
      if (!AppleAgxGpuvaG3TableSpanWithinLocal(
          segment == ADMISSION_MEMORY_POOL_SEGMENT ? pool.GuestIpaAddress : view.GuestIpaAddress,
          segment == ADMISSION_MEMORY_POOL_SEGMENT ? pool.Bytes : view.Bytes,
          group, 0x4000ULL)) return AdmissionLiveWaitNativeSpan;
    } else {
      if (ipa != previous + 0x1000ULL) return AdmissionLiveWaitNoncontiguous;
      if (pte->Segment != segment) return AdmissionLiveWaitMixedSegment;
      if (pte->ReadOnly != writable) return AdmissionLiveWaitMixedPermission;
    }
    previous = ipa;
  }
  /* The complete group proof above covers all implied native slots. */
  return AdmissionLiveWaitEligible;
}

NTSTATUS AdmissionGpuvaG3BuildPagingBuffer(ADMISSION_CONTEXT *adapter,
                                            DXGKARG_BUILDPAGINGBUFFER *args) {
  ADMISSION_G3_STATE *state;
  ADMISSION_G3_PROCESS *process;
  DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update;
  DXGK_PAGETABLEUPDATEADDRESS address;
  ULONGLONG table_ipa = 0ULL, original_table_ipa, root_ipa;
  ADMISSION_G3_PAGING_FAILURE failure;
  ULONGLONG unpublished_before[32], unpublished_after[32];
  ULONGLONG leaf64k_before[32], leaf64k_after[32];
  ULONGLONG groups_before[8], groups_after[8];
  ULONG shapes_before;
  BOOLEAN unpublished_changed = FALSE, leaf64k_changed = FALSE,
          groups_changed = FALSE, live_update = FALSE, attached;
  ADMISSION_SCANOUT_MEMORY_VIEW view;
  APPLE_AGX_GPUVA_G3_NODE *table;
  ULONGLONG *table_words;
  UINT limit;
  UINT word_index;
  UINT copy_first, copy_count;
  UINT wait_ms;
  const UINT job_wait_limit_ms = 3000u; /* > TdrDelay (2 s) */
  LARGE_INTEGER delay;
  ULONGLONG locked_at, phase, now;
  NTSTATUS status;
  if (adapter == NULL || args == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
  state = (ADMISSION_G3_STATE *)adapter->GpuvaG3State;
  if (state == NULL) return STATUS_INVALID_DEVICE_STATE;
  if (args->Operation == DXGK_OPERATION_VIRTUAL_FILL)
    AdmissionGpuvaG3NoteAllocationPaging(adapter, args->FillVirtual.hAllocation,
        1u, 0u);
  if (args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER)
    AdmissionGpuvaG3NoteAllocationPaging(adapter,
        args->TransferVirtual.hAllocation, 2u, 0u);
  if (args->Operation == DXGK_OPERATION_VIRTUAL_FILL ||
      args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER ||
      args->Operation == DXGK_OPERATION_SIGNAL_MONITORED_FENCE)
    return AdmissionG3EncodeVirtualPaging(adapter, args);
  if (args->Operation == DXGK_OPERATION_FLUSH_TLB) {
    ADMISSION_G3_FLUSH_RECEIPT receipt;
    ADMISSION_G3_TABLE_SHADOW *shadow;
    BOOLEAN owned = FALSE;
    ULONGLONG start = args->FlushTlb.StartVirtualAddress;
    ULONGLONG end = args->FlushTlb.EndVirtualAddress;
    const ULONGLONG va_limit = 1ULL << 39;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = 1u;
    receipt.Bytes = sizeof(receipt);
    receipt.Process = (ULONGLONG)(ULONG_PTR)args->FlushTlb.hProcess;
    receipt.RootSegment = args->FlushTlb.RootPageTableAddress.SegmentId;
    receipt.RootOffset = args->FlushTlb.RootPageTableAddress.SegmentOffset;
    receipt.InputStart = start;
    receipt.InputEnd = end;
    if (start == 0ULL && end == 0ULL) {
      receipt.Branch = 2u; /* Explicit full-ASID flush. */
    } else if (start >= end || start >= va_limit) {
      receipt.Branch = 3u; /* Anomalous range: full-ASID flush. */
      start = end = 0ULL;
    } else {
      receipt.Branch = 1u;
      start &= ~0x3fffULL;
      end = end >= va_limit ? va_limit : (end + 0x3fffULL) & ~0x3fffULL;
    }
    receipt.FlushStart = start;
    receipt.FlushEnd = end;
    /* R165 (EXP884): VidMm may flush the TLB of a process whose native job is
     * in flight (VA free during rendering); the broker refuses that flush with
     * BUSY and FLUSH_TLB may not fail. Like R155, wait with the G3 lock
     * released for joined completion; the bound exceeds TdrDelay. */
    {
    ADMISSION_G3_PAGING_WAIT_RECEIPT at;
    ULONGLONG wait_start = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    /* rc117 (EXP2064: 15309 UPDATE_PAGE_TABLE builds took 15.2 s, about
     * 1 ms each, mostly 1 ms timer sleeps that wake late): wake on
     * state->JobEvent, which CompleteJob sets (EXP1138, as the copy
     * escape waits), with a 1 ms backstop; the bound is wall-clock. */
    ULONGLONG deadline = KeQueryInterruptTime() +
        (ULONGLONG)job_wait_limit_ms * 10000ULL;
    BOOLEAN timed_out = FALSE;
    ADMISSION_G3_LIVE_WAIT_ENTRY firstWait = {0};
    RtlZeroMemory(&at, sizeof(at));
    for (wait_ms = 0u;; ++wait_ms) {
      KeClearEvent(&state->JobEvent);
      ExAcquireFastMutex(&state->Lock);
      process = AdmissionGpuvaG3FindProcess(state, args->FlushTlb.hProcess);
      timed_out = KeQueryInterruptTime() >= deadline ? TRUE : FALSE;
      if (process == NULL || process->Poisoned || process->Graph.Uncertain ||
          !process->Graph.JobInFlight ||
          process->Graph.LiveAdditive || timed_out)
        break;
      if (wait_ms == 0u) {
        AdmissionG3SnapPagingWait(state, process, &at);
        AdmissionG3LiveWaitSnapshot(state, process, &firstWait);
        firstWait.Reason = AdmissionLiveWaitDisabled;
        firstWait.Operation = args->Operation;
        firstWait.Va = args->FlushTlb.StartVirtualAddress;
        firstWait.RangeBytes = args->FlushTlb.EndVirtualAddress > firstWait.Va ?
            args->FlushTlb.EndVirtualAddress - firstWait.Va : 0ULL;
        firstWait.AddressKind = 1u; firstWait.Index = ~0ULL;
      }
      ExReleaseFastMutex(&state->Lock);
      delay.QuadPart = -10000LL; /* 1 ms backstop */
      (void)KeWaitForSingleObject(&state->JobEvent, Executive, KernelMode,
                                  FALSE, &delay);
    }
    if (wait_ms) {
      firstWait.EndQpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
      firstWait.Iterations = wait_ms;
      firstWait.LastReason = process && process->Graph.LiveAdditive ?
          AdmissionLiveWaitEligible : AdmissionLiveWaitDisabled;
      firstWait.Exit = process == NULL || process->Poisoned || process->Graph.Uncertain ?
          AdmissionLiveWaitInvalid :
          !process->Graph.JobInFlight ? AdmissionLiveWaitIdle :
          process->Graph.LiveAdditive ? AdmissionLiveWaitAdmitted : AdmissionLiveWaitTimeout;
      AdmissionRecordG3LiveWait(adapter, &firstWait);
    }
    AdmissionG3NotePagingWait(adapter, 2u, wait_ms,
        (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - wait_start,
        timed_out, &at);
    }
    address.GpuPhysical = args->FlushTlb.RootPageTableAddress;
    status = AdmissionGpuvaG3ResolveTable(adapter, &address,
        DXGK_PAGETABLEUPDATE_GPU_PHYSICAL, &root_ipa);
    receipt.ResolveStatus = (ULONG)status;
    if (!NT_SUCCESS(status) && process != NULL &&
        address.GpuPhysical.SegmentId == ADMISSION_MEMORY_LOCAL_SEGMENT &&
        NT_SUCCESS(AdmissionMemoryRuntimeLocalView(adapter, &view)) &&
        address.GpuPhysical.SegmentOffset <=
            MAXULONGLONG - view.GuestIpaAddress) {
      ULONGLONG candidate = view.GuestIpaAddress +
          address.GpuPhysical.SegmentOffset;
      if (candidate == process->BootstrapIpa) {
        root_ipa = candidate;
        status = STATUS_SUCCESS;
      } else {
        for (shadow = process->TableShadows; shadow != NULL;
             shadow = shadow->Next)
          if (candidate == shadow->BrokerIpa) {
            root_ipa = candidate;
            status = STATUS_SUCCESS;
            break;
          }
      }
    }
    if (NT_SUCCESS(status) && process != NULL) {
      receipt.ResolvedRootIpa = root_ipa;
      if (root_ipa == process->BootstrapIpa ||
          root_ipa == process->Graph.RootIpa)
        owned = TRUE;
      for (shadow = process->TableShadows; shadow != NULL;
           shadow = shadow->Next) {
        if (root_ipa == shadow->OriginalIpa) {
          root_ipa = shadow->BrokerIpa;
          owned = TRUE;
          break;
        }
        if (root_ipa == shadow->BrokerIpa) {
          owned = TRUE;
          break;
        }
      }
    }
    receipt.BrokerStatus = (ULONG)(owned ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER);
    if (process != NULL) receipt.GraphRootIpa = process->Graph.RootIpa;
    if (process == NULL || !NT_SUCCESS(status) || !owned) {
      receipt.Branch = 4u; /* Foreign process or root. */
      status = STATUS_INVALID_PARAMETER;
    } else if (!process->Graph.Created || process->Graph.Slot == 0u ||
               process->Poisoned) {
      receipt.Branch = 5u; /* No active translation slot. */
      status = STATUS_SUCCESS;
    } else if (root_ipa != process->Graph.RootIpa) {
      receipt.Branch = 6u; /* Owned root is not the active root. */
      status = STATUS_SUCCESS;
    } else if (!AppleAgxGpuvaG3GraphFlush(&process->Graph, start, end)) {
      receipt.BrokerStatus = process->Graph.LastStatus;
      status = STATUS_DEVICE_HARDWARE_ERROR;
    }
    ExReleaseFastMutex(&state->Lock);
    AdmissionRecordGpuvaG3Flush(adapter, &receipt);
    AdmissionRecordGpuvaG3BrokerFailures(adapter, &state->Client);
    AdmissionRecordG3PagingWait(adapter);
    if (!NT_SUCCESS(status) && receipt.BrokerStatus != 0u &&
        receipt.Branch != 4u)
      return STATUS_GRAPHICS_ALLOCATION_BUSY;
    return status;
  }
  if (args->Operation != DXGK_OPERATION_UPDATE_PAGE_TABLE)
    return STATUS_NOT_SUPPORTED;
  update = &args->UpdatePageTable;
  RtlZeroMemory(&failure, sizeof(failure));
  failure.Version = 3u;
  failure.Bytes = sizeof(failure);
  failure.TableFirstNonzeroIndex = MAXULONG;
  failure.Level = update->PageTableLevel;
  failure.UpdateMode = (ULONG)update->UpdateMode;
  failure.Index = MAXULONG;
  failure.TableAddress = update->UpdateMode ==
      DXGK_PAGETABLEUPDATE_CPU_VIRTUAL ?
      (ULONGLONG)(ULONG_PTR)update->PageTableAddress.CpuVirtual :
      update->PageTableAddress.GpuPhysical.SegmentOffset;
  limit = update->PageTableLevel == 0u ?
              (update->Flags.Use64KBPages ? 512u : 8192u) :
          update->PageTableLevel == 1u ? 2048u :
          update->PageTableLevel == 2u ? 8u : 0u;
  if (limit == 0u || update->NumPageTableEntries == 0u ||
      update->StartIndex >= limit ||
      update->NumPageTableEntries > limit - update->StartIndex ||
      update->pPageTableEntries == NULL || update->pPageTableEntries64KB != NULL ||
      update->Reserved0 != 0u ||
      update->Flags.NativeFence ||
      update->Flags.Reserved ||
      (update->Flags.Use64KBPages &&
       (AppleAgxGpuvaG3AdmissionContract(
            1u, ADMISSION_GPUVA_G1B_PAGE_PROFILE).Leaf64KBytes == 0u ||
        update->PageTableLevel == 2u)) ||
      (update->UpdateMode != DXGK_PAGETABLEUPDATE_GPU_PHYSICAL &&
       update->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL)) {
    AdmissionG3RecordLeafEarly(state, update, 1u, STATUS_INVALID_PARAMETER);
    return STATUS_INVALID_PARAMETER;
  }
  /* CPU_VIRTUAL updates complete now; supplied DMA buffers stay untouched. */
  status = AdmissionGpuvaG3ResolveTable(adapter, &update->PageTableAddress,
                                        update->UpdateMode, &table_ipa);
  if (!NT_SUCCESS(status)) {
    (void)AdmissionG3RejectPaging(&failure,
        AdmissionG3PagingFailureTableAddress, MAXULONG, NULL, 0ULL, status);
    AdmissionRecordGpuvaG3PagingFailure(adapter, &failure);
    AdmissionRecordGpuvaG3BrokerFailures(adapter, &state->Client);
    AdmissionG3RecordLeafEarly(state, update, 2u, status);
    return status;
  }
  failure.TableIpa = table_ipa;
  original_table_ipa = table_ipa;
  /* R155: VidMm may build a GPU_PHYSICAL update for a process whose native
   * job is in flight. This paging buffer executes on node 0 only after that
   * job's fence (joined completion ends the job and releases the lease before
   * the fence completes), and DxgkDdiBuildPagingBuffer may not return a busy
   * status for UpdatePageTable. Wait, with the G3 lock released, for the job
   * to finish; the bound exceeds TdrDelay so a genuine hang stays a TDR. */
  {
  ADMISSION_G3_PAGING_WAIT_RECEIPT at;
  ULONGLONG wait_start = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  /* rc117 (EXP2064: 15309 UPDATE_PAGE_TABLE builds took 15.2 s, about
   * 1 ms each, mostly 1 ms timer sleeps that wake late): wake on
   * state->JobEvent, which CompleteJob sets (EXP1138, as the copy
   * escape waits), with a 1 ms backstop; the bound is wall-clock. */
  ULONGLONG deadline = KeQueryInterruptTime() +
      (ULONGLONG)job_wait_limit_ms * 10000ULL;
  ULONGLONG lock_ticks = 0ULL, check_ticks = 0ULL, asked, got;
  BOOLEAN timed_out = FALSE;
  ADMISSION_G3_LIVE_WAIT_ENTRY firstWait = {0}, detail = {0};
  ULONG liveReason = AdmissionLiveWaitEligible;
  RtlZeroMemory(&at, sizeof(at));
  for (wait_ms = 0u;; ++wait_ms) {
    KeClearEvent(&state->JobEvent);
    asked = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    ExAcquireFastMutex(&state->Lock);
    got = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    lock_ticks += got - asked;
    process = AdmissionGpuvaG3FindProcess(state, update->hProcess);
    liveReason = AdmissionG3LiveUpdateReason(process, original_table_ipa, update, adapter, &detail);
    check_ticks += (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - got;
    live_update = liveReason == AdmissionLiveWaitEligible ? TRUE : FALSE;
    timed_out = KeQueryInterruptTime() >= deadline ? TRUE : FALSE;
    if (process == NULL || process->Poisoned || process->Graph.Uncertain ||
        !process->Graph.JobInFlight ||
        live_update || timed_out)
      break;
    if (wait_ms == 0u) {
      AdmissionG3SnapPagingWait(state, process, &at);
      firstWait = detail;
      AdmissionG3LiveWaitSnapshot(state, process, &firstWait);
      firstWait.Reason = liveReason;
      firstWait.Operation = args->Operation;
      firstWait.Va = update->FirstPteVirtualAddress;
      firstWait.RangeBytes = (ULONGLONG)update->NumPageTableEntries *
          (update->PageTableLevel == 2u ? (1ULL << 36) :
           update->PageTableLevel == 1u ? (1ULL << 25) :
           update->Flags.Use64KBPages ? 0x10000ULL : 0x1000ULL);
      firstWait.TableIpa = original_table_ipa;
      firstWait.Level = update->PageTableLevel;
      firstWait.StartIndex = update->StartIndex;
      firstWait.EntryCount = update->NumPageTableEntries;
      firstWait.UpdateFlags = update->Flags.Repeat |
          (update->Flags.InitialUpdate << 1) | (update->Flags.NotifyEviction << 2) |
          (update->Flags.Use64KBPages << 3);
      firstWait.Allocation = (ULONGLONG)(ULONG_PTR)update->hAllocation;
      firstWait.AllocationOffset = update->AllocationOffsetInBytes;
      firstWait.AddressKind = 1u;
    }
    ExReleaseFastMutex(&state->Lock);
    delay.QuadPart = -10000LL; /* 1 ms backstop */
    (void)KeWaitForSingleObject(&state->JobEvent, Executive, KernelMode,
                                FALSE, &delay);
  }
  state->LeafWork.LockTicks += lock_ticks;
  if (lock_ticks > state->LeafWork.LockMaxTicks)
    state->LeafWork.LockMaxTicks = lock_ticks;
  state->LeafWork.CheckTicks += check_ticks;
  if (wait_ms) {
    firstWait.EndQpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    firstWait.Iterations = wait_ms;
    firstWait.LastReason = liveReason;
    firstWait.Exit = process == NULL || process->Poisoned || process->Graph.Uncertain ?
        AdmissionLiveWaitInvalid :
        !process->Graph.JobInFlight ? AdmissionLiveWaitIdle :
        live_update ? AdmissionLiveWaitAdmitted : AdmissionLiveWaitTimeout;
    AdmissionRecordG3LiveWait(adapter, &firstWait);
  }
  AdmissionG3NotePagingWait(adapter, 1u, wait_ms,
      (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - wait_start,
      timed_out, &at);
  }
  locked_at = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  RtlCopyMemory(unpublished_before, state->UnpublishedGroups,
                sizeof(unpublished_before));
  RtlCopyMemory(leaf64k_before, state->Leaf64KPtes, sizeof(leaf64k_before));
  RtlCopyMemory(groups_before, state->SystemGroups, sizeof(groups_before));
  shapes_before = state->SystemShapesGeneration;
  if (process == NULL || process->Poisoned || process->Graph.Uncertain) {
    status = STATUS_INVALID_DEVICE_STATE;
    ExReleaseFastMutex(&state->Lock);
    AdmissionG3RecordLeafEarly(state, update,
        process == NULL ? 3u : process->Poisoned ? 4u : 5u, status);
    ExAcquireFastMutex(&state->Lock);
  } else if (!live_update && process->Graph.JobInFlight) {
    status = STATUS_DEVICE_BUSY;
    if (update->PageTableLevel == 0u)
      AdmissionG3RecordLeaf(process, table_ipa, update, status);
  } else {
    status = AdmissionMemoryRuntimeLocalView(adapter, &view);
    if (!NT_SUCCESS(status) || view.CpuAddress == NULL ||
        original_table_ipa < view.GuestIpaAddress ||
        view.Bytes < 0x4000ULL ||
        original_table_ipa - view.GuestIpaAddress > view.Bytes - 0x4000ULL) {
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableAddress, MAXULONG, NULL, 0ULL,
          STATUS_INVALID_ADDRESS);
      goto PagingDone;
    }
    table_words = (ULONGLONG *)((PUCHAR)view.CpuAddress +
        (SIZE_T)(original_table_ipa - view.GuestIpaAddress));
    status = AdmissionGpuvaG3BrokerTable(
        process, original_table_ipa, TRUE, &table_ipa);
    if (!NT_SUCCESS(status)) {
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableGraph, MAXULONG, NULL, 0ULL, status);
      goto PagingDone;
    }
    failure.BrokerTableIpa = table_ipa;
    if (!AdmissionG3PrepareTableReuse(process, table_ipa,
            2u - update->PageTableLevel,
            (BOOLEAN)(update->Flags.InitialUpdate != 0u))) {
      failure.TableAddBranch = 2u;
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableGraph, MAXULONG, NULL, 0ULL,
          STATUS_INVALID_ADDRESS);
      goto PagingDone;
    }
    phase = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    /* GraphRegisterTable is idempotent for an existing page.  Clear only a
     * newly admitted page, before the broker sees its physical contents.  A
     * page VidMm reuses at another level (EXP846) is new at that level. */
    for (table = process->Graph.Tables; table != NULL; table = table->Next)
      if (table->Ipa == table_ipa &&
          table->Level == 2u - update->PageTableLevel) break;
    /* VidMm may have used the page for something else since its last copy. */
    if (table == NULL || update->Flags.InitialUpdate)
      InterlockedIncrement64(&state->LeafWork.CopyEpoch);
    if (table == NULL) {
      for (word_index = 0u; word_index < 0x4000u / sizeof(*table_words);
           ++word_index) {
        if (table_words[word_index] != 0ULL) {
          failure.TableFirstNonzeroIndex = word_index;
          failure.TableFirstNonzeroWord = table_words[word_index];
          break;
        }
      }
      RtlZeroMemory(table_words, 0x4000u);
      KeMemoryBarrier();
    }
    /* 1 = broker registration attempted, 2 = refused, 3 = graph cache.
     * Exact broker subreason is intentionally not inferred from OWNERSHIP. */
    failure.TableAddBranch = table == NULL ? 1u : 3u;
    if (!AdmissionG3RegisterTable(process, table_ipa,
                                 2u - update->PageTableLevel)) {
      failure.TableAddBranch = 2u;
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableGraph, MAXULONG, NULL, 0ULL,
          STATUS_INVALID_ADDRESS);
    } else {
      state->LeafWork.Phase[APPLE_AGX_GPUVA_G3_PHASE_TABLE] +=
          (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - phase;
      if (update->PageTableLevel == 0u) {
        status = AdmissionG3UpdateLeaf(process, table_ipa, update, adapter,
                                       &failure);
        AdmissionG3RecordLeaf(process, table_ipa, update, status);
      } else {
        phase = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
        status = AdmissionG3UpdateParent(process, table_ipa, update, adapter,
                                         &failure);
        state->LeafWork.ParentTicks +=
            (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - phase;
      }
    }
    if (update->PageTableLevel == 0u) {
      /* 16-KiB leaves: all that this update can have changed. */
      UINT scale = update->Flags.Use64KBPages ? 16u : 1u;
      copy_first = update->StartIndex * scale / 4u;
      copy_count = ((update->StartIndex + update->NumPageTableEntries) * scale +
                    3u) / 4u - copy_first;
    } else {
      copy_first = 0u;
      copy_count = 2048u;
    }
    phase = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    if (NT_SUCCESS(status) &&
        !NT_SUCCESS(AdmissionGpuvaG3MirrorTable(
            process, original_table_ipa, table_words, copy_first, copy_count)))
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableMirror, MAXULONG, NULL, 0ULL,
          STATUS_DEVICE_HARDWARE_ERROR);
    now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    state->LeafWork.Phase[APPLE_AGX_GPUVA_G3_PHASE_MIRROR] += now - phase;
    /* UpdatePageTable names both the owning process and the target table.
     * WDDM level2 is our native root (level0). Select its acknowledged shadow
     * here: CPU staging can precede the context's SetRootPageTable callback.
     * An eviction of a former root must not select it again. BindRoot uses
     * the same inactive broker relocation/generation contract as SetRoot. */
    if (NT_SUCCESS(status) && update->PageTableLevel == 2u &&
        !update->Flags.NotifyEviction &&
        !AppleAgxGpuvaG3GraphBindRoot(&process->Graph, table_ipa)) {
      ADMISSION_G3_POISON(process,2u);
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableGraph, MAXULONG, NULL, 0ULL,
          STATUS_DEVICE_HARDWARE_ERROR);
    }
    phase = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    attached = !NT_SUCCESS(status) || !process->PrivateLeafIpa ||
               AdmissionG3AttachPrivateLeaves(process);
    state->LeafWork.LinkTicks +=
        (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart - phase;
    if (!attached) {
      ADMISSION_G3_POISON(process,2u);
      status = AdmissionG3RejectPaging(&failure,
          AdmissionG3PagingFailureTableGraph, MAXULONG, NULL, 0ULL,
          STATUS_DEVICE_HARDWARE_ERROR);
    }
    if (failure.Branch == 0u &&
        failure.TableFirstNonzeroIndex != MAXULONG)
      failure.Branch = AdmissionG3PagingTableInitialized;
  }
PagingDone:
  RtlCopyMemory(unpublished_after, state->UnpublishedGroups,
                sizeof(unpublished_after));
  unpublished_changed = RtlCompareMemory(unpublished_before,
      unpublished_after, sizeof(unpublished_before)) !=
      sizeof(unpublished_before);
  RtlCopyMemory(leaf64k_after, state->Leaf64KPtes, sizeof(leaf64k_after));
  leaf64k_changed = RtlCompareMemory(leaf64k_before, leaf64k_after,
      sizeof(leaf64k_before)) != sizeof(leaf64k_before);
  RtlCopyMemory(groups_after, state->SystemGroups, sizeof(groups_after));
  groups_changed = RtlCompareMemory(groups_before, groups_after,
      sizeof(groups_before)) != sizeof(groups_before);
  if (process != NULL && failure.Branch != 0u) {
    failure.GraphLastStatus = process->Graph.LastStatus;
    failure.GraphUncertain = process->Graph.Uncertain;
  }
  if (process != NULL && !NT_SUCCESS(status) &&
      process->Graph.Uncertain) ADMISSION_G3_POISON(process,2u);
  /* Staged under the state lock: the receipt copies the slots itself. */
  if (state->SystemShapesGeneration != shapes_before)
    AdmissionRecordGpuvaG3SystemShapes(adapter, state->SystemShapes);
  now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  state->LeafWork.Phase[APPLE_AGX_GPUVA_G3_PHASE_ALL] += now - locked_at;
  ++state->LeafWork.PhaseUpdates;
  ExReleaseFastMutex(&state->Lock);
  if (unpublished_changed)
    AdmissionRecordGpuvaG3UnpublishedGroups(adapter, unpublished_after);
  if (leaf64k_changed)
    AdmissionRecordGpuvaG3Leaf64KPtes(adapter, leaf64k_after);
  if (groups_changed)
    AdmissionRecordGpuvaG3SystemGroups(adapter, groups_after);
  AdmissionRecordG3PagingWait(adapter);
  AdmissionRecordGpuvaG3PagingFailure(adapter, &failure);
  AdmissionRecordGpuvaG3BrokerFailures(adapter, &state->Client);
  if (!NT_SUCCESS(status) && failure.Branch != 0u &&
      failure.GraphLastStatus != 0u)
    return STATUS_GRAPHICS_ALLOCATION_BUSY;
  return status;
}

#endif
