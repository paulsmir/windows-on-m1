#include <ntifs.h>
#include "render_admission.h"
#include "render_native_staging.h"
#include "render_native_staging_receipt.h"

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
/* MmAllocatePagesForMdlEx supplies zeroed WC pages in native 64KiB chunks.
 * A separate ordinary ExistingSysMem allocation supplies VidMm provenance.
 * This owner retains the original MDL until CPU views, WDDM bindings and the
 * caller's acknowledged GPU graph have all retired.
 *
 * Process-notify runs before address-space deletion in the last exiting
 * thread. Its mapping-only mutex serializes that boundary with foreign
 * attach/unmap. Never acquire this mutex under a GPU/pool lock, and never do
 * GPU, pool, registry, final object-release or callback-removal work under it.
 * https://learn.microsoft.com/windows-hardware/drivers/ddi/ntddk/nc-ntddk-pcreate_process_notify_routine
 * https://learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-mmunmaplockedpages
 */
#define NATIVE_RING_LIMIT 4u
#define NATIVE_RING_MAX_BYTES (128u << 20)
#define NATIVE_RING_CHUNK 0x10000u
#define NATIVE_BINDING_MAGIC 0x4e53424eu
C_ASSERT(PAGE_SIZE == 0x1000u);

typedef struct _NATIVE_RING {
  ADMISSION_CONTEXT *Adapter;
  PVOID GpuProcess;
  PEPROCESS Owner;
  PMDL Mdl;
  PVOID UserVa;
  ULONGLONG Token;
  ULONG Bytes, Bindings;
  volatile LONG Closing;
  BOOLEAN Preparing, Releasing, Charged, EverBound;
  /* Receipt-only (Wom1NativeRingState). */
  ULONG OsProcessId, DestroyCalls, LastDestroyResult, LastKeepReason;
  ULONG BusyAllocations;
} NATIVE_RING;

typedef struct _NATIVE_BINDING {
  NATIVE_RING *Ring;
  ULONGLONG Offset, Bytes;
  ULONG Magic;
} NATIVE_BINDING;

static FAST_MUTEX NativeLock;
static NATIVE_RING *NativeRings[NATIVE_RING_LIMIT];
/* 0 absent, 1 initialization, 2 accepting, 3 final unload, 4 abandoned backing. */
static volatile LONG NativeState;
static ULONGLONG NativeNextToken;
/* Counters of Wom1NativeRingState; NativeLock covers them. */
static ADMISSION_NATIVE_RING_STATE NativeReceipt;

static VOID NativeCount(unsigned int *Counter) {
  if (*Counter != MAXULONG) ++*Counter;
}

/* Caller holds NativeLock. Copies the counters and the live slots. */
static VOID NativeSnapshotLocked(ULONG Event, ULONG OsProcessId, ULONG Result,
                                 ADMISSION_NATIVE_RING_STATE *Out) {
  ULONG i;
  NativeReceipt.Version = ADMISSION_NATIVE_RING_STATE_VERSION;
  NativeReceipt.Bytes = sizeof(NativeReceipt);
  ++NativeReceipt.Sequence;
  NativeReceipt.LastEvent = Event;
  NativeReceipt.LastOsProcessId = OsProcessId;
  NativeReceipt.LastResult = Result;
  *Out = NativeReceipt;
  for (i = 0u; i < NATIVE_RING_LIMIT && i < ADMISSION_NATIVE_RING_STATE_SLOTS; ++i) {
    const NATIVE_RING *ring = NativeRings[i];
    ADMISSION_NATIVE_RING_SLOT *slot = &Out->Slots[i];
    RtlZeroMemory(slot, sizeof(*slot));
    if (ring == NULL) continue;
    slot->OsProcessId = ring->OsProcessId;
    slot->Bytes = ring->Bytes;
    slot->Bindings = ring->Bindings;
    slot->Flags = (ring->UserVa != NULL ? ADMISSION_NATIVE_RING_MAPPED : 0u) |
        (ring->Closing ? ADMISSION_NATIVE_RING_CLOSING : 0u) |
        (ring->Preparing ? ADMISSION_NATIVE_RING_PREPARING : 0u) |
        (ring->Releasing ? ADMISSION_NATIVE_RING_RELEASING : 0u) |
        (ring->EverBound ? ADMISSION_NATIVE_RING_EVER_BOUND : 0u);
    slot->DestroyCalls = ring->DestroyCalls;
    slot->LastDestroyResult = ring->LastDestroyResult;
    slot->LastKeepReason = ring->LastKeepReason;
    slot->BusyAllocations = ring->BusyAllocations;
    slot->Token = ring->Token;
  }
}

