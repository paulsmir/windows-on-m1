/* Process-lifetime store of translated shaders (dxbc_translation_cache.h).
 * SPDX-License-Identifier: MIT */
#include "dxbc_translation_cache.h"
#include "dxbc_to_nir.h"
#include "nir.h"
#include "nir_serialize.h"
#include "util/blob.h"
#include "../winsys/agx_win32_disk_cache.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK store_lock = SRWLOCK_INIT;
#define STORE_LOCK() AcquireSRWLockExclusive(&store_lock)
#define STORE_UNLOCK() ReleaseSRWLockExclusive(&store_lock)
#else
#include <pthread.h>
static pthread_mutex_t store_lock = PTHREAD_MUTEX_INITIALIZER;
#define STORE_LOCK() pthread_mutex_lock(&store_lock)
#define STORE_UNLOCK() pthread_mutex_unlock(&store_lock)
#endif

/* Every environment switch a translator reads (tests/test_translation_cache.py
 * holds this list against the sources). */
static const char *const translator_switches[] = {
   "APPLE_AGX_DXIL_MIN16",      "APPLE_AGX_D3D12_NULL_PS",  "APPLE_AGX_DXIL_INDEX_MASK_ADD",
   "APPLE_AGX_DXIL_INDEX_MASK", "APPLE_AGX_DXIL_CLIP_CULL", "APPLE_AGX_D3D_CF_OPT",
   "APPLE_AGX_D3D_SCRATCH_ARRAYS", "DXIL_SPIRV_CONFIG",
};

struct entry {
   uint64_t hash, checksum, used;
   size_t key_bytes, nir_bytes;
   struct dxbc_binding_map map;
   unsigned char *data; /* key, then serialized NIR */
};

static struct entry entries[DXBC_TRANSLATION_CACHE_ENTRIES];
static size_t budget = DXBC_TRANSLATION_CACHE_BUDGET;
static uint64_t uses;
static struct dxbc_translation_stats stats;

static uint64_t
fnv64(uint64_t h, const void *data, size_t bytes)
{
   const unsigned char *p = data;
   for (size_t i = 0; i < bytes; ++i)
      h = (h ^ p[i]) * 1099511628211ull;
   return h;
}

static uint64_t
entry_checksum(const struct entry *e)
{
   return fnv64(fnv64(14695981039346656037ull, e->data + e->key_bytes, e->nir_bytes), &e->map, sizeof(e->map));
}

/* process: with the compiler options, which hold addresses. The key of another
 * run's entry leaves them out: they are constants of the driver build, one
 * table for each stage, and the build is part of that key. */
static bool
write_key(struct blob *key, const struct dxbc_translation_input *in, bool process)
{
   if (!in || !in->tokens || !in->bytes || !in->limits || !in->options)
      return false;
   const uint64_t options = (uintptr_t)in->options;
   blob_write_uint32(key, in->stage);
   blob_write_bytes(key, in->limits, DXBC_BINDING_KIND_COUNT * sizeof(uint32_t));
   blob_write_uint32(key, in->passthrough_registers);
   blob_write_uint32(key, in->passthrough_positions);
   if (process) {
      blob_write_bytes(key, &options, sizeof(options));
      blob_write_bytes(key, in->options, sizeof(*in->options));
   }
   blob_write_uint32(key, in->xfb != NULL);
   if (in->xfb)
      blob_write_bytes(key, in->xfb, sizeof(*in->xfb));
   for (unsigned i = 0; i < ARRAY_SIZE(translator_switches); ++i) {
      const char *value = getenv(translator_switches[i]);
      blob_write_uint32(key, value != NULL);
      blob_write_string(key, value ? value : "");
   }
   blob_write_uint64(key, in->bytes);
   blob_write_bytes(key, in->tokens, in->bytes);
   return !key->out_of_memory;
}

static void
drop(struct entry *e)
{
   stats.bytes -= (uint32_t)(e->key_bytes + e->nir_bytes);
   stats.entries--;
   free(e->data);
   memset(e, 0, sizeof(*e));
}

static struct entry *
find(const struct blob *key, uint64_t hash)
{
   for (unsigned i = 0; i < DXBC_TRANSLATION_CACHE_ENTRIES; ++i) {
      struct entry *e = &entries[i];
      if (e->data && e->hash == hash && e->key_bytes == key->size && !memcmp(e->data, key->data, key->size))
         return e;
   }
   return NULL;
}

