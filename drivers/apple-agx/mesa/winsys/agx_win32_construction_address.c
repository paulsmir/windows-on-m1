#include "agx_win32_construction_address.h"
#include <stdlib.h>
#include <string.h>

#define ALIGN16K(x) (((x) + 0x3fffULL) & ~0x3fffULL)
#define FIRST_CAPACITY 1024u

/* Open addressing with linear probing by token; Capacity is a power of two
 * and at most half full. Token 0 is an empty place. */
static unsigned home(const AGX_WIN32_CONSTRUCTION_SPACE *s, APPLE_AGX_U64 token) {
  return (unsigned)((token * 0x9E3779B97F4A7C15ULL) >> 32) & (s->Capacity - 1u);
}
static AGX_WIN32_CONSTRUCTION_OBJECT *place(const AGX_WIN32_CONSTRUCTION_SPACE *s,
                                            APPLE_AGX_U64 token) {
  unsigned i = home(s, token);
  while (s->Objects[i].Token && s->Objects[i].Token != token)
    i = (i + 1u) & (s->Capacity - 1u);
  return &s->Objects[i];
}
static AGX_WIN32_CONSTRUCTION_OBJECT *find(const AGX_WIN32_CONSTRUCTION_SPACE *s,
                                           APPLE_AGX_U64 token) {
  AGX_WIN32_CONSTRUCTION_OBJECT *o = s->Objects ? place(s, token) : NULL;
  return o && o->Token ? o : NULL;
}
static int grow(AGX_WIN32_CONSTRUCTION_SPACE *s) {
  AGX_WIN32_CONSTRUCTION_SPACE old = *s;
  unsigned i;
  if (s->Objects && (s->Count + 1ULL) * 2ULL <= s->Capacity) return 1;
  s->Capacity = old.Capacity ? old.Capacity * 2u : FIRST_CAPACITY;
  s->Objects = s->Capacity ? (AGX_WIN32_CONSTRUCTION_OBJECT *)calloc(s->Capacity, sizeof(*s->Objects)) : NULL;
  if (!s->Objects) { *s = old; return 0; }
  for (i = 0; i < old.Capacity; ++i)
    if (old.Objects[i].Token) *place(s, old.Objects[i].Token) = old.Objects[i];
  free(old.Objects);
  return 1;
}

AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionInitialize(
    AGX_WIN32_CONSTRUCTION_SPACE *s, APPLE_AGX_U64 base, APPLE_AGX_U32 gen) {
  if (!s || !base || (base & 0x3fffULL) || !gen) return AgxWin32ConstructionArgument;
  memset(s, 0, sizeof(*s)); s->Base=base; s->Next=base; s->Generation=gen;
  return AgxWin32ConstructionSuccess;
}
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionReserve(
    AGX_WIN32_CONSTRUCTION_SPACE *s, APPLE_AGX_U64 token, APPLE_AGX_U64 serial,
    APPLE_AGX_U64 bytes, APPLE_AGX_U64 *address) {
  AGX_WIN32_CONSTRUCTION_OBJECT *o;
  APPLE_AGX_U64 size;
  if (address) *address = 0;
  if (!s || !address || !token || !serial || !bytes || !s->Generation) return AgxWin32ConstructionArgument;
  size = ALIGN16K(bytes);
  if (size < bytes || s->Next > ~0ULL - size) return AgxWin32ConstructionRange;
  o = find(s, token);
  if (o) return o->Serial == serial ? AgxWin32ConstructionState : AgxWin32ConstructionStale;
  if (!grow(s)) return AgxWin32ConstructionCapacity;
  o = place(s, token);
  o->Token = token; o->Serial = serial; o->Address = s->Next; o->Bytes = bytes;
  o->Generation = s->Generation;
  ++s->Count;
  *address = s->Next;
  s->Next += size;
  return AgxWin32ConstructionSuccess;
}
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionResolve(
    const AGX_WIN32_CONSTRUCTION_SPACE *s, APPLE_AGX_U64 token, APPLE_AGX_U64 serial,
    APPLE_AGX_U64 off, APPLE_AGX_U64 bytes, APPLE_AGX_U64 *address) {
  const AGX_WIN32_CONSTRUCTION_OBJECT *o;
  if (address) *address = 0;
  if (!s || !address || !token || !serial || !bytes) return AgxWin32ConstructionArgument;
  o = find(s, token);
  if (!o || o->Serial != serial || o->Generation != s->Generation) return AgxWin32ConstructionStale;
  if (off > o->Bytes || bytes > o->Bytes - off) return AgxWin32ConstructionRange;
  *address = o->Address + off;
  return AgxWin32ConstructionSuccess;
}
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionRelease(
    AGX_WIN32_CONSTRUCTION_SPACE *s, APPLE_AGX_U64 token, APPLE_AGX_U64 serial) {
  AGX_WIN32_CONSTRUCTION_OBJECT *o;
  unsigned hole, i, mask;
  if (!s || !token || !serial) return AgxWin32ConstructionArgument;
  o = find(s, token);
  if (!o || o->Serial != serial) return AgxWin32ConstructionStale;
  if (!--s->Count) { /* the last one gives the memory back: no close call */
    free(s->Objects);
    s->Objects = NULL;
    s->Capacity = 0;
    return AgxWin32ConstructionSuccess;
  }
  /* Close the hole: move back each later object whose probe crosses it. */
  mask = s->Capacity - 1u;
  hole = (unsigned)(o - s->Objects);
  for (i = (hole + 1u) & mask; s->Objects[i].Token; i = (i + 1u) & mask)
    if (((i - home(s, s->Objects[i].Token)) & mask) >= ((i - hole) & mask)) {
      s->Objects[hole] = s->Objects[i];
      hole = i;
    }
  memset(&s->Objects[hole], 0, sizeof(s->Objects[hole]));
  return AgxWin32ConstructionSuccess;
}
