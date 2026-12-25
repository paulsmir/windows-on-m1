/* Process-lifetime, in-memory shader variant store (agx_win32_variant_cache.h).
 * SPDX-License-Identifier: MIT */
#include "agx_win32_variant_cache.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK cache_lock = SRWLOCK_INIT;
#define CACHE_LOCK() AcquireSRWLockExclusive(&cache_lock)
#define CACHE_TRYLOCK() TryAcquireSRWLockExclusive(&cache_lock)
#define CACHE_UNLOCK() ReleaseSRWLockExclusive(&cache_lock)
#else
#include <pthread.h>
static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
#define CACHE_LOCK() pthread_mutex_lock(&cache_lock)
#define CACHE_TRYLOCK() (pthread_mutex_trylock(&cache_lock) == 0)
#define CACHE_UNLOCK() pthread_mutex_unlock(&cache_lock)
#endif

void (*AgxWin32VariantCacheHook)(const uint32_t *values, unsigned count);
uint64_t (*AgxWin32VariantCacheShaderHook)(unsigned stage);
void (*AgxWin32VariantCacheHitHook)(const uint32_t *values, unsigned count);

uint32_t
agx_win32_variant_code_hash(const void *code, size_t size)
{
   const unsigned char *p = code;
   uint32_t h = 2166136261u;
   for (size_t i = 0; i < size; ++i)
      h = (h ^ p[i]) * 16777619u;
   return h;
}

#define BUCKETS 4096u

struct entry {
   struct entry *chain;      /* bucket chain */
   struct entry *newer, *older; /* LRU list */
   uint64_t hash;
   size_t key_size, blob_size;
   struct agx_win32_variant_origin origin; /* receipt only */
   /* key bytes, then blob bytes, follow the header (entry_data) */
};

static unsigned char *
entry_data(struct entry *e)
{
   return (unsigned char *)(e + 1);
}

static struct entry *buckets[BUCKETS];
static struct entry *newest, *oldest;
static size_t budget = AGX_WIN32_VARIANT_CACHE_BUDGET;
static struct agx_win32_variant_cache_stats stats;

/* FNV-1a 64: bucket selection only; equality is on the full key bytes. */
static uint64_t
key_hash(const unsigned char *key, size_t size)
{
   uint64_t h = 14695981039346656037ull;
   for (size_t i = 0; i < size; ++i)
      h = (h ^ key[i]) * 1099511628211ull;
   return h;
}

static struct entry **
find(const void *key, size_t key_size, uint64_t hash)
{
   struct entry **slot = &buckets[hash % BUCKETS];
   for (; *slot; slot = &(*slot)->chain) {
      if ((*slot)->hash == hash && (*slot)->key_size == key_size &&
          !memcmp(entry_data(*slot), key, key_size))
         return slot;
   }
   return slot;
}

static void
lru_unlink(struct entry *e)
{
   if (e->newer) e->newer->older = e->older; else newest = e->older;
   if (e->older) e->older->newer = e->newer; else oldest = e->newer;
   e->newer = e->older = NULL;
}

static void
lru_push(struct entry *e)
{
   e->older = newest;
   e->newer = NULL;
   if (newest) newest->newer = e; else oldest = e;
   newest = e;
}

static size_t
entry_bytes(const struct entry *e)
{
   return e->key_size + e->blob_size;
}

static void
evict_oldest(void)
{
   struct entry *e = oldest;
   struct entry **slot = find(entry_data(e), e->key_size, e->hash);
   *slot = e->chain;
   lru_unlink(e);
   stats.bytes -= entry_bytes(e);
   stats.entries--;
   stats.evictions++;
   free(e);
}

static void
snapshot_words(uint32_t *values)
{
   values[AGX_WIN32_VCACHE_LOOKUPS] = (uint32_t)stats.lookups;
   values[AGX_WIN32_VCACHE_HITS] = (uint32_t)stats.hits;
   values[AGX_WIN32_VCACHE_MISSES] = (uint32_t)stats.misses;
   values[AGX_WIN32_VCACHE_STORES] = (uint32_t)stats.stores;
   values[AGX_WIN32_VCACHE_EVICTIONS] = (uint32_t)stats.evictions;
   values[AGX_WIN32_VCACHE_ENTRIES] = (uint32_t)stats.entries;
   values[AGX_WIN32_VCACHE_BYTES] = (uint32_t)stats.bytes;
   const uint8_t *t = stats.last_miss_tag;
   values[AGX_WIN32_VCACHE_MISS_TAG_LO] =
      t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
   values[AGX_WIN32_VCACHE_MISS_TAG_HI] =
      t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
}