/* Outside NativeLock: staging only, no registry I/O. */
static VOID NativePublish(ADMISSION_CONTEXT *Adapter,
                          const ADMISSION_NATIVE_RING_STATE *State) {
  if (Adapter != NULL) AdmissionNativeRingStateStage(Adapter, State);
}

static VOID NativeUnmapLocked(NATIVE_RING *Ring) {
  KAPC_STATE attached;
  BOOLEAN foreign;
  InterlockedExchange(&Ring->Closing, 1);
  if (Ring->UserVa == NULL) return;
  foreign = PsGetCurrentProcess() != Ring->Owner;
  if (foreign) KeStackAttachProcess((PRKPROCESS)Ring->Owner, &attached);
  /* No failure is converted into UserGone. Keep this attach region limited
   * to the documented original-process unmap operation. */
  MmUnmapLockedPages(Ring->UserVa, Ring->Mdl);
  if (foreign) KeUnstackDetachProcess(&attached);
  Ring->UserVa = NULL;
}

static VOID NativeProcessNotify(HANDLE Parent, HANDLE ProcessId,
                                BOOLEAN Create) {
  ADMISSION_NATIVE_RING_STATE snapshot;
  ADMISSION_CONTEXT *adapter = NULL;
  ULONG i;
  UNREFERENCED_PARAMETER(Parent);
  UNREFERENCED_PARAMETER(ProcessId);
  if (Create) return;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i)
    if (NativeRings[i] != NULL &&
        NativeRings[i]->Owner == PsGetCurrentProcess()) {
      if (NativeRings[i]->UserVa != NULL) NativeCount(&NativeReceipt.ExitUnmaps);
      NativeUnmapLocked(NativeRings[i]);
      adapter = NativeRings[i]->Adapter;
    }
  if (adapter != NULL)
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_EXIT_UNMAP,
        HandleToULong(PsGetCurrentProcessId()), 0u, &snapshot);
  ExReleaseFastMutex(&NativeLock);
  if (adapter != NULL) NativePublish(adapter, &snapshot);
}

NTSTATUS AdmissionNativeStagingInitialize(void) {
  NTSTATUS status;
  LONG prior = InterlockedCompareExchange(&NativeState, 1, 0);
  if (prior == 2) return STATUS_SUCCESS;
  if (prior != 0) return STATUS_DEVICE_BUSY;
  ExInitializeFastMutex(&NativeLock);
  status = PsSetCreateProcessNotifyRoutine(NativeProcessNotify, FALSE);
  InterlockedExchange(&NativeState, NT_SUCCESS(status) ? 2 : 0);
  return status;
}

VOID AdmissionNativeStagingUninitialize(void) {
  PEPROCESS owners[NATIVE_RING_LIMIT];
  ULONG i, count = 0u;
  NTSTATUS status;
  LONG state = InterlockedCompareExchange(&NativeState, 3, 2);
  if (state != 2 && state != 3) return;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i)
    if (NativeRings[i] != NULL) NativeUnmapLocked(NativeRings[i]);
  ExReleaseFastMutex(&NativeLock);
  /* Final VOID unload cannot retain a registered callback, even if normal
   * Stop's empty-registry invariant failed. Removing our exact registered
   * callback is required to succeed; no lock may be held across removal. */
  status = PsSetCreateProcessNotifyRoutine(NativeProcessNotify, TRUE);
  NT_ASSERT(NT_SUCCESS(status));
  UNREFERENCED_PARAMETER(status);
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    if (NativeRings[i] != NULL) {
      owners[count++] = NativeRings[i]->Owner;
      NativeRings[i]->Owner = NULL;
    }
  }
  /* A live owner has no GPU-retirement proof. Keep its MDL, binding metadata
   * and charged quota; state 4 permits no future pool/backing callout. This
   * bounded final-unload containment is not normal process reclamation. */
  InterlockedExchange(&NativeState, count != 0u ? 4 : 0);
  ExReleaseFastMutex(&NativeLock);
  for (i = 0u; i < count; ++i) ObDereferenceObject(owners[i]);
}

static BOOLEAN NativeUsable(void) {
  LONG state = InterlockedCompareExchange(&NativeState, 0, 0);
  return state == 2 || state == 3;
}

static VOID NativeFreeBacking(NATIVE_RING *Ring) {
  if (Ring->Mdl != NULL) {
    MmFreePagesFromMdl(Ring->Mdl);
    ExFreePool(Ring->Mdl);
  }
  if (Ring->Charged)
    AdmissionMemoryPoolUnchargeNative(Ring->Adapter, Ring->Bytes);
}

static VOID NativeFreeOwner(NATIVE_RING *Ring) {
  ObDereferenceObject(Ring->Owner);
  ExFreePoolWithTag(Ring, ADMISSION_POOL_TAG);
}