/* Keeps a copy of a serialized translation under this process key. */
static void
keep(const struct blob *key, const void *nir, size_t nir_bytes, const struct dxbc_binding_map *map)
{
   struct entry e = {.key_bytes = key->size, .nir_bytes = nir_bytes, .map = *map};
   e.hash = fnv64(14695981039346656037ull, key->data, key->size);
   const size_t total = e.key_bytes + e.nir_bytes;
   e.data = malloc(total);
   if (e.data) {
      memcpy(e.data, key->data, e.key_bytes);
      memcpy(e.data + e.key_bytes, nir, e.nir_bytes);
      e.checksum = entry_checksum(&e);
   }
   STORE_LOCK();
   if (e.data && total <= budget && !find(key, e.hash)) {
      struct entry *slot = NULL;
      for (;;) {
         struct entry *oldest = NULL;
         slot = NULL;
         for (unsigned i = 0; i < DXBC_TRANSLATION_CACHE_ENTRIES; ++i) {
            if (!entries[i].data)
               slot = &entries[i];
            else if (!oldest || entries[i].used < oldest->used)
               oldest = &entries[i];
         }
         if (slot && stats.bytes + total <= budget)
            break;
         drop(oldest);
         stats.evictions++;
      }
      e.used = ++uses;
      *slot = e;
      stats.entries++;
      stats.bytes += (uint32_t)total;
      e.data = NULL;
   }
   STORE_UNLOCK();
   free(e.data);
}

/* The slots of a map become indices of the owner's tables: what the translators
 * can give for these limits, and nothing else. */
static bool
map_valid(const struct dxbc_binding_map *map, const uint32_t *limits)
{
   if (map->active > 1 || (!map->active && map->count) || !dxbc_binding_map_whole(map))
      return false;
   for (uint32_t i = 0; i < map->count; ++i) {
      const struct dxbc_binding *b = dxbc_binding_at(map, i);
      if (b->kind >= DXBC_BINDING_KIND_COUNT ||
          (b->flags & ~(DXBC_BINDING_OPTIONAL | DXBC_BINDING_HEAP | DXBC_BINDING_DIRECT)))
         return false;
      if (b->slot >= (b->flags & DXBC_BINDING_HEAP ? DXBC_HEAP_RANGE_MAX : limits[b->kind] & ~DXBC_BINDING_LIMIT_FLAGS))
         return false;
   }
   return true;
}

/* The bindings of a map behind its own ones: in an entry they follow the map,
 * whose pointer to them is this process's and is stored as NULL. */
static uint32_t
map_tail(const struct dxbc_binding_map *map)
{
   return map->count > DXBC_BINDING_MAP_MAX ? map->count - DXBC_BINDING_MAP_MAX : 0;
}

/* The map at the start of a value; the bytes it takes, or 0: not a map that a
 * translator gives for these limits, or out of memory. */
static size_t
map_read(const unsigned char *value, size_t size, const uint32_t *limits, struct dxbc_binding_map *map)
{
   if (size < sizeof(*map))
      return 0;
   memcpy(map, value, sizeof(*map));
   const size_t own = sizeof(map->bindings), more = (size_t)map_tail(map) * sizeof(*map->bindings);
   if (map->more || map_tail(map) > DXBC_HEAP_RANGE_MAX || more > size - sizeof(*map))
      return 0;
   if (more) {
      struct dxbc_binding *all = malloc(own + more);
      if (!all)
         return 0;
      memcpy(all, map->bindings, own);
      memcpy((unsigned char *)all + own, value + sizeof(*map), more);
      const uint32_t count = map->count;
      map->more = all + DXBC_BINDING_MAP_MAX;
      const bool good = map_valid(map, limits) && dxbc_binding_map_fill(map, all, count);
      free(all);
      return good ? sizeof(*map) + more : 0;
   }
   return map_valid(map, limits) ? sizeof(*map) : 0;
}

/* An earlier run's translation: the binding map, then the serialized NIR. */
static void *
from_disk(const struct dxbc_translation_input *in, struct dxbc_binding_map *map, size_t *bytes)
{
   if (!agx_win32_disk_active(AGX_WIN32_DISK_TRANSLATION))
      return NULL;
   struct blob other;
   unsigned char *value = NULL, *copy = NULL;
   size_t size = 0;
   blob_init(&other);
   if (write_key(&other, in, false))
      value = agx_win32_disk_get(AGX_WIN32_DISK_TRANSLATION, other.data, other.size, &size);
   if (value) {
      const size_t head = map_read(value, size, in->limits, map);
      if (!head || head == size) {
         agx_win32_disk_reject(AGX_WIN32_DISK_TRANSLATION);
      } else if ((copy = malloc(size - head)) != NULL) {
         *bytes = size - head;
         memcpy(copy, value + head, *bytes);
      }
   }
   free(value);
   blob_finish(&other);
   return copy;
}