void *
agx_win32_variant_cache_get(const void *key, size_t key_size,
                            const uint8_t tag[8], size_t *blob_size,
                            struct agx_win32_variant_origin *origin)
{
   uint32_t values[AGX_WIN32_VCACHE_WORDS];
   void *copy = NULL;
   int report;
   if (!key || !key_size || !blob_size)
      return NULL;
   const uint64_t hash = key_hash(key, key_size);
   CACHE_LOCK();
   struct entry *e = *find(key, key_size, hash);
   stats.lookups++;
   if (e) {
      copy = malloc(e->blob_size ? e->blob_size : 1);
      if (copy) {
         memcpy(copy, entry_data(e) + e->key_size, e->blob_size);
         *blob_size = e->blob_size;
         if (origin)
            *origin = e->origin;
         lru_unlink(e);
         lru_push(e);
      }
   }
   if (copy) {
      stats.hits++;
   } else {
      stats.misses++;
      if (tag)
         memcpy(stats.last_miss_tag, tag, sizeof(stats.last_miss_tag));
   }
   report = (stats.lookups % AGX_WIN32_VARIANT_CACHE_REPORT_EVERY) == 0;
   if (report)
      snapshot_words(values);
   CACHE_UNLOCK();
   void (*hook)(const uint32_t *, unsigned) = AgxWin32VariantCacheHook;
   if (report && hook)
      hook(values, AGX_WIN32_VCACHE_WORDS);
   return copy;
}

int
agx_win32_variant_cache_put(const void *key, size_t key_size,
                            const void *blob, size_t blob_size,
                            const struct agx_win32_variant_origin *origin)
{
   if (!key || !key_size || (!blob && blob_size))
      return 0;
   /* Larger than the whole budget: never stored. */
   if (key_size > budget || blob_size > budget - key_size)
      return 0;
   struct entry *e = malloc(sizeof(*e) + key_size + blob_size);
   if (!e)
      return 0;
   e->hash = key_hash(key, key_size);
   e->key_size = key_size;
   e->blob_size = blob_size;
   e->origin = origin ? *origin : (struct agx_win32_variant_origin){0};
   e->chain = e->newer = e->older = NULL;
   memcpy(entry_data(e), key, key_size);
   if (blob_size)
      memcpy(entry_data(e) + key_size, blob, blob_size);
   CACHE_LOCK();
   struct entry **slot = find(key, key_size, e->hash);
   if (*slot) {
      /* another thread compiled the same variant first; keep that one */
      CACHE_UNLOCK();
      free(e);
      return 1;
   }
   while (oldest && stats.bytes + entry_bytes(e) > budget)
      evict_oldest();
   /* the eviction may have unlinked the slot's predecessor: find it again */
   slot = find(key, key_size, e->hash);
   *slot = e;
   lru_push(e);
   stats.bytes += entry_bytes(e);
   stats.entries++;
   stats.stores++;
   CACHE_UNLOCK();
   return 1;
}

void
agx_win32_variant_cache_stats(struct agx_win32_variant_cache_stats *out)
{
   if (!out)
      return;
   CACHE_LOCK();
   *out = stats;
   CACHE_UNLOCK();
}

#define PASS_WAYS 4u
struct pass_record {
   uint64_t used; /* 0: empty */
   uint32_t size;
   uint8_t key[32], data[AGX_WIN32_PASS_RECORD_BYTES];
};
static struct pass_record pass_records[AGX_WIN32_PASS_RECORDS / PASS_WAYS][PASS_WAYS];
static uint64_t pass_uses;
static uint32_t pass_stats[AGX_WIN32_PASS_WORDS];

void (*AgxWin32PassStoreHook)(const uint32_t *values, unsigned count);

