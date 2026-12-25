#ifndef APPLE_AGX_RENDER_LOCAL_CHARGE_H
#define APPLE_AGX_RENDER_LOCAL_CHARGE_H

/* D1 (EXP3282): a presentation allocation outside the pool lives in segment 2
 * only. VidMm accepts every creation and marks a device in error seconds
 * later, when a page of its resident set finds no place.
 *
 * Created bytes are not resident bytes: user mode trims idle surfaces
 * (umd_gpuva_windows.c, AdmissionUmdTrimChoose) and an application evicts its
 * own, so a process may rightly create more than the segment holds. These
 * bytes are therefore only recorded. Refused, with STATUS_NO_MEMORY, is one
 * case: the scan-out primaries of a single process alone exceed the whole
 * segment (at 311 MiB the 20th full-screen buffer of 2560x1600).
 *
 * The table fails open: a process beyond the last slot is not counted.
 * The caller serializes. Neutral types only, a host test compiles this. */

#define ADMISSION_LOCAL_CHARGE_SLOTS 64u
#define ADMISSION_LOCAL_CHARGE_REFUSED 0u
#define ADMISSION_LOCAL_CHARGE_UNCOUNTED (~0u)

typedef struct _ADMISSION_LOCAL_CHARGE_TABLE {
  struct {
    unsigned long long Bytes; /* 0: free slot */
    unsigned long long PrimaryBytes; /* of these, scan-out primaries */
    unsigned long long ProcessId;
  } Slots[ADMISSION_LOCAL_CHARGE_SLOTS];
  /* Receipt: the highest totals one process reached, and which process. */
  unsigned long long HighBytes, HighProcess;
  unsigned long long HighPrimaryBytes, HighPrimaryProcess;
  unsigned long long PoolBytes, FallbackBytes; /* render targets asked for the pool */
  unsigned int Refusals, Uncounted, PoolCount, FallbackCount;
} ADMISSION_LOCAL_CHARGE_TABLE;

/* Returns the slot + 1 to hand to the release, UNCOUNTED, or REFUSED.
 * Limit 0 refuses nothing. */
static __inline unsigned int AdmissionLocalChargeAdd(
    ADMISSION_LOCAL_CHARGE_TABLE *Table, unsigned long long ProcessId,
    unsigned long long Bytes, int Primary, unsigned long long Limit) {
  unsigned int i, slot = ADMISSION_LOCAL_CHARGE_SLOTS;
  unsigned long long held = 0ull;
  if (Bytes == 0ull) return ADMISSION_LOCAL_CHARGE_UNCOUNTED;
  for (i = 0u; i < ADMISSION_LOCAL_CHARGE_SLOTS; ++i) {
    if (Table->Slots[i].Bytes == 0ull) {
      if (slot == ADMISSION_LOCAL_CHARGE_SLOTS) slot = i;
    } else if (Table->Slots[i].ProcessId == ProcessId) {
      slot = i;
      held = Table->Slots[i].PrimaryBytes;
      break;
    }
  }
  if (Primary && Limit != 0ull && (Bytes > Limit || held > Limit - Bytes)) {
    ++Table->Refusals;
    return ADMISSION_LOCAL_CHARGE_REFUSED;
  }
  if (slot == ADMISSION_LOCAL_CHARGE_SLOTS) {
    ++Table->Uncounted;
    return ADMISSION_LOCAL_CHARGE_UNCOUNTED;
  }
  if (Table->Slots[slot].Bytes == 0ull) {
    Table->Slots[slot].ProcessId = ProcessId;
    Table->Slots[slot].PrimaryBytes = 0ull;
  }
  Table->Slots[slot].Bytes += Bytes;
  if (Primary) Table->Slots[slot].PrimaryBytes += Bytes;
  if (Table->Slots[slot].Bytes > Table->HighBytes) {
    Table->HighBytes = Table->Slots[slot].Bytes;
    Table->HighProcess = ProcessId;
  }
  if (Table->Slots[slot].PrimaryBytes > Table->HighPrimaryBytes) {
    Table->HighPrimaryBytes = Table->Slots[slot].PrimaryBytes;
    Table->HighPrimaryProcess = ProcessId;
  }
  return slot + 1u;
}

static __inline void AdmissionLocalChargeRelease(
    ADMISSION_LOCAL_CHARGE_TABLE *Table, unsigned int Slot,
    unsigned long long Bytes, int Primary) {
  unsigned long long *bytes, *primary;
  if (Slot == 0u || Slot > ADMISSION_LOCAL_CHARGE_SLOTS) return;
  bytes = &Table->Slots[Slot - 1u].Bytes;
  primary = &Table->Slots[Slot - 1u].PrimaryBytes;
  *bytes = *bytes > Bytes ? *bytes - Bytes : 0ull;
  if (Primary) *primary = *primary > Bytes ? *primary - Bytes : 0ull;
}

/* A render target that asked for the pool: placed there, or in segment 2
 * because the pool had no memory for it. */
static __inline void AdmissionLocalChargePool(
    ADMISSION_LOCAL_CHARGE_TABLE *Table, unsigned long long Bytes,
    int Placed) {
  if (Placed) {
    ++Table->PoolCount;
    Table->PoolBytes += Bytes;
  } else {
    ++Table->FallbackCount;
    Table->FallbackBytes += Bytes;
  }
}

#endif /* APPLE_AGX_RENDER_LOCAL_CHARGE_H */