struct nir_shader *
dxbc_translation_cache_get(const struct dxbc_translation_input *in, struct dxbc_binding_map *map)
{
   struct blob key;
   void *copy = NULL;
   size_t bytes = 0;
   struct dxbc_binding_map found = {0};
   blob_init(&key);
   if (!map || !write_key(&key, in, true)) {
      blob_finish(&key);
      return NULL;
   }
   const uint64_t hash = fnv64(14695981039346656037ull, key.data, key.size);
   STORE_LOCK();
   struct entry *e = find(&key, hash);
   if (e && entry_checksum(e) != e->checksum) {
      drop(e);
      stats.dropped++;
      e = NULL;
   }
   if (e && (copy = malloc(e->nir_bytes)) != NULL) {
      bytes = e->nir_bytes;
      memcpy(copy, e->data + e->key_bytes, bytes);
      found = e->map;
      e->used = ++uses;
      stats.hits++;
   } else {
      stats.misses++;
   }
   STORE_UNLOCK();
   const bool disk = !copy && (copy = from_disk(in, &found, &bytes)) != NULL;
   if (!copy) {
      blob_finish(&key);
      return NULL;
   }
   struct blob_reader reader;
   blob_reader_init(&reader, copy, bytes);
   nir_shader *nir = nir_deserialize(NULL, in->options, &reader);
   const bool whole = nir && !reader.overrun && reader.current == reader.end && nir->info.stage == in->stage;
   if (disk && whole)
      keep(&key, copy, bytes, &found);
   else if (disk)
      agx_win32_disk_reject(AGX_WIN32_DISK_TRANSLATION);
   blob_finish(&key);
   free(copy);
   if (!whole) {
      ralloc_free(nir);
      return NULL;
   }
   *map = found;
   return nir;
}

void
dxbc_translation_cache_put(const struct dxbc_translation_input *in, const struct nir_shader *nir,
                           const struct dxbc_binding_map *map)
{
   struct blob key, body, other;
   if (!nir || !map)
      return;
   blob_init(&key);
   /* blob alignment is relative to the blob: the NIR is written on its own */
   blob_init(&body);
   blob_init(&other);
   if (write_key(&key, in, true)) {
      nir_serialize(&body, nir, false);
      if (!body.out_of_memory)
         keep(&key, body.data, body.size, map);
   }
   if (agx_win32_disk_active(AGX_WIN32_DISK_TRANSLATION) && dxbc_binding_map_whole(map) && body.size &&
       !body.out_of_memory && write_key(&other, in, false)) {
      struct blob value;
      blob_init(&value);
      struct dxbc_binding_map own = *map;
      own.more = NULL;
      blob_write_bytes(&value, &own, sizeof(own));
      if (map_tail(map))
         blob_write_bytes(&value, map->more, map_tail(map) * sizeof(*map->more));
      blob_write_bytes(&value, body.data, body.size);
      if (!value.out_of_memory)
         agx_win32_disk_put(AGX_WIN32_DISK_TRANSLATION, other.data, other.size, value.data, value.size);
      blob_finish(&value);
   }
   blob_finish(&other);
   blob_finish(&body);
   blob_finish(&key);
}

void
dxbc_translation_cache_stats(struct dxbc_translation_stats *out)
{
   STORE_LOCK();
   *out = stats;
   STORE_UNLOCK();
}

void
dxbc_translation_cache_reset_for_test(size_t new_budget)
{
   STORE_LOCK();
   for (unsigned i = 0; i < DXBC_TRANSLATION_CACHE_ENTRIES; ++i)
      if (entries[i].data)
         drop(&entries[i]);
   memset(&stats, 0, sizeof(stats));
   budget = new_budget;
   STORE_UNLOCK();
}

void
dxbc_translation_cache_damage_for_test(int how)
{
   STORE_LOCK();
   struct entry *e = NULL;
   for (unsigned i = 0; i < DXBC_TRANSLATION_CACHE_ENTRIES; ++i)
      if (entries[i].data && (!e || entries[i].used > e->used))
         e = &entries[i];
   if (e && how == 0)
      e->data[e->key_bytes + e->nir_bytes / 2] ^= 0x40;
   if (e && how == 1) {
      stats.bytes -= 16;
      e->nir_bytes -= 16;
   }
   STORE_UNLOCK();
}