/* the key is a hash already */
static struct pass_record *
pass_set(const uint8_t key[32])
{
   return pass_records[(key[0] | (uint32_t)key[1] << 8) % (AGX_WIN32_PASS_RECORDS / PASS_WAYS)];
}

int
agx_win32_pass_store_get(const uint8_t key[32], void *record, size_t size)
{
   uint32_t values[AGX_WIN32_PASS_WORDS];
   int found = 0;
   CACHE_LOCK();
   struct pass_record *set = pass_set(key);
   for (unsigned i = 0; i < PASS_WAYS && !found; ++i) {
      if (set[i].used && set[i].size == size && !memcmp(set[i].key, key, sizeof(set[i].key))) {
         memcpy(record, set[i].data, size);
         set[i].used = ++pass_uses;
         found = 1;
      }
   }
   pass_stats[AGX_WIN32_PASS_HITS] += (uint32_t)found;
   const int report = ++pass_stats[AGX_WIN32_PASS_LOOKUPS] % AGX_WIN32_VARIANT_CACHE_REPORT_EVERY == 0;
   memcpy(values, pass_stats, sizeof(values));
   CACHE_UNLOCK();
   void (*hook)(const uint32_t *, unsigned) = AgxWin32PassStoreHook;
   if (report && hook)
      hook(values, AGX_WIN32_PASS_WORDS);
   return found;
}

void
agx_win32_pass_store_put(const uint8_t key[32], const void *record, size_t size)
{
   if (size > AGX_WIN32_PASS_RECORD_BYTES)
      return;
   CACHE_LOCK();
   struct pass_record *set = pass_set(key), *slot = &set[0];
   for (unsigned i = 0; i < PASS_WAYS; ++i) {
      if (set[i].used && !memcmp(set[i].key, key, sizeof(set[i].key))) {
         slot = &set[i]; /* another thread was first */
         break;
      }
      if (set[i].used < slot->used)
         slot = &set[i];
   }
   if (!slot->used)
      pass_stats[AGX_WIN32_PASS_ENTRIES]++;
   else if (memcmp(slot->key, key, sizeof(slot->key)))
      pass_stats[AGX_WIN32_PASS_EVICTIONS]++;
   slot->used = ++pass_uses;
   slot->size = (uint32_t)size;
   memcpy(slot->key, key, sizeof(slot->key));
   memcpy(slot->data, record, size);
   CACHE_UNLOCK();
}

void
agx_win32_pass_store_late(int differ)
{
   uint32_t values[AGX_WIN32_PASS_WORDS];
   CACHE_LOCK();
   pass_stats[AGX_WIN32_PASS_LATE]++;
   pass_stats[AGX_WIN32_PASS_DIFFER] += differ ? 1u : 0u;
   memcpy(values, pass_stats, sizeof(values));
   CACHE_UNLOCK();
   void (*hook)(const uint32_t *, unsigned) = AgxWin32PassStoreHook;
   if (differ && hook && values[AGX_WIN32_PASS_DIFFER] <= 64)
      hook(values, AGX_WIN32_PASS_WORDS);
}

void
agx_win32_pass_store_last(void)
{
   uint32_t values[AGX_WIN32_PASS_WORDS];
   void (*hook)(const uint32_t *, unsigned) = AgxWin32PassStoreHook;
   if (!hook || !CACHE_TRYLOCK())
      return;
   memcpy(values, pass_stats, sizeof(values));
   CACHE_UNLOCK();
   values[AGX_WIN32_PASS_LAST] = 1;
   if (values[AGX_WIN32_PASS_LOOKUPS])
      hook(values, AGX_WIN32_PASS_WORDS);
}

void
agx_win32_pass_store_stats(uint32_t values[AGX_WIN32_PASS_WORDS])
{
   CACHE_LOCK();
   memcpy(values, pass_stats, sizeof(pass_stats));
   CACHE_UNLOCK();
}

void
agx_win32_variant_cache_reset_for_test(size_t new_budget)
{
   CACHE_LOCK();
   while (oldest)
      evict_oldest();
   memset(&stats, 0, sizeof(stats));
   memset(pass_records, 0, sizeof(pass_records));
   memset(pass_stats, 0, sizeof(pass_stats));
   budget = new_budget;
   CACHE_UNLOCK();
}