static VOID NativeReleaseRegistered(NATIVE_RING *Ring, ULONG Slot) {
  /* AdapterIdle must remain FALSE until the last out-of-lock pool access.
   * Preparing/Releasing prevents a second destroy from taking this record. */
  NativeFreeBacking(Ring);
  ExAcquireFastMutex(&NativeLock);
  NT_ASSERT(NativeRings[Slot] == Ring);
  NativeRings[Slot] = NULL;
  ExReleaseFastMutex(&NativeLock);
  NativeFreeOwner(Ring);
}

static BOOLEAN NativeGeometry(PMDL Mdl, ULONG Bytes) {
  const PFN_NUMBER *pages;
  ULONG first, part;
  if (MmGetMdlByteCount(Mdl) != Bytes) return FALSE;
  pages = MmGetMdlPfnArray(Mdl);
  for (first = 0u; first < Bytes / PAGE_SIZE;
       first += NATIVE_RING_CHUNK / PAGE_SIZE) {
    ULONGLONG pfn = (ULONGLONG)pages[first];
    if ((pfn & (NATIVE_RING_CHUNK / PAGE_SIZE - 1u)) != 0ULL ||
        pfn > (ADMISSION_HVC_PHYSICAL_LIMIT - NATIVE_RING_CHUNK) >> PAGE_SHIFT)
      return FALSE;
    for (part = 1u; part < NATIVE_RING_CHUNK / PAGE_SIZE; ++part)
      if ((ULONGLONG)pages[first + part] != pfn + part) return FALSE;
  }
  return TRUE;
}

NTSTATUS AdmissionNativeStagingMap(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONG Bytes, PULONGLONG Token, PULONGLONG UserVa) {
  NATIVE_RING *ring;
  PHYSICAL_ADDRESS low, high, skip;
  NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
  ULONG i, slot = NATIVE_RING_LIMIT;
  ADMISSION_NATIVE_RING_STATE snapshot;
  BOOLEAN full = FALSE;
  if (Token != NULL) *Token = 0ULL;
  if (UserVa != NULL) *UserVa = 0ULL;
  if (Adapter == NULL || GpuProcess == NULL || Token == NULL ||
      UserVa == NULL || Bytes == 0u || Bytes > NATIVE_RING_MAX_BYTES ||
      (Bytes & (NATIVE_RING_CHUNK - 1u)) != 0u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  if (InterlockedCompareExchange(&NativeState, 0, 0) != 2)
    return STATUS_INVALID_DEVICE_STATE;
  ring = (NATIVE_RING *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                       sizeof(*ring), ADMISSION_POOL_TAG);
  if (ring == NULL) return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(ring, sizeof(*ring));
  ring->Owner = PsGetCurrentProcess();
  ObReferenceObject(ring->Owner);
  ring->Adapter = Adapter;
  ring->GpuProcess = GpuProcess;
  ring->Bytes = Bytes;
  ring->Preparing = TRUE;
  ring->OsProcessId = HandleToULong(PsGetCurrentProcessId());
  ExAcquireFastMutex(&NativeLock);
  if (InterlockedCompareExchange(&NativeState, 0, 0) != 2) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Refuse;
  }
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *other = NativeRings[i];
    if (other == NULL) { slot = i; continue; }
    if (other->Adapter == Adapter && other->GpuProcess == GpuProcess &&
        (other->Closing || other->Owner != ring->Owner)) {
      status = STATUS_ACCESS_DENIED;
      goto Refuse;
    }
  }
  if (slot == NATIVE_RING_LIMIT) {
    /* D2: every global slot is held (EXP3193 probe after Portal 2). */
    full = TRUE;
    NativeCount(&NativeReceipt.MapRefusedFull);
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_MAP_FULL,
                         ring->OsProcessId, 0u, &snapshot);
    goto Refuse;
  }
  if (NativeNextToken == ~0ULL) {
    status = STATUS_INTEGER_OVERFLOW;
    goto Refuse;
  }
  ring->Token = ++NativeNextToken;
  NativeRings[slot] = ring;
  ExReleaseFastMutex(&NativeLock);
  if (!AdmissionMemoryPoolChargeNative(Adapter, Bytes)) goto Rollback;
  ring->Charged = TRUE;
  low.QuadPart = 0;
  high.QuadPart = (LONGLONG)(ADMISSION_HVC_PHYSICAL_LIMIT - 1ULL);
  skip.QuadPart = NATIVE_RING_CHUNK;
  /* No MM_DONT_ZERO_ALLOCATION: every physical byte is zero before exposure. */
  ring->Mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)Bytes,
      MmWriteCombined,
      MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS | MM_ALLOCATE_FULLY_REQUIRED);
  if (ring->Mdl == NULL) goto Rollback;
  if (!NativeGeometry(ring->Mdl, Bytes)) {
    status = STATUS_INVALID_ADDRESS;
    goto Rollback;
  }
  ExAcquireFastMutex(&NativeLock);
  if (ring->Closing || InterlockedCompareExchange(&NativeState, 0, 0) != 2) {
    status = STATUS_INVALID_DEVICE_STATE;
  } else {
    __try {
      ring->UserVa = MmMapLockedPagesSpecifyCache(ring->Mdl, UserMode,
          MmWriteCombined, NULL, FALSE, NormalPagePriority);
      status = ring->UserVa == NULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_SUCCESS;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      status = GetExceptionCode();
    }
  }
  if (NT_SUCCESS(status)) {
    ring->Preparing = FALSE;
    *Token = ring->Token;
    *UserVa = (ULONGLONG)(ULONG_PTR)ring->UserVa;
    NativeCount(&NativeReceipt.Maps);
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_MAP, ring->OsProcessId,
                         0u, &snapshot);
    ExReleaseFastMutex(&NativeLock);
    NativePublish(Adapter, &snapshot);
    return STATUS_SUCCESS;
  }
  ExReleaseFastMutex(&NativeLock);
