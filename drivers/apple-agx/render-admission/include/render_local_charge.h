#ifndef APPLE_AGX_RENDER_LOCAL_CHARGE_H
#define APPLE_AGX_RENDER_LOCAL_CHARGE_H

/* D1 (EXP3282): a presentation allocation without the pool flag can live in
 * segment 2 only. VidMm keeps a running device's resident set whole; when one
 * page of it finds no place it marks the device in error, seconds after the
 * allocation that was too much had been created with success. The bytes each
 * process holds in this class are therefore counted, and the creation that
 * could never be resident with the others fails there with STATUS_NO_MEMORY.
 *
 * The limit leaves room for three displayed frames: DWM's flip chain, which no
 * process can evict (EXP3282: at the fatal reservation 297.5 MiB of 311 were
 * resident, 271.4 of them the game's, so 41.7 MiB that needed a place were
 * not its own; three frames are 46.9 MiB). It is a per-process limit: the sum
 * over processes may exceed the segment, VidMm then suspends devices in turn.
 *
 * The table fails open: a process beyond the last slot is not counted.
 * The caller serializes. Neutral types only, a host test compiles this. */

#define ADMISSION_LOCAL_CHARGE_SLOTS 64u
#define ADMISSION_LOCAL_CHARGE_REFUSED 0u
#define ADMISSION_LOCAL_CHARGE_UNCOUNTED (~0u)
#define ADMISSION_LOCAL_CHARGE_FRAMES 3u

typedef struct _ADMISSION_LOCAL_CHARGE_TABLE {
  struct {
    unsigned long long Bytes; /* 0: free slot */
    unsigned long long ProcessId;
  } Slots[ADMISSION_LOCAL_CHARGE_SLOTS];
  unsigned int Refusals;
} ADMISSION_LOCAL_CHARGE_TABLE;

/* A segment too small for this reasoning keeps its whole size as the limit. */
static __inline unsigned long long AdmissionLocalChargeLimit(
    unsigned long long SegmentBytes, unsigned long long FrameBytes) {
  const unsigned long long frames =
      ADMISSION_LOCAL_CHARGE_FRAMES * FrameBytes;
  return SegmentBytes > 2ull * frames ? SegmentBytes - frames : SegmentBytes;
}

/* Returns the slot + 1 to hand to the release, UNCOUNTED, or REFUSED. */
static __inline unsigned int AdmissionLocalChargeAdd(
    ADMISSION_LOCAL_CHARGE_TABLE *Table, unsigned long long ProcessId,
    unsigned long long Bytes, unsigned long long Limit) {
  unsigned int i, slot = ADMISSION_LOCAL_CHARGE_SLOTS;
  unsigned long long held = 0ull;
  if (Bytes == 0ull) return ADMISSION_LOCAL_CHARGE_UNCOUNTED;
  for (i = 0u; i < ADMISSION_LOCAL_CHARGE_SLOTS; ++i) {
    if (Table->Slots[i].Bytes == 0ull) {
      if (slot == ADMISSION_LOCAL_CHARGE_SLOTS) slot = i;
    } else if (Table->Slots[i].ProcessId == ProcessId) {
      slot = i;
      held = Table->Slots[i].Bytes;
      break;
    }
  }
  if (Bytes > Limit || held > Limit - Bytes) {
    if (Table->Refusals != ~0u) ++Table->Refusals;
    return ADMISSION_LOCAL_CHARGE_REFUSED;
  }
  if (slot == ADMISSION_LOCAL_CHARGE_SLOTS)
    return ADMISSION_LOCAL_CHARGE_UNCOUNTED;
  Table->Slots[slot].ProcessId = ProcessId;
  Table->Slots[slot].Bytes = held + Bytes;
  return slot + 1u;
}

static __inline void AdmissionLocalChargeRelease(
    ADMISSION_LOCAL_CHARGE_TABLE *Table, unsigned int Slot,
    unsigned long long Bytes) {
  if (Slot == 0u || Slot > ADMISSION_LOCAL_CHARGE_SLOTS) return;
  Table->Slots[Slot - 1u].Bytes =
      Table->Slots[Slot - 1u].Bytes > Bytes
          ? Table->Slots[Slot - 1u].Bytes - Bytes : 0ull;
}

#endif /* APPLE_AGX_RENDER_LOCAL_CHARGE_H */
