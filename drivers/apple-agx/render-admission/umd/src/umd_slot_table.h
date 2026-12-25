#ifndef APPLE_AGX_UMD_SLOT_TABLE_H
#define APPLE_AGX_UMD_SLOT_TABLE_H

/* The device's buffer slots (ADMISSION_UMD_SCREEN_BUFFER), one per live BO.
 *
 * EXP3286 (o3311): the table was an array of 4096. A game with 4096 live
 * buffers got no more: the buffer, the batch and then the device failed.
 *
 * - The table grows in chunks. A slot never moves: a pointer or an index
 *   stays good while the slot is active, also for a reader without the lock.
 *   Memory ends the growth; the directory (4M slots of at least 64 KiB each,
 *   256 GiB) is above every machine.
 * - Take, release, find by token and find by native BO do not depend on the
 *   number of slots: a free list and two chained hash tables whose links are
 *   in the slots. When a larger hash table cannot be allocated the chains
 *   get longer; nothing fails.
 * - Held lists the slots of the submission being built (CopyHeld), so a
 *   submission costs its own buffers and not all buffers of the device.
 *
 * Every change is made under ScreenBufferLock, exclusive. The including file
 * defines the slot type with Token, NativeBo, Active, NextFree, NextByToken
 * and NextByNative (links are index + 1, 0 ends) and the device with
 * ADMISSION_UMD_SLOT_TABLE ScreenBuffers. */

#define ADMISSION_UMD_SLOT_CHUNK 1024u
#define ADMISSION_UMD_SLOT_CHUNKS 4096u
#define ADMISSION_UMD_SLOT_BUCKETS 1024u /* first size, in the device */

typedef struct _ADMISSION_UMD_SLOT_LIST {
  UINT *Items;
  UINT Count, Capacity;
} ADMISSION_UMD_SLOT_LIST;

typedef struct _ADMISSION_UMD_SLOT_INDEX {
  UINT First[ADMISSION_UMD_SLOT_BUCKETS];
  UINT *Grown; /* NULL: First */
  UINT Mask;   /* 0: First */
} ADMISSION_UMD_SLOT_INDEX;

typedef struct _ADMISSION_UMD_SLOT_TABLE {
  ADMISSION_UMD_SCREEN_BUFFER *Chunk[ADMISSION_UMD_SLOT_CHUNKS];
  volatile LONG Count; /* slots ever used; every active slot is below */
  UINT Free;           /* index + 1 of a released slot */
  UINT Live;
  UINT Created; /* slots ever taken; Created - Live were released */
  ADMISSION_UMD_SLOT_INDEX ByToken, ByNative;
  ADMISSION_UMD_SLOT_LIST Held, RingPending;
#ifdef __cplusplus
  ADMISSION_UMD_SCREEN_BUFFER &operator[](UINT Index) const {
    return Chunk[Index / ADMISSION_UMD_SLOT_CHUNK][Index % ADMISSION_UMD_SLOT_CHUNK];
  }
#endif
} ADMISSION_UMD_SLOT_TABLE;

#define ADMISSION_UMD_SLOT_AT(Table, Index) \
  (&(Table)->Chunk[(Index) / ADMISSION_UMD_SLOT_CHUNK][(Index) % ADMISSION_UMD_SLOT_CHUNK])

/* For a loop over all slots. Acquire: the chunk of every counted slot is
 * visible, also to a reader without the lock. */
static __inline UINT AdmissionUmdSlotCount(const ADMISSION_UMD_SLOT_TABLE *Table) {
  return (UINT)ReadAcquire(&Table->Count);
}

static __inline UINT AdmissionUmdSlotHash(APPLE_AGX_U64 Key) {
  return (UINT)((Key * 0x9E3779B97F4A7C15ULL) >> 32);
}

static __inline UINT *AdmissionUmdSlotBucket(const ADMISSION_UMD_SLOT_INDEX *Index,
                                             APPLE_AGX_U64 Key) {
  UINT *buckets = Index->Grown ? Index->Grown : (UINT *)Index->First;
  const UINT mask = Index->Grown ? Index->Mask : ADMISSION_UMD_SLOT_BUCKETS - 1u;
  return &buckets[AdmissionUmdSlotHash(Key) & mask];
}