Rollback:
  NativeReleaseRegistered(ring, slot);
  return status;
Refuse:
  ExReleaseFastMutex(&NativeLock);
  NativeFreeBacking(ring);
  NativeFreeOwner(ring);
  if (full) NativePublish(Adapter, &snapshot);
  return status;
}

BOOLEAN AdmissionNativeStagingBind(ADMISSION_CONTEXT *Adapter,
    ULONGLONG Token, ULONGLONG Offset, ULONGLONG Bytes, PVOID *Binding) {
  NATIVE_BINDING *binding;
  ULONG i;
  if (Binding != NULL) *Binding = NULL;
  if (Adapter == NULL || Binding == NULL || Token == 0ULL || Bytes == 0ULL ||
      ((Offset | Bytes) & (NATIVE_RING_CHUNK - 1u)) != 0ULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&NativeState, 0, 0) != 2)
    return FALSE;
  binding = (NATIVE_BINDING *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
      sizeof(*binding), ADMISSION_POOL_TAG);
  if (binding == NULL) return FALSE;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *ring = NativeRings[i];
    if (ring == NULL || ring->Token != Token || ring->Adapter != Adapter ||
        ring->Owner != PsGetCurrentProcess() || ring->Preparing || ring->Releasing || ring->Closing ||
        ring->UserVa == NULL || Offset > ring->Bytes || Bytes > ring->Bytes - Offset ||
        ring->Bindings == MAXULONG)
      continue;
    ++ring->Bindings;
    ring->EverBound = TRUE;
    binding->Ring = ring;
    binding->Offset = Offset;
    binding->Bytes = Bytes;
    binding->Magic = NATIVE_BINDING_MAGIC;
    *Binding = binding;
    ExReleaseFastMutex(&NativeLock);
    return TRUE;
  }
  ExReleaseFastMutex(&NativeLock);
  ExFreePoolWithTag(binding, ADMISSION_POOL_TAG);
  return FALSE;
}

NTSTATUS AdmissionNativeStagingCancel(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONGLONG Token) {
  ADMISSION_NATIVE_RING_STATE snapshot;
  NATIVE_RING *ring = NULL;
  NTSTATUS status = STATUS_INVALID_HANDLE;
  ULONG i, slot = NATIVE_RING_LIMIT;
  if (Adapter == NULL || GpuProcess == NULL || Token == 0ULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  if (!NativeUsable())
    return STATUS_INVALID_DEVICE_STATE;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *candidate = NativeRings[i];
    if (candidate == NULL || candidate->Adapter != Adapter ||
        candidate->GpuProcess != GpuProcess || candidate->Token != Token)
      continue;
    if (candidate->Owner != PsGetCurrentProcess()) {
      status = STATUS_ACCESS_DENIED;
    } else if (candidate->Preparing || candidate->Releasing ||
               candidate->Bindings != 0u || candidate->EverBound) {
      status = STATUS_DEVICE_BUSY;
    } else {
      ring = candidate;
      slot = i;
      ring->Releasing = TRUE;
      NativeUnmapLocked(ring);
      status = STATUS_SUCCESS;
    }
    break;
  }
  ExReleaseFastMutex(&NativeLock);
  if (ring != NULL) {
    ULONG pid = ring->OsProcessId;
    NativeReleaseRegistered(ring, slot);
    ExAcquireFastMutex(&NativeLock);
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_CANCEL, pid, 0u, &snapshot);
    ExReleaseFastMutex(&NativeLock);
    NativePublish(Adapter, &snapshot);
  }
  return status;
}

