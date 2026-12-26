#ifndef AGX_D3D12_LIVE_HEAPS_H
#define AGX_D3D12_LIVE_HEAPS_H

#include <stdlib.h>
#include <string.h>

/* Which heap objects exist, by address. A shader-visible heap that shaders
 * index directly (SM 6.6) or through large tables may keep descriptors of
 * destroyed resources: D3D12 forbids only their use by a shader. The replay
 * walks such heaps for residency, so it must tell a descriptor whose object
 * is gone (its memory freed, or reused by another object) without reading
 * that object: every object gets a serial never given twice, a descriptor
 * records it, and the walk compares. Open addressing with linear probing;
 * no locking (the caller's). Plain C: also host-tested. */
typedef struct AGX_D3D12_LIVE_ENTRY {
  const void *Object; /* NULL: free */
  unsigned Serial;
} AGX_D3D12_LIVE_ENTRY;
typedef struct AGX_D3D12_LIVE_HEAPS {
  AGX_D3D12_LIVE_ENTRY *Entry;
  unsigned Capacity; /* 0 or a power of two */
  unsigned Count;
  unsigned Next; /* the last serial given */
} AGX_D3D12_LIVE_HEAPS;

static inline unsigned AgxD3d12LiveSlot(const AGX_D3D12_LIVE_HEAPS *live, const void *object) {
  unsigned long long key = (unsigned long long)(size_t)object;
  key = (key >> 4) * 0x9e3779b97f4a7c15ull;
  return (unsigned)(key >> 32) & (live->Capacity - 1u);
}
/* The object's serial, 0 when it is not alive */
static inline unsigned AgxD3d12LiveSerial(const AGX_D3D12_LIVE_HEAPS *live, const void *object) {
  unsigned i;
  if (!live->Capacity || !object) return 0;
  for (i = AgxD3d12LiveSlot(live, object); live->Entry[i].Object; i = (i + 1u) & (live->Capacity - 1u))
    if (live->Entry[i].Object == object) return live->Entry[i].Serial;
  return 0;
}
/* The object's serial, a new one when it was not alive; 0: no memory */
static inline unsigned AgxD3d12LiveAdd(AGX_D3D12_LIVE_HEAPS *live, const void *object) {
  unsigned i, serial = AgxD3d12LiveSerial(live, object);
  if (serial || !object) return serial;
  if ((live->Count + 1u) * 2u > live->Capacity) {
    AGX_D3D12_LIVE_HEAPS grown = *live;
    grown.Capacity = live->Capacity ? live->Capacity * 2u : 256u;
    grown.Entry = (AGX_D3D12_LIVE_ENTRY *)calloc(grown.Capacity, sizeof(*grown.Entry));
    if (!grown.Entry) return 0;
    for (i = 0; i < live->Capacity; ++i) {
      unsigned to;
      if (!live->Entry[i].Object) continue;
      for (to = AgxD3d12LiveSlot(&grown, live->Entry[i].Object); grown.Entry[to].Object;)
        to = (to + 1u) & (grown.Capacity - 1u);
      grown.Entry[to] = live->Entry[i];
    }
    free(live->Entry);
    *live = grown;
  }
  for (i = AgxD3d12LiveSlot(live, object); live->Entry[i].Object;) i = (i + 1u) & (live->Capacity - 1u);
  if (!++live->Next) ++live->Next;
  live->Entry[i].Object = object;
  live->Entry[i].Serial = live->Next;
  ++live->Count;
  return live->Next;
}
/* 1 when the object was alive */
static inline int AgxD3d12LiveRemove(AGX_D3D12_LIVE_HEAPS *live, const void *object) {
  unsigned hole, i;
  if (!AgxD3d12LiveSerial(live, object)) return 0;
  for (hole = AgxD3d12LiveSlot(live, object); live->Entry[hole].Object != object;)
    hole = (hole + 1u) & (live->Capacity - 1u);
  live->Entry[hole].Object = NULL;
  --live->Count;
  /* close the probe run: move back what the hole would hide */
  for (i = (hole + 1u) & (live->Capacity - 1u); live->Entry[i].Object; i = (i + 1u) & (live->Capacity - 1u)) {
    const unsigned home = AgxD3d12LiveSlot(live, live->Entry[i].Object);
    if (((i - home) & (live->Capacity - 1u)) < ((i - hole) & (live->Capacity - 1u))) continue;
    live->Entry[hole] = live->Entry[i];
    live->Entry[i].Object = NULL;
    hole = i;
  }
  return 1;
}
static inline void AgxD3d12LiveFree(AGX_D3D12_LIVE_HEAPS *live) {
  free(live->Entry);
  memset(live, 0, sizeof(*live));
}

#endif