static __inline ADMISSION_UMD_SCREEN_BUFFER *AdmissionUmdSlotFind(
    const ADMISSION_UMD_SLOT_TABLE *Table, APPLE_AGX_U64 Token) {
  UINT at = Token ? *AdmissionUmdSlotBucket(&Table->ByToken, Token) : 0u;
  while (at) {
    ADMISSION_UMD_SCREEN_BUFFER *slot = ADMISSION_UMD_SLOT_AT(Table, at - 1u);
    if (slot->Token == Token) return slot;
    at = slot->NextByToken;
  }
  return NULL;
}

static __inline ADMISSION_UMD_SCREEN_BUFFER *AdmissionUmdSlotFindNative(
    const ADMISSION_UMD_SLOT_TABLE *Table, const void *NativeBo) {
  UINT at = NativeBo ? *AdmissionUmdSlotBucket(&Table->ByNative, (ULONG_PTR)NativeBo) : 0u;
  while (at) {
    ADMISSION_UMD_SCREEN_BUFFER *slot = ADMISSION_UMD_SLOT_AT(Table, at - 1u);
    if (slot->NativeBo == NativeBo) return slot;
    at = slot->NextByNative;
  }
  return NULL;
}

/* A free slot, not yet taken, or NULL without memory. The caller may still
 * refuse and leave it. */
static __inline ADMISSION_UMD_SCREEN_BUFFER *AdmissionUmdSlotPeek(
    ADMISSION_UMD_SLOT_TABLE *Table) {
  if (Table->Free) return ADMISSION_UMD_SLOT_AT(Table, Table->Free - 1u);
  const UINT index = (UINT)Table->Count, chunk = index / ADMISSION_UMD_SLOT_CHUNK;
  if (chunk >= ADMISSION_UMD_SLOT_CHUNKS) return NULL;
  if (!Table->Chunk[chunk])
    Table->Chunk[chunk] = (ADMISSION_UMD_SCREEN_BUFFER *)HeapAlloc(GetProcessHeap(),
        HEAP_ZERO_MEMORY, ADMISSION_UMD_SLOT_CHUNK * sizeof(ADMISSION_UMD_SCREEN_BUFFER));
  return Table->Chunk[chunk] ? ADMISSION_UMD_SLOT_AT(Table, index) : NULL;
}

/* Twice as many buckets as live slots; one step per doubling. */
static __inline void AdmissionUmdSlotIndexGrow(ADMISSION_UMD_SLOT_TABLE *Table) {
  const UINT old = Table->ByToken.Grown ? Table->ByToken.Mask + 1u : ADMISSION_UMD_SLOT_BUCKETS;
  if (Table->Live < old) return;
  const UINT size = old * 2u;
  UINT *fresh = (UINT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                  (SIZE_T)size * 2u * sizeof(UINT));
  if (!fresh) return;
  if (Table->ByToken.Grown) (void)HeapFree(GetProcessHeap(), 0, Table->ByToken.Grown);
  Table->ByToken.Grown = fresh; /* one block for both */
  Table->ByNative.Grown = fresh + size;
  Table->ByToken.Mask = Table->ByNative.Mask = size - 1u;
  for (UINT i = 0u; i < (UINT)Table->Count; ++i) {
    ADMISSION_UMD_SCREEN_BUFFER *slot = ADMISSION_UMD_SLOT_AT(Table, i);
    if (!slot->Active) continue;
    UINT *head = AdmissionUmdSlotBucket(&Table->ByToken, slot->Token);
    slot->NextByToken = *head;
    *head = i + 1u;
    if (!slot->NativeBo) continue;
    head = AdmissionUmdSlotBucket(&Table->ByNative, (ULONG_PTR)slot->NativeBo);
    slot->NextByNative = *head;
    *head = i + 1u;
  }
}

/* Slot is what Peek returned under this same lock. It becomes active, clear
 * but for its token. Token is new and not 0. */
static __inline void AdmissionUmdSlotTake(ADMISSION_UMD_SLOT_TABLE *Table,
    ADMISSION_UMD_SCREEN_BUFFER *Slot, APPLE_AGX_U64 Token) {
  const BOOL reused = Table->Free != 0u;
  const UINT at = reused ? Table->Free : (UINT)Table->Count + 1u;
  if (reused) Table->Free = Slot->NextFree;
  AdmissionUmdSlotIndexGrow(Table);
  ZeroMemory(Slot, sizeof(*Slot));
  Slot->Token = Token;
  Slot->Active = TRUE;
  UINT *head = AdmissionUmdSlotBucket(&Table->ByToken, Token);
  Slot->NextByToken = *head;
  *head = at;
  ++Table->Live;
  ++Table->Created;
  if (!reused) WriteRelease(&Table->Count, (LONG)at);
}