VOID AdmissionNativeStagingUnbind(PVOID Binding) {
  NATIVE_BINDING *binding = (NATIVE_BINDING *)Binding;
  ADMISSION_NATIVE_RING_STATE snapshot;
  ADMISSION_CONTEXT *adapter;
  if (binding == NULL || !NativeUsable()) return;
  ExAcquireFastMutex(&NativeLock);
  NT_ASSERT(binding->Magic == NATIVE_BINDING_MAGIC && binding->Ring->Bindings != 0u);
  --binding->Ring->Bindings;
  binding->Magic = 0u;
  adapter = binding->Ring->Adapter;
  NativeCount(&NativeReceipt.Unbinds);
  NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_UNBIND,
                       binding->Ring->OsProcessId, binding->Ring->Bindings, &snapshot);
  ExReleaseFastMutex(&NativeLock);
  ExFreePoolWithTag(binding, ADMISSION_POOL_TAG);
  NativePublish(adapter, &snapshot);
}

/* Allocation lifetime pins Binding and its immutable original MDL. These
 * queries may run under the GPU lock at APC_LEVEL, with no registry lock. */
BOOLEAN AdmissionNativeStagingPage(PVOID Binding,
    ULONGLONG AllocationOffset, ULONGLONG Ipa) {
  const NATIVE_BINDING *binding = (const NATIVE_BINDING *)Binding;
  const PFN_NUMBER *pages;
  if (binding == NULL || binding->Magic != NATIVE_BINDING_MAGIC ||
      ((AllocationOffset | Ipa) & (PAGE_SIZE - 1u)) != 0ULL ||
      AllocationOffset >= binding->Bytes)
    return FALSE;
  pages = MmGetMdlPfnArray(binding->Ring->Mdl);
  return ((ULONGLONG)pages[(binding->Offset + AllocationOffset) >> PAGE_SHIFT]
          << PAGE_SHIFT) == Ipa;
}

/* RC61 (EXP1983): the inverse of Page, under the same lifetime contract.
 * pSystemMem is UserVa + Offset of this binding's ring, so VidMm's PTE for
 * allocation offset o carries the ring page at Offset + o. Return o for Ipa
 * only when Ipa is one of this binding's own slice pages; any other page
 * (another slice, another ring, a dummy page) is FALSE. Bind requires a
 * 64 KiB Offset/Bytes and NativeGeometry proved every 64 KiB chunk
 * contiguous, so only chunk heads are scanned (at most 2048 for 128 MiB),
 * the exact PFN is still compared. */
BOOLEAN AdmissionNativeStagingLocate(PVOID Binding, ULONGLONG Ipa,
    PULONGLONG AllocationOffset) {
  const NATIVE_BINDING *binding = (const NATIVE_BINDING *)Binding;
  const PFN_NUMBER *pages;
  ULONGLONG chunk;
  if (AllocationOffset == NULL) return FALSE;
  *AllocationOffset = 0ULL;
  if (binding == NULL || binding->Magic != NATIVE_BINDING_MAGIC ||
      (Ipa & (PAGE_SIZE - 1u)) != 0ULL)
    return FALSE;
  pages = MmGetMdlPfnArray(binding->Ring->Mdl);
  for (chunk = 0ULL; chunk < binding->Bytes; chunk += NATIVE_RING_CHUNK) {
    ULONGLONG head = (ULONGLONG)pages[(binding->Offset + chunk) >> PAGE_SHIFT]
        << PAGE_SHIFT;
    ULONGLONG inner;
    if (Ipa < head || Ipa - head >= NATIVE_RING_CHUNK) continue;
    inner = Ipa - head;
    if (((ULONGLONG)pages[(binding->Offset + chunk + inner) >> PAGE_SHIFT]
         << PAGE_SHIFT) != Ipa)
      continue;
    *AllocationOffset = chunk + inner;
    return TRUE;
  }
  return FALSE;
}

/* RC60 receipt helper, under the same lifetime contract as Page. It runs
 * only for a page the paging path already refused, so the bounded scan of
 * the immutable ring PFN array (32768 entries for 128 MiB) is off the
 * ordinary path. It decides nothing; Page remains the only authority. */
