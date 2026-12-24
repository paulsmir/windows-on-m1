#ifndef APPLE_AGX_G3_NATIVE_CACHE_H
#define APPLE_AGX_G3_NATIVE_CACHE_H

/* KMD-owned proof hints, serialized by the G3 state lock. Keys are identities,
 * never dereferenced pointers. Bounded four-way replacement can cause a miss,
 * never a false hit. No allocation or page walk on the lookup path. */
#define APPLE_AGX_G3_NATIVE_CACHE_BUCKETS 1024u
#define APPLE_AGX_G3_NATIVE_CACHE_WAYS 4u
typedef struct _APPLE_AGX_G3_NATIVE_PROOF {
  unsigned long long Allocation, Va, Bytes, Token;
  unsigned int Access;
} APPLE_AGX_G3_NATIVE_PROOF;
/* Receipt only, shared by every cache. Topology is indexed by
 * APPLE_AGX_GPUVA_G3_TOPOLOGY_*: events, and the proofs in force then (all
 * dropped, but kept at TOPOLOGY_KEPT). */
typedef struct _APPLE_AGX_G3_NATIVE_CACHE_STATS {
  unsigned long long Hits, MissesNew, MissesStale;
  unsigned long long Topology[7], TopologyProofs[7];
  unsigned long long MappingDrops, Checks, ChecksFailed;
} APPLE_AGX_G3_NATIVE_CACHE_STATS;
/* One of this many kept links has its next hit of an older proof walked. */
#define APPLE_AGX_G3_NATIVE_CACHE_CHECK_LINKS 8u
typedef struct _APPLE_AGX_G3_NATIVE_CACHE {
  unsigned long long Clock, InvalidBefore;
  /* Proofs up to this token owe one check (0: none); links kept; proofs in
   * force (Token above InvalidBefore). */
  unsigned long long CheckBefore, KeptLinks, Live;
  APPLE_AGX_G3_NATIVE_CACHE_STATS *Stats; /* or NULL */
  APPLE_AGX_G3_NATIVE_PROOF Entries[APPLE_AGX_G3_NATIVE_CACHE_BUCKETS]
                                     [APPLE_AGX_G3_NATIVE_CACHE_WAYS];
} APPLE_AGX_G3_NATIVE_CACHE;

static inline unsigned int AppleAgxG3NativeCacheBucket(unsigned long long key) {
  key ^= key >> 17;
  key ^= key >> 31;
  return (unsigned int)(key >> 4) & (APPLE_AGX_G3_NATIVE_CACHE_BUCKETS - 1u);
}

static inline void AppleAgxG3NativeCacheInvalidateAll(
    APPLE_AGX_G3_NATIVE_CACHE *cache) {
  cache->InvalidBefore = cache->Clock;
  cache->CheckBefore = 0ULL;
  cache->Live = 0ULL;
}

/* A topology change: Kept (a table linked into an empty slot) keeps every
 * proof, anything else drops them all. Reason: APPLE_AGX_GPUVA_G3_TOPOLOGY_*. */
static inline void AppleAgxG3NativeCacheTopology(
    APPLE_AGX_G3_NATIVE_CACHE *cache, unsigned int reason, int kept) {
  if (cache->Stats && reason < 7u) {
    ++cache->Stats->Topology[reason];
    cache->Stats->TopologyProofs[reason] += cache->Live;
  }
  if (!kept) AppleAgxG3NativeCacheInvalidateAll(cache);
  else if (cache->KeptLinks++ % APPLE_AGX_G3_NATIVE_CACHE_CHECK_LINKS == 0ULL)
    cache->CheckBefore = cache->Clock;
}

/* After a hit: nonzero if this proof is to be walked again all the same. */
static inline int AppleAgxG3NativeCacheCheckDue(
    APPLE_AGX_G3_NATIVE_CACHE *cache, unsigned long long token) {
  if (token > cache->CheckBefore) return 0;
  cache->CheckBefore = 0ULL;
  return 1;
}

static inline void AppleAgxG3NativeCacheChecked(
    APPLE_AGX_G3_NATIVE_CACHE *cache, int ready) {
  if (!cache->Stats) return;
  ++cache->Stats->Checks;
  if (!ready) ++cache->Stats->ChecksFailed;
}

static inline void AppleAgxG3NativeCacheInvalidate(
    APPLE_AGX_G3_NATIVE_CACHE *cache, unsigned long long allocation) {
  unsigned int i, bucket = AppleAgxG3NativeCacheBucket(allocation);
  for (i = 0u; i < APPLE_AGX_G3_NATIVE_CACHE_WAYS; ++i)
    if (cache->Entries[bucket][i].Allocation == allocation) {
      if (cache->Entries[bucket][i].Token > cache->InvalidBefore) {
        --cache->Live;
        if (cache->Stats) ++cache->Stats->MappingDrops;
      }
      cache->Entries[bucket][i].Token = 0ULL;
    }
}

static inline int AppleAgxG3NativeCacheHit(
    const APPLE_AGX_G3_NATIVE_CACHE *cache, unsigned long long allocation,
    unsigned long long va, unsigned long long bytes, unsigned int access,
    unsigned long long token) {
  unsigned int i, bucket = AppleAgxG3NativeCacheBucket(allocation);
  if (!token || token <= cache->InvalidBefore) return 0;
  for (i = 0u; i < APPLE_AGX_G3_NATIVE_CACHE_WAYS; ++i) {
    const APPLE_AGX_G3_NATIVE_PROOF *p = &cache->Entries[bucket][i];
    if (p->Token == token && p->Allocation == allocation && p->Va == va &&
        p->Bytes == bytes && p->Access == access) return 1;
  }
  return 0;
}

static inline unsigned long long AppleAgxG3NativeCacheStore(
    APPLE_AGX_G3_NATIVE_CACHE *cache, unsigned long long allocation,
    unsigned long long va, unsigned long long bytes, unsigned int access) {
  unsigned int i, bucket = AppleAgxG3NativeCacheBucket(allocation);
  APPLE_AGX_G3_NATIVE_PROOF *p = 0;
  /* Exhaustion disables new hints. Never wrap into a previously issued token. */
  if (cache->Clock == ~0ULL) return 0ULL;
  for (i = 0u; i < APPLE_AGX_G3_NATIVE_CACHE_WAYS; ++i)
    if (cache->Entries[bucket][i].Allocation == allocation) {
      p = &cache->Entries[bucket][i]; break;
    }
  for (i = 0u; !p && i < APPLE_AGX_G3_NATIVE_CACHE_WAYS; ++i)
    if (cache->Entries[bucket][i].Token <= cache->InvalidBefore)
      p = &cache->Entries[bucket][i];
  if (!p) p = &cache->Entries[bucket][cache->Clock % APPLE_AGX_G3_NATIVE_CACHE_WAYS];
  if (p->Token <= cache->InvalidBefore) ++cache->Live;
  p->Allocation = allocation; p->Va = va; p->Bytes = bytes; p->Access = access;
  p->Token = ++cache->Clock;
  return p->Token;
}
#endif