/* The slot's index, from the chain of its token. */
static __inline UINT AdmissionUmdSlotIndexOf(const ADMISSION_UMD_SLOT_TABLE *Table,
                                             const ADMISSION_UMD_SCREEN_BUFFER *Slot) {
  UINT at = *AdmissionUmdSlotBucket(&Table->ByToken, Slot->Token);
  while (ADMISSION_UMD_SLOT_AT(Table, at - 1u) != Slot)
    at = ADMISSION_UMD_SLOT_AT(Table, at - 1u)->NextByToken;
  return at - 1u;
}

static __inline void AdmissionUmdSlotSetNative(ADMISSION_UMD_SLOT_TABLE *Table,
    ADMISSION_UMD_SCREEN_BUFFER *Slot, const void *NativeBo) {
  if (Slot->NativeBo) {
    UINT *link = AdmissionUmdSlotBucket(&Table->ByNative, (ULONG_PTR)Slot->NativeBo);
    while (ADMISSION_UMD_SLOT_AT(Table, *link - 1u) != Slot)
      link = &ADMISSION_UMD_SLOT_AT(Table, *link - 1u)->NextByNative;
    *link = Slot->NextByNative;
    Slot->NextByNative = 0u;
  }
  Slot->NativeBo = NativeBo;
  if (NativeBo) {
    UINT *head = AdmissionUmdSlotBucket(&Table->ByNative, (ULONG_PTR)NativeBo);
    Slot->NextByNative = *head;
    *head = AdmissionUmdSlotIndexOf(Table, Slot) + 1u;
  }
}

static __inline void AdmissionUmdSlotRelease(ADMISSION_UMD_SLOT_TABLE *Table,
                                             ADMISSION_UMD_SCREEN_BUFFER *Slot) {
  AdmissionUmdSlotSetNative(Table, Slot, NULL);
  UINT *link = AdmissionUmdSlotBucket(&Table->ByToken, Slot->Token);
  while (ADMISSION_UMD_SLOT_AT(Table, *link - 1u) != Slot)
    link = &ADMISSION_UMD_SLOT_AT(Table, *link - 1u)->NextByToken;
  const UINT at = *link;
  *link = Slot->NextByToken;
  ZeroMemory(Slot, sizeof(*Slot));
  Slot->NextFree = Table->Free;
  Table->Free = at;
  --Table->Live;
}

/* Room for Count items in all; the items stay. FALSE without memory. */
static __inline BOOL AdmissionUmdSlotListReserve(ADMISSION_UMD_SLOT_LIST *List, UINT Count) {
  if (Count <= List->Capacity) return TRUE;
  UINT capacity = List->Capacity ? List->Capacity : 256u;
  while (capacity < Count) capacity *= 2u;
  UINT *items = (UINT *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)capacity * sizeof(UINT));
  if (!items) return FALSE;
  if (List->Count) CopyMemory(items, List->Items, (SIZE_T)List->Count * sizeof(UINT));
  if (List->Items) (void)HeapFree(GetProcessHeap(), 0, List->Items);
  List->Items = items;
  List->Capacity = capacity;
  return TRUE;
}

/* No slot is active. The table is empty again and usable. */
static __inline void AdmissionUmdSlotTableFree(ADMISSION_UMD_SLOT_TABLE *Table) {
  for (UINT i = 0u; i < ADMISSION_UMD_SLOT_CHUNKS && Table->Chunk[i]; ++i)
    (void)HeapFree(GetProcessHeap(), 0, Table->Chunk[i]);
  if (Table->ByToken.Grown) (void)HeapFree(GetProcessHeap(), 0, Table->ByToken.Grown);
  if (Table->Held.Items) (void)HeapFree(GetProcessHeap(), 0, Table->Held.Items);
  if (Table->RingPending.Items) (void)HeapFree(GetProcessHeap(), 0, Table->RingPending.Items);
  ZeroMemory(Table, sizeof(*Table));
}

#endif