VOID AdmissionNativeStagingDescribe(PVOID Binding, ULONGLONG AllocationOffset,
    ULONGLONG Ipa, PULONGLONG ExpectedIpa, PULONGLONG BindingOffset,
    PULONGLONG BindingBytes, PULONGLONG RingOffset) {
  const NATIVE_BINDING *binding = (const NATIVE_BINDING *)Binding;
  const PFN_NUMBER *pages;
  ULONG i, count;
  if (ExpectedIpa == NULL || BindingOffset == NULL || BindingBytes == NULL ||
      RingOffset == NULL)
    return;
  *ExpectedIpa = *RingOffset = ADMISSION_NATIVE_PTE_NONE;
  *BindingOffset = *BindingBytes = 0ULL;
  if (binding == NULL || binding->Magic != NATIVE_BINDING_MAGIC) return;
  *BindingOffset = binding->Offset;
  *BindingBytes = binding->Bytes;
  pages = MmGetMdlPfnArray(binding->Ring->Mdl);
  if ((AllocationOffset & (PAGE_SIZE - 1u)) == 0ULL &&
      AllocationOffset < binding->Bytes)
    *ExpectedIpa = (ULONGLONG)pages[(binding->Offset + AllocationOffset) >>
                                    PAGE_SHIFT] << PAGE_SHIFT;
  if ((Ipa & (PAGE_SIZE - 1u)) != 0ULL) return;
  count = binding->Ring->Bytes >> PAGE_SHIFT;
  for (i = 0u; i < count; ++i)
    if (((ULONGLONG)pages[i] << PAGE_SHIFT) == Ipa) {
      *RingOffset = (ULONGLONG)i << PAGE_SHIFT;
      break;
    }
}

BOOLEAN AdmissionNativeStagingOwns(PVOID Binding,
    ADMISSION_CONTEXT *Adapter, PVOID GpuProcess) {
  const NATIVE_BINDING *binding = (const NATIVE_BINDING *)Binding;
  return binding != NULL && binding->Magic == NATIVE_BINDING_MAGIC &&
      binding->Ring->Adapter == Adapter && binding->Ring->GpuProcess == GpuProcess &&
      binding->Ring->Owner == PsGetCurrentProcess() &&
      InterlockedCompareExchange(&binding->Ring->Closing, 0, 0) == 0;
}

VOID AdmissionNativeStagingUnmapProcess(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess) {
  ULONG i;
  if (!NativeUsable()) return;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i)
    if (NativeRings[i] != NULL && NativeRings[i]->Adapter == Adapter &&
        NativeRings[i]->GpuProcess == GpuProcess)
      NativeUnmapLocked(NativeRings[i]);
  ExReleaseFastMutex(&NativeLock);
}

static BOOLEAN NativeIdleLocked(ADMISSION_CONTEXT *Adapter, PVOID GpuProcess) {
  ULONG i;
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *ring = NativeRings[i];
    if (ring != NULL && ring->Adapter == Adapter && ring->GpuProcess == GpuProcess &&
        (ring->Preparing || ring->Releasing || ring->UserVa != NULL || ring->Bindings != 0u))
      return FALSE;
  }
  return TRUE;
}

BOOLEAN AdmissionNativeStagingProcessIdle(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess) {
  BOOLEAN idle;
  LONG state = InterlockedCompareExchange(&NativeState, 0, 0);
  if (state == 4) return FALSE;
  if (state < 2) return TRUE;
  ExAcquireFastMutex(&NativeLock);
  idle = NativeIdleLocked(Adapter, GpuProcess);
  ExReleaseFastMutex(&NativeLock);
  return idle;
}

BOOLEAN AdmissionNativeStagingAdapterIdle(ADMISSION_CONTEXT *Adapter) {
  ULONG i;
  BOOLEAN idle = TRUE;
  LONG state = InterlockedCompareExchange(&NativeState, 0, 0);
  if (state == 4) return FALSE;
  if (state < 2) return TRUE;
  ExAcquireFastMutex(&NativeLock);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i)
    if (NativeRings[i] != NULL && NativeRings[i]->Adapter == Adapter) {
      idle = FALSE;
      break;
    }
  ExReleaseFastMutex(&NativeLock);
  return idle;
}

VOID AdmissionNativeStagingDestroyProcess(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess) {
  NATIVE_RING *release[NATIVE_RING_LIMIT];
  ULONG slots[NATIVE_RING_LIMIT];
  ULONG i, count = 0u;
  if (!NativeUsable()) return;
  ExAcquireFastMutex(&NativeLock);
  if (NativeIdleLocked(Adapter, GpuProcess)) {
    for (i = 0u; i < NATIVE_RING_LIMIT; ++i)
      if (NativeRings[i] != NULL && NativeRings[i]->Adapter == Adapter &&
          NativeRings[i]->GpuProcess == GpuProcess) {
        NativeRings[i]->Releasing = TRUE;
        slots[count] = i;
        release[count++] = NativeRings[i];
      }
  }
  ExReleaseFastMutex(&NativeLock);
  for (i = 0u; i < count; ++i) NativeReleaseRegistered(release[i], slots[i]);
  if (count != 0u) {
    ADMISSION_NATIVE_RING_STATE snapshot;
    ExAcquireFastMutex(&NativeLock);
    NativeReceipt.FinalReleased += count;
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_FINAL_RELEASE, 0u, count,
                         &snapshot);
    ExReleaseFastMutex(&NativeLock);
    NativePublish(Adapter, &snapshot);
  }
}

