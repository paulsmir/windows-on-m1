#ifndef UMD_MEMORY_IDLE_H
#define UMD_MEMORY_IDLE_H

/* measure-memory-idle (diagnostic, class D; OOM note U1: how much of a
 * D3D12 application's GPU footprint is idle). Opt-in per process: only
 * APPLE_AGX_D3D12_MEMORY_IDLE=1 (exactly) set before the application starts
 * turns it on for its D3D12 devices; otherwise nothing is stamped, no clock
 * is read and no row is written. While on, the submission path stamps every
 * slot a queued submission holds with a millisecond clock (LastUseMs, next
 * to LastUseFence) and writes at most one row per window per device, from
 * the submission path (an idle device writes none).
 *
 * Row layout, 16 words; bytes are logical canonical spans (Active slots with
 * a kernel allocation, as in measure-memory-refusal), not physical pages:
 *  [0]      layout version (ADMISSION_UMD_MEMORY_IDLE_VERSION)
 *  [1]      live slots
 *  [2,3]    live bytes (low, high)
 *  [4,5]    resident bytes (Resident or KmtResidencyHeld)
 *  [6,7]    bytes referenced within the window: held by a submission now
 *           (SubmissionHolds or CopyHeld) or last referenced < window ago
 *  [8,9]    bytes idle >= 1 s (not held, last referenced >= 1 s ago)
 *  [10,11]  bytes idle >= window (10 s; not held, last referenced >= 10 s ago)
 *  [12,13]  bytes never referenced by a submission since the device started
 *  [14]     row sequence of this device (1, 2, ...)
 *  [15]     window in milliseconds
 * [6,7] + [10,11] + [12,13] == [2,3]; [8,9] overlaps [6,7] and [10,11]. */

#define ADMISSION_UMD_MEMORY_IDLE_VERSION 1u
#define ADMISSION_UMD_MEMORY_IDLE_WINDOW_MS 10000ull
#define ADMISSION_UMD_MEMORY_IDLE_SHORT_MS 1000ull
#define ADMISSION_UMD_MEMORY_IDLE_WORDS 16u

enum {
  AdmissionUmdIdleLive = 0,
  AdmissionUmdIdleResident,
  AdmissionUmdIdleReferenced,
  AdmissionUmdIdleShort,
  AdmissionUmdIdleLong,
  AdmissionUmdIdleNever,
  AdmissionUmdIdleTotals
};

typedef struct _ADMISSION_UMD_MEMORY_IDLE_SLOT {
  int Live, Resident, Held;
  unsigned long long Bytes, LastUseMs; /* 0: never referenced */
} ADMISSION_UMD_MEMORY_IDLE_SLOT;

typedef struct _ADMISSION_UMD_MEMORY_IDLE_STATE {
  unsigned long long StartMs, LastRowMs;
  unsigned Rows;
} ADMISSION_UMD_MEMORY_IDLE_STATE;

/* Whether a row is due at Now (ms, nonzero). The first call only starts the
 * clock; then one row per Window. Window 0 (off) is never due. */
static inline int AdmissionUmdMemoryIdleDue(ADMISSION_UMD_MEMORY_IDLE_STATE *State,
                                            unsigned long long Window,
                                            unsigned long long Now) {
  unsigned long long since;
  if (State == 0 || Window == 0u || Now == 0u) return 0;
  if (State->StartMs == 0u) {
    State->StartMs = Now;
    State->LastRowMs = Now;
    return 0;
  }
  if (Now < State->LastRowMs) return 0;
  since = Now - State->LastRowMs;
  if (since < Window) return 0;
  State->LastRowMs = Now;
  ++State->Rows;
  return 1;
}

static inline void AdmissionUmdMemoryIdleCount(
    unsigned long long Totals[AdmissionUmdIdleTotals], unsigned *Slots,
    const ADMISSION_UMD_MEMORY_IDLE_SLOT *Slot, unsigned long long Now,
    unsigned long long Window) {
  unsigned long long age;
  if (!Slot->Live) return;
  ++*Slots;
  Totals[AdmissionUmdIdleLive] += Slot->Bytes;
  if (Slot->Resident) Totals[AdmissionUmdIdleResident] += Slot->Bytes;
  if (Slot->Held) {
    Totals[AdmissionUmdIdleReferenced] += Slot->Bytes;
    return;
  }
  if (Slot->LastUseMs == 0u) {
    Totals[AdmissionUmdIdleNever] += Slot->Bytes;
    return;
  }
  age = Now > Slot->LastUseMs ? Now - Slot->LastUseMs : 0u;
  if (age >= ADMISSION_UMD_MEMORY_IDLE_SHORT_MS)
    Totals[AdmissionUmdIdleShort] += Slot->Bytes;
  if (age >= Window)
    Totals[AdmissionUmdIdleLong] += Slot->Bytes;
  else
    Totals[AdmissionUmdIdleReferenced] += Slot->Bytes;
}

static inline void AdmissionUmdMemoryIdleRow(
    unsigned Row[ADMISSION_UMD_MEMORY_IDLE_WORDS],
    const unsigned long long Totals[AdmissionUmdIdleTotals], unsigned Slots,
    unsigned Sequence, unsigned long long Window) {
  static const unsigned order[5] = {AdmissionUmdIdleLive,
      AdmissionUmdIdleResident, AdmissionUmdIdleReferenced,
      AdmissionUmdIdleShort, AdmissionUmdIdleLong};
  unsigned i;
  Row[0] = ADMISSION_UMD_MEMORY_IDLE_VERSION;
  Row[1] = Slots;
  for (i = 0u; i < 5u; ++i) {
    Row[2u + i * 2u] = (unsigned)Totals[order[i]];
    Row[3u + i * 2u] = (unsigned)(Totals[order[i]] >> 32);
  }
  Row[12] = (unsigned)Totals[AdmissionUmdIdleNever];
  Row[13] = (unsigned)(Totals[AdmissionUmdIdleNever] >> 32);
  Row[14] = Sequence;
  Row[15] = (unsigned)Window;
}

#endif