/* D2 (EXP3193): Portal 2's four rings stayed registered after its device
 * removal, so every later process in the boot mapped no arena. A ring is
 * freed only at the end of DestroyProcess; any earlier refusal there left it
 * registered for the rest of the boot. ClaimIdle takes the rings of a closing
 * process that are idle by the existing rule (no CPU view, no WDDM binding,
 * not preparing/releasing) so that the caller can release them before its
 * non-native refusals, once it has proven under its GPU lock that no
 * acknowledged or pending page-table entry of the process names one of their
 * pages (ClaimHolds). Zero bindings alone is not that proof: Unbind runs in
 * DestroyAllocation and touches no page table; only the caller's shadow
 * tables record whether a native leaf naming a ring page is still live. */
ULONG AdmissionNativeStagingClaimIdle(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ADMISSION_NATIVE_CLAIM *Claim) {
  ADMISSION_NATIVE_RING_STATE snapshot;
  ULONG i, j, chunks = 0u, reason = 0u, pid = 0u;
  if (Claim == NULL) return ADMISSION_NATIVE_KEEP_NO_MEMORY;
  RtlZeroMemory(Claim, sizeof(*Claim));
  if (Adapter == NULL || GpuProcess == NULL || !NativeUsable() ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return ADMISSION_NATIVE_KEEP_NOT_IDLE;
  ExAcquireFastMutex(&NativeLock);
  if (!NativeIdleLocked(Adapter, GpuProcess)) reason = ADMISSION_NATIVE_KEEP_NOT_IDLE;
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *ring = NativeRings[i];
    if (ring == NULL || ring->Adapter != Adapter || ring->GpuProcess != GpuProcess)
      continue;
    pid = ring->OsProcessId;
    if (reason != 0u) {
      ring->LastKeepReason = reason;
      continue;
    }
    ring->Releasing = TRUE;
    Claim->Rings[Claim->Count] = ring;
    Claim->Slots[Claim->Count++] = i;
    chunks += ring->Bytes / NATIVE_RING_CHUNK;
  }
  if (reason != 0u && pid != 0u) {
    NativeCount(&NativeReceipt.EarlyKept);
    NativeCount(&NativeReceipt.KeepReasons[reason]);
    NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_EARLY_KEEP, pid, reason, &snapshot);
  }
  ExReleaseFastMutex(&NativeLock);
  if (reason != 0u) {
    if (pid != 0u) NativePublish(Adapter, &snapshot);
    return reason;
  }
  if (Claim->Count == 0u) return 0u;
  Claim->Chunks = (PULONGLONG)ExAllocatePool2(POOL_FLAG_NON_PAGED,
      (SIZE_T)chunks * sizeof(ULONGLONG), ADMISSION_POOL_TAG);
  if (Claim->Chunks == NULL) {
    AdmissionNativeStagingClaimFinish(Adapter, Claim, ADMISSION_NATIVE_KEEP_NO_MEMORY);
    return ADMISSION_NATIVE_KEEP_NO_MEMORY;
  }
  /* Claimed rings cannot be freed or remapped until Finish: their MDLs are
   * immutable here, as for Page/Locate under a live binding. */
  for (i = 0u; i < Claim->Count; ++i) {
    const NATIVE_RING *ring = (const NATIVE_RING *)Claim->Rings[i];
    const PFN_NUMBER *pages = MmGetMdlPfnArray(ring->Mdl);
    for (j = 0u; j < ring->Bytes / PAGE_SIZE; j += NATIVE_RING_CHUNK / PAGE_SIZE)
      Claim->Chunks[Claim->ChunkCount++] = (ULONGLONG)pages[j] << PAGE_SHIFT;
  }
  /* Shell sort: MDL chunks are mostly ascending; no CRT in the KMD. */
  {
    ULONG gap, a, b;
    for (gap = Claim->ChunkCount / 2u; gap != 0u; gap /= 2u)
      for (a = gap; a < Claim->ChunkCount; ++a) {
        ULONGLONG value = Claim->Chunks[a];
        for (b = a; b >= gap && Claim->Chunks[b - gap] > value; b -= gap)
          Claim->Chunks[b] = Claim->Chunks[b - gap];
        Claim->Chunks[b] = value;
      }
  }
  return 0u;
}

/* No lock: may run under the caller's GPU lock (Claim is caller-owned). */
BOOLEAN AdmissionNativeStagingClaimHolds(const ADMISSION_NATIVE_CLAIM *Claim,
    ULONGLONG Ipa) {
  ULONG low = 0u, high;
  const ULONGLONG chunk = Ipa & ~((ULONGLONG)NATIVE_RING_CHUNK - 1ULL);
  if (Claim == NULL || Claim->Chunks == NULL || Ipa == 0ULL) return FALSE;
  high = Claim->ChunkCount;
  while (low < high) {
    const ULONG mid = low + (high - low) / 2u;
    if (Claim->Chunks[mid] == chunk) return TRUE;
    if (Claim->Chunks[mid] < chunk) low = mid + 1u; else high = mid;
  }
  return FALSE;
}

VOID AdmissionNativeStagingClaimFinish(ADMISSION_CONTEXT *Adapter,
    ADMISSION_NATIVE_CLAIM *Claim, ULONG KeepReason) {
  ADMISSION_NATIVE_RING_STATE snapshot;
  ULONG i, pid = 0u;
  if (Claim == NULL) return;
  if (Claim->Count != 0u)
    pid = ((const NATIVE_RING *)Claim->Rings[0])->OsProcessId;
  if (KeepReason == 0u) {
    for (i = 0u; i < Claim->Count; ++i)
      NativeReleaseRegistered((NATIVE_RING *)Claim->Rings[i], Claim->Slots[i]);
  }
  ExAcquireFastMutex(&NativeLock);
  if (KeepReason == 0u) {
    NativeReceipt.EarlyReleased += Claim->Count;
  } else {
    for (i = 0u; i < Claim->Count; ++i) {
      NATIVE_RING *ring = (NATIVE_RING *)Claim->Rings[i];
      NT_ASSERT(NativeRings[Claim->Slots[i]] == ring && ring->Releasing);
      ring->Releasing = FALSE;
      ring->LastKeepReason = KeepReason;
    }
    NativeCount(&NativeReceipt.EarlyKept);
    if (KeepReason < ADMISSION_NATIVE_KEEP_REASONS)
      NativeCount(&NativeReceipt.KeepReasons[KeepReason]);
  }
  if (Claim->Count != 0u)
    NativeSnapshotLocked(KeepReason == 0u ? ADMISSION_NATIVE_RING_EVENT_EARLY_RELEASE :
        ADMISSION_NATIVE_RING_EVENT_EARLY_KEEP, pid, KeepReason, &snapshot);
  ExReleaseFastMutex(&NativeLock);
  if (Claim->Chunks != NULL) ExFreePoolWithTag(Claim->Chunks, ADMISSION_POOL_TAG);
  if (Claim->Count != 0u) NativePublish(Adapter, &snapshot);
  RtlZeroMemory(Claim, sizeof(*Claim));
}

VOID AdmissionNativeStagingNoteDestroy(ADMISSION_CONTEXT *Adapter,
    PVOID GpuProcess, ULONG Result) {
  ADMISSION_NATIVE_RING_STATE snapshot;
  ULONG i, pid = 0u;
  if (Adapter == NULL || !NativeUsable()) return;
  ExAcquireFastMutex(&NativeLock);
  NativeCount(&NativeReceipt.DestroyCalls);
  if (Result < ADMISSION_NATIVE_DESTROY_RESULTS)
    NativeCount(&NativeReceipt.DestroyResults[Result]);
  for (i = 0u; i < NATIVE_RING_LIMIT; ++i) {
    NATIVE_RING *ring = NativeRings[i];
    if (ring == NULL || ring->Adapter != Adapter || ring->GpuProcess != GpuProcess)
      continue;
    if (ring->DestroyCalls != MAXULONG) ++ring->DestroyCalls;
    ring->LastDestroyResult = Result;
    pid = ring->OsProcessId;
  }
  NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_DESTROY, pid, Result, &snapshot);
  ExReleaseFastMutex(&NativeLock);
  NativePublish(Adapter, &snapshot);
}

VOID AdmissionNativeStagingNoteAllocationBusy(ADMISSION_CONTEXT *Adapter,
    PVOID Binding, ULONG Reason) {
  NATIVE_BINDING *binding = (NATIVE_BINDING *)Binding;
  ADMISSION_NATIVE_RING_STATE snapshot;
  if (Adapter == NULL || binding == NULL || !NativeUsable()) return;
  ExAcquireFastMutex(&NativeLock);
  if (binding->Magic == NATIVE_BINDING_MAGIC) {
    if (binding->Ring->BusyAllocations != MAXULONG) ++binding->Ring->BusyAllocations;
    NativeCount(Reason == ADMISSION_NATIVE_ALLOCATION_BUSY_SCANOUT ?
        &NativeReceipt.AllocationBusyScanout : &NativeReceipt.AllocationBusyOpen);
  }
  NativeSnapshotLocked(ADMISSION_NATIVE_RING_EVENT_ALLOCATION_BUSY,
      binding->Magic == NATIVE_BINDING_MAGIC ? binding->Ring->OsProcessId : 0u,
      Reason, &snapshot);
  ExReleaseFastMutex(&NativeLock);
  NativePublish(Adapter, &snapshot);
}
#endif
